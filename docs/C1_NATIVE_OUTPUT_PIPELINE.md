# Capture One 9 原厂输出链：按实际汇编分支核对

2026-10-24。对象为用户提供的 Windows `ImgCoreDll.dll`，SHA-256 `8dc3788fa14ec1c1f3fee552a0a2d2a358aeeba807d4cfe3c9da87815937fe62`；匹配 PDB SHA-256 `997fcfbf6abced036986b01048d9d42514032ab8740c1e468d8d0b3a112003da`，GUID/age 匹配信息见 `evidence/c1-color/native/pdb-publics.json`。下文是**原厂机器码静态分支和调用证据**，没有运行原厂程序，也未改 ARM 或现有显影代码。

`objdump` 输出中的 `IC_StaticInit`/`LSJPEGParseHeader+...` 是最近导出符号的机械标签，不能当作被分析函数名；本报告按严格匹配 PDB 的准确地址识别函数。

## 可直接引用的结果

原厂实际有“传感器处理/去马赛克 → 浮点色彩与曲线/曝光 → 输出 ICC → 按输出格式量化”的分层，但不是所有机型和引擎共享一条固定流水线。不同 Bayer 算法、负片、诊断输出、旧/新引擎、黑白及锐化版本存在互斥路径。把每个找到的函数都串成一条顺序图会产生错误。

本机 LightPhase 输入 ICC、film curve 和最终 sRGB/Adobe RGB 输出 profile 是不同角色；应保留三者及版本选择，才能接近原厂风格。原厂 `Gamma1dot8` 的名字也不能替代其实际分段函数。

## 1. 节点确实被按顺序加入链，不只是字符串出现

`COperationChain::AddToChain(char*)`，`0x180c50c00`，调用 `CImageOperationFactory::CreateFromName`，再进入对象版 `AddToChain` `0x180c50ca0`。后者把节点写入 `this[n]`，调用节点的虚函数绑定索引，再将 `n=this+2400` 自增。这确认下述 AddToChain 调用是实际构建步骤，不是只存在同名日志字符串。

证据：`native/output-extra/0x180c50c00.named.asm`、`0x180c50ca0.named.asm`。本范围没有用运行时跟踪确认用户某张照片实例化的全部节点。

## 2. RAW 构建前段与互斥的 Bayer 分派

`BuildChain` `0x180c4d1b0` 根据输出类型、RAW 对象虚函数、预览/处理选项分派到 `BuildChainRaw`、`RawDecimate`、`RawMonochrome`、`Proxy`、`SRaw`、`RawFujiXTrans` 等。不能把 proxy/QuickProof 路径当作完整 RAW 开发的证据。

在 `BuildChainRaw` `0x180c4f4e0` 中，已确认构建顺序：

1. ClearChain → Copy → MaskPrepareBase → MaskPrepare。
2. `ApplyLCC_CGA`、`SpikeNoiseReduction` 分别由其 MustRun 控制；`AdaptiveGG` 受 RAW 虚函数条件控制；旧引擎字段 `param+52432<700` 才可能加入 SurfaceSmoothing、SaturationGain、BayerBlueShift；HotPixels、ApplyLCC 另有条件。
3. 按 `settingsEx+152` 的插值枚举分派到 **13个互斥分支**，默认超范围抛 Unknown interpolation method。

跳转表已从原厂 PE 文件读取，位置 `0x18287256c`；每项 unsigned16 偏移加 `0x180c4f7cd`。完整字节、文件偏移和目的地址见 `native/output-extra/constants-and-switches.json`，可用同目录 `inspect_tables.py` 复现。

