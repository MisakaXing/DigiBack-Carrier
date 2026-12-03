# LightPhase 的 ICC 输入域与默认曲线路径复核

2026-10-24。仅分析本地 Capture One 9.0.1.13 的原始文件，没有运行原程序、修改 Qt 或连接 ARM。原生 DLL/PDB 身份同 [原输出报告](C1_NATIVE_OUTPUT_PIPELINE.md)。本轮对原 PE 的精确、未修改函数切片使用 REA/Ghidra，外部常量、虚表与真实 MSVC 参数位置另以原 DLL 汇编核对；切片缺少外部数据和被调函数，Ghidra 自动推测的 GCC 签名不是原始 ABI。

## 最关键的纠正：这四份 LightPhase ICC 默认不用 V2011 独立 film 内核

不能把 `CImgOpColorManagement::applyFilmcurve` 的 A→spline→B→色相保持运算无条件套在 LightPhase 上。函数存在和被某分支调用，不代表本型号默认选中它。

`CImgCore::SettingsToSettingsEx` 在 `0x1808d6494..653d` 对选定输入 profile 调 `GetSecretSauce`。失败时，处理引擎年份/版本 `Ex+51840 >= 700` 会将 **Ex+51832 写为 1**；旧引擎写 0。四份 LightPhase ICC 已核实没有这个私有数据。因此，正常选用这些原始 ICC 时，该字段是 1，而不是 2011。

这三个字段必须分开：

| IC_ProcessSettingsEx | AllParameters | 已观察用途 |
|---:|---:|---|
| +51832 | +52424 | LUT/色彩算法版本；无 SecretSauce 的新引擎默认 1 |
| +51840 | +52432 | 600/700/800/900 等处理引擎选择 |
| +51844 | +52436 | 特殊/诊断处理分支，正常路径为 0 |

`GenerateLookupTables16` 在 `0x18072c235` 比较第一项 **>=2011** 才创建独立 film LUT；`ColorManagement::Run` 用同一个条件决定独立 film 节点。默认值 1 不满足。作为替代，`generateAllCMLUT` 在 `0x18072cd93..ce0c` 检查 **<2011**、film 控制点数>2，然后从 `LUTParam+152` 构建 `CSpline`，将 film 折叠进主通道 LUT。

因此，把独立 film 内核和默认主 LUT 内的 film 同时应用会重复显影；即使只移植独立内核，其色相保持行为也不能冒称本型号的默认路径。

## 原始矩阵与输入 ICC 不应二选一

本轮已绑定 LightPhase 实际虚表 `0x182f7d088`：

- +1000 → `CPhaseOneImageRep::GetMatrix(WB,engine)`，`0x18060dcc0`。
- +2384 → 一个实际 `xor eax,eax; ret` 函数，因此这里回退到 +1008。
- +1008 → `CPhaseOneImageRep::GetMatrix()`，`0x18060dbc0`。函数在 `0x18060dc3e` 明确以 **0x106** 查询 IIQ tag，再取矩阵数组。

`prepareColorLUTs` 先取得该 RAW 矩阵，放入 `LUTParam+936`；随后仅当输入 profile 的 `GetP1Matrix` 成功才覆盖。四份 LightPhase ICC 缺 P1MX，不能据此把前面的 RAW 矩阵删除。

`POColorManager::generateMatrix` 在 `0x1807325d2..607` 选取上述矩阵，必要时再融合 WB 的对角矩阵；`applyCameraMatrix` 实际调用 IPP 三通道 color twist。当前样片 0x106 的 camera→ROMM 解释与这些行为相符，但矩阵的角色由实际读取及调用证明，不能只靠数值形状命名。

## 两份 profile 的来源和实际作用

结构偏移已用真实调用连通，而非猜测：`CTileExecutionManager::setSettings` 把 Ex 的 **52032 字节复制到 manager+736**；`PrepareChain` 把 manager+144 交给 BuildChain。因此 AllParameters 内嵌 Ex 的起点是 **592**。

`SettingsToSettingsExColorProfiles` 根据 `IC_ProcessSettings+2244` 起每项1024字节的 profile 名称/路径列表加载 profile。第一项放 Ex+1376，第二项放 Ex+1384，第三项放 Ex+1392；即 AllParameters 的 +1968/+1976/+1984。它支持普通磁盘 profile、内置 profile、embedded profile；首项还可通过 `CColorProfileCache::GetProfile(...OC_ColorCorrection...)` 融合编辑器的颜色校正。

