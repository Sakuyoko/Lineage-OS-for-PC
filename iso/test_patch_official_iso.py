import hashlib
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "addons"))
sys.path.insert(0, str(HERE))

from make_mbp101_addon import _find_e2fs_tool  # noqa: E402
from patch_official_iso import (  # noqa: E402
    PVD_SECTOR_OFFSET,
    patch_grub_cfg_text,
    patch_init_pc_rc_text,
    patch_system_image,
    patch_ueventd_rc_text,
    read_iso_metadata,
    repack_xorriso_args,
)

CC = shutil.which("cc") or shutil.which("gcc")


def has_e2fs():
    try:
        for t in ("mke2fs", "debugfs", "e2fsck", "resize2fs"):
            _find_e2fs_tool(t)
        return True
    except FileNotFoundError:
        return False


def debugfs_out(image, cmd):
    dbg = _find_e2fs_tool("debugfs")
    return subprocess.run([dbg, "-R", cmd, str(image)], capture_output=True, text=True, check=True).stdout


class TextPatchersTest(unittest.TestCase):
    def test_init_pc_rc_patch_is_idempotent_and_runs_before_lcd_density(self):
        orig = (
            "on early-init\n"
            "    write /proc/sys/kernel/modprobe /vendor/bin/pc-modprobe.sh\n"
            "    setprop ro.sf.lcd_density ${ro.boot.lcd_density:-160}\n"
        )
        once = patch_init_pc_rc_text(orig)
        twice = patch_init_pc_rc_text(once)
        self.assertEqual(once, twice)
        self.assertLess(once.index("pc-mbp101.sh early-init"), once.index("ro.sf.lcd_density"))

    def test_ueventd_rc_patch_is_idempotent(self):
        orig = "/sys/class/backlight/*    brightness    0664   system     system\n"
        once = patch_ueventd_rc_text(orig)
        twice = patch_ueventd_rc_text(once)
        self.assertEqual(once, twice)
        self.assertIn("bl_power", once)
        self.assertIn("smc::kbd_backlight", once)

    def test_grub_cfg_patch_is_idempotent_and_never_sets_acpi_backlight_native(self):
        orig = (
            'set timeout=5\n\n'
            'menuentry "LineageOS" {\n'
            '    linux /lineage/kernel androidboot.hardware=pc pc.src=lineage pc.live=1 pc.id=live quiet\n'
            '    initrd /lineage/initrd.img\n'
            '}\n'
        )
        once = patch_grub_cfg_text(orig)
        twice = patch_grub_cfg_text(once)
        self.assertEqual(once, twice)
        self.assertIn('menuentry "LineageOS (MacBookPro10,1 Retina)"', once)
        self.assertIn("hid_apple.fnmode=1", once)
        self.assertNotIn("acpi_backlight", once)

    def test_iso_metadata_and_xorriso_preserve_uuid_stamp_and_volid(self):
        with tempfile.TemporaryDirectory() as tmp:
            iso = Path(tmp) / "fake.iso"
            buf = bytearray(PVD_SECTOR_OFFSET + 2048)
            buf[0:8] = b"GRUBMBR!"
            buf[PVD_SECTOR_OFFSET:PVD_SECTOR_OFFSET + 6] = b"\x01CD001"
            buf[PVD_SECTOR_OFFSET + 40:PVD_SECTOR_OFFSET + 72] = b"LINEAGE_PC".ljust(32, b" ")
            buf[PVD_SECTOR_OFFSET + 813:PVD_SECTOR_OFFSET + 829] = b"2026112417083300"
            iso.write_bytes(buf)

            meta = read_iso_metadata(iso)
            self.assertEqual(meta["volid"], "LINEAGE_PC")
            self.assertEqual(meta["stamp"], "2026112417083300")
            self.assertEqual(meta["mbr"][:8], b"GRUBMBR!")

            args = repack_xorriso_args(Path("out.iso"), Path("tree"), meta["stamp"], meta["volid"], Path("mbr.bin"))
            self.assertIn("--modification-date=2026112417083300", args)
            self.assertEqual(args[args.index("-volid") + 1], "LINEAGE_PC")


