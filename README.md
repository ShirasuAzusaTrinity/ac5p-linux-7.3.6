# AC5P · Linux 7.3.6 主线内核

**DJI Osmo Action 5 Pro**（代号 **AC5P**，SoC **QCS8550 / SM8550**）的**上游主线 Linux 内核**，
目标是替换原厂 5.15 内核，在其上运行 Ubuntu。

这不是厂商内核的 fork，而是从 **kernel.org 上游 `linux-7.3.6`** 起步，
只为这块板子加必需的驱动与设备树。改动量刻意压到最小：

> **33 个既有文件被修改，新增 10 个源文件 + 3 个目录，0 个文件被删除，净 +485 / −38 行。**

| 项 | 值 |
|---|---|
| 内核版本 | `7.3.6` |
| 上游基线 tarball | `linux-7.3.6.tar.xz`，162,613,036 B，sha256 `8183d475a76a0faffa92d6cd500af421f589dfd0300a0f1060bb875e11d45723` |
| `CONFIG_LOCALVERSION` | `-ShirasuAzusa-AC5P` |
| `uname -r` | `7.3.6-ShirasuAzusa-AC5P` |
| 架构 | `arm64` |
| 目标设备 | DJI Osmo Action 5 Pro（QCS8550，无基带、无独立 GPU） |
| 目标系统 | Ubuntu（arm64 用户态） |
| Root | KernelSU `v3.3.1-81-gfcd6978b`，内建 `CONFIG_KSU=y` |
| 仓库内容 | 96,326 个跟踪条目：96,224 个 blob + 102 个符号链接，分布在 6,314 个 tree 里 |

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
| **存储是 UFS + microSD** | 启动介质走 UFS，SD 卡是第二存储（实测枚举为 `mmcblk1`） |
| **启动链是完整高通链** | XBL → ABL → UEFI → 自定义 UEFI → `BOOTAA64.EFI` → `Image` |

---

## 二、启动链

AC5P 不是 U-Boot / fastboot 直接引导 `Image` 的设备。它的启动是五级：

```mermaid
flowchart TD
    A["L0 xbl_a<br/>3,670,016 B · ELF32 ARM 裸机 · entry 0x22126000"] --> B
    A2["L0' xbl_config_a<br/>307,200 B · ELF64"] -.-> A
    B["L1 abl_a<br/>1,048,576 B · ELF32 ARM 裸机 · entry 0x9fa00000"] --> C
    C["L2 uefi_a<br/>5,242,880 B · ELF64 @0xa7000000"] --> D
    D["L3 r76<br/>3,145,728 B · FV，12 个 PE32+（自定义 UEFI）"] --> E
    E["L4 BOOTAA64.EFI<br/>15,872 B · PE32+ EFI_APP"] --> F
    F["L5 Image + ac5p.dtb<br/>41,110,016 B · ARM64 Linux"]
```

| 级 | 镜像 | 大小 | 形态 |
|---|---|---|---|
| L0 | `xbl_a` | 3,670,016 B | ELF32 ARM 裸机，entry `0x22126000` |
| L0' | `xbl_config_a` | 307,200 B | ELF64 |
| L1 | `abl_a` | 1,048,576 B | ELF32 ARM 裸机，entry `0x9fa00000` |
| L2 | `uefi_a` | 5,242,880 B | ELF64 @`0xa7000000`，`_FVH` @`0x1028` |
| L3 | `r76` | 3,145,728 B | FV，12 个 PE32+（自定义 UEFI） |
| L4 | `BOOTAA64.EFI` | 15,872 B | PE32+ EFI_APP |
| L5 | `Image` | 41,110,016 B | ARM64 Linux |

`r76` 是**自定义 UEFI**（替换原厂 `uefi_a` 之后的运行阶段），负责：

- 初始化 UFS（`UFS=2` 个驱动实例）与 USB（`Usb=2`）
- 从 UFS 或 SD 上找 `EFI/BOOT/BOOTAA64.EFI`
- 加载并把控制权交给它