| method | 此分支加入的主要 Bayer/WB 节点（仅该分支） |
|---:|---|
| 0 | BayerBilinear |
| 1 | BayerP1_1 → BayerP1_2 → NoiseSuppression → BayerP1_3 |
| 2、3 | BayerHighIso → Convert16To32f → NoiseSuppression → ApplyWhiteBalance |
| 4 | 同名 HighIso 前段 → Convert16To32f → NoiseSuppression → ApplyWhiteBalance，具有独立入口 |
| 5 | BayerMalvar → NoiseSuppression |
| 6 | BayerPixelGrouping_1 → NoiseSuppression → BayerPixelGrouping_2 → ApplyWhiteBalance |
| 7 | BayerEdgeAdaptive_1 → _2 → NoiseSuppression → _3 → ApplyWhiteBalance |
| 8 | BayerC1v2012_1 或 _1_SensorPlus → _2 → NoiseSuppression → BayerP1_3 |
| 9 | BayerEdgeAdaptive |
| 10 | BayerCFA → AlignToBayer → Resampling → BuildChainPostResampling，提前返回 |
| 11 | BayerC1v2012_1 或 _1_SensorPlus → _2 → _3 → 满足 ApplyWhiteBalance::MustRun 才加 ApplyWhiteBalance |
| 12 | BayerQuickDemosaic → Convert16To32f → ApplyWhiteBalance；特定输出11会提前返回 |

**不能由某些分支没有单独 ApplyWhiteBalance 节点就推断未应用 WB**：它可能融合在该 Bayer 实现或更早参数化中。本范围没有拆解这些 Bayer 内核。也不能将表中 WB 位置统一改写为“所有机型去马赛克前都独立做 WB”。

正常非提前返回路径在上述某个分支后继续按条件加入：亮度尖峰噪声/暖点/色差修复 → ClippingRecovery → 新旧版本条件的斑点去除与 CloneBlend → DesaturateShadows、PreColorNoise2012、LumaNoise2012、ColorNoise2012/旧 ColorNoise、Moire、紫边、径向模糊、Clarity2012/LocalToneMappingV8/Structure2012 等；这些是 MustRun/选项控制的节点，不是默认全部开启。

共同尾段 `0x180c50285..0x180c50315`：AlignToBayer → LensLight → 条件 ResamplingPrefilter → Resampling → BuildChainPostResampling。ResamplingPrefilter 在 `UseEWA` 返回 false 时加入。部分诊断输出、斑点构建调用会提前返回，不能套用此尾段。

证据：`native/chain-build-named.asm`、`native/chain-raw-named.asm`。

## 3. PostResampling 的 ColorManagement 与独立 Levels 路径互斥

`BuildChainPostResampling` `0x180c50380`：先加 ArtEffects；`param+52432<700` 才加 ShadowHighlight；LocalToneMapping 由 MustRun 控制。

随后 `0x180c50436` 检查 `param+52440`：

- **等于0**：加入 ColorManagement；输出类型3到此提前返回。
- **不等于0**：加入 ApplyExposure，再根据诊断输出类型依次选择 ApplyLevelsSeparate、ApplyLevelsCommon、GradationCurves、ApplyTargetLevelsCommon，中间可提前返回。

因此“ColorManagement 后再 ApplyExposure/Levels/GradationCurves”不是此处普遍存在的顺序。正常 ColorManagement 会在内部融合相应 LUT，而这些独立节点是另一条条件路径。

随后 ColorBalance 由 MustRun 控制。锐化版本 `CImgOpUnsharpMaskLinear::RunVer`、`u16(param+4072)>0`、另一个 RAW 虚函数结果共同决定：

- 某分支为 ApplyICCOut → AntiColorAliasing → UnsharpMask。
- 另一分支为条件 AntiColorAliasing → UnsharpMaskLinear，ApplyICCOut 之后在不同位置插入。
- Clarity 在 `param+52432>=800` 与 `<800` 的位置不同；Grains 由 MustRun 控制，并非“CCD 默认加颗粒”。

这意味着不能只凭一个操作名称断定输出 ICC 永远早于或晚于所有锐化。报告保留这些条件，不把未解码字段擅自命名为 UI 开关。

输出类型的尾部分派也已读取 `0x182872588` 跳转表。类型1进入8位输出段：若 PrintSharpening::MustRun 为真，Watermark16 → PrintSharpening → Dithering；否则 Dithering → Watermark8；然后按目标 ICC 的数据空间可转 Grey8/CMYK8。类型2有独立16位尾段。显示路径可加 ApplyScreenICC/Dithering/ApplyAlpha，和磁盘输出路径不能混合比较。JPEG 编码器本身不在本范围内，不能声称这些节点已经证明具体 JPEG 子采样/熵编码设置。

