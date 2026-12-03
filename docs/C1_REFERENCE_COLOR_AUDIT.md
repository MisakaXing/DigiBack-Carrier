# Capture One 对照图与新照片颜色审计

2026-10-24。范围仅为本工作区与用户已指定的 `xian-2` 文件夹；未启动 Capture One，未修改 RAW、Qt 或 ARM。先复核 [C1_RAW_CALIBRATION.md](C1_RAW_CALIBRATION.md) 与原厂资源 inventory，再独立检查文件来源和新拍照片的线性数据。

## 对照图结论

**没有找到可验证为 Capture One 最终导出的 JPEG / RGB TIFF。** 这不代表用户没有其他导出图；对于没有 Software / XMP / 来源记录的文件，也不能只凭缺少元数据断言它不是 Capture One 输出。

本次 `rg --files --hidden --no-ignore` 完整枚举两处根目录，检查148个 JPEG/TIFF 的实际格式、尺寸、通道、Exif Software、相机字段、ICC 描述/哈希和文件内 Capture One 名称。没有文件带 Capture One Software 或名称证据。完整清单在 [raster-inventory.json](../evidence/c1-color/reference-audit/raster-inventory.json)。

|类型|数量|证据与使用边界|
|---|---:|---|
|有显影 JSON 侧录的工程 JPEG|59|侧录明确 `render_complete`、RAW SHA、Qt/GPU renderer；不能作为原厂输出|
|明确 dcraw 显影的 RGB TIFF|12|Exif Software 都为 `dcraw v9.26`；包括 `reference-native.tif`、`reference-auto.tif`|
|单通道16-bit TIFF|4|`I;16`，3120×2060；不是全彩显影照片，不应因 `.tiff` 后缀当成 C1 输出|
|IIQ 内嵌预览的 JPEG 转存|1|见下述精确重编码校验|
|名为 LibRaw 对照的历史图|1|无软件标签；保守标记为历史名称来源，不能升级为 C1 参考|
|软件自带图片|6|安装包/工具目录中的界面素材|
|未有充分显影来源证据|65|其余截图、工程资产与无标签图；不臆断来源|

具体例子：

- `xian-2/outputs/color-audit/reference-native.tif`：RGB 3072×2047，Software=`dcraw v9.26`，输出 ICC 为 `sRGB gamma 2.222 toe slope 4.5`（496字节）。相机 Make/Model=`Phase One / LightPhase` 只证明源相机信息，不证明渲染器。
- `xian-2/lightphase-python/reports/capture-iso100/LightPhase-BB010542-ISO100.IIQ.tiff`：单通道 `I;16`，无输出 ICC、无 Software；不能拿它当彩色 TIFF。
- `artifacts/wb-review/reference-embedded.jpg`：512×341。它并非 IIQ 中原样存储的 JPEG；**用 Pillow 把原 IIQ 外层 TIFF 的 RGB 预览按 JPEG quality=75 保存，所得文件与它逐字节相同**（SHA256 `4d82c32c6cf57cd495794a826efac07a0cf660386ed2148d3009e96c13920a10`）。因此已确认它是内嵌预览的有损转存，不能当成 C1 全分辨率成片。外层预览另存为 [iiq-outer-tiff-preview.png](../evidence/c1-color/reference-audit/iiq-outer-tiff-preview.png)，仅供观察预览本身。

四份原厂 LightPhase 输入 ICC 与 `.fcrv` 的确存在，但资源存在不能替代同 RAW 的原厂渲染基准；执行顺序和输入数值域仍应由 native 分析确认。

## 新 RAW 与修复图身份

输入 `artifacts/wb-blue-review/sensor-u16le.bin` SHA256 为 `0dd8896fd45df6560024e0823d4f324a6686ff9b209257ee5fc5596f6b39418c`。它与 `arm-fixed.jpg.json`、旧 `developed.jpg.json` 所记录的源 RAW 完全一致。因此这两张工程输出可以作同源前后比较。

本次独立实现当前 shader 的左侧光学黑估计、GBRG 双线性插值、WB、camera→ROMM→sRGB 矩阵、固定报告曝光、限幅和 sRGB 编码，并对比 ARM JPEG。CPU 重建与 JPEG 的通道平均绝对差为1.54/255，99%分位差7/255；其中包含 JPEG 损失与 GPU 浮点误差。这只核对当前工程管线，不证明它等于 Capture One。

