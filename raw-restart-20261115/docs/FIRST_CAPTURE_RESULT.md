# 全新后端首张实拍结果（2026-11-15）

本轮尚未接收到有效场景RAW。新程序完整收包，但传感器像素区全部为零。不能把曝光计数增加、TS完成、文件生成或收尾成功当作有效成像通过。

## 实际运行与采集

用户要求重新激活后，旧等待capture-01正常取消，0包/0字节、cleanup成功；未当成实拍失败。当前结果来自用户随后确认拍摄的capture-02。

- 本轮独立新后端SHA256：`2a12d6ed50154142f6e24a765b269fbbf76fdd1e3f661267a7f60a3a5034da45`，实际PID5931，未调用旧后端。
- H25，ROM型号0x50，GUID `00e05800008405ae`，cap1 `0x1b82b6ff`、cap2 `1`；实际mode读回0并同值准备，ISO50。
- 后背计数14831→14832，generation9稳定，TS完成0x30，收尾成功，无自动预位。用户未报告这一张的实际功耗，不能从cleanup推断瓦数。
- 11089个图像包/传输包，每个4096字节，总45,420,544字节；私有tag40、序号1..11089连续。
- 去4字节厂商头并裁掉末尾1404字节填充后，像素45,374,784字节（4134×5488×2）全部为0；A5数0。
- wire SHA256 `7ad44abc93be72cda9bd810ce753fd540d824f6880b14331c04b3009f4ee7faf`。
- sensor SHA256 `ac491dd305ad39912f8509751e11faad4f9465745ed95c1445722c4f7243f750`。

## 独立复核

板端使用独立Python文件分析而非新Rust的统计结果，重算原始文件哈希、每包序号和直方图；逐个比较11089个停止后的DMA槽和包流，全部逐字节一致。DMA未使用的256槽及页填充仍全A5。sensor全零，连最后像素之外的相机包填充也为0。

完整证据归档625546字节，SHA256 `40daa3235448a85f75f00dfa4a690cc652fb5a693de59efab2350f175f2014e1`，已经下载本机。再次在Mac对原始包/RAW/DMA完整独立重算通过，记录于 `evidence/capture-02-local-audit.json`。

此结果把本轮“去包头/字节序/像素校正/文件封装导致全零”的解释显著收窄：此程序没有像素校正，已完成DMA页本身呈现相同的零像素；全零也不会通过16位交换变成场景。仍不能无独立线侧数据源证明相机真正发出的像素就是0，不能据此唯一归因VIA、RK DMA或CCD。

## 后续收敛边界

继续只使用本轮新REA证据补查：Legacy StartMonitor、普通帧前后的黑参考管理、首帧/ImportTags/copy路径、Windows host capability与buffer转换、实际CameraMode数值语义。

已经新确认：Legacy StartMonitor主体为空；普通黑参考处理发生在普通图完整接收并EndTransfer之后；本轮原厂copy_stream_payload取同一ISO包body并只做16位交换，没有另外从DLA取像素的第二来源。完整followup报告仍在整理，具体原生地址和Evidence由其索引绑定，不把这些有界排除扩展成所有原厂分支均已证明无影响。

当前板端接收已停止，旧GUI服务仍inactive。程序和内核不因这张全零而盲目改写，等待新的可判别依据再安排测试。

## 本轮新增模式语义核实

新REA沿属性ID、bit映射及枚举表闭合：CameraMode的bit4不是ZeroLatency。PowerMode属性mask6，表值0=Normal、2=Low、4=Ultra Low；ShutterLatency是独立mask8，当前cap2=1不支持。该H25能力支持Normal0和Ultra Low4，本轮机内实际0并同值准备，是Normal。没有证据应通过写4来修复零帧，因此未做这种设置更改或额外试拍。原字节和反编译记录由capturecore-followup的最终报告索引绑定。
