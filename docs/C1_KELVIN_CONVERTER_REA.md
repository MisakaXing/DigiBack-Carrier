# Capture One Kelvin/tint：限定字节范围的 REA 复核

> 2026-10-28 更新：本文保留早期调查状态。原 Kelvin/tint 与 V2012 完整数学现已移植并用原始指令输出核验；修正和准确范围见 [最新数值对照](C1_AWB_EXACT_FOLLOWUP.md)。

2026-10-24。对象仍为用户提供的 Capture One 9 `ImgCoreDll.dll`，SHA-256 `8dc3788fa14ec1c1f3fee552a0a2d2a358aeeba807d4cfe3c9da87815937fe62`，与先前确认 GUID/age 的 PDB 相配。

## 这次实际完成的 REA 操作

先前整个约 49 MB DLL 的 Ghidra 请求超时。本轮没有重发同样请求，而从原始 PE **逐字节、不作补丁**地提取已由 PDB 确定的三个函数区间，以原始 VA 装载为 x86_64 raw binary。区间、原始文件偏移、原文件 SHA 和切片 SHA 均在 [wb-followup](../evidence/c1-color/wb-followup/) 的 `*-provenance.json` 中。

|函数|原始区间（末端不含）|实际 REA Evidence ID|
|---|---|---|
|`CKelvinConverter::getTintLine`|`0x180706480..0x180706680`|`ev_9c09d64458db8c72be5169e604d733743f5fbf6cfa607351c576cdea54410d18`|
|`CKelvinConverter::KelvinTintToRGB`|`0x180704370..0x180706450`|`ev_6d1ddbcd701e5a7152e27c8c5e1bd4c96a313d6713a00ea77229fa47dfd95cd3`|
|`CKelvinConverter::RGBToKelvinTint`|`0x180702740..0x180704370`|`ev_9fd08591607aea4ed624a19609a8295012cfaa1b4b9e86e07f8b05b4b515b0b3`|

完整 REA JSON 与提取的可读 `.c` 反编译文本都保留。工具记录显示 Ghidra 12.1.4，默认分析完成后才提供查询；每个切片的活动原生会话均已 `close_binary`。

必须保留的限制：切片缺少 DLL 的其他函数体、导入、异常元数据和范围外 RIP 常量；原始 Windows MSVC x64 ABI 与 REA raw loader 的 `gcc` 编译器设定不同，所以反编译参数签名、寄存器类型和长向量局部变量**不能直接当原始 C++ 接口**。本报告只把经原始 PE 汇编和文件常量复核过的计算当作事实。它既不是完整 DLL 成功反编译，也不是运行 Capture One 的观测。

## 新确认：tint 的数值形状

原始 Phase One wrapper `0x180611bb0` 调 `KelvinTintToRGB` 前，将公开 tint 乘 `0.001`；反向 wrapper 将内部 tint 乘 `1000`。

`KelvinTintToRGB` 的 SSE 路径 `0x1807061f6..0x18070626a` 和 AVX 路径 `0x180705361..0x18070537d` 都可见：

```text
t = clamp(internal_tint, -0.09989999979734421, +0.09989999979734421)
factor = 1 + t / 0.10000000149011612
```

该因子同乘该温度下的 R 与 B 增益，G 保持基准，再执行通道输出校正与增益上下限。在未触发输出限幅、固定相同温度/校准的情况下，相对 tint=0，可写为：

```text
factor ≈ 1 + clamp(public_tint, -99.9, +99.9) / 100
R_tinted = R_at_tint_zero * factor
G_tinted = G_at_tint_zero
B_tinted = B_at_tint_zero * factor
```

因此正值偏洋红，负值偏绿。这里是**线性因子**，不是 `exp(c*tint)`。例如 +10 对应 R、B 约 ×1.1，−10 约 ×0.9；+10/−10 并不严格互逆。若 ARM 实现改用该形状，应说明它恢复的是 tint 部分，而非整段 KelvinConverter。

最终各通道被限制到 `0.001..this->maxGain`。原始构造器 `0x1807009b0` 的立即数确认默认字段：

|字段偏移|默认值|
|---|---:|
|`+0x00`|800|
|`+0x08`|14000|
|`+0x10`|0.1|
|`+0x18`|8.0|

最后一项就是输出增益上限。原始函数还通过 bool 输出是否发生增益限制。

## 新确认：原厂色温插值不能概括成线性 Kelvin 或 mired

函数将相机固定点（`SKelvinPoint` 每项 56 字节）读入最多 1000 点的临时数组，以 `R/(G+1e-6)`、`B/(G+1e-6)` 为基础，并产生 `h = R/(R+B)`。可见温度坐标变换为：

```text
u(K) = 1 / sqrt(K + 0.001)
```

在 SSE/AVX 代码中它由 reciprocal-sqrt 加 Newton 修整实现。随后有 3100 K、6600 K 锚点及中间量的重参数化、端点外推、区间搜索与分段插值。最后再由 `h` 还原 R/B 的比值。反编译里出现 `1/u²+100` 与 `1/u²−1000`，参与输入温度允许范围的约束；不能将其误当成全局固定色温偏移。

Phase One wrapper 还将图像对象 `+0x2d0`、`+0x2d8` 的两个 double 传给转换器。它们由之前的校准读取调用准备，影响输出；本轮没有恢复所有生成规则。因此 ARM 若继续采用倒数色温/对数增益插值，必须标注为**基于原厂固定点的近似映射**，不能宣称滑块与 C1 在每个 K/tint 都数值一致。七个原厂命名预设的直接增益不依赖这个近似问题。

## 可立即落地与待验证项

- 可直接使用此前恢复的七个 LightPhase 命名预设；来源见 [原厂白平衡报告](C1_NATIVE_WHITE_BALANCE.md)。
- 可将独立实现的手动 tint 改为上述原厂线性因子，并保留范围和增益限幅。
- 自动白平衡已确认的平滑、tile 梯度、先验与置信度结构可以独立实现，但缺失的代理图生成及精确 Kelvin 校准仍需标注。
- 本轮未恢复相机 ICC 入口的全部数值域；不能凭此把原始线性 ADC 直接送入 ICC 三维 LUT 并称为原厂输出。
- 没有执行原始 DLL，没有变更 ARM、Qt 或持续接收逻辑。最终照片是否贴近 C1，仍需同 RAW 的原厂成片对照检验。

