# Firehat / Equip-1 VT6315N 软件与初始化对照

2026-11-16。独立只读核对公开原仓库、成功案例原始 issue、当前板端已保存身份快照；没有访问串口，没有执行仓库脚本，没有修改后端、驱动或内核，没有第二台 host 实验。

## 结论

没有找到必须补入本机的 Firehat 专有 VT6315N ISO 初始化、EEPROM 烧录、GUID 设置或 PHY 寄存器脚本。**更强的源码证据是：Equip-1 当前指定的 Armbian 内核分支中，整个 `drivers/firewire/ohci.c` 和 `core-iso.c`，与本轮保存的公开 Linux v6.1.141 基线逐字节相同。** Pi 5 指定内核的五个 PPB 接收核心函数也逐字节相同。

这支持“公开成功方案没有显示出一个本机遗漏的专用 ISO 修补”，不支持“VT6315N 已证明兼容 H25”。成功对象是 DV/HDV/AV-C；没有 Phase One H25、原生 RAW、相同 IR 包长/通道/采集状态的对照。历史 ROCK 2F 预制镜像被作者称为 custom FireWire kernel，却没有源码 revision/二进制 hash，故不能声称所有历史成功镜像都已排除未公开修改。

## 版本固定与核对范围

本次下载均固定提交；原文件、原 URL、完整 SHA256 位于 `evidence/firehat-comparison-20261116/download-manifest.json`，仓库树 API 均返回 `truncated=false`。没有用当前可变 main 链接代替版本身份。

