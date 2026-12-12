# AC5P · Linux 7.3.6

DJI Osmo Action 5 Pro（**QCS8550**，骁龙 8 Gen 2 的无基带版本）上的上游主线内核。
原厂跑 5.15，这棵树换成 `linux-7.3.6`，在上面跑 Android 12 treble GSI。

不是厂商内核的 fork。从 kernel.org 的纯净 tarball 起步，只补这块板子缺的东西：

- 两块 AMOLED 面板的 DRM 驱动 —— Visionox RM690C0（主屏 400×712）、Truly CH13613（前屏 342×342），以及 DSI、DPU 颜色链路的适配
- OV50H40 主摄（单摄，C-PHY）
- AW8896 音频功放接进 ASoC
- ICM426xx IMU、LPS28DFW 气压计、AS7341 环境光
- brcmfmac 加一个 PCIe ID（`0x4362`）
- 让厂商用户态能跑起来的兼容改动：ashmem、fastrpc 的 legacy 设备节点、`/proc/cpuinfo` 补全

## 能跑什么

下面每条都在实机上看过（`7.3.6-ShirasuAzusa-AC5P`，aarch64）：

- **显示** —— 两块面板驱动都绑定成功，`ae94000.dsi.0` → RM690C0（主屏），`ae96000.dsi.0` → CH13613（前屏）
- **触摸** —— `cyttsp5`，上游驱动一行没改，只是 DT 里把 `cypress,tt21000` 节点打开；前屏那块 focaltech 是 `disabled`
- **按键 / 耳机检测** —— `ac5p-gpio-keys`、Headset Jack
- **Wi-Fi** —— brcmfmac probe 成功，`wlan0` 起得来
- **音频** —— `vendor.audio-hal` 在跑，放音走 PCM2
- **传感器** —— IMU 加速度、IMU 陀螺、LPS28DFW 气压计、AS7341 环境光，四个都出现在 sensorservice 列表里
- **背光** —— AIDL `ILights` 接上，`dumpsys lights` 能看到 `Light id=0`
- **温控** —— 把原厂那个只报固定值的 `thermal@2.0-service.mock` 换成了自己写的同名二进制，现在读的是 aoss / cpuss / cpu6 / cpu7 的真实温度
- **SD 卡** —— `mmcblk0`（`type=SD`），`p1` 挂 `/sd`，`p2` 挂 `/sdroot`
- **KernelSU** —— 内建 `CONFIG_KSU=y`，不是模块

## 还没跑起来

- **相机** —— OV50H40 驱动在，`camera.provider@2.7` 也起得来，但 HAL 还在 `St12out_of_range` 上崩，得换条路
- **前屏背光** —— 面板能驱动，背光只接了主屏
- **不接 USB 的开机** —— 一直是 `fastboot boot` 带起来的，没试过拔线直接按电源键

## 编译

```bash
sudo apt install -y build-essential bc bison flex libssl-dev libelf-dev \
                    device-tree-compiler git xz-utils gcc-15-aarch64-linux-gnu
```

```bash
export ARCH=arm64
export CROSS_COMPILE=aarch64-linux-gnu-

cp ac5p/config-7.3.6-ac5p .config
make olddefconfig
make -j"$(nproc)" Image dtbs modules
```

两个坑：

- `CROSS_COMPILE` 不能省。漏了会报 `gcc: error: unrecognized command-line option '-mlittle-endian'`。
- `ac5p/config-7.3.6-ac5p` 里 `CONFIG_INITRAMFS_SOURCE` 指着 `/tmp/ac5p_miku_work/initramfs-android.cpio.gz`，那是我机器上的临时路径。编译前改成你自己的，或者清空改用外部 initramfs。

想保持源码树干净就加 `O=`：

```bash
make O=/path/to/out ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- olddefconfig
make O=/path/to/out ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- -j"$(nproc)" Image dtbs modules
```

## 刷机

> [!WARNING]
> `CONFIG_CMDLINE_FORCE=y` 别动。原机 bootloader 内嵌的 cmdline 指向原厂 5.15 的 root，
> 一旦让内核采纳它（改成 `CMDLINE_FROM_BOOTLOADER`、清空 `FORCE`、或者试图 EXTEND），
> 实机直接 `unable to boot`。arm64 也确实没有 `CONFIG_CMDLINE_EXTEND`。
>
> 另外：不要 `fastboot flash` 任何分区，也不要 `adb root`（会搞挂 adbd），提权用 `su 0`。

```bash
adb reboot bootloader
fastboot boot r76-carrier-en.img   # 只 boot，不 flash
```

`r76-carrier-en.img` 是启动载体，里面装的是自定义 UEFI `r76` 和 `BOOTAA64.EFI`，后者去加载
`Image` 和 dtb。设备树是这一个：

```
arch/arm64/boot/dts/qcom/sm8550-dji-osmo-action5-pro-full.dtb
```

## 仓库里还有什么

内核之外的都塞在 `ac5p/`：

- `config-7.3.6-ac5p` —— 完整 defconfig
- `patches/` —— 早期整理的补丁集，只覆盖到某一版，别当成当前状态的描述
- `audit/` —— 和上游的差异清单
- `android/` —— 音频、背光、温控三个 HAL 的源码和部署脚本。它们不在内核里，是塞进 `/vendor` 跑的，但和内核改动咬得很紧

顺带一提：`brcmfmac` 里还留着几处 `CONFIG_BRCMDBG` 底下的 `pr_err` 调试打印，是当时追固件事件加的。正常编译不生效，看着碍眼可以删。

## KernelSU

来源 `tiann/KernelSU`，`git describe` 为 `v3.3.1-81-gfcd6978b`，`KSU_VERSION` 32761。

**Manager APK 必须用同一个 commit 编译**，否则版本校验过不去。

## 许可

跟上游一致，GPL-2.0。
