# Capture One 9：LightPhase 白平衡与输出管线

调查日期：2026-10-24。目标是用户提供的 Windows Capture One 9.0.1，优先还原其 LightPhase 色彩与层次，不把一般的暖色、偏绿或颗粒滤镜当成“CCD 味”。本轮不改变 ARM 连续接收服务。

## 目标身份与证据边界

主显影引擎为 `work/unpacked/app/ImgCoreDll.dll`，x86-64，SHA256 `8dc3788fa14ec1c1f3fee552a0a2d2a358aeeba807d4cfe3c9da87815937fe62`。同目录 PDB SHA256 `997fcfbf6abced036986b01048d9d42514032ab8740c1e468d8d0b3a112003da`，其 GUID 与 age 均和 PE 的 RSDS 记录一致。独立读取 MSF7/DBI/S_PUB32 得到68,215个带地址的公开符号；只用匹配 PDB 给函数定位，实际行为以真实汇编、虚表与文件常量核对。

原始完整 REA 返回保存于 [native](../evidence/c1-color/native/)，匹配符号保存在 [pdb-publics.json](../evidence/c1-color/native/pdb-publics.json)，解析器为 [c1_pdb_publics.py](../tools/c1_pdb_publics.py)。`CaptureProcess/ImgCoreDll.dll` 是另一个 x86 文件，不能混用地址。

REA 首次整库 Ghidra 自动分析到600秒启动期限后超时，失败记录完整保留为 `imgcore-color-procedures.json`。因此已经验证的主要原生结论来自匹配 PDB 定位后的真实 PE 汇编与常量，而非声称已成功生成了整库反编译。复现工具 [c1_native_functions.py](../tools/c1_native_functions.py) 保留原始与注释版 objdump 输出。函数结束暂以“下一个不同地址的 public symbol”为界，可能包含编译器异常尾块，须按控制流阅读。

另一次仅对本进程关闭全局 Decompiler Switch/Parameter/Stack 自动分析器的限定请求，`procedure_pseudo_code(0x180c4f4e0)` 仍在600秒期限内未返回可用伪代码，完整失败见 [rea-bounded/chain-raw.json](../evidence/c1-color/rea-bounded/chain-raw.json)。未修改Codex或REA持久配置；随后已调用 `close_binary`，关闭证据见 [close.json](../evidence/c1-color/rea-bounded/close.json)。这两次失败不影响本报告对匹配机器码和已引用OpenCL原文的独立检查，但不能将其写成成功反编译。

样片为 [无题会话15739.IIQ](../无题会话15739.IIQ)，SHA256 `99add6e9080b377bbe36df35d7beb3e8d44b08e794b69c7e5a8ba25a4264d346`；已用于校准、CFA、WB 与矩阵分析。其内嵌小预览与工程自行生成的全尺寸 JPEG，不能冒充同 RAW 的 Capture One 全尺寸开发输出。本轮完成本地文件检索，未要求用户重复提供此 IIQ。

本报告分别标明原厂原生代码事实、资源格式事实、LibRaw 独立实验和实现设计；静态证据不代表已观察到 Capture One 在这台后背上的运行。

## 白平衡之前：原厂 RAW 与实时传感器数据不同

既有捕获层逆向确认，保存 RAW 前存在 `current − dark − rowCorrection`、限幅及可选定点倍率的处理。当前左侧光学黑行估计只能近似这一阶段。尚未确认 BB01 实际使用的全部条件标志、暗参考倍率与精确采样窗口。

样片 `0x110` 的395,748字节经独立结构解析并对照 LibRaw 实现，可解释为缺陷记录、6份亮度平场与1份红蓝平场；尚未证明 Capture One 对每项采用完全相同的选择与应用方式。`0x107=[1.25,1,1.6]` 才是该张 as-shot WB，`0x106/226` 是 camera→ROMM 矩阵。这三种数据不能互相代替。

复核也纠正旧报告的一项结论：**未压缩 LightPhase IIQ 在 LibRaw 显影阶段仍会执行 Phase One 校准**。相同 Bayer、相同 WB/AHD/线性16位输出，内存禁用0x110后平均绝对差265.46/65535。这个对照运行的是 LibRaw，不能当成 Capture One 的像素结果。细节与消融证据见 [C1_RAW_CALIBRATION.md](C1_RAW_CALIBRATION.md)。