普通 `ApplyICCOut` 确实将 AllParameters+1968 和 +1976 放入二 profile transform，交给 `ApplyColorProfile`，不是单纯贴 JPEG 标签。前一指针也被 `GetP1Matrix`/`GetSecretSauce` 当作相机输入 profile 查询。因此普通显影时，它对应用户选择的 LightPhase 输入 ICC，后一指针对应请求的输出 ICC。

仍应保留几个条件：缺失/无效 profile 会用 `CreateBuiltin` 回退；某些非 RGB 输出、局部颜色校正、屏幕显示分支会替换/增加 profile。**本轮未取得某次原程序导出时的运行参数快照**，不能声称任意用户会话都一定是 Outdoor Daylight→sRGB；但选择这两个 profile 且关闭额外颜色校正，是有代码依据的可复现候选。

托管 REA 已确认 `Variant.FillProcessSettings`→`LoadCachedColorProfile`，以及后者从 `InputColorProfile.Path` 或内存数据调用 `IC_ColorProfileLoadBuffer`/填 profile 路径。`P1.C1.Common` 原生边界只有 film 文件创建 API，未发现 `GetIsNoPreLinearize` 或 `GetFlowAdjust` 的 P/Invoke。这个负面结论只覆盖已检查的模块及本轮解析范围。

## 默认通道 LUT 中 film 和 gamma 的实际顺序

正常 LightPhase、无 SecretSauce、引擎>=700、特殊输出字段为0时，主 LUT worker 的可见顺序是：

```text
构造等间隔线性索引 x
→ 可选曝光补偿/高光曝光曲线
→ legacy film CSpline
→ 对比度补偿 spline 等可选运算
→ 编码分支：Gamma1dot8 或 pow(max(x,0),1/1.8)
→ levels / 用户 gradation / target levels 等剩余运算
→ 量化为主 16-bit 通道表
```

film 指针来源有实际参数链：`generateAllCMLUT` 保存的 film CSpline 是调用 worker 时的 stack+0x58 参数；正常分支在 **0x18072e1f8** 对它调用 `CSpline::GetYf`。Gamma 调用位于 **0x18072e44d**；纯幂分支位于 **0x18072e521**。这证明顺序是 legacy film **先于**该次编码，而不是根据资源观感猜测。

Gamma 选择来自 `LUTParam+140 = (AllParameters+1204 !=0)`，即 **Ex+612**。本轮找到真正的 Ex 初始化器 `CDefaultProcessSettings::Get`：`0x18076efbb..efbe` 令 r9d=1，`0x18076f16a` 将整数1写到 Ex+612；`GetFromQuality` 的相关默认块也写1。`SettingsToSettingsEx` 本轮已解码路径没有覆盖612。LightPhase 虚表+1240返回 false，因此不会在 `prepareColorLUTs` 强制清零。这个默认组合选择分段 Gamma1dot8：

```text
G(x) = 0                          x <= 0
       3.852099895477295*x         0 < x <= .01947
       1.0750000476837158*sqrt(x)
         -.07500004768371582      .01947 < x <= 1
       1                          x > 1
```

之前看到的 `IC_ProcessSettings+1204=1.0` 属于另一个结构，**不能**作为上述整数开关的证据；本报告使用的是 Ex+612 的真实初始化和嵌入偏移。

`POFilmCurve::GetIsNoPreLinearize` 本身只返回对象 flags&1。DLL 内直接调用扫描只发现它的导出包装；`SettingsToSettingsExFilmCurve` 只对 CurveFromICC/Scientific 作了可见处理，并没有调用它去写 Ex+612。故不能自行解释为“Film Standard flags&1，所以跳过全部 gamma”。同样，正常 default-path 的选择仍不能替代原程序运行观测。

## FlowAdjust 1.35 与曝光：不能再随手乘一次

LightPhase 原生 `GetFlowAdjust` 在 `0x180620b50` 返回精确 float `1.350000023841858`，实际虚表槽是 **712**。film 文件也含相同数值，但它是另一个字段。`prepareColorLUTs`/`ColorManagement::SetParameters` 调的槽 **656** 实际是 `GetSoftwareGain`，不是 GetFlowAdjust：该函数读取 IIQ 0x20c 的整数倍率和 0x245 的浮点倍率，缺失时默认1。

在新引擎的 `SetParameters` `0x1809d03c9..04a7`，可执行曝光增益为：

