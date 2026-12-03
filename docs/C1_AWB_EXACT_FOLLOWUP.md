# LightPhase 原厂 AWB 数学移植与原始代码数值对照

2026-10-28。针对同一份 Capture One 9 `ImgCoreDll.dll`（SHA256 `8dc3788fa14ec1c1f3fee552a0a2d2a358aeeba807d4cfe3c9da87815937fe62`）。本轮已移植 LightPhase 的 Kelvin/tint 转换、V2012 代理图白平衡统计、相机先验及最终修整。**目前可以说这些白平衡数学已用原始函数数值验证；不能把它扩大为整条 Capture One 显影、全部后背或同 RAW 成片逐像素复刻。**

## 真实 ISO50 照片的结果

来自本次 ROCK Pi 新照片，RAW SHA256：`fff70f9a3d295ed471ad3315a97249589ee0d16f2c6a7cb5d1ab0ee90634029b`，ISO50、曝光15 ms。在现有光学边黑电平估计后，按当前渲染器相同的方法构造 512×341、未施加 WB/矩阵的 RGB16 代理：

|计算路径|R|G|B|
|---|---:|---:|---:|
|原始完整 V2012 外层、原始 IPP、原始 tile、原始 KelvinConverter|1.30656707287|1|1.17841017246|
|移植 C++|1.30656731129|1|1.17841064930|

移植结果约 **5030.16 K、tint +2.68195**，图像置信度 `0.28436318`。此前同一照片的 Grayness Index 得到约 `[1.74034,1,.89281]`、11218 K；这是两种算法结果不同，不应再把 GI 称为原厂自动。实际颜色仍由后续矩阵、ICC、曲线和曝光决定。

代理文件、SHA、原始代码输出保存在 [证据目录](../evidence/c1-color/awb-exact-20261028/)，`iso50-live-proxy.json` 明确记录来源。这里原码与移植消费的是**同一份本项目生成的代理**，没有声称该代理等于当年 Capture One 自己生成的 `.cof` 缓存。

## 本轮新增的证据

先对未修改的原始函数字节切片执行 REA/Ghidra：

|对象|VA|REA Evidence ID|
|---|---|---|
|V2012 tile worker|`0x180ce86d0..0x180ce8e44`|`ev_5b5f1cc10288f89b8d080d097ef303a0191c9663630a5bf248800a474fa410bb`|
|Kelvin→RGB 的独立 SSE 函数体|`0x180705580..0x180706450`|`ev_02ce3c998f614148a93bd2082bfa9537f84c3066ee4830819880fddd58d69708`|

完整 JSON、切片及伪代码保留在 `awb-exact-20261028/rea-retry/` 和父目录。raw loader 的 GCC 参数推测不代表原 MSVC ABI；公式同时以原 PE 汇编、常量和后述 MS ABI 执行结果核对。原生会话均已关闭。第一次受限环境阻止 Ghidra 的 Unix socket bind；在获得本地执行权限后成功，无重复假报成功。

新增受控执行探针通过 macOS Rosetta 执行用户原 DLL 中的选定纯数学机器码，不调用 DLLMain、不启动整个 Capture One、不连接相机：

- 把 PE section 只装入本进程私有地址空间，保持原地址和原始数学字节；不能把 Windows DLL 当成 macOS 本机库加载。
- 显式选择原 SSE 数学分支，原 IPP CPU dispatcher 选择 index 1。
- `__chkstk`、security cookie 做隔离栈的 no-op；所选代码无需 Windows 线程/文件/网络接口。
- CImageBuffer 分配、访问器、生命周期和相机 named-presets/EXIF provider 使用明确的测试替身；选择的 LightPhase 原始预设数值与单台温度校准 `[1,1]` 与已恢复证据一致。
- 原 `GetAutoWhiteBalanceV2012` 外层、原 IPP row/column、原 `GetTileWhiteBalanceV2012`、原 KelvinConverter 均保留。仅将内部 `ippMalloc_32f`/free 桥接到宿主对齐分配器，powf/log2/日志时间和容器访问由受控宿主桥接。

这不是完整 C1 会话的运行轨迹；但比“两个独立实现互相比较”更强，因为核心输出实际来自原始指令。

## 数值验证

[汇总结果](../evidence/c1-color/awb-exact-20261028/numeric-comparison.json) 与 [独立移植测试输出](../evidence/c1-color/awb-exact-20261028/ported-comparison.json)：

|检查|范围|最大差异|
|---|---|---:|
|Kelvin/tint 与 RGB 反转|4195 个原码样本；800..12000 K、多种正负 tint、任意 RGB 组合|gain `3.33786e-6`，K `0.00390625`，tint `5.34058e-5`|
|tile 统计|中性纹理、色偏纹理、纯色、黑、截断高光、随机通道纹理6种|gain/置信度/blue-green 数值差 `<2e-6`|
|完整 V2012 外层|64种代理 × 4组元数据，共256场景；包括黑场、纯色、高亮、随机色纹理|gain `7.15256e-7`|
|原 IPP 与标量 filter shim|同256场景，以及实际 ISO50 代理|外层输出记录相同|
|实际 ISO50 代理|原始 IPP + 全部原 AWB 算术 vs C++|R约 `2.38e-7`，B约 `4.77e-7`|

