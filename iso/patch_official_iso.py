#!/usr/bin/env python3
"""Rootless patcher that injects out-of-the-box MacBookPro10,1 support into an official LineageOS-for-PC ISO.

Why this exists:
  mateusseiboth's official LineageOS-for-PC releases verify OTA packages against upstream's
  /system_ext/etc/update-cert.pem and query upstream's official updates.json feed. By injecting the
  MacBookPro10,1 hardware & policy layer + Broadcom BCM4331 b43 firmware + the persistent
  addons/00-mbp101.img overlay into an official ISO (without altering update-cert.pem, pc.updates.url,
  efi.img, or the ISO's PVD UUID), the resulting ISO:
    1. Boots out of the box on MacBookPro10,1 (both Live USB and Installed SSD modes),
    2. Safely powers off the discrete NVIDIA GeForce GT 650M via apple-gmux / vgaswitcheroo,
    3. Enables Broadcom BCM4331 Wi-Fi, CS4206 quad-speaker audio, Retina 240 dpi, SMC 80% charge limit,
       ALS adaptive brightness, FaceTime HD camera, Bluetooth, bcm5974 trackpad, and clean S3 sleep, and
    4. Continues receiving and installing official upstream OTA updates seamlessly, with 00-mbp101.img
       preserving all MacBookPro10,1 drivers, firmware, and policies across every OTA.

Usage:
  # Full ISO mode (requires e2fsprogs + gcc + xorriso; runs 100% rootlessly, no sudo/loop-mount):
  python3 iso/patch_official_iso.py official-lineage-24.0.iso -o lineage-24.0-mbp101.iso --fetch-b43

  # Standalone raw system.img mode (requires only e2fsprogs + gcc):
  python3 iso/patch_official_iso.py --system-only system.img -o system-mbp101.img --fetch-b43
"""

import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parent
sys.path.insert(0, str(REPO_ROOT / "addons"))

from make_mbp101_addon import (  # noqa: E402
    AID_ROOT,
    AID_SHELL,
     _find_e2fs_tool,
    collect_mbp101_entries,
    compile_static_helper,
    create_mbp101_addon,
    ensure_b43_firmware,
    mode_and_gid_for,
    selinux_label_for,
)

SPARSE_MAGIC = bytes.fromhex("3aff26ed")
PVD_SECTOR_OFFSET = 16 * 2048
PVD_VOLID_SLICE = slice(PVD_SECTOR_OFFSET + 40, PVD_SECTOR_OFFSET + 72)
PVD_MOD_DATE_SLICE = slice(PVD_SECTOR_OFFSET + 813, PVD_SECTOR_OFFSET + 829)

EARLY_INIT_HOOK = "    exec - root root -- /system/bin/sh /vendor/bin/pc-mbp101.sh early-init"
UEVENTD_BL_POWER = "/sys/class/backlight/*    bl_power      0664   system     system"
UEVENTD_KBD_LED = "/sys/class/leds/smc::kbd_backlight  brightness  0664   system     system"


def is_android_sparse(image):
    with open(image, "rb") as f:
        return f.read(4) == SPARSE_MAGIC


def read_iso_metadata(iso_path):
    """Extract the Primary Volume Descriptor volume ID, 16-digit modification stamp, and 512-byte hybrid MBR."""
    with open(iso_path, "rb") as f:
        mbr = f.read(512)
        f.seek(PVD_SECTOR_OFFSET)
        pvd = f.read(2048)
    if len(pvd) < 880 or pvd[0:6] != b"\x01CD001":
        raise ValueError(f"{iso_path}: missing ISO9660 Primary Volume Descriptor at sector 16")
    volid = pvd[40:72].decode("ascii", "replace").strip() or "LINEAGE_PC"
    stamp = pvd[813:829].decode("ascii", "replace")
    if not re.fullmatch(r"\d{16}", stamp):
        raise ValueError(f"{iso_path}: unexpected PVD modification timestamp {stamp!r}")
    return {"volid": volid, "stamp": stamp, "mbr": mbr}


