#!/usr/bin/env python3
"""Stream a large ISO image to a pre-authorized Google Drive resumable session URI.

Supports:
- Ephemeral RSA-4096-OAEP-SHA256 + AES-256-CBC-PBKDF2 hybrid envelope decryption
  so one-time upload session URIs never appear in plaintext inputs, git, or logs.
- Google Scotty resumable upload protocol (`X-Goog-Upload-Command: query`,
  `upload`, `upload, finalize`, `X-Goog-Upload-Offset`, `X-Goog-Upload-Total-Size`,
  branching on `X-Goog-Upload-Status: active/final`).
- Persistent HTTP/1.1 keep-alive connections and automatic mid-stream resume via
  `X-Goog-Upload-Command: query` on transient network or 5xx errors.
"""

from __future__ import annotations

import argparse
import base64
import http.client
import json
import os
import ssl
import subprocess
import sys
import time
import urllib.parse
from pathlib import Path

DEFAULT_GRANULARITY = 256 * 1024  # 256 KiB required by Google Scotty
DEFAULT_CHUNK_MIB = 32  # 32 MiB (128 * 256 KiB)


def encrypt_envelope(plaintext: bytes, pubkey_pem_path: str) -> str:
    """Encrypt arbitrary-length bytes using RSA-4096-OAEP-SHA256 + AES-256-CBC."""
    sym_key_hex = os.urandom(32).hex().encode("ascii")
    enc_key = subprocess.run(
        [
            "openssl",
            "pkeyutl",
            "-encrypt",
            "-pubin",
            "-inkey",
            pubkey_pem_path,
            "-pkeyopt",
            "rsa_padding_mode:oaep",
            "-pkeyopt",
            "rsa_oaep_md:sha256",
            "-pkeyopt",
            "rsa_mgf1_md:sha256",
        ],
        input=sym_key_hex,
        check=True,
        capture_output=True,
    ).stdout
    enc_body = subprocess.run(
        [
            "openssl",
            "enc",
            "-aes-256-cbc",
            "-pbkdf2",
            "-salt",
            "-pass",
            f"pass:{sym_key_hex.decode('ascii')}",
        ],
        input=plaintext,
        check=True,
        capture_output=True,
    ).stdout
    return (
        base64.b64encode(enc_key).decode("ascii")
        + "."
        + base64.b64encode(enc_body).decode("ascii")
    )


def decrypt_envelope(envelope: str, privkey_pem_path: str) -> bytes:
    """Decrypt a hybrid envelope produced by `encrypt_envelope`."""
    b64_key, b64_body = envelope.strip().split(".", 1)
    sym_key_hex = subprocess.run(
        [
            "openssl",
            "pkeyutl",
            "-decrypt",
            "-inkey",
            privkey_pem_path,
            "-pkeyopt",
            "rsa_padding_mode:oaep",
            "-pkeyopt",
            "rsa_oaep_md:sha256",
            "-pkeyopt",
            "rsa_mgf1_md:sha256",
        ],
        input=base64.b64decode(b64_key),
        check=True,
        capture_output=True,
    ).stdout
    return subprocess.run(
        [
            "openssl",
            "enc",
            "-d",
            "-aes-256-cbc",
            "-pbkdf2",
            "-pass",
            f"pass:{sym_key_hex.decode('ascii')}",
        ],
        input=base64.b64decode(b64_body),
        check=True,
        capture_output=True,
    ).stdout


class _UploadClient:
    """Persistent HTTP(S) client that never leaks the target query string in logs."""

    def __init__(self, session_uri: str, timeout: int = 300) -> None:
        parts = urllib.parse.urlsplit(session_uri.strip())
        if parts.scheme not in ("https", "http") or not parts.netloc:
            raise ValueError("Invalid resumable upload URI scheme or host")
        self._scheme = parts.scheme
        self._netloc = parts.netloc
        self._target = parts.path + (f"?{parts.query}" if parts.query else "")
        self._timeout = timeout
        self._conn: http.client.HTTPConnection | None = None

    def _connect(self) -> http.client.HTTPConnection:
        if self._conn is None:
            if self._scheme == "https":
                ctx = ssl.create_default_context()
                self._conn = http.client.HTTPSConnection(
                    self._netloc, timeout=self._timeout, context=ctx
                )
            else:
                self._conn = http.client.HTTPConnection(
                    self._netloc, timeout=self._timeout
                )
        return self._conn

    def reset(self) -> None:
        if self._conn is not None:
            try:
                self._conn.close()
            except Exception:
                pass
            self._conn = None

    def put(self, headers: dict[str, str], body: bytes) -> tuple[int, dict[str, str], bytes]:
        conn = self._connect()
        req_headers = dict(headers)
        req_headers["Content-Length"] = str(len(body))
        req_headers.setdefault("Connection", "keep-alive")
        conn.request("PUT", self._target, body=body, headers=req_headers)
        resp = conn.getresponse()
        resp_body = resp.read()
        resp_headers = {k.lower(): v for k, v in resp.getheaders()}
        return resp.status, resp_headers, resp_body


