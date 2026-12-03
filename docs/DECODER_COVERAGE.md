# 火线后背的解码分派与覆盖边界

2026-11-04。范围为用户提供的 **Capture One 9.0.1** Windows 安装产物；没有把新版本、USB-only、Ethernet或者第三方相机文件格式混入火线覆盖承诺。

## 新增实现

`src/decode_profile.rs` 是无I/O的解码计划模块；`profiles/decoder-coverage.json` 是随程序嵌入的逐型号阶段清单。模块按 provider 命名空间和精确型号选择，不依赖字符串中包含 H、P、IQ 等模糊条件。它不修改硬件、不会打开采集门控。

清单逐一包括60项Phase One主型号/别名和39项Leaf SDK名称，保留以下证据边界：

- Phase One 55个实际相机INF硬件ID全部覆盖；另外5个仅在DLL型号目录中存在，标为`catalog-only`，不凭目录推断火线采集能力。
- Leaf 39个名称是SDK超集，其中35个公共类型4..38有火线身份谓词；由CaptureCore provider配置flags进一步过滤。其余旧类和仅名称项单独标记。不能说99项都是已验收的Capture One火线机型。
- Mamiya/Credo别名保留自己的型号与父ID；解码器、CFA、WB和颜色资源不自动继承父ID。原厂ISO表的继承不证明成像参数也可继承。

## 为什么不能把型号表当作解码器表

原厂按实际能力分派Legacy/Enhanced，并在后续通过型号虚表读取裁切、WB、FlowAdjust等。在线CSCSR几何和像素格式只能建立缓冲长度，不能建立CFA、裁切、黑场、缺陷表版本、平场和ICC的语义。

新计划将这些字段分别表达：

- `runtime_transport_route`：有实时能力时按Enhanced位和Legacy包头位判断；没有能力数据时明确`requires-live-protocol-capabilities`。
- `live_geometry`：实际宽高、像素格式字、样本字节数、payload长度、包头/最大包和speed。CS38依照原厂“唯一非零字节的位置”得到1/2/3/4字节，**不推导ADC精度、CFA或压缩**。
- `raw_layout`：仅已观察并实现的LightPhase与H25填入具体布局；其他机型为null，避免猜测。
- `calibration_route/binding`：Phase One目录按tag及版本解释，必须用单机身份绑定；Leaf为独立SDK路径，不可套Phase One的DLACSR或0x110校准。
- `white_balance_route/color_resources`：按型号资源与原码表分别选择；其他型号保留明确待恢复状态，避免“统一LightPhase WB”。

`raw_capture_ready` 同时要求现有`Device.supported`实时能力门控、该型号确有实现、实时布局与型号布局匹配、实时协议与实现协议匹配。即使误把某个未实现设备的`supported`置true，计划也不会将其当作LightPhase/H25采集。

## 当前阶段表

|范围|身份|原始图像采集|RAW布局/显影|校准/WB|
|---|---|---|---|---|
|LightPhase 0x42|已接入|已实现并有实拍；仍由能力门控|3120×2060、无厂商包头、BE16→LE16、GBRG；裁切来自已验收BB010542|BB010542单机校准已有证据；型号WB数学已有原函数对照|
|H25 0x50|已接入|已实现并有多SN原始包|4134×5488、4字节图像包头、BE16→LE16、GBRG、原生文件裁切/方向|原生IIQ带单机0x110；CC001454缺陷表已恢复；H25独立型号WB表已恢复，完整各阶段仍在实现|
|其他Phase One目录项|已接入|未实现/未硬件验收|实时几何不能替代缺失的布局/算法|需原厂型号参数与单机校准；不采用H25或LP默认值|
|Leaf SBP2火线身份类|已接入身份查询/规则|未实现|独立vendor CDB、图像协议/布局待恢复|独立Leaf校准/WB接口待恢复|

H25新原生校准blob含0x400、0x416、重复0x410和0x40b；LightPhase参考blob含0x400、多份0x401和0x40b。**这只是两个已观察blob的结构，不是按机型硬编码所有固件校准目录的理由。** 新计划只标Phase One目录解析路径，具体消费者仍需按tag、大小、版本与校准ID选择。

## 集成

已在`src/lib.rs`导出`pub mod decode_profile;`，CLI设备描述加入`decode_profile::plan_for_device(&device)`结果，并提供`decoder-catalog`。该步骤不会改变采集能力，所有现有写入保护与回退保持由采集代码控制。

新增模块包括四项Rust单元测试：目录逐项覆盖、provider命名空间、格式字节规则、实时几何/Enhanced/未实现型号的门控反例。四项已在Pi通过，最终Release已安装；Mac没有Rust工具链。已用Python独立检查manifest完整性、身份唯一性与证据路径，结果见下一节。最终部署记录见`evidence/model-update-20261104/README.md`。

## 来源

- `docs/C1_FIREWIRE_MODEL_REGISTRY_20261028.md`：原厂表、INF、Leaf SDK类型与provider过滤证据。
- `docs/REA_BACK_SUPPORT.md`、`docs/H25_LEGACY_CAPTURE_20261030.md`：Legacy/Enhanced及两类包布局。
- `evidence/c1-h25-native-20261104/README.md`：H25/LP独立虚表、静态校准与型号WB证据；REA `ev_020a86c283612023a7d95b55cfffc13694c00e89d954251cef0b70d96e99fd44`。
- `docs/LEAF_SBP2_IDENTIFICATION_20261028.md`：Leaf身份协议与Linux查询边界。

本轮Python独立检查结果：99个条目；Phase One60个唯一型号ID，其中55个exact-driver-id；Leaf39名称、38个唯一SDK公共ID，其中35个火线谓词类型；仅0x42/0x50填写RAW固定布局；所有证据路径存在。Pi Rust测试已通过；型号白平衡表后续接入状态见`TASKS.md`。
