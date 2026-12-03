# H25 Legacy FireWire 接收协议核对

2026-10-30。针对 Capture One 9.0.1 的 `P1CaptureCoreNet32.dll`，SHA256 `40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99`。复用既有静态证据，新增 REA 结果保存在 `evidence/h25-capture-20261030/rea/`。本调查未向后背写入；实机读值由主任务独立采集并提供。本报告不是所有 H25 固件的硬编码假设。

## 本机已确认参数

H25 CC001193，GUID `00e05800008404a9`，ROM 型号 `0x50`。CSCSR=`0xfffff0003000`、ISCSR=`0xfffff0002000`、TSCSR=`0xfffff0001000`。

|字段|实读|接收意义|
|---|---|---|
|CS04/08|4134 / 5488|完整传感器列/行，不能沿用 BB01 尺寸|
|CS38|`0x4000`|唯一非零 byte 位于第2 byte，原厂映射每样本2字节；不是 CFA 代码|
|CS44|`0x1b82b6ff`|bit17 Gain、bit23 有头/stream start/status、bit25 重传、bit28 HostCapture；bit14 direct ISO 未置|
|CS48|1|bit8 Enhanced 未置，走 Legacy；无 bit12 sensor query context|
|CS6c|`0x02001000`|最大 speed enum2/S400，最大 packet payload4096字节|
|CS30|50|基础 ISO50|
|IS12c|1|当前硬件Gain=1，需要 ISO50 时应设0，保留高16位|

完整像素长度 `4134 × 5488 × 2 = 45,374,784` 字节。现有窗口应为 IS108=0、IS10c=4133、IS110=0、IS114=5487；IS104低16=1。原厂 `FUN1024c380` 在会话初始化阶段按真实几何设完整窗口，不应每张重复初始化整个设备。

CS44置位索引：0、1、2、3、4、5、6、7、9、10、12、13、15、17、23、24、25、27、28。不能因为 bit28 可用而对正常机械快门捕获自动设置 HostCapture。

## 厂商包头确切门控

`FUN1024cc70` 从 `FUN1022e850` 返回的 CS44 取 `(caps >> 23) & 1`，经 `FUN10256510` 传给 `FUN10265c30`，后者保存到 streaming object+0x70。H25 本机 bit23=1，因此需要每包4字节厂商头。LightPhase BB01 的无头线路不可直接复用。

`FUN10265f30` 在有头分支把 wire payload 的首四字节解释为：

```text
byte0     = type
byte1..3  = sequence BE24
```

例如 `40 00 00 01` 是第1个图像包；`40 00 2b 51` 是第11089个图像包。序号不是 BE32 右移8，而是 BE32 的低24位。

`FUN1024f6a0` 和 `FUN10267690` 使用图像容量 `packet_bytes - 4`，只将 type=0x40 且 `1 <= seq <= count` 的数据拷入 `(seq-1)*capacity`。满4096字节payload时每包4092字节图像，共11089个图像包：前11088包各4092字节，末包只需2688字节图像。末包有效payload至少2692字节；额外填充不能进入 RAW。

原厂会跳过 non-image 包，并维护序号存在位图以发现缺包，随后按 capability bit25 请求重传。type0x80的具体语义此处未证明，只能称 non-image。没有实现重传时应记录并跳过 non-image，要求最终所有序号完整，缺包时明确失败。不能把非图像包计入11089或以它们填满像素。

IEEE1394总线头、Linux cdev分离的8字节接收元数据和上述4字节私有payload头是三件事。只从实际payload剥除4字节。完整重组后按 BE16 样本转换 LE16；不删除第一像素、不使用 BB010542 的 FEFE 签名。

## 普通外部触发的必要顺序

1. 建立真实尺寸接收缓冲区、FireWire RX context、IRM资源，配置 TS00 packet bytes 与 TS04 `channel | speed<<16`。
2. 普通外部快门写 TS08=1。IS1fc=5是另一路 dark/host capture 操作，不加入普通外部快门路径。
3. `FUN102664e0(0)` 因 Camera+0x122非零而调用 `FUN10224160(0x81,0)`。缓存来自 CS44 bit23；本机必须写 **TS10=`0x81000000`**。
4. `FUN10224200` 随后读 TS14完整32位一次，解释为 signed i32：0成功、负值原厂错误、正值也抛错。没有原厂证据支持把非零忽略或无限轮询当作成功。
5. 等实际快门与全部图像包。原厂 TS18 getter仅接受0、0x10、0x20、0x30、0x40。正常完成等待0x30，每10ms查询，最长约10秒；bit23不存在的设备才直接返回软件兼容0xff，本机不能使用该兼容捷径。
6. `FUN10250480` 先写 TS08=0，**等待100ms**，然后结束主机RX、释放缓冲区/资源并复位TS packet/channel设置。不要以未证明含义的0x82代替停止。
7. 主项目现有拍后5秒等待是实测稳定措施，保留，再重新准备下一张。它不是从原厂函数恢复出的固定延时。

`FUN1024f630(0)` 在启动前后均被调用，但只是读取 `FUN10230630` 的 transfer status 并日志输出。参数是可选输出指针，0表示NULL；无设备写入、无清除TS18或重置计数的操作。相应反汇编为1024f630..1024f656。

CS60曝光计数可保存、检查新旧变化；没有恢复出可强加“必须精确加1”的稳定跨固件规则。物理同步线可能在软件等待期间再次触发，后拍等待不等同于禁用物理快门。

