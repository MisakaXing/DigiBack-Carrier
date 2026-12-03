# LightPhase 白平衡、单台校准与红偏：追加原生证据

2026-10-24。目标为同一份已验证 PDB GUID/age 的 Capture One 9 `ImgCoreDll.dll`，SHA-256 `8dc3788fa14ec1c1f3fee552a0a2d2a358aeeba807d4cfe3c9da87815937fe62`。本轮只读原 DLL、IIQ 与现有工程，未改 Qt、ARM 或采集状态。

**本台 BB010542 缺失 temperature-calibration 并不能解释红偏：实际对应系数为 `[1,1]`。也没有证据支持把全部白平衡增益取倒数，或统一再除一次样片 as-shot WB。** 当前工程线性颜色矩阵对红通道估计误差敏感，自动白平衡输入代理也尚未对齐原厂，二者应分别检查。

## 新实际 REA 结果

从原 PE 按 PDB 函数 VA 提取未经改动的字节切片；[证据目录](../evidence/c1-color/wb-domain-followup/) 保留源文件偏移、原文件 SHA、切片 SHA、完整工具 JSON、伪代码与汇编。`integrity.json` 验证所有切片与原文件逐字节一致。

|函数|原始 VA|新增成功 REA Evidence ID|
|---|---|---|
|`CPhaseOneImageRep::GetNamedAdjustedWhiteBalances`|`0x18060eee0`|`ev_a0eb40c87bd2f4a6dfed770295e0c5e10f21f9b8310070380cdefe21f168f72a`|
|`CPhaseOneImageRep::FetchCalibrationDataTemperatures`|`0x18060ed80`|`ev_286e646ecc1a277f2b49f7b2443e9b3e3b437415b3e93198af4f160cb6428bf1`|
|`CImgOpUnApplyWhiteBalance::Run`|`0x1809239b0`|`ev_657cd6d7b6131bcc5127c98646f78b785614712ad72298326391e5caca0267ad`|
|`CTileExecutionManager::SetSourceFromQuality`|`0x180cea250`|`ev_d05e2e8963f446063ad724bb7a5c82b5bf873a2d50e7a871fe5ac5d990751b37`|

`WhiteBalance_t::Normalize` 另有成功结果，见 `normalize-pseudo.json` 与 `rea-evidence-index.json`。全部活动原生会话已关闭。限定切片缺少外部函数/数据，REA raw loader 选用 generic gcc ABI；原程序是 Windows MSVC x64，所以伪代码签名和外部调用参数不能直接采用。以下事实都重新对应原始机器码或文件常量。

## 1. 命名预设确有额外单台校准，但本样片没有该校准

原厂 `GetNamedAdjustedWhiteBalances` 先通过相机虚表取命名列表，再加载单台标定。`0x18060ef94` 调用匹配 PDB 的 `std::operator!=`（`0x1803b42e0`），比较字符串位于 `0x1827550b8` 的 **`shot`**。非 shot 项执行：

```text
R_adjusted = R_named * image.red_scale   // image + 0x2d0
G_adjusted = G_named
B_adjusted = B_named * image.blue_scale // image + 0x2d8
```

shot 项不重复乘该校准。`AdjustRedWhiteBalance` (`0x18060f0b0`) 与 `AdjustBlueWhiteBalance` (`0x18060f0e0`) 也分别直接乘这两个字段。

`CPhaseOneImageRep` 构造器 `0x18060b5a0` 在 `0x18060b5f4..b60d` 将两个 double 明确初始化为 **1.0**。`FetchCalibrationDataTemperatures` 通过相机虚表 `+0x1f0` 取校准；`GetCalibrationData` (`0x1806102b0`) 的实际 `0x180610315` 读取 IIQ MakerNote **0x110**。

`CCalibrationData::DecodeTag` (`0x1807635e0`) 由 PE 真实跳表 `0x1827934c0` 分派；[跳表解析结果](../evidence/c1-color/wb-domain-followup/calibration-tag-dispatch.json) 确认：

|0x110内部tag|数据位置|解码后字段|有效标志|
|---|---|---|---|
|`0x41c`|payload 的两个 f32|`CCalibrationData+6397/+6401`|`+6098`|
|`0x414`|payload+2 的 u16 version=4；R/B f32 位于 payload+76/+80|`+6497/+6501`|`+6099`|

Fetch 优先用 `+6099` 路径，再用 `+6098`，均无效则保持构造器的 `[1,1]`。注意这里内部 tag 是 **0x110 blob 自己的目录项**，不能和外层 IIQ tag 混用。

对文件夹内 `无题会话15739.IIQ` 已重新完整解析。其序列号 BB010542、0x110 SHA-256 `e2562ac312d0fde38d39707ee71ab6851786ac49416dba26b943db3b8a4969f0` 与部署 profile 一致；14项内部目录为：

```text
404,405,406,407,402,408,400,401,401,401,401,401,401,40b
```

