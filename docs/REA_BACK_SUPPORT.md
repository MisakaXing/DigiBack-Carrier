# Capture One 后背支持分析与 ARM 移植边界

日期：2026-10-24。先完成本地静态分析，再进行 ARM 实机验证；后续结果见 [ARM_BRINGUP.md](ARM_BRINGUP.md)。本文保留分析时的观察与实现边界。

## 分析对象与方法

原始文件：`P1CaptureCoreNet32.dll`，来自用户已有 Capture One 9.0.1 Windows 安装包。

SHA256：`40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99`。

本次通过 REA 的持久 stdio 会话，使用已有 Ghidra 12.1.4 / JDK21 / Node24 工具链实际反编译。没有运行原厂 DLL、修改原厂软件或更新 Codex MCP 配置。已有 snapshot 的目标 hash 匹配；新增分析原始返回保存在 `evidence/rea/`，索引为 `evidence/rea/index.json`。已关闭分析会话。

本次观察、据此的设计选择、尚未实测的行为分别列出。反编译文本不是原始源码，静态调用不代表相机已执行。

## 核心观察

|问题|原厂代码/数据事实|本项目的处理|
|---|---|---|
|如何识别型号|`FUN_10237fc0` 查询 48 字节主表及 16 字节别名表，终止值 `0xffffff`|从 ROM 取得真实 vendor/unit model，查型号表；未知型号保留数值，只读报告|
|型号表多大|51 条主表记录（含 No model、Unknown model 两条占位）及 11 条别名，包含非飞思品牌别名|区分“有名字”和“可采集”，不把表项数量当实机支持数|
|Legacy/Enhanced 如何选择|`FUN_1022a080` 调 `FUN_10231bc0`；后者返回 CS48 bit8|记录能力与 CSR，首版仅实现经过复核的 LightPhase Legacy 裸流路径|
|旧机 ISO 列表|`FUN_10254810` 在 CS44 bit14=0 时读型号记录 +0x0c 的至多 10 个 uint16，遇 0 结束|LightPhase 0x42 仅允许 ISO50/100；不套用邻近型号的 ISO200/400|
|硬件增益|`FUN_10231060` 检查 CS44 bit17，写描述符 `0x7839012c`|读改写 IS12c 低16位；50→0、100→1，保留其他位并读回|
|直接 ISO|`FUN_10230dd0` 检查 CS44 bit14，写描述符 `0x7839014c`|BB01 无此能力，禁止直接向该寄存器写 50/100；其他型号的动态 ISO 列表尚未实现|
|HostCapture|`FUN_102305a0` 仅在 CS44 bit28 可用时置 TS08 bit16|BB01 的 bit28=0，普通捕获仅 TS08=1，不伪造 HostCapture|
|流启动命令|`FUN_102664e0` 只有 Camera+0x122 缓存非零才发送 `0x81`；此前证据已将缓存关联到 CS44 bit23|当前 BB01 跳过 0x81，不发送语义未确认的 0x82|
|外部与软件触发|`FUN_1024f880` 等待首帧；另一个软件事件才写 IS1fc=4|当前 UI 准备接收后提示物理操作，不把“接收就绪”称为已曝光|
|EnableShutter|`FUN_1024d800` 检查主机状态后仅保存 agent 内部标志|不据该名称发明额外相机寄存器写入|
|CSR 定位|`FUN_10222160` 先找 d1/fe 路径，兼容直接 d1；缺少 EMCSR 时仅 CS48 bit7 允许 TS+0x100 映射|ROM/目录 CRC、边界检查后映射，缺失字段不猜地址|

型号表提取脚本为 `tools/extract_models.py`，完整结果为 `evidence/model-table-pe.json`。主表逐字节与 REA `read_bytes` 返回比对，2448 字节一致，结果见 `evidence/validation/model-table-comparison.json`。名称按原始 ASCII 零终止字符串解析。

主表例子：LightPhase 0x42、H5 0x48、H20 0x44、P20 0x51、P25 0x52、P45+ 0x64、P65+ 0x66、IQ180 0x72、IQ280 0x75、IQ250 0x80、IQ3 100MP 0x86。这只是该版本的静态身份登记，不证明每个型号能通过本项目曝光、接收或正确显影。

