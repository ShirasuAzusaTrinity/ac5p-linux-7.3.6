# AC5P 内核树

## 这是什么

DJI Osmo Action 5 Pro 的内核。芯片是 QCS8550，原厂跑 5.15，这棵树把它换成上游主线 `linux-7.3.6`，上面跑 Android 12 GSI。

不是那种「打几个补丁编译一下」的程度。上游根本不认识这块板子，该补的都得自己补。

## 为什么会有这棵树

主线内核对 QCS8550 的支持差不多到「能点亮」为止，剩下全是空白。两块 AMOLED 面板、主摄、音频功放、光感、气压计、无线网卡，一样一样加进来。

还有一半改动跟硬件无关：厂商的 Android 用户态（`libadsprpc.so`、`sscrpcd`、相机 HAL、各种刷机工具箱）是按 5.15 BSP 的假设写的，换了内核就得顺着它来，不然连服务都起不来。

## 大致改了什么

**显示** —— 两块面板的 DRM 驱动（Truly CH13613、Visionox RM690C0），加上 DSI、DPU 颜色链路上的一些调整。

**相机** —— OV50H40 传感器驱动，含 C-PHY 配置。机器上就这一颗主摄。

**音频** —— AW8896 智能功放接进 ASoC。

**传感器** —— ICM42600 IMU、气压计、AS7341 光感。IMU 那个改动有点意思：板上读回来的 WHOAMI 和 DT 写的对不上，原驱动会直接 probe 失败，改成在已知型号家族里认下实际探测到的型号，打条日志继续走。

**无线** —— brcmfmac 加一个新的 PCIe ID。

**让厂商用户态能跑的兼容层** —— ashmem 加回来（Android 12 还离不开它）；`fastrpc` 额外注册一批 legacy 设备节点名（`adsprpc-smd` 那一套），并订阅 sensors PD 的上下线；`/proc/cpuinfo` 补上 `Hardware:` / `Model:` 行。最后这条听着无聊，但缺了它 UotanToolbox 之类的工具会把机器认成「未知设备」。

## `ac5p/` 里装了什么

跟内核改动绑在一起的东西都放这儿：

- `config-7.3.6-ac5p` — 完整 defconfig
- `patches/` — 早期整理的补丁集
- `audit/` — 和上游的差异清单
- `android/` — 三个 Android HAL 的源码和部署脚本：音频路由、背光、温控。它们不在内核里，是塞进 `/vendor` 跑的，但和内核改动咬得很紧

## 还没弄好的

相机 HAL 还在崩，`camera.provider@2.7-service-google` 抛 `St12out_of_range`，得从另一条路解决。冷启动没实测过。背光只做了主屏，副屏没碰。