def patch_init_pc_rc_text(text):
    """Idempotently insert pc-mbp101.sh early-init right before ro.sf.lcd_density in init.pc.rc."""
    if "pc-mbp101.sh early-init" in text:
        return text
    lines = text.splitlines(keepends=True)
    out = []
    inserted = False
    for line in lines:
        if not inserted and "setprop ro.sf.lcd_density" in line:
            out.append(EARLY_INIT_HOOK + "\n")
            inserted = True
        out.append(line)
    if not inserted:
        out.append("\non early-init\n" + EARLY_INIT_HOOK + "\n")
    return "".join(out)


def patch_ueventd_rc_text(text):
    """Idempotently add bl_power and smc::kbd_backlight rules to ueventd.rc."""
    additions = []
    if "bl_power" not in text:
        additions.append(UEVENTD_BL_POWER)
    if "smc::kbd_backlight" not in text:
        additions.append(UEVENTD_KBD_LED)
    if not additions:
        return text
    suffix = ("" if text.endswith("\n") else "\n") + "\n".join(additions) + "\n"
    return text + suffix


def patch_grub_cfg_text(text):
    """Idempotently add a MacBookPro10,1 live boot entry (with hid_apple.fnmode=1; never acpi_backlight=native)."""
    marker = 'menuentry "LineageOS (MacBookPro10,1 Retina)"'
    if marker in text:
        return text
    m = re.search(
        r'menuentry "LineageOS" \{\s*linux (/\S+)\s+([^\n]+)\n\s*initrd (/\S+)\s*\}',
        text,
    )
    if not m:
        return text
    kernel_path, cmdline, initrd_path = m.group(1), m.group(2).strip(), m.group(3)
    mbp_entry = (
        f'{marker} {{\n'
        f'    linux {kernel_path} {cmdline} hid_apple.fnmode=1\n'
        f'    initrd {initrd_path}\n'
        f'}}\n\n'
    )
    insert_at = m.end()
    return text[:insert_at] + "\n\n" + mbp_entry.rstrip("\n") + text[insert_at:]


def _debugfs_read_file(debugfs_bin, image, ext_path, work_dir):
    dump_target = Path(work_dir) / "dump.tmp"
    dump_target.unlink(missing_ok=True)
    res = subprocess.run(
        [debugfs_bin, "-R", f"dump {ext_path} {dump_target}", str(image)],
        capture_output=True,
        text=True,
    )
    if res.returncode == 0 and dump_target.is_file():
        data = dump_target.read_bytes()
        dump_target.unlink(missing_ok=True)
        return data
    return None


def _debugfs_stat_exists(debugfs_bin, image, ext_path):
    out = subprocess.run(
        [debugfs_bin, "-R", f"stat {ext_path}", str(image)],
        capture_output=True,
        text=True,
    ).stdout
    return "Inode:" in out


def _ext4_free_bytes(image):
    debugfs_bin = _find_e2fs_tool("debugfs")
    out = subprocess.run([debugfs_bin, "-R", "stats", str(image)], capture_output=True, text=True, check=True).stdout
    free_blocks = None
    block_size = None
    for line in out.splitlines():
        if line.startswith("Free blocks:"):
            free_blocks = int(line.split(":", 1)[1].strip())
        elif line.startswith("Block size:"):
            block_size = int(line.split(":", 1)[1].strip())
    if free_blocks is None or block_size is None:
        return 0
    return free_blocks * block_size


