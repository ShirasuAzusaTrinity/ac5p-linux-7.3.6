# AC5P 本地改动详解

本目录记录本内核树相对 **上游 mainline `linux-7.3.6`** 的**全部**改动。

所有数据由权威对比得出：

```bash
# 上游基准
curl -O https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-7.3.6.tar.xz
# sha256 = 8183d475a76a0faffa92d6cd500af421f589dfd0300a0f1060bb875e11d45723
tar -xf linux-7.3.6.tar.xz

# 权威对比
diff -rq linux-7.3.6 <本树>
```

## 总览

| 类别 | 数量 |
|---|---|
| 修改的既有文件 | **33** |
| 新增文件（不含 KSU 与构建产物） | **12** |
| 删除的文件 | **0** |
| 净增行数 | **+485 / −38**（33 个修改文件合计） |

## 目录结构

```
ac5p/
├── README.md                  ← 本文件
├── config-7.3.6-ac5p          ← 实际构建用 .config（263,332 B）
└── patches/                   ← 33 个 diff -u 补丁，与下方顺序一致
    ├── 01-.gitignore.patch
    ├── 02-arch_arm64_boot_dts_qcom_Makefile.patch
    ├── 03-drivers_Kconfig.patch
    ├── ...
    └── 33-mm_shmem.patch
```

补丁为 `a/` `b/` 前缀形式，应用方式：

```bash
cd linux-7.3.6
for p in /path/to/ac5p/patches/*.patch; do
    patch -p1 < "$p"
done
```

---

# 一、逐文件改动（33 个，按 diffstat 排序）

## 1.1 显示链路（DRM / DSI / 面板 / 时钟）

### `drivers/gpu/drm/msm/msm_fbdev.c` (+24 / −1)

DPU 从字节 0 开始扫描 RGB 顺序，而 fbdev 期望的字节序与之不符，导致颜色通道错位（红蓝互换）。
补丁在 fbdev 路径上强制 XBGR 顺序。

```c
/* AC5P: this DPU scans out RGB order from byte 0, while ... */
```

### `drivers/gpu/drm/msm/dsi/dsi_host.c` (+22 / −5)

DSI RGB 分量顺序运行时可控，并顺带修掉上游一个 bug（命令模式路径未生效）。
AC5P 走的是 **command mode** 面板，所以必须覆盖该路径。

```c
/* ac5p:rgb_swap: AC5P DSI RGB component order, runtime overridable. */
/* ac5p:rgb_swap: honour runtime RGB order (command mode path used by AC5P) */
```

### `drivers/gpu/drm/sysfb/simpledrm.c` (+1 / −1)

`drm_client_setup()` 的像素格式参数：

```diff
-	drm_client_setup(dev, sdev->sysfb.fb_format);
+	drm_client_setup(dev, drm_format_info(DRM_FORMAT_XRGB8888));
```

启动早期 simpledrm 拿不到可信的 `fb_format`（UEFI GOP 报告的格式与实际扫描不一致），
固定为 `XRGB8888` 才能避免早期花屏 / 颜色错误。

### `drivers/clk/qcom/dispcc-sm8550.c` (+7 / −2)

给 `disp_cc_mdss_byte1_clk_src` 与 `disp_cc_mdss_pclk1_clk_src` 加上
`CLK_OPS_PARENT_ENABLE`：

```diff
-		.flags = CLK_SET_RATE_PARENT,
+		.flags = CLK_SET_RATE_PARENT | CLK_OPS_PARENT_ENABLE,
```

不加时改频率会在父时钟关闭状态下操作子时钟，导致 DSI 时钟设置失败 / 黑屏。

### `drivers/gpu/drm/panel/Kconfig` (+18) / `Makefile` (+2)

新增两个面板驱动选项：

| 选项 | 说明 |
|---|---|
| `CONFIG_DRM_PANEL_VISIONOX_RM690C0` | Visionox RM690C0（AC5P 主面板之一） |
| `CONFIG_DRM_PANEL_TRULY_CH13613` | Truly CH13613（另一批次面板） |

