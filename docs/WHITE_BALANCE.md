# 白平衡修正与复现

2026-10-24。目标按用户确认：自然中性色，不匹配旧样片的偏蓝风格。

后续已增加七套LightPhase原厂预设和相机自动模式，新移植的相机自动在新实拍上偏蓝，当前默认使用灰像素检测（GI），相机自动保留为实验选项。新界面、参数、原厂tint恢复及部署说明见 [WHITE_BALANCE_PRESETS_ARM.md](WHITE_BALANCE_PRESETS_ARM.md)。下文保留此前GI方法的依据与验证；GI现在是默认算法。

## 原因与选择

原版对全图有效样本取灰世界均值。大面积天空、树木、彩色建筑会改变估计，均值不等于真实光源。旧样片 `无题会话15739.IIQ` 经 LibRaw 读取的 as-shot 为 R=1.25/G=1/B=1.600000024；原始预览与 LibRaw 相机白平衡渲染均偏蓝。它不是这只传感器跨光源恒定的白平衡校准，不能直接覆盖新曝光。

参考并下载了作者 [Grayness Index 实现](https://github.com/yanlinqian/Grayness-Index)，版本 `ce4e180760859425195bb371f9df38c012109fe3`；依据 [Qian 等，CVPR 2019，On Finding Gray Pixels](https://openaccess.thecvf.com/content_CVPR_2019/html/Qian_On_Finding_Gray_Pixels_CVPR_2019_paper.html) 的公式独立用 C++ 实现。项目运行不依赖 MATLAB、Python、OpenCV 或网络。原始代码为 LGPL-3.0；下载、hash 与许可证记录保存在 `evidence/wb/`，没有将 MATLAB 代码链接或复制进可执行程序。

新的自动流程：

1. 从扣黑后的线性 camera RGB 建立约 512×341 的面积平均网格，避免原来固定间隔抽样丢掉像素。
2. 7×7 平滑；sigma0.5 高斯导数计算 log(R/(R+G+B))、log(B/(R+G+B)) 的梯度，合成 GI。
3. 剔除暗、饱和与低对比区域，平滑 GI，选择灰度指数最低的 0.1% 网格点（至少32点），由这些原生 RGB 计算增益。
4. 无足够空间对比时回退 [Shades of Gray，p=6](https://library.imaging.org/cic/articles/12/1/art00008)；低信号时用 unity 并警告。
5. 增益在 camera RGB 空间、颜色矩阵之前应用；输出仍由 GPU 进行整幅去马赛克和色彩处理。

与作者 MATLAB 的差别：使用完整 Bayer 区域的面积平均、边界复制代替循环卷绕、过滤后重新检查无效候选、至少32点。默认参数是移植的工程设置，未宣称复现论文数据集精度。

## 实际结果与边界

ISO100 新照片原版为 `[1.468628645,1,1.095333934]`；新的 GI 为 `[1.445361137,1,1.091975331]`，选用174点。ARM Mali-T860 实测完整3072×2047显影与CPU JPEG编码约1.234秒。旧图保留，RAW SHA256 均为 `c8c62c67202f2a90eaa893d5fbc885f9a521893d54d1802ff3e0c9309f68ce61`。

自动修正幅度有限。场景里没有已知反射率灰卡，不能由“天空应当白”或平均RGB相等证明绝对色准。灰像素估计也可能受单色材质、雾、混合光源影响。Qt 增加“点取中性灰”：点击已知中性的灰/白物体，以对应全传感器32×32区域重新估计，可用于灰卡标定；支持旋转预览后的坐标反算，原始 RAW 不变。JPEG报告保留方法、区域与实际增益。

## 使用

```sh
phaseone-viewer --render /path/meta.json --output /path/gi.jpg --wb grayness-index
phaseone-viewer --render /path/meta.json --output /path/shades.jpg --wb shades-of-gray
phaseone-viewer --render /path/meta.json --output /path/legacy.jpg --wb gray-world
phaseone-viewer --render /path/meta.json --output /path/manual.jpg --wb 1.4,1,1.1
phaseone-viewer --render /path/meta.json --output /path/neutral.jpg --neutral-box 500,800,64,64
```

中性区域用全传感器坐标，必须在有效区域内且含至少32组未过曝/非暗 Bayer样本；无效区域明确失败。可通过页面选择三种自动算法、重新显影或点取中性灰。重新显影覆盖该采集目录的 `developed.jpg`，源RAW不变。

自测新增大面积绿色干扰 + 有纹理中性条带，分别验证自动GI、中性区域和手动增益输出的中性及已知增益，并验证拒绝越界区域。原有低信号、几何、整幅光学扣黑和高光测试仍执行。实际照片与合成测试的证据分别保存，不把后者当真实色准标定。
