# Android 7.3.6 · AC5P 主线内核

**DJI Osmo Action 5 Pro**（代号 **AC5P**，SoC **QCS8550 / SM8550**）的**上游主线 Linux 内核**，
目标是替换原厂 5.15 内核，在其上运行 Android 12 treble GSI。

这不是厂商内核的 fork，而是从 **kernel.org 上游 `linux-7.3.6`** 出发，
只为这块板子加必要的驱动与设备树。改动量刻意压到最小：**33 个文件、+485 / −38 行、12 个新增文件、0 删除**。

| | |
|---|---|
| 内核版本 | `7.3.6`（上游基线 sha256 `8183d475…`） |
| `CONFIG_LOCALVERSION` | `-ShirasuAzusa-AC5P` |
| `uname -r` | `7.3.6-ShirasuAzusa-AC5P` |
| 架构 | `arm64` |
| 目标设备 | DJI Osmo Action 5 Pro（QCS8550，无基带、无独立 GPU） |
| 目标系统 | Android 12 / API 31，treble GSI，system-as-root |
| Root | KernelSU `v3.3.1-81-gfcd6978b`，内建 `CONFIG_KSU=y` |

---

## 一、这块板子是什么

DJI Osmo Action 5 Pro 是一台运动相机，硬件上是一块 **QCS8550** 板：
骁龙 8 Gen 2 的无基带版本（`qcs8550`，与 `sm8550` 引脚兼容），跑 Linux 而非完整 Android 手机栈。

关键特征决定了它和普通手机内核移植的差异：

| 特征 | 影响 |
|---|---|
| **无基带** | 没有 `remoteproc/modem`，没有 RIL；`qmi` 相关初始化会失败但不影响启动 |
| **无独立 GPU 加速器** | DPU 直出，走 `simpledrm` + 自写面板驱动，不依赖 Adreno 固件 |
| **屏幕是 MIPI-DSI command mode AMOLED** | 不是 video mode，DSI 路径与常见手机不同 |
| **相机是单摄 C-PHY** | OV50H40，C-PHY 三 trio，需自写 CSIPHY 寄存器表 |
| **存储是 UFS + microSD** | 启动介质走 UFS，SD 卡是第二存储（`mmcblk1`） |
| **启动链是完整高通链** | XBL → ABL → UEFI → 自定义 UEFI → `BOOTAA64.EFI` → `Image` |

---

## 二、启动链

AC5P 不是 U-Boot / fastboot 直接引导 `Image` 的设备。它的启动是五级：

```
L0  xbl_a            3,670,016 B   ELF32 ARM 裸机   entry 0x22126000
L0' xbl_config_a       307,200 B   ELF64
L1  abl_a            1,048,576 B   ELF32 ARM 裸机   entry 0x9fa00000
L2  uefi_a           5,242,880 B   ELF64 @0xa7000000，_FVH @0x1028
L3  r76              3,145,728 B   FV，12 个 PE32+ 模块（自定义 UEFI）
L4  BOOTAA64.EFI        15,872 B   PE32+ EFI_APP
L5  Image           42,498,560 B   ARM64 Linux
```

`r76` 是**自定义 UEFI**（替换原厂 `uefi_a` 之后的运行阶段），负责：

- 初始化 UFS（`UFS=2` 个驱动实例）与 USB（`Usb=2`）
- 从 UFS 或 SD 上找 `EFI/BOOT/BOOTAA64.EFI`
- 加载并把控制权交给它

`BOOTAA64.EFI` 是一个极小的 EFI 应用（15,872 B），只做一件事：
从它所在的文件系统读 `Image` + `dtb`，`LoadImage` + `StartImage`。

> **注意**：`r76` **只带 UFS 与 USB**，不含 virtio / SDHCI / NVMe / AHCI。
> 在 QEMU 里跑它会找不到启动盘，这是设计使然，不是 bug。
> 同理 `xbl_a` / `abl_a` 是 AArch32 裸机代码，QEMU 无法直接加载。

---

## 三、这份树包含什么

```
.
├── arch/arm64/boot/dts/qcom/
│   ├── sm8550-dji-osmo-action5-pro-full.dts     991 行  ← 主 DT
│   ├── sm8550-dji-osmo-action5-pro-drm.dts      556 行  ← 显示子集
│   ├── sm8550-dji-osmo-action5-pro-npu.dts      898 行  ← NPU 子集
│   ├── sm8550-dji-osmo-action5-pro-touch.dts    489 行  ← 触摸子集
│   └── sm8550-dji-osmo-action5-pro-wifi.dts     433 行  ← WiFi 子集
├── drivers/
│   ├── gpu/drm/panel/
│   │   ├── panel-visionox-rm690c0.c             322 行  ← 新增
│   │   └── panel-truly-ch13613.c                330 行  ← 新增
│   ├── media/i2c/
│   │   ├── ov50h40.c                            709 行  ← 新增
│   │   └── ov50h40_regs.h                     1,742 行  ← 新增
│   ├── staging/android/                       1,034 行  ← 新增（ashmem）
│   └── kernelsu/                                163 文件 ← 内联 KernelSU
├── ac5p/
│   ├── README.md                    ← 逐文件改动详解
│   ├── config-7.3.6-ac5p            ← 实际构建 .config
│   └── patches/                     ← 33 个 diff -u 补丁
├── README.md                        ← 本文件
└── ...                              ← 上游 7.3.6 其余部分
```