### 新增 `drivers/gpu/drm/panel/panel-visionox-rm690c0.c`（322 行）

AC5P 的 AMOLED 面板驱动，MIPI-DSI command mode。含初始化序列、亮度表、睡眠/唤醒。

### 新增 `drivers/gpu/drm/panel/panel-truly-ch13613.c`（330 行）

同机另一批次面板。两套面板通过 DT 中的 `compatible` 区分，固件里是哪个就加载哪个。

---

## 1.2 相机链路（CAMSS / CCI / 传感器）

AC5P 用 **OV50H40**（50MP OmniVision，C-PHY）单摄。上游主线从未支持这代组合，
因此改动量最大。

### 新增 `drivers/media/i2c/ov50h40.c`（709 行）

OV50H40 图像传感器驱动：I2C 寄存器读写、V4L2 子设备、电源序列、
上电/下电、曝光/增益控制、格式枚举（含 50MP 全分辨率与 binning 模式）。

### 新增 `drivers/media/i2c/ov50h40_regs.h`（1,742 行）

传感器初始化寄存器表。

### `drivers/media/platform/qcom/camss/camss-csiphy-3ph-1-0.c` (+159)

**本树最大的单点新增**：SM8550 CSIPHY v2.2.0 的 **3PH C-PHY**（3-trio）寄存器表。

```c
/* SM8550 CSIPHY v2.2.0 3PH C-PHY (3-trio, 3.5Gsps / 7.98Gbps) */
static const struct csiphy_lane_regs lane_regs_sm8550_cphy[] = {
	{0x02f4, 0x00, 0, CSIPHY_DEFAULT_PARAMS},
	...
};
```

三组 trio（`0x02xx` / `0x06xx` / `0x0axx`），每组 30+ 寄存器。
C-PHY 与 D-PHY 的 lane 配置模型完全不同，必须单独一套表。

### `drivers/media/platform/qcom/camss/camss-vfe-gen3.c` (+97 / −1)

补上 VFE 顶层的 IRQ 寄存器定义与使能/禁止逻辑：

```c
/* Top level IRQ registers (same layout as VFE 680) */
#define VFE_TOP_IRQn_STATUS(vfe, n)	((vfe_is_lite(vfe) ? 0x1c : 0x44) + (n) * 4)
#define VFE_TOP_IRQn_MASK(vfe, n)	((vfe_is_lite(vfe) ? 0x24 : 0x34) + (n) * 4)
#define VFE_TOP_IRQn_CLEAR(vfe, n)	((vfe_is_lite(vfe) ? 0x2c : 0x3c) + (n) * 4)
#define VFE_TOP_IRQ_CMD(vfe)		(vfe_is_lite(vfe) ? 0x38 : 0x30)
#define VFE_TOP_IRQ_CMD_GLOBAL_CLEAR	BIT(0)
#define VFE_TOP_IRQ0_RESET_ACK		BIT(31)

/* Bus level IRQ registers, relative to BUS_REG_BASE */
#define VFE_BUS_IRQn_MASK(vfe, n)	(BUS_REG_BASE + 0x18 + (n) * 4)
#define VFE_BUS_IRQn_CLEAR(vfe, n)	(BUS_REG_BASE + 0x20 + (n) * 4)
#define VFE_BUS_IRQn_STATUS(vfe, n)	(BUS_REG_BASE + 0x28 + (n) * 4)
#define VFE_BUS_IRQ_GLOBAL_CLEAR(vfe)	(BUS_REG_BASE + 0x30)
```

新增 `vfe_disable_irq()` / `vfe_enable_irq()` / `vfe_rdi_wm_base()`。
没有这些，VFE 中断不响应，取流立刻超时。

### 其余 camss 文件（小改动）