四组 metadata 是：缺失 EXIF；f/8、1/100 s、ISO50；相同曝光且闪光标志为真；f/1.4、1/25 s、ISO800。机械镜头的未知光圈保持缺失，不从场景亮度猜一个数写入。

`tests/c1_wb_native.cpp` 读取保存的原码输出测试移植，已加入 CTest `c1-white-balance-native`；ARM 可直接运行该测试，不需要原 DLL 或 Rosetta。测试数学容差独立于实现，未用移植自己生成期望数据。

## 相对旧近似修正的关键点

### Kelvin/tint

原算法不是倒数色温的 log-gain 连线。对13个原始 LightPhase 固定点：

1. 计算 `R/(float(G)+1e-6)`、`B/(float(G)+1e-6)`，然后 `h=R/(R+B)`。
2. 温度坐标为 `u=1/sqrt(K+.001)`；3100 K、6600 K 附近的固定点决定端点的 u/h 斜率。
3. 在 h=.5 处插值得到 B 偏移，再对 `1/(B+offset)` 按 h 插值，最后反变换。
4. tint 采用原始线性倍率，输出在 `.001..8` 限幅。RGB 反转先把输入通道夹到原 `.01..20` 范围，再取温度及 tint。

因此 UI 填 800 K 时，原码实际上会落在数学下限约885.5 K，而不是返回固定点 `.1,1,8`。原 SSE 的 reciprocal/rsqrt 近似与 ARM 标量 sqrt/div 有几个浮点 ULP 的残差；不声称字节逐位一致。

### 参考、平滑与 tile

本 LightPhase 预设列表完整时，原 tile reference 为：

```text
(daylight + 2*[2,1,1.2] + flash) / 4
```

中间固定向量由找到 cloudy 项的分支启用；不能把它误读成 tungsten、fluorescent 或 as-shot 增益。先前实现按名称简化、直接使用 shot，均不符合这条原码路径。

保留原 9-tap `[7,17,32,46,52,46,32,17,7]`、两遍除256，并在**每遍**执行 RGB16 nearest/ties-to-even 量化。原 IPP 的实际 ROI 和零填边界与“整幅 clamp edge blur”不同，已依原调用起点和宽高实现。10×10 分区使用固定 `floor((width-8)/10)`、`floor((height-8)/10)`，尾数不分配到后面 tile。

梯度统计使用原 RGB16 尺度，不按当前白电平再次归一；差分固定乘 `1/65535`。中性置信度只在通过相同高亮和梯度符号筛选后累加，分母固定为 `(tileWidth-1)*(tileHeight-1)`。删除旧实现添加的 `pixel>.001`、`accepted>=4`、`all gradients>=32` 等并非原算法的门槛。

### 先验和最后修整

LightPhase 的 shot/daylight/cloudy/shade/tungsten/fluorescent/flash 初始代价为1，HMI为4；曝光信息有效时改变日光/云天/阴影/闪光代价，真实闪光标志额外令 flash 代价乘 `.01`。blue/green 统计可以继续改变部分先验代价。

使用原 temperature/tint 范围限制及每次 `.1` 的置信度惩罚、置信度加权聚合、log2 gain 距离选择、`alpha=clamp(sumConfidence/50,.15,.9)` 线性混合。最后保留负 tint 减半、较大正 tint 的专有修整和 `K=1.02*K+100`。

黑场零置信度时，原 SSE 会将均值 NaN 经其夹取规则转为确定的先验结果。ARM 显式重现该有限结果，避免传播 NaN；置信度仍为0。这不代表黑场提供了可用的光源测量。

## 未闭环的范围

- 本次只完成 **LightPhase/BB010542 温度校准为1的白平衡数学**；不能直接作为 H25 或所有飞思后背的模型标定。
- `.cof` 的实际缓存层级、尺寸、SturdyJPEG 压缩误差，以及原厂 RAW 空间/坏点/暗场校准还没有用同一 RAW 的原厂缓冲对照。
- 本项目实时 RAW 仍使用估计的光学边黑电平。源代理不同，即使 AWB 数学完全相同，也可能得到不同增益。
- 原输出去马赛克、ICC、曲线、锐化、降噪与 JPEG 的整个链条属于另外的移植和验证；本报告的数字不能替代同 RAW 原厂导出对照。

## 重现

```sh
cmake --build build/qt --target phaseone-c1-wb-test
ctest --test-dir build/qt -R 'white-balance' --output-on-failure

# 只在具备 Rosetta 的本地 Mac 重跑原始纯数学基准。
clang -arch x86_64 -O2 evidence/c1-color/awb-exact-20261028/native-awb-outer-probe.c -o /tmp/c1-awb-native
PHASEONE_NATIVE_REAL_IPP=1 arch -x86_64 /tmp/c1-awb-native '/path/to/original/ImgCoreDll.dll' outer 64 0
```

原始目标摘要、派生 fixture/harness 摘要见 [manifest.json](../evidence/c1-color/awb-exact-20261028/manifest.json)。不应将原 DLL 或该 x64 探针装入 ARM 生产服务；生产路径是已移植的独立 C++。
