# 原厂重新取证与独立 Rust RAW 后端

2026-11-15 用户要求重新开始。此目录没有依赖原采集实现；原项目保留，但旧结论、旧反编译和旧成功帧不作为本轮协议依据。串口文件传输、编译器和 REA 会话工具仅作为基础设施复用。

`docs/CAPTURE_CONTROL.md`、`docs/DRIVER_CONTRACT.md` 及对应原始 REA Evidence 是本轮协议来源；`evidence/original-artifacts.json` 绑定原厂文件的 SHA256。目标机当次 UAPI 头文件独立下载在 `evidence/board-headers/`。

`backend/` 是新建 Cargo 工程，采集链为纯 Rust → Linux libc 系统调用 → firewire-cdev；没有 C 采集桥或旧程序子进程。`uapi-oracle.c` 只核对本机头文件 ABI，不参与采集。

第一版只验证 Legacy、两字节传感器样本、ISO50 的一次外部快门曝光。每帧重新应用本轮读出的机内CameraMode（原厂getter的ffffffff转换为0）；不把固定0冒称为原厂永远默认值。型号从 ROM 读出，能力和几何从实时 CSR 读出。先只读 `probe`、后不使能相机的 `empty` 队列验收，再允许 `capture`。Enhanced、需 sensor-mode query、存储模式切换或硬件白平衡初始化的能力分支明确尚未实现。本阶段不显影，不应用校准，不写 IIQ，不自动连续预位。

```sh
phaseone-raw probe --device /dev/fw1 --guid 00e05800008405ae --out probe-01
phaseone-raw empty --device /dev/fw1 --guid 00e05800008405ae --out empty-01
phaseone-raw capture --device /dev/fw1 --guid 00e05800008405ae --out capture-01 --wait-seconds 1800
```

输出路径必须是新目录。`iso-payload.bin` 保存原始等时包 payload，`packets.jsonl` 保存每包 ISO 头、时间戳、槽位和长度，`sensor.u16be.raw` 只移除已核实的厂商包头并裁掉最终填充，保留线上大端字节序。无效包也先落盘，部分文件是否完整由 `result.json` 判断，不能凭文件扩展名判定成功。

正常收尾遵循新恢复的 TS08=0、100ms等待、TS包长0/通道ff、主机停止与资源释放。DMA 确认停止后另存全映射快照和描述符完成信息；不能确认停止时不把快照声称为稳定数据。总线代际变化后不会重放控制写入或自动恢复采集。

Linux 接收策略中的工程选择单独记录：单张独占预留4915个带宽单位，预留图像包数外256槽，当前每槽请求完成中断以保证有限单帧尾包可见。这些不是声称从 Windows 原厂恢复出的常数。不启用软件快门、重传、自动复位或循环试拍。

验收必须分开看：完整的包/序号/长度、完整的像素字节、曝光计数、零值/A5残留、后续场景内容。传输完整且全零会保留文件并返回非成功状态；非零也仅标记 `nonzero-unvalidated`，不是已验证图像质量。

当前 Enhanced 协议范围见 [Enhanced 独立协议模块](../docs/C1_ENHANCED_PROTOCOL_MODULE_20261118.md)。原工作区的 `TASKS.md` 记录逐次上板试验。

新增可选 `capture --calibration-on-connect yes`：先完成HostConnect窗口准备，再按本轮已验证的原厂2803合同下载机内校准，之后才Prepare/RX/TS8/81。校准只保存到connection-calibration，不进入FrameWriter；下载失败不会arm。默认关闭以保留原基线。独立 `calibration` 模式只读数据、不触发快门、不写校准flash。