| 文件 | 增/删 | 内容 |
|---|---|---|
| `camss-video.c` | +19 / −3 | 视频节点 format / buffer 处理适配 C-PHY |
| `camss-csid-gen3.c` | +11 / −4 | CSID v2 的 lane / VC 映射 |
| `camss-csid.c` | +5 / −4 | CSID 通用路径 |
| `camss-csid.h` | +1 | 新字段声明 |
| `camss-csiphy.c` | +2 / −2 | C-PHY 模式判别 |
| `camss-csiphy.h` | +1 | 新字段声明 |
| `camss-ispif.c` | +2 / −2 | ISPIF 时钟 / 输入选择 |
| `camss-vfe.c` | +2 / −2 | VFE 通用路径 |
| `camss.c` | +3 / −1 | `sm8550_resources` 资源描述修正 |

### `drivers/i2c/busses/i2c-qcom-cci.c` (+2 / −2)

CCI（相机控制接口）总线适配 AC5P 的 I2C hub 拓扑。

### `drivers/media/i2c/Kconfig` (+10) / `Makefile` (+1)

```kconfig
config VIDEO_OV50H40
	tristate "OmniVision OV50H40 sensor support"
	...
	  OmniVision OV50H40 50MP C-PHY CMOS sensor driver for DJI Action 5 Pro.
```

---

## 1.3 无线（brcmfmac）

### `drivers/net/wireless/broadcom/brcm80211/include/brcm_hw_ids.h` (+1)

新增 AC5P 所用模组的 PCIe device ID 宏 `BRCM_PCIE_43752_4362_DEVICE_ID`。

### `drivers/net/wireless/broadcom/brcm80211/brcmfmac/pcie.c` (+1)

```diff
 	BRCMF_PCIE_DEVICE(BRCM_PCIE_43752_DEVICE_ID, WCC_SEED),
+	BRCMF_PCIE_DEVICE(BRCM_PCIE_43752_4362_DEVICE_ID, WCC_SEED),
```

不注册这个 ID，固件里 `14e4:xxxx` 就匹配不上，`brcmfmac` 根本不 probe。

### `.../brcmfmac/fweh.h` (+4) / `msgbuf.c` (+20)

早期逆向事件链时加的无条件 `pr_err` 调试打印，现全部包进
`IS_ENABLED(CONFIG_BRCMDBG)`：

```c
if (IS_ENABLED(CONFIG_BRCMDBG))
	pr_err("brcmfmac INSTR ...");
```

fweh.h 1 处，msgbuf.c 3 处。默认 `CONFIG_BRCMDBG=n`，运行时零输出。

---

## 1.4 ASHMEM（Android 共享内存）

Android 12 的 GSI 需要 `/dev/ashmem`。上游主线在 5.x 后就删除了 ashmem。

### 新增 `drivers/staging/android/` 整个目录

| 文件 | 行数 | 说明 |
|---|---|---|
| `ashmem.c` | 930 | 完整 ashmem 驱动（ioctl / mmap / 引用计数 / 回收） |
| `ashmem.h` | 27 | 内部头 |
| `uapi/ashmem.h` | 48 | UAPI ioctl 定义（`ASHMEM_SET_NAME` 等） |
| `trace/ashmem.h` | 29 | tracepoint |
| `Kconfig` | — | `CONFIG_ASHMEM` |
| `Makefile` | — | — |

### `drivers/staging/Kconfig` (+3) / `Makefile` (+1)

```diff
+source "drivers/staging/android/Kconfig"
+obj-y += android/
```

### `include/linux/shmem_fs.h` (+2)

导出 `shmem_file_vm_ops()`：

```c
/* vm_ops selection for a shmem backing file (used by drivers/staging/android/ashmem.c) */
extern const struct vm_operations_struct *shmem_file_vm_ops(struct file *file);
```

### `mm/shmem.c` (+18 / −8)

把内联的 vm_ops 选择逻辑抽成可复用函数：

```c
const struct vm_operations_struct *shmem_file_vm_ops(struct file *file)
{
	struct inode *inode = file_inode(file);

	return inode->i_nlink ? &shmem_vm_ops : &shmem_anon_vm_ops;
}

static int shmem_mmap_prepare(struct vm_area_desc *desc)
{
	file_accessed(desc->file);
	desc->vm_ops = shmem_file_vm_ops(desc->file);
	return 0;
}
```