| 对象 | 固定身份 | 用途 |
|---|---|---|
| [Firehat 当前仓库](https://github.com/computerequipmentgroup/firehat/tree/4f0f238f936848bad1964da3a535974adc99b65a) | `4f0f238f936848bad1964da3a535974adc99b65a`，2026-09-24 | 原理图、当前 src；38 个树条目 |
| [Equip-1 当前仓库](https://github.com/computerequipmentgroup/equip-1/tree/a378cd224605d7549509b237669b7fd4fd7218f1) | `a378cd224605d7549509b237669b7fd4fd7218f1`，2026-09-26 | Buildroot、overlay、init、DV 程序；209 个树条目 |
| [成功当天之前的历史源码](https://github.com/computerequipmentgroup/firehat/tree/13e6a27cc26fb6c6109950f6e1ae0dee6290238c) | `13e6a27cc26fb6c6109950f6e1ae0dee6290238c`，2026-03-02 | `os/os.py` 与旧 README，避免仓库重组造成时序误读 |
| Equip-1 选择的 [Armbian 分支](https://github.com/armbian/linux-rockchip/tree/82c6b3ef1c935064d4aa87f698412fdc37a4435f) | `rk-6.1-rkr6.1` 本次解析为 `82c6b3ef1c935064d4aa87f698412fdc37a4435f` | 实际内核源码对照，不是仅比较 defconfig |
| Equip-1 Pi 5 [固定内核](https://github.com/raspberrypi/linux/tree/576cc10e1ed50a9eacffc7a05c796051d7343ea4) | `576cc10e1ed50a9eacffc7a05c796051d7343ea4` | Pi 分支 OHCI 与 DMA overlay 核对 |

在当前 Firehat 仓库历史中可找到三月的旧 `os/` 布局；当前 Equip-1 仓库的相同截止时间提交查询为空。因此不能把现在两个仓库的目录结构，直接当成三月 issue 当时的文件布局。

## issue 实际证明了什么

原 issue 与 comments 的原始 JSON 使用用户已保存文件；重新计算 hash 与原 download manifest 一致。

| 原始记录 | 可确认的事实 | 边界 |
|---|---|---|
| [2026-03-03 DV 捕获日志](https://github.com/geerlingguy/raspberry-pi-pcie-devices/issues/805#issuecomment-3993333728) | VT6315 已枚举；dvgrab 输出 34.22 MiB、299 frames；PCI 使用 INTx IRQ39、MSI disabled、ASPM disabled | 这是实际捕获，不只是枚举；但同时有 channels-available 警告，未给内核 hash 或完整源 revision |
| [issue 设置说明](https://github.com/geerlingguy/raspberry-pi-pcie-devices/issues/805) | Pi 开启 FireWire/OHCI、external PCIe、`pcie-32bit-dma`，并关闭 ASPM | 平台配置，不是 VT6315 专用 ISO 算法修改 |
| [2026-04-06 后续日志](https://github.com/geerlingguy/raspberry-pi-pcie-devices/issues/805#issuecomment-4193873097) | 自动 quirks `0x11`；本地 GUID 全零；SBP2 登录成功 | 不能倒推三月 DV 当时 GUID，也不能证明 H25 不依赖 host identity |
| [硬件参与者后续说明](https://github.com/geerlingguy/raspberry-pi-pcie-devices/issues/805#issuecomment-4239521911) | 原型存在 A/B 线对修正及 XCPS/总线供电接法问题 | 属于该原型硬件记录，没有给出应照抄的 PHY 寄存器初始化序列 |

另一条评论里的 `firewire_load="YES"` 来自 FreeBSD 指南，并非 Linux OHCI 初始化证据；不应加入本机 Linux 配置。`dvgrab -guid ...` 是选择远端摄像机，不是编程本地控制器 GUID。

## 软件、overlay、EEPROM/GUID 与 PHY

**应用层。** [三月 `os.py`](https://github.com/computerequipmentgroup/firehat/blob/13e6a27cc26fb6c6109950f6e1ae0dee6290238c/os/os.py) 的采集入口只是启动 dvgrab、设置 buffers 和文件名；其 modprobe 用于 USB mass-storage，不用于 FireWire PHY。当前 [DvSource](https://github.com/computerequipmentgroup/equip-1/blob/a378cd224605d7549509b237669b7fd4fd7218f1/src/equip1d/dvsource.py) 也把 DV/HDV 接收交给 dvgrab，自己管理管道、预览与录制。没有发现应用层访问 VT6315 PCI 配置空间、EEPROM、OHCI MMIO 或 PHY 的命令。

**ROCK 2F 供电。** [pcie-enable.dts](https://github.com/computerequipmentgroup/equip-1/blob/a378cd224605d7549509b237669b7fd4fd7218f1/src/buildroot/dts/pcie-enable.dts) 建立 GPIO1_A4 控制的常开 3.3V fixed regulator；post-build 把它合入 DTB。作者注释说明缺少它会让 PCIe 不建立链路。这是 RK3528/Firehat 的供电使能，不能移植到 RK3566 当作通用修复。当前本机已枚举 VT6315、远端相机且收到 ASYNC/ISO 数据，现有证据不指向“完全缺少此供电 enable”。

**Pi 5。** 当前 configs 选择 Raspberry Pi 6.6 固定提交、开启 FIREWIRE/OHCI/SBP2；boot config 另强制 PCIe Gen1以诊断 link-down。当前 boot config 未列三月 issue 中的 `pcie-32bit-dma` 与 `pcie_aspm=off`，所以这些不是能混成一个“已验证统一镜像”的配置清单。[原 DMA overlay](https://github.com/raspberrypi/linux/blob/576cc10e1ed50a9eacffc7a05c796051d7343ea4/arch/arm/boot/dts/overlays/pcie-32bit-dma-overlay.dts) 修改 host `dma-ranges` 并阻止固件按 revision 改写；这与 endpoint 的 DMA mask 不是同一层。

**EEPROM/GUID。** 当前 [Firehat 原理图](https://github.com/computerequipmentgroup/firehat/blob/4f0f238f936848bad1964da3a535974adc99b65a/hw/pcb/firehat.kicad_sch) 的结构化器件列表未出现独立 EEPROM；控制器 SDA/SCL 的连接位置标为 no-connect。原始 KiCad 文件与导出的 `schematic-components.json` 已保存；不据此猜测未测量的 EE_EN 电平或芯片内部默认值。公开软件树中也未找到 EEPROM 镜像/烧录工具、本地 GUID patch 或 PHY 读写脚本。旧 README 指向的 Google Drive custom image 没有提供足够的内核构建身份，未下载或执行该系统镜像。

## 与本机 c928 / 6.1.141 的直接比较

| 项目 | Firehat / Equip-1 证据 | 本机已保存证据与含义 |
|---|---|---|
| OHCI 修补 | 当前 Armbian 选定分支整个 `ohci.c` 等于 stable v6.1.141 | c928 模块是本轮给定的 GUID-only 构建；实际 modinfo 的额外参数说明零硬件 GUID 时才应用 fallback。此报告没有重新反汇编或重新认证全部模块差异 |
| quirks | Armbian、Pi、stable 对 VT6315 rev00 都含 cycle-timer+NO_MSI；日志 `0x11` 与该组合一致 | 本机 sysfs `quirks=0` 是“不强制覆盖”的参数，不是 effective flags=0；不能据此认为漏用了 `0x11`。非零 quirks 参数会覆盖自动表，不建议为模仿日志盲目强制 |
| DMA | Pi issue 的 overlay 针对 Broadcom host DMA 窗口 | 本机 streaming/coherent mask 都实测 32，2GiB RAM，PCIe 节点无 dma-ranges/IOMMU-map；仍不能由 mask 单独证明地址翻译、cache 或每次 DMA 正确 |
| GUID | 没有公开要求先编程本地 GUID；后续日志本地零 GUID 可运行基本 FireWire/SBP2 | 本机 fallback `0x96ca152ae9cb276e`，远端 H25 `0x00e05800008405ae`；没有证据证明应删掉、改成 Firehat 的零 GUID，或可由它单独解释图像全零 |
| PHY/总线参数 | 仅看到常规驱动/总线管理日志，未找到额外 PHY 初始化程序 | 没有可依据此案例补入本机的特定寄存器序列；不能把 root/gap_count 日志当作 VT6315 私有补丁 |

本机身份原件：`evidence/module-identity-fresh-local/module-identity-fresh/inventory.json` 的 OHCI SHA256 为 `c928400980a0eebe2f2cd369a15eeb28ad2311a5c28eebc606bdcf5f7b29be1a`；`evidence/kernel-identity-fresh.log` 记录 PCI `1106:3403 rev00`、两个 32-bit mask、`quirks=0` 与 power/control=on。这里的 sysfs/原日志用于状态对照，不用同版本字符串冒充同源码证明。

## ISO 源码比较与可复核 hash

| 下载文件 | SHA256 | 结果 |
|---|---|---|
| [Armbian OHCI](https://github.com/armbian/linux-rockchip/blob/82c6b3ef1c935064d4aa87f698412fdc37a4435f/drivers/firewire/ohci.c) | `db8431a13f80153dd61ae89da65741795c397007b9d5d059adcb072bc2c16d40` | 整文件等于本轮 stable v6.1.141 OHCI |
| [Armbian core-iso](https://github.com/armbian/linux-rockchip/blob/82c6b3ef1c935064d4aa87f698412fdc37a4435f/drivers/firewire/core-iso.c) | `2d7d02539b29bfd2825bb418122dcdc10a5ca348839672c6eacb869c615222ce` | 整文件等于本轮 stable v6.1.141 core-iso |
| [Pi 5 OHCI](https://github.com/raspberrypi/linux/blob/576cc10e1ed50a9eacffc7a05c796051d7343ea4/drivers/firewire/ohci.c) | `cf81269491913700fd707cd0d41a4f8eb47fe5dde15cb9de98f16914171597be` | 整文件有版本差异，下面五个核心函数等于基线 |
| [历史 os.py](https://github.com/computerequipmentgroup/firehat/blob/13e6a27cc26fb6c6109950f6e1ae0dee6290238c/os/os.py) | `a54576d2669aa7790c6e4958d15b85855441228d94e06c5ef98db2d724be1f17` | 普通 dvgrab 前端，非 OHCI/PHY 初始化器 |

逐函数比对涵盖 `copy_iso_headers`、`handle_ir_packet_per_buffer`、`queue_iso_packet_per_buffer`、`ohci_queue_iso`、`ohci_start_iso`；两个外部内核版本的这五个函数都与 stable 基线完全相同，包含 header/payload 分拆、streaming DMA 同步、IR 模式选择和启动。完整函数 hash/行号保存为 `iso-function-comparison.json`。

Pi 整文件仍有 managed coherent allocation/free、异步 timestamp、bus-reset handling 等版本差异，原始 diff 保存在 `pi-vs-stable-ohci.diff`。不能把“五个函数相同”扩大成“两个内核所有 DMA 生命周期行为都相同”，也没有证据把这些一般版本差异认定为 VT6315/H25 必需修补。

## 对共同故障隔离的约束

此成功案例削弱“ARM Linux 或 VT6315N 天生不能收任何非零 ISO payload”的泛化判断，但不能排除本板 PCIe/PHY/供电、具体 kernel build、PPB/mmap 或 H25 相机状态中的共同故障。它没有提供一个可以直接移植并已证明治愈 H25 全零的初始化步骤。

在没有第二独立 host/接收器的条件下，本次源码比较无法独立证明 H25 线缆上的完整像素值，也不能用另一种设备的 DV 成功判定 H25 兼容。没有据此执行强制 quirks、EEPROM 编程、PHY 寄存器写、DMA overlay 或驱动替换。
