#!/usr/bin/env python3
"""Build the OTA-persistent MacBookPro10,1 driver & policy overlay add-on (00-mbp101.img).

pc-init mounts every *.img in <install_folder>/addons/ as a read-only overlayfs layer over /
before switching root into Android, and PcInstaller's commit_update() preserves <install_folder>/addons/
across every official upstream OTA update. Packaging the MacBookPro10,1 userspace helpers, init hooks,
ueventd permissions, bcm5974 trackpad .idc profiles, and Broadcom BCM4331 b43 firmware into
00-mbp101.img keeps the machine working out of the box even after an official upstream OTA replaces
system.img, kernel, and initrd.img.

  make_mbp101_addon.py -o out/mbp101/00-mbp101.img [--b43-dir DIR | --fetch-b43]
"""

import argparse
import json
import os
import shutil
import subprocess
import tempfile
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parent

ANDROID = 17
ARCH = "x86_64"
FORMAT = 1
ADDON_NAME = "mbp101"
ADDON_TITLE = "Apple MacBookPro10,1 (Early 2013 15-inch Retina) hardware & policy pack"

# SELinux labels matching AOSP + device/pc/pc_x86_64/BoardConfig.mk (TARGET_COPY_OUT_VENDOR := system/vendor).
LABEL_SYSTEM = "u:object_r:system_file:s0"
LABEL_VENDOR = "u:object_r:vendor_file:s0"
LABEL_VENDOR_CFG = "u:object_r:vendor_configs_file:s0"
LABEL_VENDOR_FW = "u:object_r:vendor_fw_file:s0"

AID_ROOT = 0
AID_SHELL = 2000


def _find_e2fs_tool(name):
    found = shutil.which(name)
    if found:
        return found
    for prefix in ("/sbin", "/usr/sbin", "/usr/local/sbin"):
        candidate = Path(prefix) / name
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return str(candidate)
    raise FileNotFoundError(f"Required e2fsprogs tool not found: {name}")


def compile_static_helper(source, output, cc=None):
    """Compile a static x86_64 helper C binary so it runs on any Android release without bionic ABI drift."""
    compiler = cc or os.environ.get("CC") or shutil.which("x86_64-linux-gnu-gcc") or shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        raise RuntimeError("No C compiler (gcc/cc) found to build MacBookPro10,1 static helpers")
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [compiler, "-O2", "-static", "-s", "-Wall", "-Wextra", "-Werror", "-o", str(output), str(source)],
        check=True,
    )
    output.chmod(0o755)
    return output


def ensure_b43_firmware(b43_dir=None, fetch=False, work_dir=None):
    """Locate or fetch extracted b43/*.fw blobs (ucode29_mimo.fw, ht0initvals29.fw, ht0bsinitvals29.fw, ...)."""
    if b43_dir:
        p = Path(b43_dir)
        if (p / "b43" / "ucode29_mimo.fw").is_file():
            return p / "b43"
        if (p / "ucode29_mimo.fw").is_file():
            return p
        raise FileNotFoundError(f"ucode29_mimo.fw not found in {p}")

    default_staged = REPO_ROOT / "vendor/pc/firmware/b43"
    if (default_staged / "ucode29_mimo.fw").is_file():
        return default_staged

    if fetch:
        target = Path(work_dir) / "fw" if work_dir else Path(tempfile.mkdtemp(prefix="mbp101-fw-"))
        subprocess.run([str(REPO_ROOT / "firmware/fetch_b43_firmware.sh"), str(target)], check=True)
        return target / "b43"

    return None


def selinux_label_for(rel_posix):
    """Return the AOSP SELinux label for a path relative to the Android root inside system.img / addon.img."""
    if rel_posix.startswith("system/vendor/firmware"):
        return LABEL_VENDOR_FW
    if rel_posix.startswith("system/vendor/etc"):
        return LABEL_VENDOR_CFG
    if rel_posix.startswith("system/vendor"):
        return LABEL_VENDOR
    return LABEL_SYSTEM