`BOOTAA64.EFI` 是一个极小的 EFI 应用（15,872 B），只做一件事：
从它所在的文件系统读 `Image` + `dtb`，`LoadImage` + `StartImage`。

> **注意**：`r76` **只带 UFS 与 USB**，不含 virtio / SDHCI / NVMe / AHCI
> （实测 PEIM 计数：`UFS=2 Usb=2 Serial=1 DxeCore=2`，其余全为 0）。
> 在 QEMU 里跑它会找不到启动盘，这是设计使然，不是 bug。
> 同理 `xbl_a` / `abl_a` 是 AArch32 裸机代码，QEMU 无法直接加载。

---

## 三、这份树包含什么

```
.
├── arch/arm64/boot/dts/qcom/
│   ├── sm8550-dji-osmo-action5-pro-full.dts   1,220 行  ← 主 DT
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
│   ├── staging/android/                       1,049 行  ← 新增（ashmem）
│   └── kernelsu/                                163 文件 ← 内联 KernelSU
├── ac5p/
│   ├── README.md                    ← 逐文件改动详解
│   ├── build.sh                     ← 构建脚本（LOCALVERSION / INITRAMFS）
│   ├── config-7.3.6-ac5p            ← 实际构建 .config（263,534 B）
│   ├── patches/                     ← 33 个 diff -u 补丁
│   └── audit/                       ← 权威差异证据
├── README.md                        ← 本文件
└── ...                              ← 上游 7.3.6 其余部分
```

**不含**：编译产物（`*.o` / `*.ko` / `*.a` / `*.cmd` / `Module.symvers` / `include/config/`）、
厂商闭源固件、校准数据、设备密钥、编辑器备份文件。

实测三个"零"：远端 clone 里 `artifacts: 0`，`backups: 0`，`*.rej: 0`。

---

## 四、改动概览

完整的逐文件说明在 [`ac5p/README.md`](ac5p/README.md)。这里只给全貌。

| 子系统 | 文件数 | 内容 |
|---|---|---|
| 显示 | 8 | 面板驱动 ×2、DSI RGB 顺序、DPU fbdev 字节序、DPCC 时钟、simpledrm 格式 |
| 相机 | 10 | OV50H40 驱动 + 寄存器表、CSIPHY 3PH C-PHY、VFE 中断、CSID/ISPIF/CCI |
| 无线 | 4 | BCM43752 的 PCIe device ID、调试打印门控 |
| ASHMEM | 6 | 完整驱动 + `shmem_file_vm_ops()` 导出 |
| dma-heap | 1 | `system` 堆 0666（否则非 root 媒体栈打不开） |
| 构建入口 | 5 | Kconfig / Makefile / DT Makefile / .gitignore |

### 逐文件 diffstat（33 个修改文件）