@unittest.skipUnless(CC and has_e2fs(), "needs cc + e2fsprogs")
class SystemImagePatcherIntegrationTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="test-patch-sys-"))
        self.addCleanup(shutil.rmtree, self.tmp)

    def test_patches_tight_system_img_and_preserves_official_ota_certificate(self):
        # Build a small (12 MiB) raw ext4 system.img so resize2fs growth is exercised automatically!
        root = self.tmp / "sysroot"
        (root / "system/vendor/etc/init/hw").mkdir(parents=True)
        (root / "system/system_ext/etc").mkdir(parents=True)
        (root / "system/vendor/etc/init/hw/init.pc.rc").write_text(
            "on early-init\n"
            "    write /proc/sys/kernel/modprobe /vendor/bin/pc-modprobe.sh\n"
            "    setprop ro.sf.lcd_density ${ro.boot.lcd_density:-160}\n"
        )
        (root / "system/vendor/etc/ueventd.rc").write_text(
            "/sys/class/backlight/*    brightness    0664   system     system\n"
        )
        official_cert = b"-----BEGIN CERTIFICATE-----\nOFFICIAL_MATEUSSEIBOTH_OTA_KEY\n-----END CERTIFICATE-----\n"
        (root / "system/system_ext/etc/update-cert.pem").write_bytes(official_cert)

        base_img = self.tmp / "system.img"
        mke2fs = _find_e2fs_tool("mke2fs")
        subprocess.run(
            [mke2fs, "-q", "-t", "ext4", "-b", "4096", "-d", str(root), str(base_img), "12M"],
            check=True,
        )

        b43 = self.tmp / "b43"
        b43.mkdir()
        (b43 / "ucode29_mimo.fw").write_bytes(b"BCM4331_UCODE29")
        (b43 / "ht0initvals29.fw").write_bytes(b"BCM4331_HT0INIT")
        (b43 / "ht0bsinitvals29.fw").write_bytes(b"BCM4331_HT0BSINIT")

        out_img = self.tmp / "system-mbp101.img"
        patch_system_image(base_img, out_img=out_img, b43_dir=b43)
        # Re-run a second time in-place to prove full idempotence!
        patch_system_image(out_img, b43_dir=b43)

        # 1. Official OTA certificate is bit-for-bit identical
        cert_dump = self.tmp / "cert.out"
        dbg = _find_e2fs_tool("debugfs")
        subprocess.run([dbg, "-R", f"dump /system/system_ext/etc/update-cert.pem {cert_dump}", str(out_img)],
                       check=True, capture_output=True)
        self.assertEqual(hashlib.sha256(cert_dump.read_bytes()).hexdigest(),
                         hashlib.sha256(official_cert).hexdigest())

        # 2. Binaries, mbp101.rc, b43 firmware, .idc files, and persistent 00-mbp101.img are present with SELinux labels
        self.assertIn("Mode:  0755", debugfs_out(out_img, "stat /system/vendor/bin/pc-mbp101.sh"))
        self.assertIn("vendor_file", debugfs_out(out_img, "ea_get /system/vendor/bin/pc-mbp101-smc security.selinux"))
        self.assertIn("vendor_configs_file", debugfs_out(out_img, "ea_get /system/vendor/etc/init/mbp101.rc security.selinux"))
        self.assertIn("vendor_configs_file", debugfs_out(out_img, "ea_get /system/vendor/etc/mbp101/00-mbp101.img security.selinux"))
        self.assertIn("vendor_fw_file", debugfs_out(out_img, "ea_get /system/vendor/firmware/b43/ucode29_mimo.fw security.selinux"))
        self.assertIn("system_file", debugfs_out(out_img, "ea_get /system/usr/idc/Vendor_05ac_Product_0262.idc security.selinux"))

        # 3. init.pc.rc and ueventd.rc inside system.img were updated cleanly once
        init_text = debugfs_out(out_img, "cat /system/vendor/etc/init/hw/init.pc.rc")
        self.assertEqual(init_text.count("pc-mbp101.sh early-init"), 1)
        ueventd_text = debugfs_out(out_img, "cat /system/vendor/etc/ueventd.rc")
        self.assertIn("bl_power", ueventd_text)
        self.assertIn("smc::kbd_backlight", ueventd_text)


if __name__ == "__main__":
    unittest.main()
