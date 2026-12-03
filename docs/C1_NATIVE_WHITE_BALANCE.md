# Capture One 9 原厂白平衡：静态代码复核

> 2026-10-28 更新：本文保留早期调查状态。原 Kelvin/tint 与 V2012 完整数学现已移植并用原始指令输出核验；修正和准确范围见 [最新数值对照](C1_AWB_EXACT_FOLLOWUP.md)。

2026-10-24；目标为用户提供的 Windows `ImgCoreDll.dll`。本报告基于匹配 GUID/age 的原厂 PDB、PE 文件的真实汇编和只读常量解析。没有执行 DLL，没有启动 Capture One，没有修改 ARM 或主程序。静态结论不能等同某次真实照片处理的运行记录。

## 结论

原厂可识别的 **V2012 自动白平衡** 是“平滑后的 RGB 图像→10×10分区→带筛选的8阶梯度统计→相机命名白平衡/Kelvin先验约束→置信度混合→温度/色调修整”。它不是当前代码的 Grayness Index，也不是全图灰世界。

LightPhase 有专用 Kelvin 固定点表；原厂把自动结果映射到相机专属 temperature/tint 空间，再作先验选择与修整。单独读取 IIQ `0x107` 只能得到一张照片的 as-shot 增益，不能得到上述自动过程。

白平衡产生的主要结果仍是 camera RGB 增益，最终“Capture One 风格”还依赖后续相机 ICC、基础曲线和输出流程。不能把某个固定 WB 或人为加蓝当作完整复现。

## 目标与证据身份

|文件/函数|身份或地址|
|---|---|
|`ImgCoreDll.dll`|SHA256 `8dc3788fa14ec1c1f3fee552a0a2d2a358aeeba807d4cfe3c9da87815937fe62`，image base `0x180000000`|
|`ImgCoreDll.pdb`|SHA256 `997fcfbf6abced036986b01048d9d42514032ab8740c1e468d8d0b3a112003da`，GUID/age匹配|
|`CTileExecutionManager::GetAutoWhiteBalanceV2012`|`0x180ce63d0`|
|`CTileExecutionManager::GetTileWhiteBalanceV2012`|`0x180ce86d0`|
|`CPhaseOneLightPhaseImageRep::GetKelvinFixPoints`|`0x1806210b0`|
|`POColorManager::GenerateWhiteBalance`|`0x18072bf30`|
|`POColorManager::GenerateCameraWhiteBalance`|`0x18072c000`|

完整 PDB 索引：[pdb-publics.json](../evidence/c1-color/native/pdb-publics.json)。汇编文件的 objdump 顶层导出标签可能显示最近的无关 export；这里的函数身份以匹配 PDB 的实际 VA 为准，没有将误导性 `IC_StaticInit`/`LSJPEGParseHeader` 标签当作目标函数名。

原始汇编：[awb-v2012-named.asm](../evidence/c1-color/native/awb-v2012-named.asm)、[awb-tile-named.asm](../evidence/c1-color/native/awb-tile-named.asm)、[lightphase-kelvin-named.asm](../evidence/c1-color/native/lightphase-kelvin-named.asm)。常量脚本 [read_native_wb_constants.py](../evidence/c1-color/calibration/read_native_wb_constants.py) 从 PE section 映射真实文件字节，结果 [wb-rip-constants.json](../evidence/c1-color/native/wb-rip-constants.json) 和 [wb-derived-tables.json](../evidence/c1-color/native/wb-derived-tables.json)。这批衍生证据不是新产生的 REA Evidence ID，不冒充动态验证。

## 输入与平滑：先处理RGB代理，不是直接对全部Bayer求均值

`0x180ce64fa..6505` 调 `SetSourceFromQuality`，quality enum值2；随后从 source image buffer 取得 inner pointer、width、height和stride。仅凭这里不能给 quality=2赋予“全分辨率”或“最低质量”语义，也不能确定上游代理生成全部步骤。

`0x180ce74e8..75c6` 为 **16-bit、3通道交错 RGB** 输入调用 IPP 的 `ippiFilterRow_16u_C3R`、`ippiFilterColumn_16u_C3R`：

```text
9-tap kernel = [7,17,32,46,52,46,32,17,7]
divisor = 256
anchor = 4
```

核的32-bit整数直接在 PE `0x1828764a0..64c3` 读取；9项和为256。滤波排除了相应边界。`0x180ce76e4..7712` 计算 `(width−8)/10`、`(height−8)/10`，`0x180ce77b1` 调 tile worker，内外循环各10次，形成100个tile。这与直接固定间隔 Bayer 抽样不同。

## Tile worker：筛选、8阶梯度与中性置信度

以下公式是依据汇编整理的可读表达，没有声称是原始源码。令当前像素原生 RGB 为 `R,G,B`，该次传入的参考增益为 `a,g,b`；16-bit各通道值按float使用。

### 1. 偏蓝/偏绿的场景统计

`0x180ce8785..88df` 有三组明确阈值：

