import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
SCRIPT = HERE / "pc-mbp101.sh"
PERSIST_SCRIPT = HERE / "pc-mbp101-ota-persist.sh"
SH = shutil.which("sh")
CC = shutil.which("cc") or shutil.which("gcc")


@unittest.skipUnless(SH, "needs sh")
class PcMbp101ScriptTest(unittest.TestCase):
    """End-to-end simulation of pc-mbp101.sh and pc-mbp101-ota-persist.sh on virtual sysfs/proc/dev."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="test-mbp101-"))
        self.addCleanup(shutil.rmtree, self.tmp)

        self.sys = self.tmp / "sys"
        self.proc = self.tmp / "proc"
        self.dev = self.tmp / "dev"
        self.vendor = self.tmp / "vendor"
        self.data = self.tmp / "data"
        self.props_file = self.tmp / "props.db"
        self.calls_file = self.tmp / "calls.log"
        self.bin_dir = self.tmp / "bin"

        for d in (
            self.sys / "class/dmi/id",
            self.sys / "firmware/efi/efivars",
            self.sys / "kernel/debug/vgaswitcheroo",
            self.sys / "bus/pci/devices",
            self.sys / "bus/pci/drivers/nouveau",
            self.sys / "bus/pci/drivers/i915",
            self.sys / "bus/pci/drivers/snd_hda_intel",
            self.sys / "class/drm",
            self.sys / "devices/platform/applesmc.768",
            self.sys / "class/power_supply/BAT0",
            self.proc / "sys/vm",
            self.dev / "dri",
            self.vendor / "bin",
            self.vendor / "lib64/hw",
            self.vendor / "etc/mbp101",
            self.data / "vendor/mbp101",
            self.bin_dir,
        ):
            d.mkdir(parents=True, exist_ok=True)

        self.props_file.write_text("")
        (self.proc / "cmdline").write_text("androidboot.hardware=pc pc.src=lineage quiet\n")
        (self.proc / "mounts").write_text("")

        # Fake Android shell helpers: getprop, setprop, modprobe, cmd, wm, settings
        self._make_tool(
            "getprop",
            f"""#!/bin/sh
key="$1"
default="$2"
val=$(grep -E "^$key=" "{self.props_file}" | tail -n 1 | cut -d= -f2-)
if [ -n "$val" ]; then
    printf '%s\\n' "$val"
elif [ -n "$default" ]; then
    printf '%s\\n' "$default"
fi
""",
        )
        self._make_tool(
            "setprop",
            f"""#!/bin/sh
printf '%s=%s\\n' "$1" "$2" >> "{self.props_file}"
""",
        )
        for tool in ("modprobe", "cmd", "wm", "settings"):
            self._make_tool(
                tool,
                f"""#!/bin/sh