def _ensure_ext4_headroom(image, needed_bytes):
    free_now = _ext4_free_bytes(image)
    margin = needed_bytes + (24 << 20)
    if free_now >= margin:
        return
    e2fsck = _find_e2fs_tool("e2fsck")
    resize2fs = _find_e2fs_tool("resize2fs")
    cur_size = Path(image).stat().st_size
    # Keep non-multiple of 256 KiB or 4 KiB-aligned size; grow by needed + 32 MiB.
    grow_to_mb = (cur_size + margin + (16 << 20)) // (1 << 20) + 1
    subprocess.run([e2fsck, "-fy", str(image)], capture_output=True)
    subprocess.run([resize2fs, str(image), f"{grow_to_mb}M"], check=True, capture_output=True)


def inject_files_into_ext4(image, staged_files):
    """Inject a list of (host_file_path, ext4_rel_posix) into an existing ext4 image via debugfs -w."""
    debugfs_bin = _find_e2fs_tool("debugfs")
    e2fsck_bin = _find_e2fs_tool("e2fsck")

    total_payload = sum(Path(src).stat().st_size for src, _ in staged_files)
    _ensure_ext4_headroom(image, total_payload)

    # Collect all ancestor directories that may need to be created.
    dirs = []
    seen_dirs = set()
    for _, rel_dest in staged_files:
        parts = rel_dest.strip("/").split("/")[:-1]
        cur = ""
        for p in parts:
            cur = f"{cur}/{p}" if cur else p
            if cur not in seen_dirs:
                seen_dirs.add(cur)
                dirs.append(cur)

    cmds = []
    for d in dirs:
        ext_d = "/" + d
        if not _debugfs_stat_exists(debugfs_bin, image, ext_d):
            mode, gid = mode_and_gid_for(d, is_dir=True)
            label = selinux_label_for(d)
            cmds += [
                f"mkdir {ext_d}",
                f"sif {ext_d} uid {AID_ROOT}",
                f"sif {ext_d} gid {gid}",
                f"sif {ext_d} mode {mode}",
                f'ea_set {ext_d} security.selinux "{label}"',
            ]

    for src, rel_dest in staged_files:
        rel_clean = rel_dest.strip("/")
        ext_path = "/" + rel_clean
        mode, gid = mode_and_gid_for(rel_clean, is_dir=False)
        label = selinux_label_for(rel_clean)
        cmds += [
            f"rm {ext_path}",
            f"write {Path(src).resolve()} {ext_path}",
            f"sif {ext_path} uid {AID_ROOT}",
            f"sif {ext_path} gid {gid}",
            f"sif {ext_path} mode {mode}",
            f'ea_set {ext_path} security.selinux "{label}"',
        ]

    with tempfile.TemporaryDirectory(prefix="mbp101-dbg-") as tmp:
        cmd_file = Path(tmp) / "inject.cmds"
        cmd_file.write_text("\n".join(cmds) + "\n")
        subprocess.run([debugfs_bin, "-w", "-f", str(cmd_file), str(image)], check=True, capture_output=True)

    subprocess.run([e2fsck_bin, "-fy", str(image)], capture_output=True)