证据：`native/chain-post-named.asm`，特别 `0x180c50432..0x180c5053b`、`0x180c50565..0x180c507ba`、`0x180c508f2..0x180c50b99`。

## 4. ColorManagement 内部的真实调用顺序

`CImgOpColorManagement::Run` `0x1809c69f0`，对有效输入执行：

```text
若 param+52436 == 2：applyFilmNegativeConversion
applyCameraMatrix
applyLocalExposure
applySaturation
若 param+52424 >= 2011：applyFilmcurve
applyColors
若 outputType != 3：applyPostCurveMasks
```

`applyCameraMatrix` `0x1809c7930` 从 `POColorManager::Get16bitLUTs` 返回的结构偏移192读取3×3矩阵，扩成3×4，调用 `ippiColorTwist_32f_C3IR` 对三通道浮点缓冲原位处理。这里不是“找到矩阵名称”而已，能看到实际 IPP 算子调用。

`applyColors` `0x1809c6cb0` 从 LUT 结构偏移8/16/24取三张16位表；普通分支对各通道值索引查表。输出类型3传入特殊标志，走复制分支。输入浮点先视其 scale 条件进行缩放/32f→16u转换；因此这些表不应被描述为独立于浮点量程、无条件对归一化 RAW 施加的曲线。

曲线处理的 Run 调用目标为 `0x1809ca760`；公开符号 `applyFilmcurve` 位于另一个含CPU分派的入口 `0x1809d1410`。两段呈现相同的LUT/矩阵处理结构，编译器版本化关系属于推断，不能把前者写成已观察到直接调用后者。已见 `generateFilmcurveLUT` `0x180731fe0` 使用 POGradationCurve 建立 CSpline，在0..1等间隔采样并乘65536，供浮点通道处理；新引擎实际还结合颜色空间变换和插值，不能直接用一张8点的 per-channel 线性插值替代并称像素一致。

证据：`native/color-run-named.asm`、`native/output-extra/0x1809c7930.named.asm`、`0x1809c6cb0.named.asm`、`native/focused-asm/0x180731fe0.named.asm`、`0x1809d1410.named.asm`。

## 5. Gamma1dot8：原厂代码存在两种互斥编码函数

`POColorManager::Gamma1dot8` `0x18072f980` 实际对有限实数的行为为：

```text
x <= 0             → 0
0 < x <= .01947    → 3.852099895477295 * x
.01947 < x <= 1    → 1.0750000476837158 * sqrt(x) - .07500004768371582
x > 1              → 1
```

有 SSE 与 AVX/FMA CPU 分派；两者数学结构一致，舍入细节可不同。**这不是 pow(x,1/1.8)**，也不是 sRGB OETF。常数原始 PE 地址/字节/float 值已保存在 `constants-and-switches.json`。

真实调用点 `generateAllCMLUT` 内部 `0x18072e3e4..0x18072e59b`：

- LUT 参数字节 `+140 != 0`：对当前已经过前段 spline 处理的非负值调用上述 Gamma1dot8，并可 Clamp16Bit 保存。
- `+140 == 0`：改走 `powf(max(0,x),0.5555555820465088)`；指数原始常量地址 `0x18278f2f8`。

这个字节在 `prepareColorLUTs` `0x1809cd7a4..0x1809cd800` 中由处理参数 `+1204!=0` 得来；若存在 RAW 对象且其虚函数槽1240返回真，则清零。尚未把该虚函数绑定到所有 LightPhase 实例，因此**不能宣称这台机器必然用近似 Gamma 或必然用纯1/1.8幂**。需要继续跟踪用户会话参数，而不是根据函数名选一个实现。

本证据已把编码连接到 `generateAllCMLUT` 生成的通道曲线与实际 `applyColors` 查表、再到后续 ApplyICCOut；但原厂将曝光、levels、film与用户曲线多次折叠进 LUT，而且有引擎条件分支。本范围不足以把整段精准化简为“线性 RAW → 某固定 gamma → ICC”，也没有证明仅喂给输入 ICC 一组线性值就与原厂一致。

## 6. ApplyICCOut 真的调用色彩管理，而不是给 JPEG 贴标签