printf '{tool} %s\\n' "$*" >> "{self.calls_file}"
""",
            )
        for helper in ("pc-mbp101-smc", "pc-mbp101-mixer"):
            hp = self.vendor / "bin" / helper
            hp.write_text(f'#!/bin/sh\nprintf "{helper} %s\\n" "$*" >> "{self.calls_file}"\n')
            hp.chmod(0o755)

        persist_dst = self.vendor / "bin/pc-mbp101-ota-persist.sh"
        shutil.copyfile(PERSIST_SCRIPT, persist_dst)
        persist_dst.chmod(0o755)

    def _make_tool(self, name, content):
        p = self.bin_dir / name
        p.write_text(content)
        p.chmod(0o755)

    def _set_dmi(self, vendor="Apple Inc.", product="MacBookPro10,1"):
        (self.sys / "class/dmi/id/sys_vendor").write_text(vendor + "\n")
        (self.sys / "class/dmi/id/product_name").write_text(product + "\n")

    def _get_prop(self, key):
        val = None
        for line in self.props_file.read_text().splitlines():
            if line.startswith(key + "="):
                val = line.split("=", 1)[1]
        return val

    def _setup_dual_gpu(self, i915_connected=True, nv_connected=False):
        # Intel HD 4000 (0000:00:02.0) -> card1 / renderD129 (intentionally card1 to prove we handle
        # boots where nouveau grabbed card0 first!).
        igpu = self.sys / "bus/pci/devices/0000:00:02.0"
        (igpu / "drm/card1").mkdir(parents=True)
        (igpu / "drm/renderD129").mkdir(parents=True)
        (igpu / "power").mkdir(parents=True)
        (igpu / "vendor").write_text("0x8086\n")
        (igpu / "device").write_text("0x0166\n")
        (igpu / "class").write_text("0x030000\n")
        (igpu / "power/control").write_text("on\n")
        (igpu / "drm/card1/gt_max_freq_mhz").write_text("850\n")
        (igpu / "drm/card1/gt_boost_freq_mhz").write_text("850\n")
        (igpu / "drm/card1/gt_min_freq_mhz").write_text("350\n")
        (igpu / "drm/card1/gt_RP0_freq_mhz").write_text("1250\n")
        (igpu / "drm/card1/gt_RP1_freq_mhz").write_text("650\n")
        (igpu / "drm/card1/gt_RPn_freq_mhz").write_text("350\n")
        (igpu / "drm/card1/device").symlink_to(igpu)
        (igpu / "driver").symlink_to("../../drivers/i915")
        (self.sys / "class/drm/card1").symlink_to(igpu / "drm/card1")
        edp_i915 = self.sys / "class/drm/card1-eDP-1"
        edp_i915.mkdir()
        (edp_i915 / "status").write_text("connected\n" if i915_connected else "disconnected\n")

        # NVIDIA GeForce GT 650M (0000:01:00.0, class 0x030000 VGA controller!) -> card0 / renderD128
        bridge = self.sys / "devices/pci0000:00/0000:00:01.0"
        dgpu = bridge / "0000:01:00.0"
        (dgpu / "drm/card0").mkdir(parents=True)
        (dgpu / "drm/renderD128").mkdir(parents=True)
        (dgpu / "power").mkdir(parents=True)
        (bridge / "power").mkdir(parents=True)
        (bridge / "power/control").write_text("on\n")
        (dgpu / "vendor").write_text("0x10de\n")
        (dgpu / "device").write_text("0x0fd5\n")
        (dgpu / "class").write_text("0x030000\n")
        (dgpu / "power/control").write_text("on\n")
        (dgpu / "driver").symlink_to(self.sys / "bus/pci/drivers/nouveau")
        (self.sys / "bus/pci/devices/0000:01:00.0").symlink_to(dgpu)
        (self.sys / "bus/pci/drivers/nouveau/0000:01:00.0").symlink_to(dgpu)
        (self.sys / "bus/pci/drivers/nouveau/unbind").write_text("")
        (self.sys / "class/drm/card0").symlink_to(dgpu / "drm/card0")
        edp_nv = self.sys / "class/drm/card0-eDP-2"
        edp_nv.mkdir()
        (edp_nv / "status").write_text("connected\n" if nv_connected else "disconnected\n")

        # NVIDIA GK107 HDMI Audio (0000:01:00.1, class 0x040300)
        nhda = bridge / "0000:01:00.1"
        (nhda / "power").mkdir(parents=True)
        (nhda / "vendor").write_text("0x10de\n")
        (nhda / "device").write_text("0x0e1b\n")
        (nhda / "class").write_text("0x040300\n")
        (nhda / "power/control").write_text("on\n")
        (nhda / "driver").symlink_to(self.sys / "bus/pci/drivers/snd_hda_intel")
        (self.sys / "bus/pci/devices/0000:01:00.1").symlink_to(nhda)
        (self.sys / "bus/pci/drivers/snd_hda_intel/0000:01:00.1").symlink_to(nhda)
        (self.sys / "bus/pci/drivers/snd_hda_intel/unbind").write_text("")

        for node in ("card0", "card1", "renderD128", "renderD129"):
            p = self.dev / "dri" / node
            p.write_text("")
            p.chmod(0o660)

        (self.sys / "kernel/debug/vgaswitcheroo/switch").write_text("")

    def run_mbp101(self, stage, extra_env=None):
        env = dict(
            os.environ,
            PATH=f"{self.bin_dir}:{os.environ['PATH']}",
            MBP_SYSFS=str(self.sys),
            MBP_PROCFS=str(self.proc),
            MBP_DEVFS=str(self.dev),
            MBP_VENDOR_DIR=str(self.vendor),
            MBP_KMSG=str(self.tmp / "kmsg.log"),
        )
        if extra_env:
            env.update(extra_env)
        return subprocess.run([SH, str(SCRIPT), stage], env=env, capture_output=True, text=True, check=True)

    def test_strict_no_op_on_other_machines(self):
        for vendor, product in (("Dell Inc.", "Latitude 7490"), ("Apple Inc.", "MacBookPro11,1")):
            self._set_dmi(vendor, product)
            for stage in ("early-init", "modprobe", "drivers", "audio", "wakeup", "post-boot", "charge-limit"):
                self.run_mbp101(stage)
        self.assertEqual(self.props_file.read_text(), "")
        self.assertFalse(self.calls_file.exists())

    def test_early_init_sets_retina_density_and_crocus_opengl_hwui(self):
        self._set_dmi()
        self.run_mbp101("early-init")
        self.assertEqual(self._get_prop("ro.sf.lcd_density"), "240")
        self.assertEqual(self._get_prop("ro.surface_flinger.max_frame_buffer_acquired_buffers"), "3")
        self.assertEqual(self._get_prop("ro.hwui.use_vulkan"), "false")

        # User can opt into experimental Vulkan HWUI via persist.vendor.pc.mbp.vulkan_hwui=1.
        self.props_file.write_text("persist.vendor.pc.mbp.vulkan_hwui=1\n")
        self.run_mbp101("early-init")
        self.assertEqual(self._get_prop("ro.sf.lcd_density"), "240")
        self.assertIsNone(self._get_prop("ro.hwui.use_vulkan"))

    def test_drivers_isolates_and_powers_off_gt650m_when_i915_owns_panel(self):
        self._set_dmi()
        self._setup_dual_gpu(i915_connected=True, nv_connected=False)
        self.run_mbp101("drivers")

        # 1. EFI gpu-power-prefs variable armed to exact 8 bytes (attr=7, payload=1 IGD)
        efi_var = self.sys / "firmware/efi/efivars/gpu-power-prefs-fa4ce28d-b62f-4c99-9cc3-6815686e30f9"
        self.assertEqual(efi_var.read_bytes(), b"\x07\x00\x00\x00\x01\x00\x00\x00")

        # 2. drm_hwcomposer pinned to i915's /dev/dri/card1 (even though nouveau grabbed card0!)
        self.assertEqual(self._get_prop("vendor.hwc.drm.device"), f"{self.dev}/dri/card1")

        # 3. nouveau's card0 & renderD128 moved out of /dev/dri/{card*,renderD*} globs and chmod 0000
        #    so minigbm_gbm_mesa cannot grab nouveau's render node, HDMI audio 01:00.1 unbound, and
        #    vgaswitcheroo received OFF (keeping nouveau registered so gmux_resume() re-cuts power
        #    across S3 sleep/wake).
        self.assertFalse((self.dev / "dri/card0").exists())
        self.assertFalse((self.dev / "dri/renderD128").exists())
        self.assertEqual((self.dev / "dri/.isolated_card0").stat().st_mode & 0o777, 0)
        self.assertEqual((self.dev / "dri/.isolated_renderD128").stat().st_mode & 0o777, 0)
        self.assertEqual((self.dev / "dri/card1").stat().st_mode & 0o777, 0o660)
        self.assertIn("0000:01:00.1", (self.sys / "bus/pci/drivers/snd_hda_intel/unbind").read_text())
        self.assertEqual((self.sys / "kernel/debug/vgaswitcheroo/switch").read_text().strip(), "OFF")
        self.assertEqual(self._get_prop("vendor.pc.mbp101.dgpu"), "off")
        self.assertEqual(self._get_prop("vendor.pc.mbp101.drivers_done"), "1")

        # 4. Fallback path when vgaswitcheroo is absent: unbinds nouveau directly and sets PCI auto PM.
        self.props_file.write_text("")
        (self.sys / "kernel/debug/vgaswitcheroo/switch").unlink()
        self.run_mbp101("drivers")
        self.assertIn("0000:01:00.0", (self.sys / "bus/pci/drivers/nouveau/unbind").read_text())

    def test_drivers_never_black_screens_cold_boot_started_on_nvidia(self):
        self._set_dmi()
        self._setup_dual_gpu(i915_connected=False, nv_connected=True)
        self.run_mbp101("drivers")

        # EFI gpu-power-prefs IS armed for the next reboot, while nouveau stays bound for this session!
        efi_var = self.sys / "firmware/efi/efivars/gpu-power-prefs-fa4ce28d-b62f-4c99-9cc3-6815686e30f9"
        self.assertEqual(efi_var.read_bytes(), b"\x07\x00\x00\x00\x01\x00\x00\x00")
        self.assertEqual((self.sys / "bus/pci/drivers/nouveau/unbind").read_text(), "")
        self.assertEqual((self.sys / "kernel/debug/vgaswitcheroo/switch").read_text(), "")
        self.assertEqual(self._get_prop("vendor.pc.mbp101.dgpu"), "armed_for_reboot")

    def test_wakeup_disables_xhc1_and_bcm5974_usb_spurious_wake(self):
        self._set_dmi()
        (self.proc / "acpi").mkdir(parents=True)
        (self.proc / "acpi/wakeup").write_text(
            "Device\tS-state\t  Status   Sysfs node\n"
            "LID0\t  S3\t*enabled   platform:PNP0C0D:00\n"
            "XHC1\t  S3\t*enabled   pci:0000:00:14.0\n"
        )
        usb_tp = self.sys / "bus/usb/devices/1-1.2"
        (usb_tp / "power").mkdir(parents=True)
        (usb_tp / "idVendor").write_text("05ac\n")
        (usb_tp / "idProduct").write_text("0262\n")
        (usb_tp / "power/wakeup").write_text("enabled\n")

        self.run_mbp101("wakeup")
        # Writing "XHC1" to /proc/acpi/wakeup toggles it; verify XHC1 was written and USB wakeup disabled.
        self.assertEqual((self.proc / "acpi/wakeup").read_text().strip(), "XHC1")
        self.assertEqual((usb_tp / "power/wakeup").read_text().strip(), "disabled")

    def test_post_boot_tunes_16gb_ram_ssd_ivybridge_cpufreq_and_ota_persistence(self):
        self._set_dmi()
        self._setup_dual_gpu(i915_connected=True, nv_connected=False)

        # 16 GB RAM, non-rotational SATA SSD (sda), and Ivy Bridge intel_cpufreq policy0
        (self.proc / "meminfo").write_text("MemTotal:       16305124 kB\n")
        for knob in ("swappiness", "vfs_cache_pressure", "dirty_ratio", "dirty_background_ratio", "extra_free_kbytes"):
            (self.proc / "sys/vm" / knob).write_text("0\n")

        sda_q = self.sys / "block/sda/queue"
        sda_q.mkdir(parents=True)
        (sda_q / "rotational").write_text("0\n")
        (sda_q / "scheduler").write_text("[none] mq-deadline bfq\n")
        (sda_q / "read_ahead_kb").write_text("128\n")
        (sda_q / "rq_affinity").write_text("1\n")
        (sda_q / "nomerges").write_text("0\n")

        pol0 = self.sys / "devices/system/cpu/cpufreq/policy0"
        pol0.mkdir(parents=True)
        (pol0 / "scaling_driver").write_text("intel_cpufreq\n")
        (pol0 / "scaling_available_governors").write_text("performance schedutil\n")
        (pol0 / "scaling_governor").write_text("powersave\n")
        cpu0_pwr = self.sys / "devices/system/cpu/cpu0/power"
        cpu0_pwr.mkdir(parents=True)
        (cpu0_pwr / "energy_perf_bias").write_text("6\n")
        pstate = self.sys / "devices/system/cpu/intel_pstate"
        pstate.mkdir(parents=True)
        (pstate / "no_turbo").write_text("1\n")
        c6 = self.sys / "devices/system/cpu/cpu0/cpuidle/state3"
        c7 = self.sys / "devices/system/cpu/cpu0/cpuidle/state4"
        c6.mkdir(parents=True)
        c7.mkdir(parents=True)
        (c6 / "latency").write_text("80\n")
        (c6 / "disable").write_text("0\n")
        (c7 / "latency").write_text("109\n")
        (c7 / "disable").write_text("0\n")

        # Simulate battery-mode I/O & PCIe throttling applied by upstream DeviceTuning.cpp
        scsi0 = self.sys / "class/scsi_host/host0"
        scsi0.mkdir(parents=True)
        (scsi0 / "link_power_management_policy").write_text("med_power_with_dipm\n")
        aspm = self.sys / "module/pcie_aspm/parameters"
        aspm.mkdir(parents=True)
        (aspm / "policy").write_text("powersupersave\n")
        (self.sys / "bus/pci/devices/0000:00:02.0/power/control").write_text("auto\n")

        # Simulate Apple SMC dual fans
        smc_hw = self.sys / "class/hwmon/hwmon2"
        smc_hw.mkdir(parents=True)
        (smc_hw / "name").write_text("applesmc\n")
        (smc_hw / "fan1_min").write_text("2000\n")
        (smc_hw / "fan1_max").write_text("5900\n")
        (smc_hw / "fan1_manual").write_text("1\n")
        (smc_hw / "fan2_min").write_text("2000\n")
        (smc_hw / "fan2_max").write_text("5500\n")
        (smc_hw / "fan2_manual").write_text("1\n")

        (self.sys / "class/power_supply/BAT0/charge_control_end_threshold").write_text("100\n")

        # Simulated installed partition for pc-mbp101-ota-persist.sh
        part = self.tmp / "mnt/pc-part"
        (part / "lineage").mkdir(parents=True)
        (part / "lineage/system.img").write_bytes(b"SYSTEM_IMG")
        addon_src = self.vendor / "etc/mbp101/00-mbp101.img"
        addon_src.write_bytes(b"MBP101_OVERLAY_IMAGE")

        self.run_mbp101(
            "post-boot",
            extra_env={
                "MBP_ADDON_SRC": str(addon_src),
                "MBP_INSTALL_PART_DIR": str(part),
            },
        )

        # Verify 16 GB RAM tuning
        self.assertEqual((self.proc / "sys/vm/swappiness").read_text().strip(), "10")
        self.assertEqual((self.proc / "sys/vm/extra_free_kbytes").read_text().strip(), "65536")

        # Verify SATA SSD tuning & battery-mode DIPM/ASPM unthrottling
        self.assertEqual((sda_q / "scheduler").read_text().strip(), "mq-deadline")
        self.assertEqual((sda_q / "read_ahead_kb").read_text().strip(), "512")
        self.assertEqual((sda_q / "rq_affinity").read_text().strip(), "2")
        self.assertEqual((scsi0 / "link_power_management_policy").read_text().strip(), "max_performance")
        self.assertEqual((aspm / "policy").read_text().strip(), "default")
        self.assertEqual((self.sys / "bus/pci/devices/0000:00:02.0/power/control").read_text().strip(), "on")

        # Verify Ivy Bridge balanced profile: schedutil (NEVER powersave!), EPB=4, Turbo ON (0),
        # full Intel HD 4000 RP0 (1250 MHz) + RP1 floor (650 MHz), C7-IVB disabled (C6 kept),
        # Apple SMC fans in hardware auto loop, and Settings Power Profiles unlocked!
        self.assertEqual((pol0 / "scaling_governor").read_text().strip(), "schedutil")
        self.assertEqual((cpu0_pwr / "energy_perf_bias").read_text().strip(), "4")
        self.assertEqual((pstate / "no_turbo").read_text().strip(), "0")
        self.assertEqual(self._get_prop("persist.sys.pc.power.turbo"), "1")
        self.assertEqual((c6 / "disable").read_text().strip(), "0")
        self.assertEqual((c7 / "disable").read_text().strip(), "1")
        self.assertEqual((self.sys / "class/drm/card1/gt_max_freq_mhz").read_text().strip(), "1250")
        self.assertEqual((self.sys / "class/drm/card1/gt_boost_freq_mhz").read_text().strip(), "1250")
        self.assertEqual((self.sys / "class/drm/card1/gt_min_freq_mhz").read_text().strip(), "650")
        self.assertEqual((smc_hw / "fan1_manual").read_text().strip(), "0")
        self.assertEqual((smc_hw / "fan1_min").read_text().strip(), "2000")
        self.assertEqual(self._get_prop("persist.sys.pc.power.cstates"), "light")
        self.assertEqual(self._get_prop("vendor.pc.power.profiles"), "balanced,saving,performance")
        self.assertEqual(self._get_prop("vendor.pc.power.fan_curve"), "1")

        # Verify 80% default Apple SMC battery ceiling
        self.assertEqual(self._get_prop("persist.sys.pc.power.charge_limit"), "80")
        self.assertEqual((self.sys / "class/power_supply/BAT0/charge_control_end_threshold").read_text().strip(), "80")

        # Verify OTA persistence installed 00-mbp101.img atomically into <install_folder>/addons/,
        # and does NOT overwrite a newer user-installed addon on subsequent boots.
        self.assertEqual((part / "lineage/addons/00-mbp101.img").read_bytes(), b"MBP101_OVERLAY_IMAGE")
        (part / "lineage/addons/00-mbp101.img").write_bytes(b"NEWER_V2_ADDON_IMAGE")
        self.run_mbp101(
            "post-boot",
            extra_env={
                "MBP_ADDON_SRC": str(addon_src),
                "MBP_INSTALL_PART_DIR": str(part),
            },
        )
        self.assertEqual((part / "lineage/addons/00-mbp101.img").read_bytes(), b"NEWER_V2_ADDON_IMAGE")


@unittest.skipUnless(CC, "needs C compiler")
class NativeHelpersBuildTest(unittest.TestCase):
    """Verify pc_mbp101_smc.c, pc_mbp101_mixer.c, and audio/pc-mixer.c compile cleanly with -Werror."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="mbp101-cc-"))
        self.addCleanup(shutil.rmtree, self.tmp)

    def test_compile_smc_and_mixer_helpers(self):
        smc = self.tmp / "pc-mbp101-smc"
        mixer = self.tmp / "pc-mbp101-mixer"

        subprocess.run([CC, "-O2", "-Wall", "-Wextra", "-Werror", "-o", str(smc), str(HERE / "pc_mbp101_smc.c")],
                       check=True)
        subprocess.run([CC, "-O2", "-Wall", "-Wextra", "-Werror", "-o", str(mixer), str(HERE / "pc_mbp101_mixer.c")],
                       check=True)

        pc_mixer_text = (REPO / "audio/pc-mixer.c").read_text()
        self.assertIn('"Front Speaker"', pc_mixer_text)
        self.assertIn('"Surround Speaker"', pc_mixer_text)

        # Invalid args exit cleanly with usage code 2
        self.assertEqual(subprocess.run([str(smc)], capture_output=True).returncode, 2)
        self.assertEqual(subprocess.run([str(smc), "set", "10"], capture_output=True).returncode, 2)


if __name__ == "__main__":
    unittest.main()