def patch_system_image(system_img, out_img=None, repo_root=REPO_ROOT, smc_bin=None, mixer_bin=None,
                       b43_dir=None, fetch_b43=False):
    """Inject MacBookPro10,1 binaries, scripts, init/ueventd hooks, .idc files, b43 fw, and 00-mbp101.img."""
    system_img = Path(system_img)
    if is_android_sparse(system_img):
        raise ValueError(f"{system_img} is an Android sparse image; convert with simg2img first")

    target_img = Path(out_img) if out_img else system_img
    if target_img.resolve() != system_img.resolve():
        target_img.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(system_img, target_img)

    debugfs_bin = _find_e2fs_tool("debugfs")
    with tempfile.TemporaryDirectory(prefix="mbp101-sys-") as work:
        work_path = Path(work)

        # Record upstream's official OTA signing certificate hash before patching (must stay identical).
        ota_cert_path = "/system/system_ext/etc/update-cert.pem"
        cert_before = _debugfs_read_file(debugfs_bin, target_img, ota_cert_path, work_path)
        cert_sha_before = hashlib.sha256(cert_before).hexdigest() if cert_before else None

        if smc_bin is None:
            smc_bin = compile_static_helper(Path(repo_root) / "mbp101/pc_mbp101_smc.c", work_path / "pc-mbp101-smc")
        if mixer_bin is None:
            mixer_bin = compile_static_helper(Path(repo_root) / "mbp101/pc_mbp101_mixer.c", work_path / "pc-mbp101-mixer")
        resolved_b43 = ensure_b43_firmware(b43_dir=b43_dir, fetch=fetch_b43, work_dir=work_path)

        # Build the persistent OTA overlay image 00-mbp101.img so installed SSD boots survive upstream OTAs.
        addon_img = work_path / "00-mbp101.img"
        create_mbp101_addon(
            addon_img,
            repo_root=repo_root,
            smc_bin=smc_bin,
            mixer_bin=mixer_bin,
            b43_dir=resolved_b43,
            fetch_b43=False,
        )

        staged = collect_mbp101_entries(
            repo_root=repo_root,
            smc_bin=smc_bin,
            mixer_bin=mixer_bin,
            b43_dir=resolved_b43,
            include_ueventd=False,
        )
        staged.append((addon_img, "system/vendor/etc/mbp101/00-mbp101.img"))

        # Patch existing init.pc.rc and ueventd.rc inside system.img idempotently.
        orig_init = _debugfs_read_file(debugfs_bin, target_img, "/system/vendor/etc/init/hw/init.pc.rc", work_path)
        if orig_init is not None:
            patched_init = work_path / "init.pc.rc"
            patched_init.write_text(patch_init_pc_rc_text(orig_init.decode("utf-8")))
            staged.append((patched_init, "system/vendor/etc/init/hw/init.pc.rc"))

        orig_ueventd = _debugfs_read_file(debugfs_bin, target_img, "/system/vendor/etc/ueventd.rc", work_path)
        if orig_ueventd is not None:
            patched_ueventd = work_path / "ueventd.rc"
            patched_ueventd.write_text(patch_ueventd_rc_text(orig_ueventd.decode("utf-8")))
            staged.append((patched_ueventd, "system/vendor/etc/ueventd.rc"))
        elif (Path(repo_root) / "rootdir/ueventd.rc").is_file():
            staged.append((Path(repo_root) / "rootdir/ueventd.rc", "system/vendor/etc/ueventd.rc"))

        inject_files_into_ext4(target_img, staged)

        if cert_sha_before is not None:
            cert_after = _debugfs_read_file(debugfs_bin, target_img, ota_cert_path, work_path)
            cert_sha_after = hashlib.sha256(cert_after).hexdigest() if cert_after else None
            if cert_sha_after != cert_sha_before:
                raise RuntimeError("Official OTA certificate hash changed unexpectedly during patching!")

    return target_img


def repack_xorriso_args(out_iso, tree, stamp, volid, mbr_file):
    return [
        "xorriso", "-as", "mkisofs", "-graft-points", f"--modification-date={stamp}",
        "-b", "boot/grub/i386-pc/eltorito.img", "-no-emul-boot", "-boot-load-size", "4",
        "-boot-info-table", "--grub2-boot-info", "--grub2-mbr", str(mbr_file),
        "--efi-boot", "efi.img", "-efi-boot-part", "--efi-boot-image", "--protective-msdos-label",
        "-r", "-iso-level", "3", "-volid", volid, "-o", str(out_iso), str(tree),
    ]