统计可重现于 [color-statistics.json](../evidence/c1-color/reference-audit/color-statistics.json)。

## “红色偏重”能从图中证明什么

同 RAW 从旧 camera-auto 换成 GI 后，R 增益 `1.39875→1.45708`（+4.17%），B 增益 `1.17990→1.08554`（约−8.00%）。自动亮度也从 `1.05942→1.24538`（约+17.55%）变化。因此画面同时经历白平衡与曝光变化，不能只归因某一项。

下表为**相同坐标区域** JPEG 通道中位数。坐标采用原始3072×2047输出方向，ROI完整记录在 JSON。

|区域|旧输出 R,G,B|修复图 R,G,B|可以解释的事实|
|---|---|---|---|
|全图|116,138,153|138,151,154|原先蓝色占优明显减弱；全图统计不能给出绝对白平衡真值|
|候选混凝土表面|122,148,162|145,161,162|该区域仍偏青；材质/光源未标定，不能把它自动定为灰卡|
|红色漆墙|177,154,172|203,167,172|红色相对更明显，符合用户对红色变重的观察|
|青色漆墙|57,139,163|84,152,164|彩色材质，不能用作中性目标|
|树叶|74,100,105|91,109,105|树叶也从偏蓝向偏暖方向变化；不能用其均值强迫灰世界|
|未验证的天空|208,225,245|243,244,245|这只描述像素，**天空不是已标定中性目标**，不能用它证明 GI 是正确白平衡|

因此可以确认“红墙相对旧图变暖、红更显眼”，但仅凭这张未知材质/光源的照片无法量化绝对红偏，更无法推导应统一减多少红。全局均值/中位数也不支持把当前照片简单描述成所有区域都红。

## 矩阵与硬截断的实际影响

当前两级矩阵相乘为：

```text
 3.964750  -2.893485  -0.071259
-0.622309   2.162852  -0.540548
-0.020015  -1.051610   2.071625
```

它对相机通道差异和 WB 误差很敏感。这里是在审计当前实现，并未证明应把该矩阵和原厂 ICC 串联；串联可能重复转换，应以 native 调用与资源数值域为准。

独立重建修复图得到：

- 转换后、输出限幅前，R/G/B 超过1的像素分别约 **0.984% / 0.0306% / 1.149%**。
- R/G/B 小于0分别约 **0.0481% / 0% / 0.0118%**。
- WB 后在相机域先碰到白值上限的 R 像素仅约0.000366%；G/B为0。
- 上述红墙 ROI 的三个通道均无低于0或超过1的像素，**该处红色更重不能直接归因于硬截断**。

当前确实缺少原厂 gamut/色彩 LUT 与基础曲线的行为，但这张照片上的红墙不能作为“高光截断把红推重”的证据。硬截断更应在高饱和目标与高光过渡中专门测量。全图1%暗部 JPEG 分位数仍为 `[66,89,89]`，缺少深黑层次的观感也值得分开处理；没有已知黑目标时不能每张把最暗像素强压为0冒充传感器校准。

## 下一步比较边界

1. 优先把已恢复 ICC / Film Standard 的输入域、输出域、与 WB/曝光的顺序落实；不要在未确认的矩阵后直接叠加输入 ICC，也不要用“CCD味”作为加红、加蓝或强饱和的依据。
2. 同 RAW 对比时先固定 WB 和曝光，再独立替换色彩/曲线。当前换 WB 同时改变自动曝光，会掩盖是色相、明度还是饱和度变化。
3. 当前无可验证的 C1 全尺寸导出基准；可以继续实施有证据的阶段，但成片应标明近似，不能用内嵌小预览或 dcraw TIFF 宣称数值匹配 C1。
4. 最有价值的基准是同 RAW 的 Film Standard 与 Linear Response、固定 WB/曝光、明确相机输入 ICC、16-bit sRGB TIFF。未来实拍可加入灰卡与色卡；不把未标定天空、墙面或树叶当成已知中性物。

复现：使用包含 `numpy` 与 `Pillow` 的 Python 运行 `tools/diagnose-color-reference.py`。脚本只读输入，并把清单及统计写入 `evidence/c1-color/reference-audit/`。
