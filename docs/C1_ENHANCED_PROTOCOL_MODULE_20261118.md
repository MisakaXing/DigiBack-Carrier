# Enhanced 独立协议模块 v4

2026-11-18，接续 v3（11月17日）。原厂范围仍是 Capture One 9.0.1、原 DLL SHA256 `40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99`。

这轮将已闭合协议写成 `raw-restart-20261115/backend/src/enhanced.rs`，不是继续只列骨架。没有接串口、发相机命令、改驱动或改变 LP/H25 实机流程。**Enhanced 完整 capture 仍未打开**；模块里的低层 CSR 方法不能单独替代完整采集生命周期。

## 已完成

| 内容 | 实现与原码证据 |
|---|---|
| 能力门控 | 同时要求 CS48 bit8、CS44 bit23；与 Legacy、renderer 的能力独立 |
| group4地址 | `resolve_group4` 优先显式ROM组；只有 CS48 bit7 且 TS/CS 组均存在，才允许 TS+0x100 fallback。新REA `10222160`，判定位描述符0x1fa0048 |
| 连接prefix | 拒绝CF=1；HostPresent=2；100ms/5s storage转换；group4+0x24默认1（允许显式缓存0x65覆盖）；group4+0x00=0x400 |
| 构造参数闭合 | v3曾列未知的对象+0xd4/+0xd8，实际在`10243820`末尾明确初始化1/0x400；有CS48 bit17则跳过旧+0x24配置 |
| 错误收尾 | 在HostPresent写前记录attempted，ACK失败仍能清理；disconnect写0、等200ms、storage不再0x80；这是断连尾部，不冒充worker停止 |
| 快门分路 | normal still写group4+0x30；active LivePreview走缓存control bit1后写+0x50，要求CS48 bit10。不能仅因“支持LivePreview”就切后者。`10262b80/102322b0/102459d0` |
| 状态解码 | 严格分开low8=0/10/20/30、IIB字节=0/10、pending字节；保留未知最高字节。不给0x10/0x20编造物理传感器阶段名称 |
| BeginTransfer | host RX准备后写+0x14=0x44c，读status，写+0x04=0x10，再读status；没有调用Legacy0x81 |
| done / EOS | 10ms poll、10s边界、取消支持；读取+0x18末帧号并保留原值/越界夹取；条件EOS +0x20=1前后各10ms |
| ImageInfo请求 | done且IIB-ready后读取+0x10长度，生成DLA0x2820请求；本地长度上限与完整payload检查 |
| IIB结构解析 | 新REA `10235070/1023a430`：BE版本1、u16计数；每项12B为id16、**element-size16**、byte-size32、inline/offset32。≤4B内联，>4B必须在目录后；空tag忽略；按2/4/8B元素可转换LE |
| 独立tagged装配器 | 新REA `10267690`：byte0=0x40、后3字节BE24且1-based帧号；按序号重排；拒绝缺包/冲突重复；不调用Legacy `frame.rs` |
| Enhanced硬件WB | 要求bit8+bit5，读取group4+0x100且为5/6/7才写+0x104/108/10c float bits，不擅改mode |
| CLI离线检查 | `enhanced-status WORD`、`enhanced-iib FILE`，明确camera_accessed=false；`models`列出partial Enhanced组件，同时维持完整capture未开放 |

这些工作已编译进后端源码/库及离线CLI。未启用的硬件生命周期仍显示具体 blocker。不能将以上完成项描述为“所有Enhanced后背已经能拍摄”。

## 新证据

独立 REA/Ghidra会话 `evidence/software-models-20261117/rea-enhanced-v4/`，共18次函数分析，完整JSON/汇编/伪代码与实际解析函数入口在 `index.json`。其中 `csr-base-candidate.json` 是一次范围探索，实际解析到102223a0的async-speed配置，**不作为group4映射证据**；映射结论来自后续精确的10222160。会话已经关闭。

IIB第二个16位字段不是TIFF“类型枚举”：`1023a430`直接把它用于element width、检查size是否整除，再由10235070按宽度swap。模块保留字段原值和effective_element_size（声明0时取整块byte-size），没有把4误读为TIFF LONG枚举。未闭合tag语义仍以原始字节输出。

原厂对损坏IIB tag可记录错误后跳过；本地模块更严格地拒绝目录越界、重叠、重复tag和element-size不整除。对冲突重复包也拒绝而非覆盖，这是明示的本地完整性策略。

tagged装配器返回的是**完整帧内容字节（包括尾帧padding）**，不是已经识别压缩方式的传感器RAW。已证实的原厂复制函数随后会做16位交换，但不能据此把所有Enhanced内容直接当作u16 Bayer；独立`decode_sensor_frame`仍返回明确错误。

## 硬阻塞与下一步

1. **每图tag语义绑定尚未闭合**：IIB结构已实现，但几何、压缩、实际data length、CFA/校准/WB等tag如何进入图像对象仍需追 `102631a0` 和虚函数+0xd8。当前该函数Ghidra伪代码包含大量“Removing unreachable block”，必须根据汇编/控制流补齐，不能将截断伪代码当完整语义。
2. **主机RX生命周期尚未接入Enhanced**：SetupAndStart、buffer descriptor格式、tagged模式选择条件、capacity/last-frame/padding以及cancel/错误 teardown须与现有Linux cdev逐项对齐。已有独立装配器并不能证明主机接收配置正确。
3. **重传恢复尚未完成**：原厂10266c60及其下层wire命令/缺帧位图已留证据，但尚未转成可完成缺帧恢复的Rust模块。
4. **DLA0x2820 wire封装尚未接入**：已确定请求命令和响应长度，不能把0x2803机内校准的请求头只改命令号就宣称完成；需核对原厂102237d0/下载adapter的对齐、块号和状态。
5. **完整连接收尾尚未组装**：prefix之后几何/模式/ISO/机内校准、worker停止/notification清除/设备重新就绪需要用一个有状态生命周期整合；目前只提供有边界的原厂低层协议。

这些都是可定位的实现缺口，不是因“没有实测就不让用”。下一轮可以先离线闭合tag语义和DLA封装，再把主机RX与有限单帧状态机接到新agent；不能让现有Legacy协议兜底吞掉Enhanced型号。

## 验证与候选

- 97项Rust测试通过：95库测试+2链路测试，新增15项覆盖上述顺序、异常ACK、CF拒绝、超时/取消、状态域、IIB内联/偏移、端序、乱序/重包/缺帧、组4fallback及快门路径。
- 两个新离线CLI实际运行通过，IIB样本明确为synthetic，不冒充相机采集。
- Host与ARM64 musl构建通过。
- v4候选：`raw-restart-20261115/artifacts/software-models-20261117-v4/phaseone-raw`，1,053,224 bytes，SHA256 `68942e721dc290036f7540476659dc56a96370890d6600049b2ca023e15c49a9`。
- v3冻结校验仍为`d1aa6020d68400265fb13d77aac16e78651c1a579de50c06f5b686633fa14ec2`，未覆盖。
- 没有Enhanced实机验证，也没有新增读取/写入设备的CLI命令。