| 文件 | + | − |
|---|---|---|
| `.gitignore` | 22 | 0 |
| `arch/arm64/boot/dts/qcom/Makefile` | 6 | 0 |
| `drivers/Kconfig` | 2 | 0 |
| `drivers/Makefile` | 2 | 0 |
| `drivers/clk/qcom/dispcc-sm8550.c` | 7 | 2 |
| `drivers/dma-buf/dma-heap.c` | 14 | 0 |
| `drivers/gpu/drm/msm/dsi/dsi_host.c` | 22 | 5 |
| `drivers/gpu/drm/msm/msm_fbdev.c` | 24 | 1 |
| `drivers/gpu/drm/panel/Kconfig` | 18 | 0 |
| `drivers/gpu/drm/panel/Makefile` | 2 | 0 |
| `drivers/gpu/drm/sysfb/simpledrm.c` | 1 | 1 |
| `drivers/i2c/busses/i2c-qcom-cci.c` | 2 | 2 |
| `drivers/media/i2c/Kconfig` | 10 | 0 |
| `drivers/media/i2c/Makefile` | 1 | 0 |
| `camss-csid-gen3.c` | 11 | 4 |
| `camss-csid.c` | 5 | 4 |
| `camss-csid.h` | 1 | 0 |
| **`camss-csiphy-3ph-1-0.c`** | **159** | 0 |
| `camss-csiphy.c` | 2 | 2 |
| `camss-csiphy.h` | 1 | 0 |
| `camss-ispif.c` | 2 | 2 |
| **`camss-vfe-gen3.c`** | **97** | 1 |
| `camss-vfe.c` | 2 | 2 |
| `camss-video.c` | 19 | 3 |
| `camss.c` | 3 | 1 |
| `brcmfmac/fweh.h` | 4 | 0 |
| `brcmfmac/msgbuf.c` | 20 | 0 |
| `brcmfmac/pcie.c` | 1 | 0 |
| `brcm_hw_ids.h` | 1 | 0 |
| `drivers/staging/Kconfig` | 3 | 0 |
| `drivers/staging/Makefile` | 1 | 0 |
| `include/linux/shmem_fs.h` | 2 | 0 |
| `mm/shmem.c` | 18 | 8 |
| **合计** | **485** | **38** |

### 新增内容（13 个条目）

| 条目 | 类型 | 规模 |
|---|---|---|
| `README.md` | 文件 | 461 行 |
| `sm8550-dji-osmo-action5-pro-full.dts` | 文件 | 1,220 行 / 28,458 B |
| `sm8550-dji-osmo-action5-pro-npu.dts` | 文件 | 898 行 / 18,520 B |
| `sm8550-dji-osmo-action5-pro-drm.dts` | 文件 | 556 行 / 11,432 B |
| `sm8550-dji-osmo-action5-pro-touch.dts` | 文件 | 489 行 / 10,198 B |
| `sm8550-dji-osmo-action5-pro-wifi.dts` | 文件 | 433 行 / 9,059 B |
| `panel-visionox-rm690c0.c` | 文件 | 322 行 / 8,577 B |
| `panel-truly-ch13613.c` | 文件 | 330 行 / 9,130 B |
| `ov50h40_regs.h` | 文件 | 1,742 行 / 38,433 B |
| `ov50h40.c` | 文件 | 709 行 / 20,267 B |
| `ac5p/` | 目录 | 40 个文件（README + build.sh + .config + 33 补丁 + 4 审计） |
| `drivers/kernelsu/` | 目录 | 163 个文件 |
| `drivers/staging/android/` | 目录 | 6 个文件（ashmem） |

### 几个必须理解的改动

**1. `CONFIG_CMDLINE_FORCE=y` 是红线**（见第六节）

**2. `dma-heap.c` 的 `0666`**

`dma_heap_init()` 是 `subsys_initcall`，比用户态 `ueventd` 早得多，
`/dev/dma_heap/*` 的 uevent 无人接收，`ueventd.rc` 规则永远不生效，
节点停在 `crw-------`。非 root 的用户态媒体栈打不开 → 录屏 / 投屏 /
surface encode 全挂。必须在驱动里设 `*mode = 0666`。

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

| 产物 | 路径 | 实测大小 |
|---|---|---|
| 内核 | `arch/arm64/boot/Image` | 41,110,016 B |
| 设备树 | `arch/arm64/boot/dts/qcom/sm8550-dji-osmo-action5-pro-full.dtb` | 121,394 B |
| 模块 | 931 个 `.ko` | — |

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
内核会去挂一个不存在的 rootfs，实机直接 `unable to boot`（已复现）。