**不含**：编译产物（`*.o` / `*.ko` / `*.a` / `*.cmd` / `Module.symvers` / `include/config/`）、
厂商闭源固件、校准数据、设备密钥、编辑器备份文件。

---

## 四、改动概览

完整的逐文件说明在 [`ac5p/README.md`](ac5p/README.md)。这里只给全貌。

| 子系统 | 文件数 | 内容 |
|---|---|---|
| 显示 | 8 | 面板驱动 ×2、DSI RGB 顺序、DPU fbdev 字节序、DPCC 时钟、simpledrm 格式 |
| 相机 | 10 | OV50H40 驱动 + 寄存器表、CSIPHY 3PH C-PHY、VFE 中断、CSID/ISPIF/CCI |
| 无线 | 4 | BCM43752 的 PCIe device ID、调试打印门控 |
| ASHMEM | 6 | 完整驱动 + `shmem_file_vm_ops()` 导出 |
| dma-heap | 1 | `system` 堆 0666（否则 C2 软编全挂） |
| 构建入口 | 5 | Kconfig / Makefile / DT Makefile / .gitignore |

### 几个必须理解的改动

**1. `CONFIG_CMDLINE_FORCE=y` 是红线**（见第五节）

**2. `dma-heap.c` 的 `0666`**

`dma_heap_init()` 是 `subsys_initcall`，比 Android `ueventd` 早得多，
`/dev/dma_heap/*` 的 uevent 无人接收，`ueventd.rc` 规则永远不生效，
节点停在 `crw-------`。`mediacodec` 打不开 → `screenrecord` / `scrcpy` /
MediaCodec surface encode 全挂。必须在驱动里设 `*mode = 0666`。

**3. `mm/shmem.c` 导出 `shmem_file_vm_ops()`**

`shmem_file_setup()` 创建的 inode 是 unlinked（`i_nlink == 0`），必须用
`shmem_anon_vm_ops`；tmpfs 里挂着的文件用 `shmem_vm_ops`。
ashmem 需要这个判断，所以把内联逻辑抽成函数导出。

**4. `csiphy-3ph-1-0.c` 的 +159 行 C-PHY 寄存器表**

C-PHY 与 D-PHY 的 lane 配置模型完全不同。三组 trio（`0x02xx`/`0x06xx`/`0x0axx`），
每组 30+ 寄存器，这是相机能出图的前提。

---

## 五、编译

### 依赖

```bash
sudo apt install -y build-essential bc bison flex libssl-dev libelf-dev \
                    device-tree-compiler git xz-utils
sudo apt install -y gcc-15-aarch64-linux-gnu
```

实测环境：`aarch64-linux-gnu-gcc (Ubuntu 15.2.0-16ubuntu1) 15.2.0`、
`ld 2.46`、`dtc 1.7.2`、`GNU tar 1.35`。

### 构建

```bash
export ARCH=arm64
export CROSS_COMPILE=aarch64-linux-gnu-

cp ac5p/config-7.3.6-ac5p .config
make olddefconfig

# ★ 编译前必须核对这两行
grep -E '^CONFIG_CMDLINE(_FORCE)?=' .config

make -j"$(nproc)" Image dtbs modules
```

| 产物 | 路径 |
|---|---|
| 内核 | `arch/arm64/boot/Image`（42,498,560 B） |
| 设备树 | `arch/arm64/boot/dts/qcom/sm8550-dji-osmo-action5-pro-full.dtb` |
| 模块 | 937 个 `.ko` |

带外部输出目录（推荐，源码树保持干净）：

```bash
make O=/path/to/out ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- olddefconfig
make O=/path/to/out ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- -j"$(nproc)" Image dtbs modules
```

> `CROSS_COMPILE` 是**必须**的。缺了会报
> `gcc: error: unrecognized command-line option '-mlittle-endian'`。

### `CONFIG_INITRAMFS_SOURCE`

`ac5p/config-7.3.6-ac5p` 里这一项指向一个临时路径。编译前改成你自己的
initramfs 路径，或清空改用外部 initramfs。

---

## 六、★ 红线：`CONFIG_CMDLINE_FORCE=y`

> **这是本设备上唯一不可改动的配置。改动即 `unable to boot`。**

原机 bootloader 内嵌的 cmdline 含：

```
root=PARTUUID=54b2b83c-ddcf-4590-924c-51bd9e641b88 rootfstype=ext4 init=/sbin/init
```

这是**原厂 5.15 内核**的 root 定位。一旦让内核采纳它
（`CMDLINE_FROM_BOOTLOADER`、清空 `FORCE`、或试图 EXTEND），
内核会去挂一个不存在的 rootfs，实机直接 `unable to boot`。