## 原厂白平衡：拍摄记录、自动估计与相机标定三层

`CImgCore::GetAutoWhiteBalance` 的入口与 V2012 worker 分开；已精读 worker `0x180ce63d0` 及 tile worker `0x180ce86d0` 的真实汇编、相机虚表和常量。恢复的是 C1 9 内可辨识的 V2012 自动算法，不能扩大成历代 C1 全部算法。

可确认的算法结构：

1. 对16位三通道 RGB 代理图先行后列作可分离滤波，9项整数核为 `[7,17,32,46,52,46,32,17,7]/256`。
2. 将内区分成10×10块。每块排除该工作尺度下的高亮，检查 RGB 梯度的一致性，并按接近中性的程度加权。
3. 设各通道梯度能量为 `E=dx²+dy²`、该像素梯度权重为 `q`，累加 `q×E⁴`，由 `(Σ(q×EG⁴)/Σ(q×ER⁴))^(1/8)` 与蓝通道对应式得到增益估计；无有效梯度时回退并降低置信度。
4. 用相机命名白平衡、Kelvin范围、曝光/ISO/闪光元数据等形成先验。在 log2 的 R/G、B/G 空间计算距离，再按置信度混合图像估计与所选先验；图像权重限制在0.15..0.9。
5. 最后在该相机的 temperature/tint 坐标中再作修整，包括可见的 `T=1.02*T+100` 分支，然后转换回 RGB 增益。

这与现工程的 Grayness Index 是两种算法。滤波源 quality=2 的精确缩放/上游生成、Kelvin转换器全部插值和原厂同RAW数值仍须进一步核对；本轮没有将恢复的数学结构标成已运行验证的替换模块。

LightPhase 专用标定表恢复了13个温度固定点，以及命名预设。以G归一：

|参考|R/G|G|B/G|
|---|---:|---:|---:|
|5000K / daylight|1.268546|1|1.151100|
|6000K|1.388061|1|1.054473|
|fluorescent|1.254695|1|1.600265|
|样片0x107|1.250000|1|1.600000|

**推断**：样片记录的增益非常接近本型号原厂荧光灯预设；若实际场景是日光，这可以解释蓝偏风险。数值相近不能证明拍摄当时的具体操作或光源。它更不能作为新日光场景的固定WB。完整13点、命名预设、每个阈值与函数地址见 [C1_NATIVE_WHITE_BALANCE.md](C1_NATIVE_WHITE_BALANCE.md)。

## 相机颜色与基础曲线

已格式化解析4个 LightPhase 输入 ICC：Outdoor Daylight、Portrait Natural、Product Flash、Product Tungsten。它们都是 ICC v2.1、RGB→Lab，带33³、16位 A2B0 3D CLUT。四份 LUT 内容不同；当前相机→ROMM→sRGB 的3×3矩阵无法表达这些非线性颜色响应。

已解析7份 LightPhase `.fcrv`，并以原生构造器 `0x18074a8b0` 和 getter 核对字段。version4在label后的16字节依次为 u32 flags、float flowAdjust、u32 sensorType、u32 productID。Auto/Standard 的 flowAdjust均1.35，sensorType为0x3020c，productID为0x42。控制点读取后调用 `POGradationCurve::SetXAndY`，LUT生成采用 `CSpline`，不是直接直线连接文件点。

Auto 与 Film Standard 控制点相同，但 flags 分别35和3，多出的0x20在实际 `GetCurveFromICC` 中被读取。**不能把Auto视为无条件使用Standard点集**。另有 no-prelinearize、scientific、curve-from-file等标志。Linear Response的存储点不是y=x；必须保留原厂选择、编码域与参数组合。

标准 LittleCMS 解释器的实验表明这些 ICC 基本保持中性轴，同时对彩色改变色相、饱和度与明度。它们的输入等通道0.18输出 L*约25，说明必须查清 ICC 前的编码域，不能直接把线性 RAW 喂进去再重复套 gamma。