`shmem_file_setup()` 创建的 inode 是 unlinked（`i_nlink == 0`），必须用
`shmem_anon_vm_ops`；tmpfs 里仍挂着的文件用 `shmem_vm_ops`。
ashmem 需要这个判断，所以必须导出。

> 之所以要自己实现 ashmem，是因为 GSI 里 `libc` / `libbinder` 的
> `/dev/ashmem` 调用没有可替代品；不用 `memfd` 是因为 GSI 的 SELinux
> 策略只允许访问 `ashmem_device`。

---

## 1.5 显示相关早期启动

### `drivers/dma-buf/dma-heap.c` (+14)

```c
if (mode && !strncmp(dev_name(dev), "system", 6))
	*mode = 0666;
```

**为什么必须在驱动里做，不能靠 `ueventd.rc`：**

1. `dma_heap_init()` 是 `subsys_initcall`，比 Android `init` 启动 `ueventd` 早得多。
2. `/dev/dma_heap/*` 的 uevent 在 `ueventd` 起来前就发完了，无人接收。
3. `/system/etc/ueventd.rc` 的 `/dev/dma_heap/system 0444 system system` 规则永远不生效。
4. 节点停留在内核 class 默认的 `crw-------`。
5. `mediacodec` / `media.swcodec` 以非 root `O_RDWR` 打开失败 → C2 软编全挂
   （`screenrecord`、`scrcpy`、MediaCodec surface encode 全部失败）。
6. `/dev` 是 devtmpfs，节点创建早于 `ueventd`，靠 `ueventd.rc` 补救无效。

`reserved` 与各 `*cma_region` 堆保持 `0600`（仅 root），这是有意的。

---

## 1.6 构建入口（必需）

### `drivers/Kconfig` (+2)

```diff
 endmenu
+
+source "drivers/kernelsu/Kconfig"
```

### `drivers/Makefile` (+2)

```diff
 obj-$(CONFIG_S390)		+= s390/
+
+obj-$(CONFIG_KSU) += kernelsu/
```

### `arch/arm64/boot/dts/qcom/Makefile` (+6)

```make
dtb-$(CONFIG_ARCH_QCOM) += sm8550-dji-osmo-action5-pro-wifi.dtb
dtb-$(CONFIG_ARCH_QCOM) += sm8550-dji-osmo-action5-pro-touch.dtb
dtb-$(CONFIG_ARCH_QCOM) += sm8550-dji-osmo-action5-pro-drm.dtb
dtb-$(CONFIG_ARCH_QCOM) += sm8550-dji-osmo-action5-pro-npu.dtb
dtb-$(CONFIG_ARCH_QCOM) += sm8550-dji-osmo-action5-pro-full.dtb
```

### `.gitignore` (+22)

新增 AC5P 本地备份文件规则（`*.orig*` / `*.pre-*` / `*.bak*` / `*.rej`），
并放行 `ac5p/patches/`（上游 `.gitignore:135` 有一条 `patches` 会整目录吞掉）。

---

# 二、新增设备树（5 个）

全部位于 `arch/arm64/boot/dts/qcom/`，`model = "DJI Osmo Action 5 Pro (QCS8550)"`，
`compatible = "dji,osmo-action5-pro", "qcom,qcs8550", "qcom,sm8550"`。

| 文件 | 行数 | 用途 |
|---|---|---|
| `sm8550-dji-osmo-action5-pro-full.dts` | 991 | **主 DT**，全部外设 |
| `sm8550-dji-osmo-action5-pro-drm.dts` | 556 | 只含显示链路（调试面板/DSI 用） |
| `sm8550-dji-osmo-action5-pro-npu.dts` | 898 | 只含 NPU / EVA |
| `sm8550-dji-osmo-action5-pro-touch.dts` | 489 | 只含触摸 |
| `sm8550-dji-osmo-action5-pro-wifi.dts` | 433 | 只含 WiFi |

## 主 DT 中的外设清单

