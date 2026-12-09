# Phase One Enhanced 火线收图

主后端 `phaseone` 的 `capture` 和 `listen` 读取后背配置 ROM 和 `CSCSR+0x48`。已识别的 Phase One CSR 设备在 bit 8 置位时使用 Enhanced 静态图像流程，同时要求 `CSCSR+0x44` bit 23。组 4 优先取 ROM 项，只有设备声明兼容能力时才使用 `TSCSR+0x100`。Legacy LightPhase/H25 继续使用各自已经实测的收图路径。独立 `phaseone-raw` 仍保留通用 Legacy 单帧实验路径。

## 收图顺序

1. 对报告 HostPresent 能力的后背写入 `2`，完成存储握手和组 4 初始化。按需查询传感器上下文。普通拍摄通过组 4 启用快门。
2. 根据后背和实际总线路径的能力协商等时包长和速度，先启动主机接收，再设置 TS 包长和通道，发送 Enhanced 开始命令 `group4+0x04=0x10`。
3. 读取 `group4+0x08` 的完成状态及 `group4+0x18` 的末包编号。按私有包头的序号校验完整性。后背声明重传且队列仍有预留空间时，用命令 `0x84` 请求缺包，并检查每次应答。
4. 等待 IIB 就绪，通过 DLA `0x2820` 下载逐张信息。异步区域为 `0xfffc` 字节，每块保留实际请求长度。成功后停主机 DMA，发送 `group4+0x04=0x20`，再释放通道。取消或出错时尽力清理。总线重置后禁止继续向旧节点写寄存器。
5. 保存 `iso-full.bin`、`packets.jsonl`、去头负载 `enhanced-image.bin` 和存在的 `image-info.bin` / `image-info.json`。输出 `enhanced-frame.json` 表明像素、容器和传输各自的结果。可解释的 16 位格式可输出 `sensor-u16le.bin`。IIB 格式值为 0、3、5 或 6，且通过几何及相应行表核对时，还会生成 `capture.IIQ`。本地以一张原厂模式 3 的 P25 文件重建包络，LibRaw 解出的 22,687,392 个传感器样本与原文件逐点一致。模式 6 目前有 P+ 固件和离线测试证据。

REA/Ghidra 12.1.4 重查 Capture One 9.0.1 `P1CaptureCoreNet32.dll`（SHA-256 `40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99`）。`0x10225010` 核对主机 RX 建立和 TS 设置，证据 `ev_fd7de8736b1ba2cd71d4464613c1a6bc0fbe792c2e685745e089b890de51104f`。`0x102482e0` 核对 IIB 就绪和下载命令，证据 `ev_0416a6a519fb59c81c399a8234ef1d75857c4b5cbdb8d233e21192e4a939fe74`。正常终止顺序见 `0x102486a0` 和 `0x10266690`。本地实现使用 Linux cdev 的有限接收队列和 flush 机制。

## 运行和验证状态

```sh
phaseone probe --device /dev/fw1
phaseone capture --device /dev/fw1 --output captures/enhanced-001 --timeout 60
phaseone listen --device /dev/fw1 --output captures/enhanced-session --frame-timeout 30
```

实际设备路径从探测结果确认。Enhanced 命令未指定 `--iso` 时沿用后背上的 ISO 设置。CLI 输出为文件和事件。Qt 使用探测结果的实时能力位区分 Enhanced 与已验证的 Legacy 路径；启动监听前，后端重新检查所选 GUID 和协议，不从一个协议降级试写另一个协议。Enhanced 不自动写入默认 ISO。

## Qt 接入候选

Enhanced 复用原有的单次预位、连续重启监听、接收／显影／保存进度和正式照片发布流程。有效 IIQ 由独立的 LibRaw 显影进程处理，不冒充 H25 的 Capture One 专用颜色管线。普通模式保存全分辨率 JPEG 和带预览的 IIQ；仅 RAW 模式发布含内嵌预览的 IIQ。显影阶段保留原始传输和未处理的 IIQ，只有发布成功才清理相应接收缓存。JPEG 和发布后的 IIQ 以首次有效收图时间作为拍摄时间近似，不声称读取了物理快门触发时间。

发布包必须同时包含匹配版本的 Rust CLI、Qt Viewer 和支持 `--capture` 的 `phaseone-full-preview`（LibRaw）。单参数全尺寸预览 CLI 保持兼容。Enhanced 帧的格式、包络、显影或保存失败时明确报错，不将仅成功传输标记为照片已保存。离线模拟只能验证软件接入；真正的 FireWire 传输、设备固件兼容性与长期连续拍摄，仍需使用实际型号验收。

P21/P30/P45 和后期 P+ 的原厂固件已经确认会报告 Enhanced。模拟后背可以验证两套开始和结束命令、帧组装、重传和 IIB 交换的边界，无法验证某台后背的固件、控制器和传感器在真实链路上的表现。早期 H/LightPhase、P20/P25 的不同固件及具备 FireWire 的 IQ 型号，仍需按实际 ROM、能力字和格式上机逐型号验收。超出实现范围的采样或 IIQ 格式会记录原因，后端不会把传输数据当作同一型号的 Bayer 像素。Leaf SBP2 属于另一条协议。