def query_session(client: _UploadClient, total_size: int) -> tuple[str, int, int, bytes]:
    """Query Google Scotty for current upload status, received offset, and granularity."""
    code, hdrs, body = client.put(
        {
            "X-Goog-Upload-Command": "query",
            "X-Goog-Upload-Total-Size": str(total_size),
        },
        b"",
    )
    upload_status = hdrs.get("x-goog-upload-status", "").strip().lower()
    if not upload_status and 200 <= code < 300:
        upload_status = "final"
    received = int(hdrs.get("x-goog-upload-size-received", "0"))
    granularity = int(hdrs.get("x-goog-upload-chunk-granularity", str(DEFAULT_GRANULARITY)))
    if granularity <= 0:
        granularity = DEFAULT_GRANULARITY
    return upload_status, received, granularity, body


def stream_file_to_session(
    file_path: Path,
    session_uri: str,
    chunk_mib: int = DEFAULT_CHUNK_MIB,
    max_retries: int = 8,
) -> dict:
    """Stream `file_path` to `session_uri` and return parsed final metadata."""
    total_size = file_path.stat().st_size
    client = _UploadClient(session_uri)

    try:
        status, offset, granularity, init_body = query_session(client, total_size)
    except Exception:
        client.reset()
        status, offset, granularity = "active", 0, DEFAULT_GRANULARITY
        init_body = b""

    if status == "final":
        return _parse_final_body(init_body, total_size)
    if status and status != "active":
        raise RuntimeError(f"Unexpected initial X-Goog-Upload-Status: {status!r}")

    raw_chunk = max(granularity, chunk_mib * 1024 * 1024)
    chunk_size = (raw_chunk // granularity) * granularity

    print(
        f"[gdrive-upload] Starting stream: size={total_size} bytes, "
        f"resume_offset={offset}, chunk_size={chunk_size} bytes "
        f"(granularity={granularity})",
        flush=True,
    )

    t0 = time.monotonic()
    last_log = t0

    with file_path.open("rb") as fh:
        while offset < total_size:
            fh.seek(offset)
            remaining = total_size - offset
            to_read = min(chunk_size, remaining)
            data = fh.read(to_read)
            if not data:
                raise RuntimeError(f"Unexpected EOF at offset {offset}/{total_size}")

            is_final = (offset + len(data)) == total_size
            cmd = "upload, finalize" if is_final else "upload"
            headers = {
                "X-Goog-Upload-Command": cmd,
                "X-Goog-Upload-Offset": str(offset),
                "X-Goog-Upload-Total-Size": str(total_size),
                "Content-Type": "application/octet-stream",
            }

            attempt = 0
            while True:
                try:
                    code, hdrs, resp_body = client.put(headers, data)
                    up_status = hdrs.get("x-goog-upload-status", "").strip().lower()

                    if code == 400 and offset == 0 and chunk_size > granularity:
                        # Fall back to exact 256 KiB granularity if server rejected multi-MiB chunk
                        client.reset()
                        chunk_size = granularity
                        print(
                            f"[gdrive-upload] Falling back to chunk_size={chunk_size}",
                            flush=True,
                        )
                        break

                    if up_status == "final":
                        elapsed = max(0.001, time.monotonic() - t0)
                        mib_s = (total_size / (1024 * 1024)) / elapsed
                        print(
                            f"[gdrive-upload] Completed 100.0% ({total_size}/{total_size} bytes) "
                            f"in {elapsed:.1f}s ({mib_s:.1f} MiB/s)",
                            flush=True,
                        )
                        client.reset()
                        return _parse_final_body(resp_body, total_size)

                    if up_status == "active" and code < 400:
                        if is_final:
                            # Explicit finalize step if server treated upload+finalize separately
                            f_code, f_hdrs, f_body = client.put(
                                {
                                    "X-Goog-Upload-Command": "finalize",
                                    "X-Goog-Upload-Offset": str(total_size),
                                    "X-Goog-Upload-Total-Size": str(total_size),
                                },
                                b"",
                            )
                            if f_hdrs.get("x-goog-upload-status", "").strip().lower() == "final":
                                client.reset()
                                return _parse_final_body(f_body, total_size)
                            raise RuntimeError(
                                f"Finalize did not reach final status (HTTP {f_code})"
                            )

                        srv_recv = hdrs.get("x-goog-upload-size-received")
                        offset = int(srv_recv) if srv_recv is not None else (offset + len(data))
                        now = time.monotonic()
                        if now - last_log >= 5.0:
                            pct = (offset * 100.0) / total_size
                            mib_s = (offset / (1024 * 1024)) / max(0.001, now - t0)
                            print(
                                f"[gdrive-upload] Progress: {pct:5.1f}% "
                                f"({offset // (1024 * 1024)}/{total_size // (1024 * 1024)} MiB, "
                                f"{mib_s:.1f} MiB/s)",
                                flush=True,
                            )
                            last_log = now
                        break

                    raise RuntimeError(
                        f"Chunk at offset={offset} returned HTTP {code}, "
                        f"X-Goog-Upload-Status={up_status!r}"
                    )
                except Exception as exc:
                    attempt += 1
                    client.reset()
                    if attempt > max_retries:
                        raise RuntimeError(
                            f"Upload aborted at offset {offset} after {max_retries} retries: "
                            f"{type(exc).__name__}: {exc}"
                        ) from None
                    backoff = min(30, 2**attempt)
                    print(
                        f"[gdrive-upload] Transient error at offset {offset} "
                        f"(attempt {attempt}/{max_retries}: {type(exc).__name__}); "
                        f"querying session in {backoff}s...",
                        flush=True,
                    )
                    time.sleep(backoff)
                    try:
                        q_status, q_recv, _, q_body = query_session(client, total_size)
                        if q_status == "final":
                            client.reset()
                            return _parse_final_body(q_body, total_size)
                        if q_status == "active":
                            offset = q_recv
                            break
                    except Exception:
                        client.reset()

    client.reset()
    raise RuntimeError("Exited upload loop unexpectedly without final status")


def _parse_final_body(body: bytes, total_size: int) -> dict:
    if body:
        try:
            parsed = json.loads(body.decode("utf-8", errors="replace"))
            if isinstance(parsed, dict):
                return {
                    "id": parsed.get("id"),
                    "name": parsed.get("name"),
                    "size": parsed.get("size", str(total_size)),
                    "mimeType": parsed.get("mimeType"),
                    "md5Checksum": parsed.get("md5Checksum"),
                    "sha256Checksum": parsed.get("sha256Checksum"),
                }
        except Exception:
            pass
    return {"size": str(total_size)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_enc = sub.add_parser("encrypt", help="Encrypt a session URI from stdin with RSA+AES")
    p_enc.add_argument("--pubkey", required=True, help="Path to recipient RSA public key PEM")

    p_up = sub.add_parser("upload", help="Decrypt envelope and stream file to Google Drive")
    p_up.add_argument("--file", required=True, help="Path to file to stream")
    p_up.add_argument("--privkey", required=True, help="Path to ephemeral RSA private key PEM")
    p_up.add_argument("--envelope-file", required=True, help="Path to ciphertext envelope file")
    p_up.add_argument("--shred-keys", action="store_true", help="Delete key & envelope files immediately after decrypting")
    p_up.add_argument("--chunk-mib", type=int, default=DEFAULT_CHUNK_MIB)
    p_up.add_argument("--result-json", help="Optional path to write non-sensitive result JSON")

    args = parser.parse_args()

    if args.cmd == "encrypt":
        uri_bytes = sys.stdin.buffer.read().strip()
        if not uri_bytes:
            raise SystemExit("Empty URI on stdin")
        sys.stdout.write(encrypt_envelope(uri_bytes, args.pubkey))
        return 0

    if args.cmd == "upload":
        env_text = Path(args.envelope_file).read_text(encoding="utf-8").strip()
        session_uri = decrypt_envelope(env_text, args.privkey).decode("utf-8").strip()
        if args.shred_keys:
            for p in (args.privkey, args.envelope_file):
                try:
                    os.unlink(p)
                except OSError:
                    pass
        result = stream_file_to_session(
            Path(args.file), session_uri, chunk_mib=args.chunk_mib
        )
        print(f"[gdrive-upload] Drive result: {json.dumps(result)}", flush=True)
        if args.result_json:
            Path(args.result_json).write_text(json.dumps(result, indent=2), encoding="utf-8")
        return 0

    return 1


if __name__ == "__main__":
    raise SystemExit(main())