| 类别 | compatible | 驱动状态 |
|---|---|---|
| 主面板 | `visionox,rm690c0-ac5p` | ✅ 本树新增 |
| 备面板 | `truly,ch13613-ac5p` | ✅ 本树新增 |
| 触摸 | `focaltech,ft5426` | ✅ 上游 `edt-ft5x06.c` |
| 触摸（备） | `cypress,tt21000` | ✅ 上游 `cyttsp5.c` |
| 相机 | `ovti,ov50h40` | ✅ 本树新增 |
| 气压计 | `st,lps28dfw`, `st,lps22df` | ✅ 上游 `st_pressure`（走 `lps22df` 兼容项） |
| 光感 | `ams,as7341` | ⚠️ 上游无驱动 |
| RTC | `nxp,pcf85063a` | ✅ 上游 `rtc-pcf85063.c` |
| 智能功放 | `awinic,aw8896` | ⚠️ **树外模块**（不在本仓库） |
| NPU / EVA | `qcom,ac5p-eva` | ⚠️ **树外模块**（不在本仓库） |
| 音频卡 | `qcom,sm8550-sndcard` | ✅ 上游 `sc8280xp.c` |

⚠️ 说明：`aw8896` 与 `ac5p-eva` 的源码是**树外模块**，在独立目录编译成 `.ko`，
未包含在本仓库中。本仓库只含 DT 引用。`as7341` 需自行补驱动或改用 `lps22df`。

## 其他 DT 细节

```dts
aliases {
	serial0 = &uart7;
	mmc0 = &sdhc_2;          /* SD 卡 */
};

chosen {
	stdout-path = "serial0:921600n8";
};
```

SD 卡节点有意保守配置（bringup 策略）：

```dts
&sdhc_2 {
	bus-width = <4>;
	no-sdio;
	no-mmc;
	/* Bringup policy: avoid unvalidated UHS voltage switching and tuning. */
	no-1-8-v;
	max-frequency = <25000000>;
};
```

音频：3 个 dai-link（2 路 capture + 1 路 playback），`model = "QCS8550-AC5P"`。

`/delete-node/ &reserved_memory;` —— 用原厂相机的固定内存映射替换通用 SM8550 保留区。
这一步不做，相机 DMA 会踩到 bootloader 占用的区域。

---

# 三、KernelSU（内联，不属"改动"）

`drivers/kernelsu/` 是 [tiann/KernelSU](https://github.com/tiann/KernelSU) 的
`kernel/` 子目录，已**实体化**为普通目录（原为指向 `/root/KernelSU/kernel` 的符号链接）。

| 项 | 值 |
|---|---|
| commit | `fcd6978bf4aedf883bd36b5fce85eb3262073821` |
| `git describe` | `v3.3.1-81-gfcd6978b` |
| `KSU_VERSION` | 32761 |
| 文件数 | 163 |
| 集成 | `CONFIG_KSU=y`（内建，非 `.ko`） |

其中 `drivers/kernelsu/include/uapi` 原本是指向 `../../uapi` 的相对符号链接，
也已实体化，否则仓库里会是一个坏链接。

---

# 四、校验方式

```bash
# 1) 每个补丁在干净上游树上应干净应用
cd linux-7.3.6
for p in /path/to/ac5p/patches/*.patch; do
    patch -p1 --dry-run < "$p" || echo "FAILED: $p"
done

# 2) 应用后与工作树比对（应无差异）
for p in /path/to/ac5p/patches/*.patch; do patch -p1 < "$p"; done
diff -rq . /path/to/this/repo --exclude=.git
```

# 五、已知问题

| 问题 | 说明 |
|---|---|
| `aw8896` / `ac5p-eva` 源码不在本仓库 | 树外模块，DT 已引用，需另取源码编译 |
| `as7341` 无主线驱动 | 光感不可用，除非自行移植 |
| `*.orig-*` / `*.pre-*` 备份已从仓库排除 | 相应补丁已全部生成在 `patches/` |
| `config-7.3.6-ac5p` 的 `CONFIG_INITRAMFS_SOURCE` 指向临时路径 | 编译前需自行修改或清空 |