资源结构、完整哈希与输出 recipe 参数见 [C1_COLOR_RESOURCES.md](C1_COLOR_RESOURCES.md)。四份 LightPhase ICC 没有额外私有 tag 或非零附加尾部；不能仅凭引擎存在 `GetSecretSauce` 一类名字，就认定本机型用到了这样的私有数据。

## 已恢复的原生管线骨架

这是一张阶段图，不代表每个可选节点在所有照片上都会运行。实际静态分派以 `COperationChain::BuildChainRaw`（0x180c4f4e0）、`BuildChainPostResampling`（0x180c50380）和各 operation 的真实调用为依据。

```mermaid
flowchart TD
  A[传感器与原厂暗参考校准] --> B[RAW读取与空间校准]
  B --> C[按方法选择去马赛克路径\n白平衡与插值相互配合]
  C --> D[修复与降噪 / 镜头光量 / 重采样]
  D --> E{色彩处理模式}
  E --> F[ColorManagement\n矩阵 / 曝光 / 饱和度 / 曲线 / LUT]
  E --> G[另一分支\nApplyExposure / Levels / Gradation]
  F --> H[按版本选择细节处理与ICC输出转换]
  G --> H
  H --> I[按配方位深与尺寸输出\nJPEG / TIFF等]
```

关键约束：

- RAW链首先Copy/MaskPrepare，LCC、spike noise等由条件选择；插值method分派是互斥分支。不能把所有列出的Bayer算法顺序运行。
- method11的分支包含 `BayerC1v2012_1`（SensorPlus版本另选）→`_2`→`_3`，然后按条件加 `ApplyWhiteBalance`；method1走 `BayerP1_1→_2→NoiseSuppression→P1_3`，未见独立同名WB节点。不能据此认为后者没有白平衡，更不能将一个全局WB节点机械塞在所有插值算法前。
- Post构建器读取参数字段+52440来选择 `ColorManagement` 或另一套 `ApplyExposure/Levels/Gradation`。目前保留原字段和分支证据，不给未完全追踪的所有枚举值强行附上UI版本名称。
- `CImgOpColorManagement::Run`（0x1809c69f0）可见：可选负片转换→相机矩阵→局部曝光→饱和度→按引擎字段条件进入曲线处理→通道LUT。独立的 `ApplyICCOut::Run`（0x1809164d0）调用 `CColorTransformCache::ApplyColorProfile`。输入相机profile、输出profile以及生成的内部LUT是一组协作处理，不能把“色彩管理”简化为一次矩阵乘法。
- `POColorManager::Gamma1dot8` 这个名字不能直接译为 `pow(x,1/1.8)`。真实函数的内区公式为低端 `3.8521*x`、阈值约0.01947以上 `1.075*sqrt(x)-0.075`，两端限幅。生成1D LUT时是否使用它由参数分支选择，另一个分支调用powf。不能将它无条件附加为第二道gamma。
- 细节、ApplyICCOut、屏幕ICC、位深转换的部分位置由输出类型与处理版本选择；GPU实现也可能融合节点。上图没有声称固定一次ICC、固定某一去马赛克或全程用同一数据域。

详细分支表与可复现地址见 [C1_NATIVE_OUTPUT_PIPELINE.md](C1_NATIVE_OUTPUT_PIPELINE.md)。仍需解决的精度问题是：LightPhase运行时默认profile和插值method，ICC前的完整数值域/scale、V9曲线节点和全部相机参数的融合，以及对同RAW原厂开发输出的数值核验。当前证据已经足以排除“GI+3×3矩阵+gamma等于C1”的实现假设，尚不能声称逐像素原厂复现。

### 原厂GPU内核也已找到实际引用

本轮抽取出两段明文 OpenCL 源码，并把代码构造器/Build 到源码地址的引用对应起来，超出了单纯搜索 `__kernel` 字符串的证据：

- `CLKernelApplyExposure` 引用 [0x182726960.cl](../evidence/c1-color/native/output-opencl/0x182726960.cl)，32,901字节，SHA256 `0f29573affd6a3affdf025b810b94db641ad0324246b436b34a95eb66a642828`。Build选择21种宏变体；包含曝光倍率、曲线/编码等子阶段。变体3明确保留近似编码与1/1.8幂两支，GPU该片段的上界行为还与CPU封装不同，不能忽略前后量程与限幅。
- `CImgOpColorManagement::GetCLKernel→CLCMKernel` 引用 [0x1827f4440.cl](../evidence/c1-color/native/output-opencl/0x1827f4440.cl)，12,063字节，SHA256 `082b5ff8af651863e50bac5f63183a6d940f32645756be30d332b09e921490be`。可见矩阵、可选局部曝光、HSV饱和度与通道LUT的融合运算。

