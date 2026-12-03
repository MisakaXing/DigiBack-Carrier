# Capture One 原厂 Film 数学及红色偏重复核

> 2026-10-28更正：本报告的A→spline→B色相保持内核属于V2011独立Film分支；LightPhase默认无SecretSauce、算法版本1时不使用它。其实际legacy主LUT已执行原始机器码验证，见[C1原码数值验证](C1_OUTPUT_NATIVE_VALIDATION_20261028.md)。

2026-10-24。继续分析原用户提供的 Capture One 9 `ImgCoreDll.dll`，原文件 SHA-256 `8dc3788fa14ec1c1f3fee552a0a2d2a358aeeba807d4cfe3c9da87815937fe62`。本报告区分机器码事实、独立数学复现与未通过的完整输出假设。

## 本轮实际 REA

用匹配PDB确定函数范围，从原PE精确提取未改动字节，以x86_64 raw载入REA/Ghidra 12.1.4：

|范围|成功结果|Evidence ID|
|---|---|---|
|`applyFilmcurve` SSE实现 `0x1809d1860..0x1809d1da0`|逐像素Film计算|`ev_e21beb5ab6c3b3c23002224363c7efc0380182f2d83443ff8f1f558b1673a04e`|
|`CSpline::UpdateDerivatives` `0x180c9eea0..0x180ca0380`|端点条件和内部方程|`ev_874fbd3ab274f2f760786f71a1cc16eaf61dfd9db6e37a1363c1eb9bad8bb99f`|

切片SHA、文件偏移和原始VA见 `evidence/c1-color/film-math-followup/slice-provenance.json`。原始PE的常量另行按section映射读取，未把缺失的RIP数据或raw loader参数类型当成可信结果。原Windows MSVC ABI与raw loader默认ABI不匹配，结论仅限已和原始汇编交叉核对的数学。全部本轮原生会话均已关闭。

`Run`实际调用的编译器版本入口另有地址，不能由此声称用户某次运行必然执行本SSE变体；这里恢复的是明确存在的原厂Film实现。先前已保存AVX分支具有相同处理结构。

## Film不是对最终sRGB逐通道套八个点

输入为已经通过RAW矩阵处理的浮点RGB，原厂范围按约65535计。先作扩展矩阵A，再将每个通道用Film LUT插值，随后作逆矩阵B并将负数置0：

```text
A = [ 1.821573 -0.557973 -0.263600
     -0.238584  1.234391  0.004193
     -0.019920 -0.190733  1.210653 ]
B = [ 0.587731 0.285289 0.126981
      0.113504 0.864778 0.021718
      0.027552 0.140936 0.831512 ]
c = max(0, B * filmLUT(A * originalRGB))
```

原厂float常量实测 `max(abs(B*A-I))=1.014e-6`。LUT用截断索引、0..65534范围的相邻两项线性插值；并不等同直接以归一化RGB查询8个资源点。

**接下来没有直接输出c**。令原始RGB的最大、最小、亮度为 `vmax,vmin,L`，c的对应量为 `cmax,cmin,Lc`；亮度权重由原始PE确认是 `[0.288047,0.711861,0.000092]`。令 `dv=vmax-vmin`、`dc=cmax-cmin`：

```text
若dv > 0.1（原始65535数值域）:
    a = dc*Lc / (cmax*dv + dc*(L-vmax))
否则:
    a = 0
b = Lc-L*a
若b < 0:
    a = Lc/L
    b = 0
outputRGB = a*originalRGB + b
```

这一步把曲线后的亮度/饱和度目标重新施加到原来的RGB，通过公共倍率和公共偏移保留通道顺序及色相关系。简单per-channel曲线会走另一条颜色轨迹，尤其红色不能仅靠全局减R来模拟该处理。还有一个全局诊断/高亮开关会按原值输出二值高亮；本轮未认定用户使用它。

## 资源曲线的插值

`CSpline(POGradationCurve*)`对八点资源传flags90。原始 `SetXY` 和 `UpdateDerivatives` 的相应位为：start=2、end=8，未传入端点参数时两参数为0。内部求解一阶导数，方程等价于自然三次样条：

```text
起点: 2*m0/h0 + m1/h0 = 3*(y1-y0)/h0²
内部: m(i-1)/hprev + 2*(1/hprev+1/hnext)*mi + m(i+1)/hnext
      = 3*((yi-y(i-1))/hprev² + (y(i+1)-yi)/hnext²)
终点: m(n-2)/hlast + 2*m(n-1)/hlast = 3*(y(n-1)-y(n-2))/hlast²
```

独立求解和SciPy natural CubicSpline的一阶导数最大差 `2.665e-15`；比对记录见 `math-verification.json`。flags90还在求导后加入外部端点，用于区间外行为；本轮的比较只验证资源原始[0,1]内数学，不声称全部边界/版本路径一致。`generateFilmcurveLUT`采样0..1并乘65536，图像端以约65535域查询，两种常数不能随意混成一个。

## 红色偏重的证据和限度

同一实拍RAW的GI结果比旧相机自动令R增益+4.17%、B增益−8.00%，同时p99自动提亮也改变。旧工程的camera→ROMM→sRGB矩阵第一列约 `[3.96475,-0.62231,-0.02002]`，会放大相机R增益误差。数值敏感性和RAW未改动的证据见 `wb-domain-followup` 及 [参考图审计](C1_REFERENCE_COLOR_AUDIT.md)。

红墙区域确实变得更红更亮；该区域没有硬截断。候选混凝土区域仍偏青，且没有已知灰卡，所以不能据此认定整张都有固定红偏，也不能猜一个全局减红系数。更缺少输入ICC及原厂Film对彩色的非线性响应，单纯换WB算法无法补齐风格。

## 已做、未通过的完整管线假设

`tools/probe-c1-output.py`使用实际RAW、固定GI增益、保留0x106矩阵、上述Film数学、两个真实Gamma分支、四个原厂LightPhase ICC，经过独立LittleCMS转换到sRGB，共16个半尺寸Bayer四格预览。原始RAW的SHA在执行前后相同。

这组是**待证假设的反例测试**，不是C1输出：简单串接“矩阵→1.35 gain→资源Film→Gamma→ICC”明显洗白，已拒绝将其作为完整显影部署。中间LUT还融合曝光/levels/对比，flowAdjust是否已折入曲线、Gamma开关、用户参数均须继续绑定。控制点/函数名真实不代表随意串接就成立。

候选及详细参数在 `artifacts/c1-output-probes/`。没有把这组失败候选替换ARM显示，没有变更FireWire接收握手。与真实C1风格的差距仍是未完成工作，不能将暖色、强红、加颗粒或人为压黑冒称原厂CCD风格。