```text
blue_count += (b*B > 1.2*g*G && g*G > a*R && B > 4096)
green_count += 0.5*(g*G > 1.1*b*B && g*G > a*R && G > 1024)
green_count += (g*G > 1.21*b*B && g*G > 1.1*a*R && G > 1024)
```

这些标签是本报告对条件的描述，不能证明原厂把它们定义成语义级“天空/树叶识别”。这两类统计会影响后续相机先验的代价，说明自动过程对大面积偏色有专门处理。

### 2. 排除高亮、要求相邻梯度方向一致

`0x180ce88df..8914` 只在原生 `R,G,B` 都小于 **32767.5** 时继续梯度统计；这是本函数的实际工作尺度，不能直接把它写成“整只ADC只支持15位”。

`0x180ce891a..89dc` 计算右邻和下邻的差分，每个差分乘 **1/65535**。令 `dxC,dyC` 为通道C的差分。`0x180ce89e4..8a55` 要求：

```text
dxR*dxG > 0
dxG*dxB > 0
dxR*dyR > 0
dxG*dyG > 0
dxB*dyB > 0
```

因此单色边缘、方向不一致和无可用梯度的区域不贡献这部分显影光源估计。

### 3. 梯度能量比加权，而非全图均值

令 `EC = dxC² + dyC²`。`0x180ce8a6a..8bc2` 产生权重：

```text
eR = a²*ER; eG = g²*EG; eB = b²*EB
q = (min(eR,eB)+eG) / (max(eR,eB)+eG+0.0001525902189)
```

`q` 偏重在该参考白平衡下梯度响应相近的通道。`0x180ce8c1e..8c7d` 累加：

```text
SR += ER⁴*q
SG += EG⁴*q
SB += EB⁴*q
```

因 `EC` 本来是梯度幅度平方，4次幂对应8阶梯度幅度统计。`0x180ce8cfa..8d47` 输出：

```text
tile_R = (SG/SR)^(1/8)
tile_G = 1
tile_B = (SG/SB)^(1/8)
```

这个可观察结构与高阶 gray-edge 一类思想相近；这里不据公式相似就宣称原厂抄用某篇论文、具体标准实现或当前 GI 实现。

### 4. 中性色比例与无有效样本回退

该函数另在通过筛选的像素计算：

```text
n = min(a*R,g*G,b*B)/(max(a*R,g*G,b*B)+100)
neutral_sum += n²
tile_confidence = sqrt(neutral_sum/((tile_width−1)*(tile_height−1)))
```

梯度累加无效时，`0x180ce8d4d..8d9d` 回退为传入参考增益 `[a/g,1,b/g]`，并把 `neutral_sum` 乘 **0.01**。这会在后续降权，而不是无条件认为纯色/无纹理画面可靠。

## 全局AWB：相机预设、曝光信息与Kelvin约束

`0x180ce6684..673f` 先取 process settings 内字段；随后通过实际相机对象的虚表调用。针对LightPhase，读取原厂虚表 `0x182f7d088` 得到：

|偏移|真实目标|作用|
|---|---|---|
|+`0x418`|`0x180620bc0`|LightPhase `GetNamedWhiteBalances`|
|+`0x428`|`0x1806210b0`|LightPhase `GetKelvinFixPoints`|
|+`0x440`|`0x180611ad0`|PhaseOne RGB→temperature/tint|
|+`0x448`|`0x180611bb0`|PhaseOne temperature/tint→RGB|
|+`0x5a0`|`0x1806c7480`|ISO读取|
|+`0x698`|`0x1806c6f40`|Flash metadata读取|
|+`0x920`|`0x1806f0e90`|初始化KelvinConverter|

这把原先未知的间接调用收窄到实际LightPhase类；不是仅凭函数名字符串猜测。

`0x180ce670d..6801` 计算2000K、9000K的参考增益。`0x180ce6825..68b9` 可见f-number、exposure、ISO组成的 `fnumber²/(ISO*exposure)`；缺任何信息时走缺省分支。`0x180ce692c` 取命名白平衡列表，并根据 `shot`、`daylight`/`fine weather`/`direct sunlight`/`sunny`、`cloudy`、`shade`、`tungsten`/`incandescent` 等名称和闪光灯/曝光线索设置先验代价。初始代价数组32项均4，某些命名项改为1或更低。

通过tile估计后，每个tile先转 temperature/tint；超出相机预设给出的温度/色调范围会限制回区间并降低置信度，随后再转RGB。100个tile的RGB估计按 `tile_confidence` 加权求平均（`0x180ce7a1e..7b59`）。

`0x180ce7d31..7e49` 为各相机命名预设计算明确的 **log2增益比平方距离**：

```text
distance_i = prior_cost_i * (
  (log2(preset_R/preset_G) − log2(estimated_R))² +
  (log2(preset_B/preset_G) − log2(estimated_B))²)
```