```text
base   = positive(All+52456) ? All+52456
                              : (positive(All+52460) ? All+52460 : 1)
extra  = positive(All+52468) ? All+52468 : All+52464
gain   = base * exp2(All+1116)
if extra > .001: gain *= extra
gain  *= valid_software_gain_or_1
All+492 = gain
```

这些默认字段来自 `SettingsToSettingsExCameraConfig`：Ex+51864/51868/51872/51876 由 `SCameraConfig_Defaults` 对应字段复制；`GetDefaultConfigValues` 从相机配置和 ISO/引擎选择默认值，并允许 RAW `ModifyDefaults` 修整。**2026-10-28追加：coreConfig.cdx已解码并绑定gain1与sensorRangeGain1.119，限定默认主LUT已执行原码验证，详见[C1原码数值验证](C1_OUTPUT_NATIVE_VALIDATION_20261028.md)。本段保留下述2026-10-24时的未完成状态**，因此不能把 gain 精确化简为 1.35 或 1/1.35。也没有在本轮的 GetCurve→GetPoints 路径看到对文件控制点额外乘 flowAdjust 或做 pow 的预处理。

## 对下一次实现的约束

默认 LightPhase 候选应保留 **WB→IIQ 0x106 矩阵→legacy 主通道 LUT（包含 film 与条件编码）→LightPhase 输入 ICC→显式 sRGB 输出 ICC**。V2011 独立 film/hue-preserving 内核应作为另一算法版本候选，不能称作本型号默认，也不应和 legacy film 叠加。

依然缺少三项才能声称原厂效果已验证：实际相机配置曝光默认数值；原始16-bit代理/全尺寸缓冲的数值 scale 与 WB 共同比例；同一 RAW、固定 WB、同 profile/curve 的原程序导出像素。红色过重不能通过随意删除矩阵或追加降红滤镜来掩盖；先固定这些条件，再分别比较 ICC、白平衡和曲线版本。

## 可审计证据

完整目录：[icc-domain-followup](../evidence/c1-color/icc-domain-followup/)。`extract_slices.py` 校验原 DLL SHA256，再按 PE section 映射抽取；`slice-provenance.json` 记录每段原地址、源文件偏移、边界与摘要。`constants.json` 记录虚表/数值的原字节。

| REA 观察 | Evidence ID |
|---|---|
| prepareColorLUTs | `ev_83f082c882ab662346678b0cf0e56f173ae6222ada43dd314258c9f091a387c7` |
| generateAllCMLUT | `ev_da3b44c0e692602f3c08f4f9a9e7f09db060ffebecaabe2f8c9ea674a2b49948` |
| 主 LUT OpenMP worker | `ev_ecb833872222df94cc7b9eeebd10f37198e874e3a7a952d61e63992e1a67fb56` |
| generateMatrix | `ev_175d44b58665910a275071f0053fb0649dc9e9a68429b67d0a6dc9968de4c89c` |
| ColorManagement::SetParameters | `ev_398814b6a16f383c6d04bca314ff353318e8c0a26c170a6b99451308636e3e5c` |
| SettingsToSettingsEx | `ev_26fae40eacd6449d2e1de87b26b1a49c382024a8b082ed160301fa53489d8dc1` |
| SettingsToSettingsExColorProfiles | `ev_6dd7cd3071e03de920fddc979ceb086c409d754888d8bdb13b4b88e4bebd38c9` |
| tile setSettings | `ev_35ee19a7945b6cc027786ab3e1ab656aac36b09ac7ef1383fe4a217fc6202cb6` |
| CameraConfig→Ex | `ev_2ae8e77e50681bd5aee06de34ca7410cd3ec12781fd195a4928008b60a1b521a` |
| 托管 Variant/Settings/加载器 | `ev_2dc0051207c3c40eae345203b9c605ade773f8041d590df97d12bee7f7e9e7c2` |
| Common 互操作类型 | `ev_51140ffe19a083ff98f05a93eb0206f35bd4f43d3d7bc53798a0c2c308abb8a3` |
| Common 原生 API 边界 | `ev_a030181f6ae06a2345fcecce8da0bb2c0c4c018eb3abbd3a8327d0425e2aef76` |

托管整模块 member 检查一度超过预算；后续按实际类型选择成功。一次超过 MCP 10MB 响应预算的完整记录已从同会话 retained evidence 导出，保存在 `rea-complete-bundle.json` 和 `managed-core-variant-full.json`，不是根据截断预览作结论。