`CImgOpApplyICCOut::Run` `0x1809164d0`：输出类型3、14..18先走复制旁路；普通彩色分支从处理参数 `+1968` 和 `+1976` 取 profile 指针，构造两个 profile 的列表，调用 `CColorTransformCache::ApplyColorProfile` `0x180782c80`，并传入参数 `+4064/+4068`。这证明这里实际转换像素，而不是仅写 metadata。

`+1968` 对象的数据空间为 Gray 时另走灰度分支。两个指针分别由哪些具体 UI/source/working/output profile 填入、intent/额外参数的枚举，需要结合参数初始化代码核对，不能只凭列表位置假定。四个 LightPhase ICC 资源的 RGB→Lab 结构和输出 recipe 的 sRGB/AdobeRGB 设置是互补证据，不是本机某次运行的 profile 指针快照。

证据：`native/icc-output/0x1809164d0.named.asm`，特别 `0x1809164fc..0x18091661b`；参数初始化见主调查 `native/icc-output-params/0x1809d0370.named.asm`。

## 7. Auto/Film Standard 和私有 profile 字段的边界

资源报告已同步纠正：FCRV v4 的 label 后是**16字节** `flags:u32,flowAdjust:f32,sensorType:u32,productID:u32`。Auto=35 与 Standard=3 差值32确实是 CurveFromICC；二者只在点集上相同，不能说行为必然相同。

`SettingsToSettingsExFilmCurve` `0x1808d6fd0` 在 CurveFromICC 为真时调用当前输入 profile 的 `GetP1FilmCurveName`，有效名称可导致从缓存/同目录 `.fcrv` 替换；无名称或加载失败则保留原曲线。调用最终将科学曲线标志写入 settingsEx，详情见 [资源报告](C1_COLOR_RESOURCES.md)。

主调查确认 `GetP1Matrix` 寻找 `P1MX` tag；四个 LightPhase ICC 的 tag table 均没有此私有 tag，所以不能把“引擎支持私有矩阵 getter”说成“本机 profile 内有私有矩阵”。同样，SecretSauce getter 遍历特定签名的 tag 并校验结构；本机资源缺少额外私有 tag。实际相机矩阵可能来自其他参数来源，不能从这个缺席直接推断矩阵恒为单位阵。

## 8. 对当前移植程序的可执行设计结论

先保留不可逆损失最小的传感器 RAW 与黑电平/校准元数据；把 WB 估计及应用、选择的引擎/插值方法、输入 ICC、film curve、输出 profile 和锐化/降噪参数分别记录。这样才能区分“颜色不对”来自中性点估计、矩阵/LUT、重复 gamma、错误曲线还是输出色域。

离线兼容模式应支持同一 RAW 固定 WB、显式选择 LightPhase 输入 ICC 与 Film Standard；Auto 必须遵守 CurveFromICC fallback，不能只按文件点集去重。Gamma 的近似段与纯幂分支应分别保留，在确认实际选用字段前不擅自简化。用同一张 RAW 的原厂16位输出作基准后，才将经验证的组合 LUT 部署 GPU。

目前已确认的是原厂程序具有上述条件链构建和具体调用，不是整个原厂显影器已被完整复刻。尚未确认本机当前选中的 Bayer 算法、实际引擎年份/版本字段、完整 spline/film 内核、ICC输入编码域的所有条件以及像素级原厂对照结果。所有结论保持静态证据边界，不声称获得“逐像素一致”或以主观偏色代替“CCD味”。

## 9. 补充：已抽取与实际类构造器绑定的原厂 OpenCL 源码

限定读取两个实际构造器引用，未扩大到所有内核。原文保留混淆变量、空白和宏，不作重命名或“还原源代码”的宣称；它们本来就是 DLL 中 NUL 结尾的明文源码字符串。

| 原文 | PE 虚拟地址 / 文件偏移 / 长度（不含 NUL） | SHA-256 |
|---|---|---|
| `native/output-opencl/0x182726960.cl` | `0x182726960` / `41047904` / `32901` | `0f29573affd6a3affdf025b810b94db641ad0324246b436b34a95eb66a642828` |
| `native/output-opencl/0x1827f4440.cl` | `0x1827f4440` / `41890368` / `12063` | `082b5ff8af651863e50bac5f63183a6d940f32645756be30d332b09e921490be` |