必须逐字保持（230 字节）：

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
| `allow_mismatched_32bit_el0` | 允许 32 位进程在混合 EL0 配置下运行 |
| `clk_ignore_unused` | 不回收"未使用"时钟（否则 DSI/相机时钟被关） |
| `pd_ignore_unused` | 同上，电源域 |
| `vt.global_cursor_default=0` | 关掉 tty 光标闪烁 |
| `video=DSI-2:d` | 禁用 simpledrm 对 DSI-2 的接管（面板驱动自己管） |
| `androidboot.hardware=ac5p` | 向用户态暴露的硬件名（保留参数） |
| `androidboot.selinux=permissive` | 保留的 Android 兼容参数，Ubuntu 用户态不解析 |
| `androidboot.serialno=AC5PMIKU0001` | 向用户态暴露的序列号（保留参数） |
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

`r76-carrier-en.img`（72,482,816 B）是打包好的启动载体（含自定义 UEFI `r76` + `BOOTAA64.EFI`）。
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
| commit 标题 | `manager: Update Material3 and migrate text fields` |
| `KSU_VERSION` | **32761**（= 30000 + 2761） |
| 集成 | 内建 `CONFIG_KSU=y`（非 `.ko`） |
| 符号数 | 272（`grep -i ksu System.map \| grep -vc checksum`） |
| 目录规模 | 163 个文件 |

关键符号（`System.map` 实测）：

```
kernelsu_init          ffff8000820b63c4 T
sys_call_table         ffff800081470d00 D
ksu_syscall_dispatcher ffff800081066300 t
```

内核内字符串：`KernelSU: welcome to KernelSU version 32761, package name me.weishu.kernelsu`

因为用 `=y` 而非 `MODULE`，`ksu_late_loaded` 恒为 `false`，
走正常早期挂载；`strings` 里的 `late load mode, skipping kprobe hooks`
是 `#ifdef MODULE` 死代码，运行时不会打印。

**KSU Manager APK 必须用同一个 `fcd6978` 编译**，否则 `KSU_VERSION` 校验不过。

> 集成说明：`drivers/kernelsu/` 是从 KernelSU 仓库 `kernel/` 子目录**实体化复制**进来的
> （原本是构建主机上的符号链接），其内部的 `include/uapi -> ../../uapi` 相对链接也一并实体化，
> 否则仓库里会存一个指向不存在路径的坏链接。

---

## 九、审计

仓库自带完整的、可复现的差异证据，全部在 [`ac5p/audit/`](ac5p/audit/)。

| 文件 | 内容 |
|---|---|
| [`full-diff-raw.txt`](ac5p/audit/full-diff-raw.txt) | `diff -rq --no-dereference` 原始输出，已剥离主机路径 |
| [`modified-files.txt`](ac5p/audit/modified-files.txt) | 33 个被修改文件清单 |
| [`added-files.txt`](ac5p/audit/added-files.txt) | 新增文件清单 |
| [`deleted-files.txt`](ac5p/audit/deleted-files.txt) | 删除清单（0 条） |

复现方法：

```bash
curl -O https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-7.3.6.tar.xz
echo "8183d475a76a0faffa92d6cd500af421f589dfd0300a0f1060bb875e11d45723  linux-7.3.6.tar.xz" | sha256sum -c
tar -xf linux-7.3.6.tar.xz
git clone <this repo> repo && cd repo && git archive HEAD | tar -x -C ../repo-export

LC_ALL=C diff -rq --no-dereference ../linux-7.3.6 ../repo-export
```

期望输出：**33 行 `differ`，10 行 `Only in <repo>`（文件），3 行 `Only in <repo>`（目录），
以及 1 行 `Only in <upstream>/Documentation: .renames.txt`**。

> 关于 `.renames.txt`：这是 `tools/docs/gen-renames.py` 的生成物，
> 上游内核 `.gitignore` 第 13 行 `.*` 规则把它排除在 git 之外，
> 所以**任何 git checkout 都不含它**。它不是本仓库删除的文件。

补丁可复现性（实测）：

