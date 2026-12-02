#!/usr/bin/env python3
"""Unit tests for iso/upload_gdrive_resumable.py."""

from __future__ import annotations

import hashlib
import http.server
import json
import os
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import upload_gdrive_resumable as ugr  # noqa: E402


class _MockScottyState:
    def __init__(self, strict_256k_only: bool = False, fail_once_at: int | None = None) -> None:
        self.buf = bytearray()
        self.finalized = False
        self.strict_256k_only = strict_256k_only
        self.fail_once_at = fail_once_at
        self.failed_already = False


def _make_handler(state: _MockScottyState):
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *args) -> None:
            return

        def do_PUT(self) -> None:
            length = int(self.headers.get("Content-Length", "0"))
            body = self.rfile.read(length) if length else b""
            cmd = self.headers.get("X-Goog-Upload-Command", "")

            if cmd == "query":
                self.send_response(200)
                self.send_header("X-Goog-Upload-Status", "final" if state.finalized else "active")
                self.send_header("X-Goog-Upload-Size-Received", str(len(state.buf)))
                self.send_header("X-Goog-Upload-Chunk-Granularity", str(256 * 1024))
                self.send_header("Content-Length", "0")
                self.end_headers()
                return

            offset = int(self.headers.get("X-Goog-Upload-Offset", "-1"))
            if (
                state.fail_once_at is not None
                and not state.failed_already
                and offset >= state.fail_once_at
            ):
                state.failed_already = True
                self.send_response(503)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return

            if state.strict_256k_only and "finalize" not in cmd and len(body) != 256 * 1024:
                self.send_response(400)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return

            if offset != len(state.buf):
                self.send_response(400)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return

            if "finalize" not in cmd and (len(body) % (256 * 1024)) != 0:
                self.send_response(400)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return

            state.buf.extend(body)
            if "finalize" in cmd:
                state.finalized = True
                resp_json = json.dumps(
                    {
                        "id": "drive-file-123",
                        "name": "lineage-pc-gapps.iso",
                        "size": str(len(state.buf)),
                        "sha256Checksum": hashlib.sha256(state.buf).hexdigest(),
                    }
                ).encode("utf-8")
                self.send_response(200)
                self.send_header("X-Goog-Upload-Status", "final")
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(resp_json)))
                self.end_headers()
                self.wfile.write(resp_json)
            else:
                self.send_response(200)
                self.send_header("X-Goog-Upload-Status", "active")
                self.send_header("X-Goog-Upload-Size-Received", str(len(state.buf)))
                self.send_header("Content-Length", "0")
                self.end_headers()

    return Handler


class UploadGDriveResumableTests(unittest.TestCase):
    def test_hybrid_crypto_and_resumable_stream_with_retry(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            priv = tmp_dir / "priv.pem"
            pub = tmp_dir / "pub.pem"
            subprocess.run(
                ["openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:4096", "-out", str(priv)],
                check=True,
                capture_output=True,
            )
            subprocess.run(
                ["openssl", "pkey", "-in", str(priv), "-pubout", "-out", str(pub)],
                check=True,
                capture_output=True,
            )

            # 1.7 MiB payload (non-multiple of 256 KiB to exercise final chunk)
            payload = os.urandom(1750000)
            iso_file = tmp_dir / "test.iso"
            iso_file.write_bytes(payload)

            state = _MockScottyState(fail_once_at=1024 * 1024)
            srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), _make_handler(state))
            th = threading.Thread(target=srv.serve_forever, daemon=True)
            th.start()
            try:
                port = srv.server_address[1]
                secret_uri = f"http://127.0.0.1:{port}/upload/drive/v3/files?uploadType=resumable&upload_id=SECRET_TOKEN_XYZ"
                env = ugr.encrypt_envelope(secret_uri.encode("utf-8"), str(pub))
                self.assertNotIn("SECRET_TOKEN_XYZ", env)

                env_file = tmp_dir / "uri.enc"
                env_file.write_text(env, encoding="utf-8")
                res_file = tmp_dir / "result.json"

                proc = subprocess.run(
                    [
                        sys.executable,
                        str(Path(__file__).resolve().parent / "upload_gdrive_resumable.py"),
                        "upload",
                        "--file",
                        str(iso_file),
                        "--privkey",
                        str(priv),
                        "--envelope-file",
                        str(env_file),
                        "--shred-keys",
                        "--chunk-mib",
                        "1",
                        "--result-json",
                        str(res_file),
                    ],
                    check=True,
                    capture_output=True,
                    text=True,
                )
                combined_logs = proc.stdout + proc.stderr
                self.assertNotIn("SECRET_TOKEN_XYZ", combined_logs)
                self.assertFalse(priv.exists())
                self.assertFalse(env_file.exists())
                self.assertEqual(bytes(state.buf), payload)

                meta = json.loads(res_file.read_text(encoding="utf-8"))
                self.assertEqual(meta["id"], "drive-file-123")
                self.assertEqual(meta["sha256Checksum"], hashlib.sha256(payload).hexdigest())
            finally:
                srv.shutdown()
                srv.server_close()

    def test_fallback_to_256k_granularity(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            payload = os.urandom(3000000)
            iso_file = Path(tmp) / "strict.iso"
            iso_file.write_bytes(payload)

            state = _MockScottyState(strict_256k_only=True)
            srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), _make_handler(state))
            th = threading.Thread(target=srv.serve_forever, daemon=True)
            th.start()
            try:
                port = srv.server_address[1]
                uri = f"http://127.0.0.1:{port}/upload?upload_protocol=resumable"
                meta = ugr.stream_file_to_session(iso_file, uri, chunk_mib=2)
                self.assertEqual(bytes(state.buf), payload)
                self.assertEqual(meta["size"], str(len(payload)))
            finally:
                srv.shutdown()
                srv.server_close()


if __name__ == "__main__":
    unittest.main()