必须逐字保持（230 字节，含首尾引号内空格）：

```
CONFIG_CMDLINE="allow_mismatched_32bit_el0 clk_ignore_unused pd_ignore_unused vt.global_cursor_default=0 video=DSI-2:d androidboot.hardware=ac5p androidboot.selinux=permissive androidboot.serialno=AC5PMIKU0001 audit=0 printk.devkmsg=on loglevel=4"
CONFIG_CMDLINE_FORCE=y
```

支撑事实：

- arm64 **没有** `CONFIG_CMDLINE_EXTEND`（`grep -c CMDLINE_EXTEND arch/arm64/Kconfig` = 0）
- `COMMAND_LINE_SIZE` 在 arm64 为 **2048**（不是 512）
- 生效逻辑在 `drivers/of/fdt.c`，`FORCE` 分支用 `strscpy` **整体覆盖** DT `bootargs`

各自的含义：

| 参数 | 作用 |
|---|---|
| `allow_mismatched_32bit_el0` | 允许 32 位进程在混合 EL0 配置下运行（GSI 里有 32 位 HAL） |
| `clk_ignore_unused` | 不回收"未使用"时钟（否则 DSI/相机时钟被关） |
| `pd_ignore_unused` | 同上，电源域 |
| `vt.global_cursor_default=0` | 关掉 tty 光标闪烁 |
| `video=DSI-2:d` | 禁用 simpledrm 对 DSI-2 的接管（面板驱动自己管） |
| `androidboot.hardware=ac5p` | GSI 用来选 `init.ac5p.rc` |
| `androidboot.selinux=permissive` | 首启宽容模式，否则 SELinux 拒绝一切 |
| `androidboot.serialno=AC5PMIKU0001` | adb 序列号 |
| `audit=0` | 关 audit 噪声 |
| `printk.devkmsg=on` | 允许用户态写 `/dev/kmsg` |
| `loglevel=4` | 只打 warning 以上，避免刷屏 |

---

## 七、部署

```bash
# 只 boot，不要 flash
adb reboot bootloader
fastboot boot r76-carrier-en.img
```

`r76-carrier-en.img` 是打包好的启动载体（含自定义 UEFI `r76` + `BOOTAA64.EFI`）。
`r76` 负责从 UFS/SD 找到 `EFI/BOOT/BOOTAA64.EFI`，后者再加载 `Image` + `dtb`。

> **绝不 `fastboot flash` 任何分区。**
> **不要 `adb root`**（会搞挂 adbd），提权用 `su 0`。

---

## 八、KernelSU

| 项 | 值 |
|---|---|
| 来源 | [`tiann/KernelSU`](https://github.com/tiann/KernelSU) `main` |
| commit | `fcd6978bf4aedf883bd36b5fce85eb3262073821` |
| `git describe` | `v3.3.1-81-gfcd6978b` |
| `KSU_VERSION` | **32761** |
| 集成 | 内建 `CONFIG_KSU=y`（非 `.ko`） |
| 符号数 | 259（`grep -i ksu System.map \| grep -vc checksum`） |

内核内字符串：`KernelSU: welcome to KernelSU version 32761, package name me.weishu.kernelsu`

因为用 `=y` 而非 `MODULE`，`ksu_late_loaded` 恒为 `false`，
走正常早期挂载；`strings` 里的 `late load mode, skipping kprobe hooks`
是 `#ifdef MODULE` 死代码，运行时不会打印。

**KSU Manager APK 必须用同一个 `fcd6978` 编译**，否则 `KSU_VERSION` 校验不过。

---

## 九、当前状态

### 已验证

| 项 | 证据 |
|---|---|
| 内核可编译 | `Image` 42,498,560 B |
| `CMDLINE_FORCE` + 230 B cmdline | `.config` 实测 |
| KSU 内建 | `System.map` 259 个 `ksu` 符号 |
| 启动链 | `fastboot boot` 返回 `OKAY` |
| 937 个外部模块 ABI 一致 | `readelf` 逐个核对 |
| 与上游差异可审计 | 33 补丁 + 权威 diff（+485 / −38） |

### 未验证（接手请注意）

| 风险 | 说明 |
|---|---|
| 当前 `Image` 未在真机完成冷启动 | 只到 `fastboot boot OKAY`，未抓到 `adb devices` 出现 |
| KSU 未在真机确认接管 `sys_call_table` | 仅编译期符号证据 |
| 设备上未安装 KSU Manager APK | App 无法提权，只有 `su` shell 能验证 |
| 启动 trampoline 硬编码 `mmcblk0` | 设备实测 SD 是 `mmcblk1`，可能导致找不到 SD |

---

## 十、许可证

内核本体 **GPL-2.0**（见 [`COPYING`](COPYING) 与 [`LICENSES/`](LICENSES/)）。
`drivers/kernelsu/` 为 **GPL-2.0**。
设备树源文件沿用 `GPL-2.0 OR BSD-3-Clause` 双许可（SPDX 头已保留）。