def mode_and_gid_for(rel_posix, is_dir):
    if is_dir:
        if rel_posix == "system/vendor/bin" or rel_posix.startswith("system/vendor/bin/"):
            return "040755", AID_SHELL
        return "040755", AID_ROOT
    if rel_posix.startswith("system/vendor/bin/"):
        return "0100755", AID_SHELL
    return "0100644", AID_ROOT


def collect_mbp101_entries(repo_root=REPO_ROOT, smc_bin=None, mixer_bin=None, b43_dir=None, include_ueventd=True):
    """Return a list of (source_path, dest_rel_posix) entries for the MacBookPro10,1 overlay."""
    repo_root = Path(repo_root)
    entries = [
        (repo_root / "mbp101/pc-mbp101.sh", "system/vendor/bin/pc-mbp101.sh"),
        (repo_root / "mbp101/pc-mbp101-ota-persist.sh", "system/vendor/bin/pc-mbp101-ota-persist.sh"),
        (repo_root / "mbp101/mbp101.rc", "system/vendor/etc/init/mbp101.rc"),
        (repo_root / "input/Vendor_05ac_Product_0262.idc", "system/usr/idc/Vendor_05ac_Product_0262.idc"),
        (repo_root / "input/Vendor_05ac_Product_0263.idc", "system/usr/idc/Vendor_05ac_Product_0263.idc"),
        (repo_root / "input/Vendor_05ac_Product_0264.idc", "system/usr/idc/Vendor_05ac_Product_0264.idc"),
        (repo_root / "input/Vendor_05ac_Product_0262.idc", "system/vendor/usr/idc/Vendor_05ac_Product_0262.idc"),
        (repo_root / "input/Vendor_05ac_Product_0263.idc", "system/vendor/usr/idc/Vendor_05ac_Product_0263.idc"),
        (repo_root / "input/Vendor_05ac_Product_0264.idc", "system/vendor/usr/idc/Vendor_05ac_Product_0264.idc"),
    ]
    if include_ueventd and (repo_root / "rootdir/ueventd.rc").is_file():
        entries.append((repo_root / "rootdir/ueventd.rc", "system/vendor/etc/ueventd.rc"))
    if smc_bin:
        entries.append((Path(smc_bin), "system/vendor/bin/pc-mbp101-smc"))
    if mixer_bin:
        entries.append((Path(mixer_bin), "system/vendor/bin/pc-mbp101-mixer"))
    if b43_dir:
        b43_path = Path(b43_dir)
        for fw in sorted(b43_path.iterdir()):
            if fw.is_file():
                entries.append((fw, f"system/vendor/firmware/b43/{fw.name}"))
    for src, _ in entries:
        if not Path(src).is_file():
            raise FileNotFoundError(src)
    return entries


def _debugfs_commands(staging):
    commands = [f'ea_set / security.selinux "{LABEL_SYSTEM}"']
    for entry in sorted(staging.rglob("*")):
        rel = entry.relative_to(staging).as_posix()
        path = "/" + rel
        mode, gid = mode_and_gid_for(rel, entry.is_dir())
        label = selinux_label_for(rel)
        commands += [
            f"sif {path} uid {AID_ROOT}",
            f"sif {path} gid {gid}",
            f"sif {path} mode {mode}",
            f'ea_set {path} security.selinux "{label}"',
        ]
    return commands