选取最小距离先验。相机预设列表少于4项的分支还补充了2000..9000K范围内的固定网格候选；这里的精确分支首次静态状态与完整模型覆盖尚未运行验证。

`0x180ce81ee..82ba` 将相机先验和图像估计混合，图像估计权重：

```text
alpha = max(0.15, min(0.9, sum_tile_confidence/50))
WB = (1−alpha)*chosen_prior + alpha*image_estimate
```

最后还回到temperature/tint空间（`0x180ce8328..8401`）：可见负tint减半，某些正tint分支限制偏移，以及 `temperature = 1.02*temperature + 100` 后再转RGB。它包含可重复的偏好修整，说明“原厂自动白平衡”并非仅把全图中性色做到RGB相等。具体 UI tint 单位不能直接套到当前手动camera gain数值。

## LightPhase 专用Kelvin固定点

`GetKelvinFixPoints` 在 map 中构造13个固定点。实际 `WhiteBalance_t` 构造器 `0x1806f0bb0` 只保存传入的3个double和bool，**不自动把G归一成1**；下表展示为便于比较而独立计算的G归一结果。原始tuple与读取依据保存在 `wb-derived-tables.json`。

|K|R/G|G|B/G|
|---:|---:|---:|---:|
|800|0.100000|1|8.000000|
|1300|0.300000|1|3.500000|
|2000|0.564192|1|2.153608|
|3000|0.875719|1|1.585269|
|4000|1.104148|1|1.306480|
|5000|1.268546|1|1.151100|
|6000|1.388061|1|1.054473|
|7000|1.476600|1|0.989617|
|8000|1.543612|1|0.943619|
|9000|1.595431|1|0.909603|
|10000|1.636312|1|0.883604|
|11000|1.669167|1|0.863196|
|12000|1.696012|1|0.846817|

原厂初始化链 `0x1806f0e90` 从虚表+0x428取本相机固定点，逐点送 `CKelvinConverter::addPoint`，最后 `doneAddingPoints`。实际PhaseOne wrapper调用 `CKelvinConverter::RGBToKelvinTint`/`KelvinTintToRGB`，还带校准温度条件；其公开tint与内部tint之间可直接观察到 `×1000`/`×0.001`。固定点表已恢复，不代表已经恢复完整插值、外推、tint轨迹和校准温度影响算法。

## LightPhase命名预设及样片偏蓝的具体线索

另从 `0x180620bc0` 恢复该型号增加的7个命名预设；该函数先调用基类读取列表，再追加这些项。原始汇编：[lightphase-named-whitebalances.asm](../evidence/c1-color/native/lightphase-named-whitebalances.asm)。以下为G归一结果，完整原始tuple在 `wb-derived-tables.json`：

|名称|R/G|B/G|
|---|---:|---:|
|flash|1.355993|1.079283|
|hmi|1.143602|0.966636|
|fluorescent|1.254695|1.600265|
|tungsten|0.820459|1.667690|
|daylight|1.268546|1.151100|
|cloudy|1.372391|1.066502|
|shade|1.476600|0.989617|

**推断，有明确边界**：旧样片 `0x107=[1.25,1,1.6]` 与原厂 fluorescent 预设极接近（R差0.004695，B差0.000265），所以它很可能来自该预设或近似手动值；仅凭数值还不能证明当年的UI选择、实际光源或Capture One自动路径。相对于同相机daylight值，它会明显多放大蓝通道。这比笼统把旧图偏蓝叫作“CCD味”更有证据，也进一步说明不能把样片as-shot作为所有新场景的永久WB。

## 白平衡增益交给后续管线

`POColorManager::GenerateWhiteBalance` `0x18072bf30..bfed` 保存传入R/G/B（对象+16/+20/+24）。附加的浮点参数若小于0，会计算 `2^parameter` 并同乘各通道，结果写入+44/+48/+52；参数非负则因子1。这是可见的共同亮度倍率分支，不改变三通道之间的相对白平衡，附加参数的完整业务语义尚未从全部调用点确认。

`GenerateCameraWhiteBalance` `0x18072c000` 只把三个float保存至+32/+36/+40。二者保留不同状态；单看函数名不能据此武断决定两组增益总是相乘、互相覆盖或分别处在ICC前后。实际像素运算和链构建顺序应与主原厂输出管线报告一起阅读。

## 可以据此做什么、还不能声称什么

可以恢复本型号的温度基准表、固定模糊核、tile梯度/阈值、先验距离和置信混合结构，形成有证据的相机感知白平衡实现设计。当前GI实现应继续标为外部算法；如果引入本次结构，应有独立新方法名、原始RAW保留和同RAW对照。

尚缺：quality=2源图精确生成/尺度、完整NamedWhiteBalance读取到各模型时的运行事实、KelvinConverter全部插值/温度分支、最终像素级WB与ICC先后交互，以及原厂同RAW自动结果/成片数值对照。静态恢复这些阶段，不等于已经跑通C1算法，也不等于成片已有C1色彩/“CCD味”。