def patch_iso(in_iso, out_iso, repo_root=REPO_ROOT, smc_bin=None, mixer_bin=None,
              b43_dir=None, fetch_b43=False, delete_input=False):
    """Extract an official LineageOS-for-PC ISO, patch lineage/system.img + GRUB menus, and repack."""
    if not shutil.which("xorriso"):
        raise RuntimeError(
            "xorriso is required to unpack/repack full .iso images (e.g. `apt install xorriso`), "
            "or use `--system-only system.img` to patch a raw system.img directly."
        )
    in_iso = Path(in_iso)
    out_iso = Path(out_iso)
    meta = read_iso_metadata(in_iso)

    out_iso.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="mbp101-iso-", dir=out_iso.parent) as work:
        work_path = Path(work)
        tree = work_path / "iso"
        tree.mkdir()

        subprocess.run(
            ["xorriso", "-osirrox", "on", "-indev", str(in_iso), "-extract", "/", str(tree)],
            check=True,
            capture_output=True,
        )
        if delete_input:
            in_iso.unlink(missing_ok=True)
        # Ensure extracted files/dirs are writable by the current non-root user.
        for entry in [tree, *tree.rglob("*")]:
            if entry.is_symlink():
                continue
            mode = entry.stat().st_mode
            entry.chmod(mode | (0o700 if entry.is_dir() else 0o600))

        sys_img = tree / "lineage/system.img"
        if not sys_img.is_file():
            raise FileNotFoundError(f"{in_iso} does not contain /lineage/system.img")

        patch_system_image(
            sys_img,
            repo_root=repo_root,
            smc_bin=smc_bin,
            mixer_bin=mixer_bin,
            b43_dir=b43_dir,
            fetch_b43=fetch_b43,
        )

        for cfg_rel in ("boot/grub/grub.cfg", "boot/grub/loopback.cfg"):
            cfg_path = tree / cfg_rel
            if cfg_path.is_file():
                cfg_path.write_text(patch_grub_cfg_text(cfg_path.read_text()))

        mbr_file = work_path / "boot_hybrid.img"
        # First 432 bytes hold GRUB's hybrid MBR bootstrap code (xorriso fills partition entries).
        mbr_file.write_bytes(meta["mbr"][:432] + bytes(512 - 432))

        subprocess.run(
            repack_xorriso_args(out_iso, tree, meta["stamp"], meta["volid"], mbr_file),
            check=True,
            capture_output=True,
        )

    return out_iso


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("input", nargs="?", type=Path, help="Input official LineageOS-for-PC .iso")
    ap.add_argument("--system-only", type=Path, metavar="SYSTEM_IMG",
                    help="Patch a standalone raw ext4 system.img instead of a full .iso")
    ap.add_argument("-o", "--out", type=Path, required=True, help="Output .iso or system.img path")
    ap.add_argument("--b43-dir", type=Path, help="Directory holding extracted b43/*.fw firmware blobs")
    ap.add_argument("--fetch-b43", action="store_true",
                    help="Download & extract Broadcom BCM4331 b43 firmware automatically (recommended)")
    ap.add_argument("--smc-bin", type=Path, help="Prebuilt static pc-mbp101-smc binary")
    ap.add_argument("--mixer-bin", type=Path, help="Prebuilt static pc-mbp101-mixer binary")
    ap.add_argument("--delete-input", action="store_true",
                    help="Delete input .iso right after extraction to save disk space in CI")
    args = ap.parse_args()

    if bool(args.input) == bool(args.system_only):
        ap.error("Provide either an input .iso positional argument OR --system-only SYSTEM_IMG")

    if args.system_only:
        out = patch_system_image(
            args.system_only,
            out_img=args.out,
            smc_bin=args.smc_bin,
            mixer_bin=args.mixer_bin,
            b43_dir=args.b43_dir,
            fetch_b43=args.fetch_b43,
        )
    else:
        out = patch_iso(
            args.input,
            args.out,
            smc_bin=args.smc_bin,
            mixer_bin=args.mixer_bin,
            b43_dir=args.b43_dir,
            fetch_b43=args.fetch_b43,
            delete_input=args.delete_input,
        )
    print(f"{out}: {out.stat().st_size >> 20} MiB")


if __name__ == "__main__":
    main()