原始源码变量名已混淆，未把它们冒称原始工程源码；常量、分支和数学仍可核对。完整文件偏移、VA、长度、hash和引用汇编保存在 [source-manifest.json](../evidence/c1-color/native/output-opencl/source-manifest.json)。这为ARM GPU移植提供了可验证的运算参照，尚未在目标Mali上编译/运行这些原厂内核，也不证明内核绑定的完整会话参数已经恢复。

## 当前工程与原厂观感的差距

初次分析时实现是工程预览：左边缘行扣黑估计、外部 Grayness Index 自动 WB、双线性去马赛克、矩阵转换、按每张 p99 提亮、硬限幅、sRGB 编码与质量95 JPEG。第二张连续照片的自动提亮为2.262倍；阴影残余也随之抬起。后续已把七套原厂预设及近似相机自动白平衡接入ARM，见[部署与验证](WHITE_BALANCE_PRESETS_ARM.md)；其他显影阶段仍缺少基础曲线、原厂相机 ICC、完整校准与细节处理，因此偏灰、颜色与高光层次差异不能只归因白平衡。

“CCD 味”在本项目中的可验证目标为：中性色可靠，LightPhase 原厂 profile 的彩色响应，Film Standard 的黑位/中间调/高光过渡，以及不过分抹掉 CCD 细节的降噪与锐化。具体输入 profile 需根据光源和对照图选择，不能在没有运行证据时把 Outdoor 或 Portrait 指定成原厂默认。

## ARM移植的显影契约与验收

1. 保留采集RAW、来源hash与当前持续接收握手；颜色开发独立运行。
2. 本台校准与相机型号profile分开：匹配暗参考、0x110空间校准、相机矩阵、WB和风格资源各自记录来源与适用范围；不把BB010542校准应用到所有后背。
3. 增加相机感知WB：至少恢复LightPhase温度标定和预设；若移植V2012梯度估计，标明源图尺度、过滤、先验和转换器尚未验证的差异。灰卡/手动固定WB用于隔离色彩管线对照，Auto结果另验。
4. 以LightPhase输入ICC与Film Standard为外观基线，保留Auto/Linear及ICC前域的真实语义。正确域与顺序确认后，才将组合1D/3D LUT上传GPU；继续使用浮点中间缓冲，避免过早8位量化/硬剪高光。
5. 用明确的输出ICC生成JPEG并嵌入相同profile；Qt显示使用色彩管理。网页/一般屏幕可选sRGB，这是工程输出选择，不能声称安装包所有全尺寸预设原本就是sRGB。
6. 分别核验中性区域、色相/饱和度、阴影/高光曲线和100%细节；对同RAW原厂输出才计算像素/色差指标。现有IIQ内嵌预览仅作局部外观线索，LibRaw/工程JPEG用于管线调试，两者均不是C1全尺寸真值。

本报告初次交付为逆向结果、资源解析与可复现证据。后续白平衡已部署，三段KelvinConverter的新REA结果见[C1_KELVIN_CONVERTER_REA.md](C1_KELVIN_CONVERTER_REA.md)；现有ARM JPEG仍未达到完整原厂匹配显影，未将数值域不明的ICC/曲线直接部署。

## 官方产品语义交叉核对

- [Capture One 2013原厂说明](https://www.captureone.com/blog/take-full-control-of-the-tone-mapping-by-using-a-linear-film-curve)：ICC 与基础曲线共同决定相机整体观感；Film Standard 与默认 ICC 配合设计，具有较深黑位及柔和高光过渡。
- [Capture One白平衡说明](https://support.captureone.com/hc/en-us/articles/360002595838-The-White-Balance-tool-overview)：Shot、Auto、灰卡/吸管、Kelvin/Tint 是不同控制方式；Auto 是估计起点。

以上文档支持产品层语义，不能代替 C1 9 原生代码的执行顺序证据。