| 检查 | 结果 |
|---|---|
| 在干净上游树上 `patch -p1 --dry-run` 全部 33 个补丁 | 0 失败 |
| 实际应用 33 个补丁 | 0 失败 |
| 应用后与远端 clone 的 33 个修改文件逐字节 `cmp` | **identical: 33 / differs: 0** |
| 残留 `.rej` | 0 |

---

## 十、当前状态

### 已验证

| 项 | 证据 |
|---|---|
| 内核可编译 | `Image` 41,110,016 B |
| `CMDLINE_FORCE` + 230 B cmdline | `.config` 实测 |
| KSU 内建 | `System.map` 272 个 `ksu` 符号 |
| 启动链 | `fastboot boot` 返回 `OKAY` |
| 931 个外部模块 ABI 一致 | `readelf` 逐个核对 |
| 与上游差异可审计 | 33 补丁 + 权威 diff（+485 / −38），补丁重放 33/33 逐字节一致 |
| 仓库无编译产物 / 备份 | 远端 clone 实测 `artifacts: 0`、`backups: 0` |
| 无真实密钥泄露 | 全树扫描，命中项均为上游自带公开测试密钥 |

### 未验证（接手请注意）

| 风险 | 说明 |
|---|---|
| 当前 `Image` 未在真机完成冷启动 | 只到 `fastboot boot OKAY`，未抓到 `adb devices` 出现 |
| KSU 未在真机确认接管 `sys_call_table` | 仅编译期符号证据 |
| 设备上未安装 KSU Manager APK | App 无法提权，只有 `su` shell 能验证 |
| 启动 trampoline 硬编码 `mmcblk0` | 设备实测 SD 是 `mmcblk1`，可能导致找不到 SD |

### 禁用产物

| Image md5 | 状态 |
|---|---|
| `7b4c48b51f5b523c81ab7ed724fc2ea4` | 历史 FORCE 版本，未冷启动验证 |
| `90f7d912f8dbdfb581c1b60eae5b5a50` | 上一轮基线 |
| `89738a998840bcd20306a5e1bd970785` | 兜底 `Image.pre-r13` |
| `474951599a12d4036935c56374a11f05` | ⛔ **事故版，禁用**（就是 `unable to boot` 那次） |

---

## 十一、树内、树外与缺失驱动

设备树引用的 `compatible` 与实际驱动支持状况：

| compatible | 驱动 | 状态 |
|---|---|---|
| `visionox,rm690c0-ac5p` | `panel-visionox-rm690c0.c` | ✅ 本树新增 |
| `truly,ch13613-ac5p` | `panel-truly-ch13613.c` | ✅ 本树新增 |
| `ovti,ov50h40` | `drivers/media/i2c/ov50h40.c` | ✅ 本树新增 |
| `focaltech,ft5426` | `edt-ft5x06.c` | ✅ 上游 |
| `cypress,tt21000` | `cyttsp5.c` | ✅ 上游 |
| `nxp,pcf85063a` | `rtc-pcf85063.c` | ✅ 上游 |
| `st,lps28dfw` / `st,lps22df` | `st_pressure_i2c.c`（走 `lps22df` 兼容项） | ✅ 上游 |
| `qcom,sm8550-sndcard` | `sound/soc/qcom/sc8280xp.c` | ✅ 上游 |
| **`awinic,aw8896`** | — | ⚠️ **树外模块**，源码不在本仓库 |
| **`qcom,ac5p-eva`** | — | ⚠️ **树外模块**，源码不在本仓库 |
| **`ams,as7341`** | — | ⚠️ **上游无驱动**，光感不可用 |

---

## 十二、许可证

内核本体 **GPL-2.0**（见 [`COPYING`](COPYING) 与 [`LICENSES/`](LICENSES/)）。
`drivers/kernelsu/` 为 **GPL-2.0**（见 `drivers/kernelsu/LICENSE`）。
`drivers/staging/android/` 的 ashmem 沿用 **GPL-2.0**。
设备树源文件沿用 `GPL-2.0 OR BSD-3-Clause` 双许可（SPDX 头已保留）。
