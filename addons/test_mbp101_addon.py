import json
import os
import shutil
import subprocess
import tempfile
import unittest
import zipfile
from pathlib import Path

from make_mbp101_addon import _find_e2fs_tool, create_mbp101_addon

CC = shutil.which("cc") or shutil.which("gcc")


def has_e2fs():
    try:
        _find_e2fs_tool("mke2fs")
        _find_e2fs_tool("debugfs")
        _find_e2fs_tool("e2fsck")
        return True
    except FileNotFoundError:
        return False


def debugfs_out(image, cmd):
    dbg = _find_e2fs_tool("debugfs")
    return subprocess.run([dbg, "-R", cmd, str(image)], capture_output=True, text=True, check=True).stdout


@unittest.skipUnless(CC and has_e2fs(), "needs cc + e2fsprogs")
class Mbp101AddonBuildTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="test-mbp101-addon-"))
        self.addCleanup(shutil.rmtree, self.tmp)
        self.b43 = self.tmp / "b43"
        self.b43.mkdir()
        for name in ("ucode29_mimo.fw", "ht0initvals29.fw", "ht0bsinitvals29.fw"):
            (self.b43 / name).write_bytes(b"BCM4331_FW_" + name.encode())

    def test_builds_4k_block_ext4_addon_with_selinux_labels_and_b43_firmware(self):
        img = self.tmp / "00-mbp101.img"
        create_mbp101_addon(img, b43_dir=self.b43)
        self.assertTrue(img.is_file())

        stats = debugfs_out(img, "stats")
        self.assertIn("Block size:               4096", stats)

        # Executables in /system/vendor/bin with 0100755 and vendor_file SELinux label
        for name in ("pc-mbp101.sh", "pc-mbp101-ota-persist.sh", "pc-mbp101-smc", "pc-mbp101-mixer"):
            stat = debugfs_out(img, f"stat /system/vendor/bin/{name}")
            self.assertIn("Mode:  0755", stat)
            ea = debugfs_out(img, f"ea_get /system/vendor/bin/{name} security.selinux")
            self.assertIn("vendor_file", ea)

        # Init rc + ueventd.rc with vendor_configs_file SELinux label
        self.assertIn("vendor_configs_file", debugfs_out(img, "ea_get /system/vendor/etc/init/mbp101.rc security.selinux"))
        self.assertIn("vendor_configs_file", debugfs_out(img, "ea_get /system/vendor/etc/ueventd.rc security.selinux"))

        # Trackpad .idc profiles with system_file SELinux label
        for pid in ("0262", "0263", "0264"):
            self.assertIn("system_file", debugfs_out(img, f"ea_get /system/usr/idc/Vendor_05ac_Product_{pid}.idc security.selinux"))

        # Broadcom BCM4331 firmware blobs with vendor_fw_file SELinux label
        self.assertIn("vendor_fw_file", debugfs_out(img, "ea_get /system/vendor/firmware/b43/ucode29_mimo.fw security.selinux"))

    def test_can_package_installer_addon_zip(self):
        out_zip = self.tmp / "mbp101-addon.zip"
        create_mbp101_addon(out_zip, b43_dir=self.b43, as_zip=True)
        with zipfile.ZipFile(out_zip) as zf:
            self.assertEqual(sorted(zf.namelist()), ["addon.img", "addon.json"])
            manifest = json.loads(zf.read("addon.json"))
            self.assertEqual(manifest["name"], "mbp101")
            self.assertEqual((manifest["android"], manifest["arch"]), (17, "x86_64"))


if __name__ == "__main__":
    unittest.main()