原文和精确偏移 manifest 位于 `evidence/c1-color/native/output-opencl/`。复现：`python3 evidence/c1-color/native/output-opencl/extract_selected_sources.py`，脚本先验证整个 DLL SHA，再用 PE section 映射精确抽取两个字符串。

### 9.1 曝光处理类及 Gamma 两支有原厂 OpenCL 文本佐证

`CLKernelApplyExposure` 构造器 `0x1800084c0` 在指令 `0x180008521` 将第一段源码地址作为基类构造器参数传入；随后循环创建21个子 kernel（index0..20）。其 `Build` `0x180008d20` 在 `0x180008e0b..0x180008ea5` 实际拼接：

```text
#define z3dbd1ff682 <子kernel index>
<原始源码>
```

然后通过子对象虚函数执行 build。故源码中的 `#if z3dbd1ff682==...` 是真正被这个构建器选择的变体，不是仅从全 DLL 搜索到一个无归属的 `__kernel` 字符串。宿主诊断名称是 `ApplyExposure`；源码入口名称为混淆后的 `z5a01a3b6f8`，本范围不推断宿主名到混淆入口名的完整映射机制。

已精读且可复现的两个变体：

- **index3，源码行158..189**：参数为 `global float* input, global float* output, int8 region, int inputStride, int outputStride, int mode`。region 的 s2/s3 是边界宽高，s45/s01分别参与源/目标偏移。`mode>0` 执行 `.01947` 阈值的 `1.075*sqrt(x)+(1−1.075)` / `3.8521*x` / 0 分段；`mode<=0` 执行 `pow(max(0,x),1/1.8)`。这直接佐证第5节汇编中的两个条件编码方案。**GPU此文本没有CPU函数的 x>1 输出1的上限分支**，不能声称二者对任意超范围输入逐位等价。
- **index6，源码行219..228**：同样的平面浮点 input/output、region和两个stride，加一个 `float gain`，像素执行 `output=input*gain`。这是可直接移植的标量曝光增益算子，但此处未追宿主把 EV 转成 gain 的具体公式，不能仅凭该参数就说它等于 `2^EV`。

源码还包含 float16 矩阵和带导数的 cubic spline 计算，说明原厂 GPU 路径具有可读数学表达式；本次没有把未绑定的其他 index 擅自命名为 FilmcurveV9。

### 9.2 ColorManagement 的 GetCLKernel 有实际构造引用

`CImgOpColorManagement::GetCLKernel` `0x1809d0520` 在 `0x1809d055f` 创建 `CLCMKernel`（构造器 `0x1809d05a0`），该构造器 `0x1809d0908` 等五处引用第二段原文，并以 `ApplyColors` 作为宿主名称。它构造局部参数编译宏 `z93a6893130` 的0/2/4/8/16变体；`Build@CLCMKernel` `0x1809d29f0` 确实依次调用5个子 kernel 的 build。

第二段实际入口为 `zefe087aadc`，源码约行111开始，参数原型包含：浮点4通道输入、ushort4输出、region/stride、三张 global ushort LUT、float16矩阵、float4控制参数、一个 global float4 spline数组及点数、饱和度控制；局部调整宏大于0时附加 mask字节数组、偏移/步长与权重向量。

可直接从文本确认的顺序为：可选倒数式负片变换 → 矩阵 dot products → 可选基于mask的 `exp` 曝光乘数 → 可选 RGB↔HSV 饱和度 spline → 总体 scale → 可选局部饱和度 → `convert_ushort4_sat_rte` → 各通道查三张16位LUT → 可选后曲线局部对比/亮度处理 → 输出。这个顺序与CPU ColorManagement的矩阵、局部曝光、饱和度、通道LUT分层相呼应；**没有在该源码范围中证明V9专用filmcurve插入位置或所有CPU/GPU细节完全等同**。

实际参数的物理含义只在可以从运算确认的层面命名；例如 float16 的前三个 float4 被 dot 后产生RGB，确认为矩阵。其余混淆字段尚不强行套 UI 名称。至此已有两个带原厂宿主引用的 GPU 源码证据，但尚未执行这些内核，也未在 ARM 上编译或部署原厂兼容实现。