## ISO与RAW显影

H25原厂静态选择50/100/200/400；本机无direct ISO，不能把ISO数值写IS12c。`FUN1024e700` 只将Gain selector设为 `selected_iso > base_iso`，值0或1。`FUN10251660` 保存独立标签：base ISO tag104、selected ISO tag105、hardware gain tag20b、software factor tag20c。

```text
gain = selected_iso > base_iso ? 1 : 0
software_factor = max(1, (selected_iso / base_iso) / (gain ? 2 : 1))
```

|选择|IS12c低16|软件倍率|
|---|---|---|
|50|0|1|
|100|1|1|
|200|1|2|
|400|1|4|

200/400需保存选定ISO与软件倍率并传入显影；不能仅写Gain1后声称ISO400已实现。项目 `qt/renderer.cpp` 已有 `meta["software_gain"]` → C1 pipeline 的独立softwareGain，适合在扣黑/线性规范化后、曲线前乘一次。不要放大并截断原始u16，也不要和曝光补偿重复乘。

两张公开H25 RAW实际经本机LibRaw0.21.5核对，raw4134×5488、active4096×5455、left26/top22、filters0x4b4b4b4b、完整raw原点CFA=**GBRG**，两个裁切偏移均偶数因此active仍GBRG。样本为 `evidence/web-samples-20261028/H25_Outdoor.IIQ` 与 `H25_IT8_Card.TIF`。这为本机wire几何一致的H25提供离线CFA依据，不是对每个后背任意旋转的替代检查。禁止套用 LightPhase BB010542 的扣黑、白平衡或序列号专属校准。

## 新REA证据索引

|原厂函数/结论|Evidence ID|相对文件|
|---|---|---|
|1024cc70 bit23传给stream pool|`ev_92c58f1117d768d9914cf0c552d4cbaeb5a14bd7efdcb5d287ddadc2afa69781`|`legacy-allocate-pool-header-gate.json/.c`|
|10256510构造pool|`ev_2eeb970149f980d9b034a1afc32b4266f29dd941c498cff0bba294ffcb73f8d3`|`stream-mode-constructor-caller.json/.c`|
|10265c30保存header bool|`ev_0568cc800be014ce305b2661a9a0d808d4a1f814f635b21125dea3f236c2b164`|`stream-header-mode-init.json/.c`|
|10265f30 type/BE24|`ev_7b6655b66dcd2412cb3a131b2ddb9a87f8eeffa7ccb5d9b76205131eb35af57c`|`packet-header-decode.json/.c`|
|10266740首个图像type40等待|`ev_ff7ed1e1d13f7a3d3fbd6e570efe94b9fd06e57f2cd0676937d38074cd345cab`|`packet-integrity-state-update.json/.c`|
|10266c60存在位图、跳non-image与84重传|`ev_82e12999a4dc7a31f003b1b17043688eb2036baf8067574e6f13f94024f752a2`|`packet-retransmit-state-update.json/.c`|
|10224200 stream命令TS14零成功|`ev_d32ab8a9c7499325344cb5e6d2056c879a8d51d075d8f125ae939dda576f403e`|`stream-command-acknowledgement.json/.c`|
|1024f630仅查询/记录TS状态|`ev_13503fe4f7e0ca7034c59cea0db7c3f8ecbffa0099e5f69779968302b41b7af0`|`legacy-cancel-poll-no-device-io.json/.c`|
|102231c0最大packet=CS6c低24|`ev_fbd332fdfba10bc09c3ce08d3ead6e26d916d0dd4cd9a36d4564394616284a6a`|`maximum-packet-capacity.json/.c`|

既有几何/初始化、copy、start、finish、ISO证据见 `LIGHTPHASE_BB01_PROTOCOL_AND_INTERFACES.md`、`C1_WIRE_TO_RAW_LAYOUT_20261028.md`、`FIREWIRE_FEATURES_ANALYSIS_20261028.md`。没有在本调查里补写未证实的H25 reset、CRC算法、自动唤醒或休眠控制。

## 当前实现离线验收

新增 `tests/h25_packet.rs` 的5项测试覆盖status-first/BE24、seq1、non-image跳过、缺序号/重复/错误generation拒绝、中途短包拒绝、末包padding隔离、实际45,374,784字节尺寸与2692字节末payload。

新增 `tests/h25_capture.rs` 的2项测试使用本机真实 `fixtures/h25-cc001193-rom.rs` 和实读CSR值，模拟两张完整ISO400照片：每帧先RX、TS08=1、TS81、TS14=0、完整seq及TS18=30、TS08=0、等待至少100ms再RXstop；校验原始数据长度与BE16转换、软件倍率4元数据、恢复原始寄存器。另验证正/负ACK、未知TS状态均拒绝生成RAW并清理。测试不需要真实后背，不证明物理快门信号或实际DMA行为。

2026-10-30 离线执行通过：h25_packet 5、h25_capture 2、原BB01 lifecycle 23、protocol 14、features 5、features_device 6，共55项。现有代码允许strict连续序号，原厂可利用序号位图重排/重传；尚未实现重传时此策略会明确拒绝缺失/重复/乱序照片，不生成移位RAW。H25使用4096字节slot，主机额外保留256个non-image包容量，末512个slot逐包IRQ，以覆盖最后图像包不落在批次中断边界的情况；这是Linux接收实现选择，不是已恢复的Capture One常数。
