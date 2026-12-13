# AC5P · Linux 7.3.6

DJI Osmo Action 5 Pro（**QCS8550**，骁龙 8 Gen 2 的无基带版本）上的上游主线内核。
原厂跑 5.15，这棵树换成 `linux-7.3.6`，目标是在上面跑 Android 12 treble GSI。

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

## 编译

```bash
sudo apt install -y build-essential bc bison flex libssl-dev libelf-dev \
                    device-tree-compiler git xz-utils gcc-15-aarch64-linux-gnu
```

```bash
export ARCH=arm64
export CROSS_COMPILE=aarch64-linux-gnu-

cp ac5p/config-7.3.6-ac5p .config
make LOCALVERSION= olddefconfig
make -j"$(nproc)" LOCALVERSION= Image dtbs modules
```

三个坑：

- `CROSS_COMPILE` 不能省。漏了会报 `gcc: error: unrecognized command-line option '-mlittle-endian'`。
- `LOCALVERSION=` 也不能省，而且**每一条 make 都要带**。`scripts/setlocalversion:201` 的规则是：`LOCALVERSION` 没被赋值、源码树又不在 annotated tag 上时，自动给版本号补一个 `+`。这棵树上面叠了提交，永远不在 tag 上，所以裸 `make` 得到的是 `7.3.6-ShirasuAzusa-AC5P+`。这个 `+` 会写进每一个 `.ko` 的 `vermagic`，而设备上的模块路径是钉死的 `7.3.6-ShirasuAzusa-AC5P`，于是全部模块都装不上。给成空字符串（不是「不写」）才能关掉补 `+` 的分支。
- `ac5p/config-7.3.6-ac5p` 里 `CONFIG_INITRAMFS_SOURCE` 指着 `/tmp/ac5p_miku_work/initramfs-android.cpio.gz`，那是我机器上的临时路径。编译前改成你自己的，或者清空改用外部 initramfs。

想保持源码树干净就加 `O=`：

```bash
make O=/path/to/out ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- LOCALVERSION= olddefconfig
make O=/path/to/out ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- -j"$(nproc)" LOCALVERSION= Image dtbs modules
```

编完先确认一下版本号对不对，省得白刷一遍：

```bash
cat out/include/config/kernel.release      # 不该有结尾的 +
strings -a out/.../aw8896.ko | grep vermagic
```

懒得记这些就 `ac5p/build.sh`，它把上面几条都串好了，`OUT=` 和 `JOBS=` 可以覆盖输出目录和并行数。

## 产物

```
arch/arm64/boot/Image
arch/arm64/boot/dts/qcom/sm8550-dji-osmo-action5-pro-full.dtb
```

> [!WARNING]
> `config-7.3.6-ac5p` 里 `CONFIG_CMDLINE_FORCE=y` 是刻意留的，别改成让 bootloader 的
> cmdline 生效 —— 那样内核会去挂一个不存在的 rootfs，实机直接 `unable to boot`。
> arm64 也确实没有 `CONFIG_CMDLINE_EXTEND`。改之前先读一遍 `CONFIG_CMDLINE` 那 230 字节。

## 仓库里还有什么

内核之外的都塞在 `ac5p/`：

- `config-7.3.6-ac5p` —— 完整 defconfig
- `patches/` —— 早期整理的补丁集，只覆盖到某一版，别当成当前状态的描述
- `audit/` —— 和上游的差异清单
- `android/` —— 音频、背光、温控三个 HAL 的源码和部署脚本。它们不在内核里，是塞进 `/vendor` 跑的，但和内核改动咬得很紧

顺带一提：`brcmfmac` 里还留着几处 `CONFIG_BRCMDBG` 底下的 `pr_err` 调试打印，是当时追固件事件加的。正常编译不生效，看着碍眼可以删。

## KernelSU

源码在 `drivers/kernelsu/`，内建，不是模块。

上游移进树之后 git 版本号推断不出来，`Kbuild` 里直接钉了 `KSU_VERSION=32762`（对应 `tiann/KernelSU` main 的 `d83cdacd`，2762 commits）。配 Manager 端时版本号要对得上，否则校验过不去。

## 许可

跟上游一致，GPL-2.0。