## 能否不用唤醒拍照

不能给所有后背一个统一答案。须区分：

1. 主机火线接收是否已监听。
2. 传感器是否已醒、是否处于常醒/Zero Latency 状态。
3. 机械快门或机身是否实际同步曝光。
4. 软件 remote capture 是否被该机型、固件与安装方式支持。

对于当前 LightPhase BB010542，实测能力无 Enhanced、无 HostCapture。静态代码虽有 IS1fc=4 的 remote capture 分支，尚未证明该命令在这只设备上能代替唤醒线或控制机械快门。普通 Legacy 的 EnableShutter 只修改软件状态；读 ROM 成功和 TS08=1 都不足以证明传感器可立即曝光。

官方 IQ 技术相机手册说明：Zero Latency 可配合单次机械快门同步，Normal Latency 需先唤醒再曝光。Zero Latency 会提高耗电。这是 IQ 手册中的设备配置，不是已恢复的 BB01 寄存器。不能把 IQ 的时序窗口直接移植到 BB01。[官方 XF/IQ 手册](https://www.phaseone.com/wp-content/uploads/2021/12/Manual_Phase_One_XF_Web.pdf)。

本次对 `awake`、`sleep` 字符串的 REA 搜索还返回线程条件变量、其他设备属性等条目；三个选定字符串的 xrefs 为空。该有限搜索不足以证明没有软件唤醒功能，也没有产生可安全执行的 BB01 wake 命令。

上板后可区分以下实验并分别保存曝光 ticks、首包时间和完整 RAW：既有按钮唤醒后快门、只按快门、唤醒后延迟再快门。未经确认，不向未知寄存器试写所谓常醒开关。

## “所有飞思后背”的实际覆盖

|范围|当前状态|继续完成所需证据|
|---|---|---|
|厂表中的 FireWire 身份|ROM 解析和静态型号登记已实现、离线测试|各实机 ROM/固件和能力回归|
|LightPhase 0x42、已知几何/能力|Rust 控制与采集代码已实现|已完成ARM ROM、增益读回、两档实拍与完整DMA；仍需冷启动和长期回归|
|其他 Legacy FireWire 后背|可识别，写入/捕获被明确阻止|帧头、像素格式、ISO/增益/软件倍率、几何、逐机校准|
|Enhanced 后背|已识别分支，尚未实现采集状态机|握手、EMCSR、pending/frame metadata、下载代理与恢复|
|消色差/黑白型号|身份可报告；当前 GPU 显影接受四种 Bayer CFA|单色像素路径与型号匹配，不能套彩色去马赛克|
|USB/Ethernet 后背、较新产品|不在本 FireWire 后端范围|对应传输后端和相应版本的原厂资料/二进制|

IQ4 官方规格列出 USB-C 与 Gigabit Ethernet；原有 FireWire 传输模块不能替代这些接口。因此“所有飞思后背”需要多个传输后端与按设备能力分流。当前 C1 9.0.1 二进制本身也不能涵盖后续全部型号。[官方 IQ4 规格](https://www.phaseone.com/wp-content/uploads/2021/12/XF_IQ4_Technical_Specs_Brochure.pdf)。

## ARM 移植实现与验证边界

`native/firewire.c` 仅适配目标 Linux UAPI，Rust 负责身份、寄存器策略、状态机、存储和日志。没有复制 Windows IOCTL 或用用户指针构造 PCI DMA 地址。

- 独立 CSR/RX fd，closure 关联异步响应；线缆寄存器 BE32 与 GET_INFO native-u32 ROM 分别处理。
- 要求 cdev API≥5，保留接收头。IRM 分配成功后 mmap、完整排队、START，再允许相机传输。
- 首轮专用总线保守预留全部 4915 带宽单位，不支持与其他等时设备共享带宽；申请失败则不使能相机。后续可在实测基础上减少预留。
- 每个描述符一个包，部分排队续排；事件头按实际 header_length/8 分解，短包只取真实 data_length。
- 每包验证信道/tcode/容量；不根据 cycle 时间差补像素，不跨 generation 拼接图像。
- 任何复位、资源丢失、超时、短包或异常都会保留证据并终止该帧。清理先关闭相机传输，再停止主机接收并释放 fd/mmap，恢复原参数并记录失败。
- 当前无可靠正式帧标记；首个有效包属于目标帧是首次接收实验的假设。长度/6277 槽匹配不能单独证明未混帧。

`native/abi_probe.c` 应在目标板编译运行，以确认其实际头文件的 sizeof/offsetof/ioctl。固定的 Linux 6.1 UAPI 副本仅用于本地事件测试与来源记录，正常 Linux 构建使用系统头文件。[Linux FireWire UAPI 文档](https://www.kernel.org/doc/html/latest/driver-api/firewire.html)。

本机 C 事件测试使用 AddressSanitizer/UBSan，覆盖末短包、事件截断、错误信道、超长包、队列越界、复位与 IRM 失效。它不模拟 OHCI 中断/DMA，不替代上板测试。

## 图像链

输入原始像素保留不变；实时 BB01 仅在明确 `live_bb01=true` 时估计光学黑。CPU 采样做灰世界白平衡、信号判断与最多 8 倍亮度估计；GPU 对整幅 Bayer 做双线性去马赛克、WB、共同高光限幅、camera→ROMM→sRGB 和 sRGB 编码。输出覆盖 3072×2047 有效区。

GPU 结果读回后由 Qt CPU JPEG 编码器以 quality95 写盘，报告明确编码后端。硬件 JPEG 是否可用取决于目标 SoC 的 V4L2/MPP 等编码接口，不能把 GPU 显影写成已经支持 GPU JPEG 熵编码。[Qt FBO 读回说明](https://doc.qt.io/qt-6/qopenglframebufferobject.html)。

当前近似光学黑/灰世界/双线性流程没有重现原厂匹配暗场、坏点、flat-field、温度与 ICC 管线。校准矩阵仅来自 BB010542；其他序列号允许保存 RAW，但不能借用其矩阵冒充正确色彩。

本地已用原有 `无题会话15739.IIQ` 提取有效传感器数据并渲染，源 SHA256 记录于 `artifacts/reference-15739/meta.json`。这是旧参考图，不是 ARM 实拍。Qt 五组硬件 GPU 自测与结果见 `evidence/validation/` 和 `build/qt/`。

## 关键 REA Evidence

|主题|Evidence ID|
|---|---|
|型号查询/别名继承|`ev_3732baac00afcd3efb5c03fdbfa6d30c53b20d2e29f6984c15475a432d4ab31b`|
|型号原始字节|`ev_42c650d25b0007059faaf3113cc3c175720203a5b300453bfc64b8cebd47b1a7`|
|Legacy/Enhanced选择|`ev_799b5d806c44d438d98e0594b9383eeea6065f12aa34635b2324fa2633aaf1d7`|
|Enhanced能力位|`ev_42a26e94033592425e7730535f567b69fecc5dd7cecaa3750bd051dd0abff70e`|
|静态 ISO 列表|`ev_c2c7da1d1f9a8ef1dd8206d356b22ec48785dbd989d6247f3be74064b6b26f24`|
|直接 ISO setter|`ev_d5050b43af3393de6b6f42a72c9a049c3e4af0393afe2ecb39084760ee86a040`|
|增益 setter|`ev_76c2467ad707fafe592a6a67da12801774c1be7ffbfeaec95d16c2ef155ab31f`|
|HostCapture门控|`ev_8ef6d3417f89d31e75f1758989c992b383bce569555bc189bbb5ba7f032b923d`|
|Legacy EnableShutter|`ev_980b7279fb98d0442a84260f118f8b285dbc8c88a6a3a3fcdc45869c3d3b5c9b`|
|CSR映射与兼容条件|`ev_99514770ee2d93b03a40f3b103d8f1059f9d33857946fecae376ace6f0b95feb`|

发生过的地址选择失败也保留在原始记录中：`0x10230f20` 等未被当前函数边界识别，不用失败结果证明能力不存在；后续选取确切 setter 函数完成了所需复核。对中间地址 `0x10222210` 的查询实际解析到包含它的 `FUN_10222160`，此处按真实函数记录引用。