def build_mbp101_image(out_image, entries):
    """Build a 4 KiB-block ext4 (-O ^has_journal) overlay image for <install_folder>/addons/00-mbp101.img."""
    mke2fs = _find_e2fs_tool("mke2fs")
    debugfs = _find_e2fs_tool("debugfs")
    e2fsck = _find_e2fs_tool("e2fsck")

    out_image = Path(out_image)
    out_image.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="mbp101-addon-") as tmp:
        tmp_path = Path(tmp)
        staging = tmp_path / "root"
        staging.mkdir()
        for src, dest in entries:
            target = staging / dest
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, target)

        payload = sum(f.stat().st_size for f in staging.rglob("*") if f.is_file())
        # 4 KiB blocks (-b 4096) match pc-init's LOOP_SET_BLOCK_SIZE(4096) regardless of image byte length.
        size_kb = max((payload * 13 // 10) // 1024 + 8192, 8192)
        size_kb = ((size_kb + 3) // 4) * 4

        out_image.unlink(missing_ok=True)
        subprocess.run(
            [mke2fs, "-q", "-t", "ext4", "-b", "4096", "-O", "^has_journal", "-d", str(staging),
             str(out_image), f"{size_kb}K"],
            check=True,
        )
        cmd_file = tmp_path / "debugfs.cmds"
        cmd_file.write_text("\n".join(_debugfs_commands(staging)) + "\n")
        subprocess.run([debugfs, "-w", "-f", str(cmd_file), str(out_image)], check=True, capture_output=True)

    subprocess.run([e2fsck, "-fy", str(out_image)], capture_output=True)
    return out_image


def addon_manifest():
    return {
        "format": FORMAT,
        "name": ADDON_NAME,
        "title": ADDON_TITLE,
        "android": ANDROID,
        "arch": ARCH,
    }


def write_addon_zip(out_zip, image_path):
    out_zip = Path(out_zip)
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out_zip, "w", zipfile.ZIP_STORED) as zf:
        zf.write(image_path, "addon.img")
        zf.writestr("addon.json", json.dumps(addon_manifest(), indent=2) + "\n")
    return out_zip


def create_mbp101_addon(out_path, repo_root=REPO_ROOT, smc_bin=None, mixer_bin=None,
                        b43_dir=None, fetch_b43=False, as_zip=False):
    """High-level helper: compiles static C tools if needed, resolves b43 firmware, and builds the image."""
    repo_root = Path(repo_root)
    with tempfile.TemporaryDirectory(prefix="mbp101-build-") as work:
        work_path = Path(work)
        if smc_bin is None:
            smc_bin = compile_static_helper(repo_root / "mbp101/pc_mbp101_smc.c", work_path / "pc-mbp101-smc")
        if mixer_bin is None:
            mixer_bin = compile_static_helper(repo_root / "mbp101/pc_mbp101_mixer.c", work_path / "pc-mbp101-mixer")
        resolved_b43 = ensure_b43_firmware(b43_dir=b43_dir, fetch=fetch_b43, work_dir=work_path)
        entries = collect_mbp101_entries(
            repo_root=repo_root,
            smc_bin=smc_bin,
            mixer_bin=mixer_bin,
            b43_dir=resolved_b43,
        )
        if as_zip:
            raw_img = work_path / "00-mbp101.img"
            build_mbp101_image(raw_img, entries)
            return write_addon_zip(out_path, raw_img)
        return build_mbp101_image(out_path, entries)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-o", "--out", type=Path, required=True, help="Output path (.img or .zip with --zip)")
    ap.add_argument("--b43-dir", type=Path, help="Path to extracted b43 firmware directory")
    ap.add_argument("--fetch-b43", action="store_true",
                    help="Download and extract Broadcom BCM4331 b43 firmware automatically")
    ap.add_argument("--smc-bin", type=Path, help="Prebuilt pc-mbp101-smc binary (compiled with gcc -static otherwise)")
    ap.add_argument("--mixer-bin", type=Path, help="Prebuilt pc-mbp101-mixer binary (compiled with gcc -static otherwise)")
    ap.add_argument("--zip", action="store_true", help="Package as an installer add-on zip (addon.img + addon.json)")
    args = ap.parse_args()

    out = create_mbp101_addon(
        args.out,
        smc_bin=args.smc_bin,
        mixer_bin=args.mixer_bin,
        b43_dir=args.b43_dir,
        fetch_b43=args.fetch_b43,
        as_zip=args.zip,
    )
    print(f"{out}: {out.stat().st_size // 1024} KiB")


if __name__ == "__main__":
    main()