没有 `0x414`、`0x41c`。因此从这份真实校准静态恢复的有效 red/blue scales 为 **1.0、1.0**。可复现脚本和完整结果：[read_sample_calibration.py](../evidence/c1-color/wb-domain-followup/read_sample_calibration.py)、[sample-temperature-calibration.json](../evidence/c1-color/wb-domain-followup/sample-temperature-calibration.json)。这不是运行原 DLL 后读取对象，而是机器码分支与实际标签的联合重建；没有用猜测数值补齐。

## 2. as-shot、归一化、撤销白平衡具有不同语义

`CPhaseOneImageRep::GetWhiteBalance` (`0x18060ec20`) 读取 **0x107** 的三个 float，逐项以 1.0 作下限后写入 `WhiteBalance_t` 的 double R/G/B 字段。该函数没有取倒数、没有矩阵乘法，也没有自动 G 归一化。本样片 `[1.25,1,1.60000002384]` 不受该下限影响。

独立 `WhiteBalance_t::Normalize` (`0x18048ca60`) 执行的确切操作是：

```text
R = R/G
B = B/G
G = 1
```

`POColorManager::GenerateWhiteBalance` (`0x18072bf30`) 保存传入三个增益，额外负曝光参数只产生所有通道共有的 `2^parameter` 倍率；它不改变通道比例。`GenerateCameraWhiteBalance` (`0x18072c000`) 另存 as-shot 三元组，两组状态不能因名称相似而无条件相乘。

`CImgOpApplyWhiteBalance::SetParameters` (`0x180920c10`) 从共同参数 `+1032/+1036/+1040` 复制增益；`ApplyWhiteBalance::Run` (`0x180920e10`) 在相应 RGB 路径读取这组三元组乘像素。新 REA 复核的 **UnApply** worker 则清楚逐通道相除：`pixel.R/=gain.R` 等。它是撤销已施加白平衡的独立处理节点；不能据它存在便把最终 UI 预设全数倒置，也尚未证明当前 LightPhase 的所有分支都会经过它。

## 3. 原厂 AWB 源图比先前报告更明确了

原厂 `GetAutoWhiteBalanceV2012` (`0x180ce63d0`) 在 `0x180ce64fa..6505` 调用 `SetSourceFromQuality` 时，settings 指针传 **NULL**、quality 传 **2**。本轮成功 REA 并结合汇编确认：在这个 NULL-settings 路径，quality 不会被需要 settings 的缩放条件改写，进入 `acquirePreview0Data` (`0x180cdea20`)；随后通过 `getBestPreviewLevel` 选择缓存代理。AWB 最终取 `currentProxyPreview+24` 的 RGB buffer，再执行已恢复的 9-tap 平滑和 10×10 梯度统计。

`loadPreview0` (`0x180cdee10`) 通过 proxy loader 虚表读取；原厂 `CProxyFileBase::loadPreview0` (`0x180c6bc70`) 可选择 Huffman decoder 或 `LoadSturdyJPEG`，与直接从实时 Bayer 每个 2×2 合成 RGB 的工程代理不同。

### 追加追踪：LightPhase 代理没有先施加成片白平衡或 ICC

进一步完成三个真实 REA 查询，完整证据保存在 [proxy-rea](../evidence/c1-color/wb-domain-followup/proxy-rea/)：

|实际函数|REA Evidence ID|
|---|---|
|`CImgOpCreateBaseProxy::Run`，`0x18083ee10`|`ev_5ba79abb2e819071f08e339d14932e9de29d222a90c837bf0bf29dcdc4942cbc`|
|其中 LightPhase 路径的 OpenMP worker，`0x1808408dc`|`ev_35346fa1f010ee8a16590d9e19fed61e4baaa19938651ccf6b3a4cbf3155b321`|
|`CProxyFileBase::LoadSturdyJPEG`，`0x180c63fc0`|`ev_9ce268d2469998b2bfa5b7cb68e43c136b73673090d3288188ce54deaf3d342e`|

创建链证据：`CreateFileProxy` (`0x180ccda90`) 把 outputType 设为5，采用默认 process settings；`COperationChain::Build` 的该分支只添加 **CreateBaseProxy**（`0x180c4d399..d3a9`），没有经过最终 ApplyWhiteBalance、ColorManagement、Film 或输出 ICC 节点。

`CreateBaseProxy::SetParameters` (`0x18083ed60`) 将三个内部 double 缩放值设为1；`Run` 针对 Bayer 输入按 CFA 排列调用面积重采样 worker。LightPhase 真实虚表 `0x182f7d088` 的 `+0x4f8` 与 `+0x4d8` 均指向 `0x180029b70`；该函数实际是 `xor eax,eax; ret`。因此 LightPhase 选择 `0x1808408dc` 分支，且**跳过末端可选 ApplyColorProfile 分支**。这里依据虚表/机器码排除了其他相机路径，未把可选分支当成所有机型事实。

