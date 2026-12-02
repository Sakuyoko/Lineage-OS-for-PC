# Apple MacBook Pro 15" Retina (Early 2013, `MacBookPro10,1`, 16GB RAM / 512GB SSD) — Out-of-the-Box Support & Official OTA Guide

基于 [`mateusseiboth/android_device_pc_x86_64`](https://github.com/mateusseiboth/android_device_pc_x86_64)（LineageOS 24.0 / Android 17 for x86_64 PCs），本仓库为 **MacBook Pro 15 英寸 Retina Early 2013（`MacBookPro10,1`，16GB DDR3L 内存 + 512GB SATA-III SSD）** 提供了完整的**开箱即用驱动支持、自动独显断电与系统策略优化**，同时**完整保留上游官方 OTA 更新通道**。

---

## 1. 硬件适配与策略优化全览 / Hardware & Policy Matrix

| 子系统 / Subsystem | `MacBookPro10,1` 硬件型号 | 适配方案与策略优化 / Driver & Policy Optimization |
|---|---|---|
| **机型自动识别** | DMI `Apple Inc.` / `MacBookPro10,1` | `pc-mbp101.sh` 通过 `/sys/class/dmi/id/{sys_vendor,product_name}` 自动识别；在任何其他 PC 上完全零副作用退出（No-op）。 |
| **双显卡与独显断电** | Intel HD Graphics 4000 (`8086:0166`) + NVIDIA GeForce GT 650M (`10de:0fd5`, PCI class `0x030000`) + `apple-gmux` (`APP000B`) | 1. 写入 Apple EFI NVRAM 变量 `gpu-power-prefs-fa4ce28d-b62f-4c99-9cc3-6815686e30f9` (`07 00 00 00 01 00 00 00`)，固件启动阶段直接将 Retina eDP 面板切到 Intel 核显。<br>2. 确认 `i915` 持有 `connected` 输出后，将 `vendor.hwc.drm.device` 锁定到 `i915` `/dev/dri/cardN`，屏蔽 `nouveau` 设备节点 (`0000`)，解绑 NVIDIA GK107 HDMI 音频 (`0000:01:00.1`)，并通过 `/sys/kernel/debug/vgaswitcheroo/switch` 执行 `IGD` + `OFF` 彻底切断 GT 650M 供电（降低约 10–15W 发热与功耗，且 S3 睡眠唤醒后 `gmux_resume()` 自动维持断电）。<br>3. 若首次冷启动面板仍在 NVIDIA 上，绝不盲目解绑 `nouveau`（避免黑屏），而是写入 EFI 变量供下次重启生效。 |
| **开箱即用 Wi-Fi** | Broadcom AirPort Extreme `BCM4331` (`14e4:4331`, 3x3 802.11a/b/g/n) | 1. 内核启用 `CONFIG_B43=m`、`CONFIG_B43_BCMA=y`、`CONFIG_B43_PHY_HT=y`、`CONFIG_BCMA_HOST_PCI=y`、`CONFIG_CORDIC=m`（免签名要求，完美兼容上游 UEFI Secure Boot 内核）。<br>2. `firmware/fetch_b43_firmware.sh` 自动编译 `b43-fwcutter` v019 并从 Broadcom `6.30.163.46` 提取校验 `ucode29_mimo.fw`、`ht0initvals29.fw`、`ht0bsinitvals29.fw` 等全部固件直接打入 ISO 与持久化层。<br>3. 亦提供 `kernel/build_broadcom_wl.sh` (`PC_BUILD_BROADCOM_WL=1`) 可选构建全速 5 GHz `wl.ko`（含 Linux 7.1+ API 适配与漫游断流补丁 `firmware/wl-failed-roam-disconnect.patch`），以及 `CONFIG_BRCMFMAC=m` 支持后期更换 `BCM94360CS2` 网卡。 |
| **图形渲染 / Vulkan** | Intel Ivy Bridge GT2 (`0x0166`, Mesa `crocus` + `intel_hasvk`) | 修复 `vulkan/driver_map.h` 与 `vulkan/vulkan_pc.c`：对 Gen 7 / 7.5 / 8 Intel 核显（含 `0x0166`）自动路由至 `vulkan.intel_hasvk.so`（而非仅支持 Skylake+ 的 `vulkan.intel.so`）；若目标镜像未内置 `intel_hasvk`，`early-init` 自动设置 `ro.hwui.use_vulkan=false` 平滑回退至 Mesa `crocus` OpenGL ES 3.0。 |
| **Retina 屏幕与背光** | 15.4" `2880×1800` IPS (220 PPI) + `gmux_backlight` / `intel_backlight` | 1. **严禁设置 `acpi_backlight=native`**（在 `MacBookPro10,1` 上会导致背光彻底失灵黑屏）。<br>2. `ueventd.rc` 授权 `/sys/class/backlight/* bl_power 0664 system system`。<br>3. 默认 `ro.sf.lcd_density=240`（`1920×1200 dp` 黄金桌面比例），并在系统更新后自动通过 `wm density` 保持缩放。 |
| **四扬声器音频与麦克风** | Cirrus Logic `CS4206` (`1013:4206`, Apple subsys `106b:2800`) | 1. 内核同时启用 `CONFIG_SND_HDA_CODEC_CIRRUS=m` 与 `CONFIG_SND_HDA_CODEC_CS420X=m`。<br>2. 扩展 `audio/pc-mixer.c` 并内置静态工具 `pc-mbp101-mixer`，开机自动解静音并拉起 `Front Speaker`、`Surround Speaker`（低音单元）、`Headphone`、`Master`、`PCM` 及双阵列内置麦克风 `Capture`。 |
| **SMC 电池限充 / 双风扇 / 键盘灯 / 光感** | Apple SMC (`APP0001`, `applesmc.768`) | 1. **电池健康限充**：包含 Linux 7.2 内核补丁 `0009-hwmon-applesmc-charge-limit-through-BCLM.patch`（向 Power HAL 暴露标准 `BAT0/charge_control_end_threshold`）**以及**静态用户态工具 `pc-mbp101-smc`（直接读写 SMC LPC `0x300/0x304` 的 `BCLM`/`BFCL` 键），默认开机保护阈值 **80%**，支持系统设置滑块动态调节。<br>2. **双风扇策略**：扩展 `power/FanCurve.cpp` 支持 `applesmc` 左右双风扇 (`fan1_min` / `fan2_min`)，始终保持 `fanN_manual=0` 由 SMC 硬件温控兜底，Cool 模式下提前抬升最低转速至 3200 RPM。<br>3. **环境光自适应亮度**：扩展 `sensors/IioSensors.cpp` 读取 `/sys/devices/platform/applesmc.768/light`（同时故意屏蔽 `applesmc` 硬盘防摔 2g 加速度计，防止笔记本屏幕误旋转）。<br>4. **键盘背光**：自动点亮 `/sys/class/leds/smc::kbd_backlight`。 |
| **CPU / 核显全血释放与电源模式** | Intel Core i7-3635QM / 3740QM / 3840QM (45W Ivy Bridge, `intel_cpufreq`) | 1. 扩展 `power/Profiles.cpp` 与 `pc-mbp101.sh` 在无 HWP/EPP 的 Ivy Bridge 平台上使用 `energy_perf_bias` (`0` / `4` / `15`)，完整激活系统设置中的 **省电 / 平衡 / 性能** 三档切换及 `applesmc` 双风扇曲线。<br>2. **彻底移除全部人为限频与电池节流**：平衡/性能档全程开启四核睿频 (`no_turbo=0`, 3.4–3.7 GHz)、解锁 Intel HD 4000 满血 `RP0` 最大/Boost 频率 (`1150–1250 MHz`) + `RP1` 唤醒基频 (`~650 MHz`)、精准屏蔽 Ivy Bridge 深层 `C7-IVB` (`109 us`) L3 缓存清空延迟、开启 Retina `2880×1800` SurfaceFlinger 三重缓冲，并禁止拔掉电源使用电池时对 SATA SSD (`DIPM`) 与无线网卡 (`ASPM`) 降速（仅在用户主动切换“省电模式”时才限频节能）。 |
| **玻璃触控板与键盘** | Apple `bcm5974` (`05ac:0262` ANSI / `0263` ISO / `0264` JIS) + `hid_apple` | 提供三款键盘布局专属 `.idc` 配置文件（桌面指针与多指手势模式，禁用合盖误触唤醒 `touch.wake = 0`），并默认设置 `hid_apple` `fnmode=1`（媒体键优先，`Fn` 组合触发 `F1–F12`）。 |
| **S3 睡眠防秒醒 / 蓝牙 / 摄像头** | Intel Panther Point `XHC1` + Broadcom BT 4.0 (`05ac:8286`) + FaceTime HD 720p (`05ac:8510`) | 自动关闭 `/proc/acpi/wakeup` 中的 `XHC1`（彻底解决 2012/2013 款 MacBook Pro 合盖睡眠 1 秒后立刻自动唤醒的通病）与触控板 USB 唤醒，同时保留开盖唤醒 (`LID0`) 与电源键唤醒；内置蓝牙 HCI USB 与 UVC 摄像头驱动开箱即用。 |
| **16GB 内存与 512GB SSD 调优** | 16GB 1600MHz DDR3L + Apple 512GB SATA-III SSD (`SM512E` / `SD512E`) | 自动针对 >=12GB 内存降低 `vm.swappiness=10`（避免 Ivy Bridge 上的 ZRAM 压缩开销）、设置 `extra_free_kbytes=65536`、提升后台常驻应用上限至 `64`；为 SATA SSD 启用 `mq-deadline`、`read_ahead_kb=512`、`rq_affinity=2` 及全天候 `max_performance` SATA 链路电源策略。 |

---

## 2. 官方 OTA 无缝更新架构 / How Official Upstream OTA Updates Keep Working

用户核心诉求是：**“OTA更新仍然走官方的更新，只是添加驱动支持和策略优化”**。我们通过剖析上游 `PcInstaller`（`installd/pkgsig.c`、`apply.c`、`grubcfg.c`）与 `initrd/pc_init.c` 的机制实现了零侵入的官方 OTA 兼容：

1. **官方签名与官方更新源 100% 原生保留**：
   - 上游 `System updates` 应用通过 `/system_ext/etc/update-cert.pem` 校验官方更新包签名，并拉取官方 [`mateusseiboth/lineage-pc-updates`](https://github.com/mateusseiboth/lineage-pc-updates) 的 `updates.json`。
   - `iso/patch_official_iso.py` 在向官方 ISO 注入驱动、固件与策略时，**完全不修改** `update-cert.pem`、`pc.updates.url`、UEFI `efi.img` 以及 ISO 的 PVD 时间戳 UUID（并在打包后自动校验 `update-cert.pem` 的 SHA-256 一致性）。
2. **跨官方 OTA 持久化叠加层 (`addons/00-mbp101.img`)**：
   - 当官方推送新版本 OTA 时，`pc-installd` 的 `commit_update()` 会用官方新版替换 `<install_folder>/system.img`、`kernel` 和 `initrd.img`，**但会完整保留 `<install_folder>/addons/*.img` 目录中的所有镜像**。
   - 上游官方自带的 `initrd.img`（`pc-init`）在每次从硬盘启动时，都会自动将 `<install_folder>/addons/*.img` 作为只读 `overlayfs` 上层挂载到 `/` 之上！
   - 我们的 `pc-mbp101-ota-persist.sh` 会在系统安装到 MacBook SSD 后的首次启动时，自动把 `/vendor/etc/mbp101/00-mbp101.img` 植入 `<install_folder>/addons/00-mbp101.img`。
   - `00-mbp101.img` 内含静态编译（零 bionic 版本依赖）的 `pc-mbp101-smc` / `pc-mbp101-mixer`、`pc-mbp101.sh`、独立 `/vendor/etc/init/mbp101.rc`（在 Android `init` 阶段早于 `composer-drm` 和各 HAL 执行独显断电与硬件初始化，不依赖 `init.pc.rc`）、`ueventd.rc`、触控板 `.idc` 以及全部 `b43/*.fw` 无线固件。因此**无论经历多少次官方 OTA 升级，Wi-Fi、独显断电、四扬声器、80% 电池限充、Retina 缩放和防秒醒策略都会永久生效**！

---

## 3. 快速制作开箱即用 ISO（推荐方案：基于官方 ISO 一键打补丁）

无需编译整套数百 GB 的 AOSP 源码，也**无需 `root` / `sudo` 权限**，只需在一台装有 `python3`、`gcc`、`e2fsprogs` 和 `xorriso` 的 Linux 机器上执行一条命令即可生成保留官方 OTA 的专属启动盘镜像：

```bash
# Debian / Ubuntu 安装基础打包依赖
sudo apt update && sudo apt install -y python3 gcc make bzip2 curl xorriso e2fsprogs

# 一键下载提取 Broadcom BCM4331 b43 固件，并将 MacBookPro10,1 全套驱动/固件/策略/OTA持久化包注入官方 ISO
python3 iso/patch_official_iso.py \
    lineage-24.0-official-pc_x86_64.iso \
    -o lineage-24.0-mbp101-pc_x86_64.iso \
    --fetch-b43
```

### 写入 U 盘并在 MacBook Pro Early 2013 上安装：
1. 将生成的 `lineage-24.0-mbp101-pc_x86_64.iso` 写入 U 盘：
   ```bash
   sudo dd if=lineage-24.0-mbp101-pc_x86_64.iso of=/dev/sdX bs=4M status=progress oflag=sync
   ```
2. 将 U 盘插入 `MacBookPro10,1`，按下电源键并长按 **`Option (Alt)`** 键，选择 **`EFI Boot`**。
3. 在 GRUB 菜单选择 **`LineageOS`** 或 **`LineageOS (MacBookPro10,1 Retina)`** 即可直接进入桌面（Wi-Fi、声音、触控板、背光全部开箱即用）。
   - *注：若此前刚从 macOS 切到独显的状态首次冷启动，脚本会自动写入 Apple EFI `gpu-power-prefs` 核显偏好并在当前会话保持屏幕显示；重启一次后即永久切换至 Intel HD 4000 并彻底断电关闭 GT 650M。*
4. 打开桌面上的 **Installer (`PcInstaller`)** 安装到内置 512GB SSD。安装完成首次进入系统后，`pc-mbp101-ota-persist.sh` 会自动在安装目录部署 `addons/00-mbp101.img`。后续在 **设置 -> 系统 -> 系统更新 (System updates)** 中直接检查并安装官方 OTA 更新即可！

---

## 4. 从完整源码编译（可选进阶方案 / Full Source Build）

如果你希望自行编译完整内核（包含 `0009-hwmon-applesmc-charge-limit-through-BCLM.patch` 内核补丁或可选的 Broadcom `wl.ko` 5 GHz 闭源驱动）与整套 LineageOS 24.0 镜像：

```bash
# 1. 编译内核（可选设置 PC_BUILD_BROADCOM_WL=1 额外编译 5 GHz wl.ko 模块）
OUT_DIR=out/kernel-pc device/pc/pc_x86_64/kernel/build_kernel.sh

# 2. 归集 linux-firmware 并自动拉取提取 Broadcom BCM4331 b43 固件到 vendor/pc/firmware/b43/
device/pc/pc_x86_64/kernel/stage_firmware.sh

# 3. 预构建 OTA 持久化叠加层镜像 out/mbp101/00-mbp101.img
python3 device/pc/pc_x86_64/addons/make_mbp101_addon.py \
    --b43-dir vendor/pc/firmware/b43 \
    -o out/mbp101/00-mbp101.img

# 4. 编译 Android 镜像
source build/envsetup.sh
lunch lineage_pc_x86_64-bp4a-userdebug
m systemimage

# 5. 生成可启动 ISO（如需在自编译包中继续信任上游官方 OTA，可传入 --official-ota-cert）
python3 device/pc/pc_x86_64/iso/build_iso.py out/lineage-24.0-mbp101.iso --embed-mbp101-addon
```

---

## 5. 运行状态检查与自定义属性 / Runtime Diagnostics & Tunables

进入系统后，可在 **Terminal** 或 `adb shell` 中查看硬件策略状态或按需调整参数：

```sh
# 查看 MacBookPro10,1 识别状态、GT 650M 断电状态、当前 DRM 设备、DPI 与充电上限
/system/bin/sh /vendor/bin/pc-mbp101.sh status

# 直接读取或设置 Apple SMC 电池充电上限（20..100，默认 80）
setprop persist.sys.pc.power.charge_limit 80

# 切换 Fn 键模式：1 = 媒体键优先（默认），2 = F1-F12 标准功能键优先
setprop persist.vendor.pc.mbp.fnmode 2

# 自定义默认 Retina 缩放密度（默认 240；220 更紧凑，260 更大）
setprop persist.vendor.pc.mbp.density 240

# 紧急排障开关：完全禁用 MacBookPro10,1 硬件策略脚本
setprop persist.vendor.pc.mbp101.disable 1
```

---

## 6. 自动化测试 / Automated Verification

本仓库为所有新增内核配置、双显卡断电状态机、Power/Sensors/Vulkan HAL、OTA 持久化 Addon 构建器及无根 ISO 补丁工具配备了完整的单元与集成测试套件：

```bash
export PATH="$PATH:/sbin:/usr/sbin"
python3 kernel/test_kconfig.py
python3 mbp101/test_mbp101.py
python3 power/test_power_mbp101.py
python3 sensors/test_sensors_mbp101.py
python3 vulkan/test_vulkan_pc.py
python3 addons/test_mbp101_addon.py
python3 iso/test_patch_official_iso.py
```