SturdyJPEG 是自定义代理压缩：`SaveSturdyJPEG` (`0x180c58530`) 明确要求 pixel format=3 的 RGB16，文件头是 `SJPG`、`0xCAFEBABE`、188字节头。读回时的 `apply_chrom` / `apply_gain` 属于多分辨率色度/增益数据重建，**没有读取 camera as-shot 或 WB 设置**。`LoadSturdyJPEG` 最后从重建 float 直接截断转换为交错 RGB16（`0x180c64c06..64ed9`）；该末端没有 gamma、白平衡或颜色矩阵运算。

所以针对已追踪的 LightPhase 路径，AWB 前并不存在“撤销成片 WB/ICC”的必要步骤：**输入是尚未白平衡的 camera RGB，保持 16位传感器数值尺度**。白平衡和输出颜色处理是在真正显影时进行。`UnApplyWhiteBalance` 是另外的撤销节点，本路径没有证据表明它夹在 proxy decode 与 AWB 之间。

这也收窄了与当前工程的差异：**未白平衡 Bayer 2×2 生成的 camera RGB，本身与原厂 AWB 色彩域相容。** 不应把“代理生成路径不同”误解成要先转 ROMM、先施加 daylight，再做自动估计。差异主要是使用哪些像素、空间平均/校准、量程及代理编解码误差。

### 可独立实现的 LightPhase 代理数学

原厂 worker `0x1808408dc` 的标量尾部 `0x1808413ae..41481` 明确产生：

```text
每个2×2 CFA单元（按实际CFA找到各位置）：
  cell.R = raw.R
  cell.G = floor((raw.G0 + raw.G1)/2)
  cell.B = raw.B

给定已按CFA配对的 cell 网格和目标宽高：
  stepX = floor((sourceWidth/2) * 65536 / targetWidth)
  halfX = stepX >> 1
  startX = stepX * outputX
  endX = startX + 2*halfX - 1
  firstX = startX >> 16
  lastX = endX >> 16

每个覆盖到的cell，横向权重：
  若 index==firstX: ((startX & 65535) XOR 65535) >> 12
  否则若 index==lastX: (endX & 65535) >> 12
  否则: 16

纵向同理，weight = weightX * weightY
  output.channel = trunc(sum(weight*cell.channel)/(sum(weight)+1))
```

first 与 last 恰为同一格时，原始标量分支优先 first；分母的 **+1** 也是真实机器码，而非普通 box average 的推测。这些权重对三通道相同，没有引入日光预设或相机色彩矩阵。输出依旧是 RGB16，不是0..1浮点，也不是 sRGB gamma 编码。

已提供独立可执行参考 [proxy_reference.py](../evidence/c1-color/wb-domain-followup/proxy_reference.py)，实现 CFA 单元和该面积权重公式；常量画面/中性轴检查通过，结果见 [proxy-reference-checks.json](../evidence/c1-color/wb-domain-followup/proxy-reference-checks.json)。该参考只用于验证恢复的数学，没有执行原 DLL，没有模拟全部原生整数溢出情形，也没有冒充 SturdyJPEG 端到端复刻。

工程可以用完整区域平均生成代理，避免稀疏抽样与细纹理/灯光发生混叠，然后保持 camera RGB16 接已恢复的9-tap及tile梯度算法。仍需明确代理分辨率与实际 CFA/crop，并按上游状态应用传感器校准；已有 factory-processed RAW 不应重复扣黑。未获得同 RAW 的原厂 `.cof` 缓存对照，SturdyJPEG 的实际压缩偏差及全部上游空间校准仍未量化；这些残差不构成再施加/撤销 WB 的证据。

## 4. 对当前红偏最有帮助的数学检查

本台 `camera→ROMM` 矩阵三行和都约为1；它把相机白平衡后的中性 `[1,1,1]` 映为 ROMM 中性，而不是隐含另一次 as-shot 校正。

工程当前矩阵组合 `ROMM→linear sRGB * camera→ROMM` 的第一列为约 `[3.96475,-0.62231,-0.02002]`。在相机中性点只把 R 增益提高10%，经现有组合后，中性 RGB 从约 `[1,1,1]` 变为：

```text
[1.39648, 0.93776, 0.997998]  // sRGB线性域，尚未gamma/限幅
```

这表明较小的红增益估计误差会被色彩变换明显放大；过亮后硬剪还可能继续改变观感。完整矩阵与纯数值敏感性结果见 [matrix-wb-sensitivity.json](../evidence/c1-color/wb-domain-followup/matrix-wb-sensitivity.json)。这是误差传播示例，**不是本次照片实际误差测量或根因定案**。

可落地的处理原则：使用固定光源预设、同 RAW 和同一中性区域隔离检查 WB；记录 WB 前后相机 RGB 及矩阵后线性 RGB，首先排除 AWB 估计过大、重复 WB、Bayer 取样错位和错误矩阵输入域。若选择原厂 Auto，应继续补齐真实代理和原厂先验/校准；若保留 GI，应保持独立算法命名。现有证据不支持凭红偏直接更改本台名义预设或把所有增益倒数。

