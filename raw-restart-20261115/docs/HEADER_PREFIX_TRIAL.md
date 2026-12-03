# H25 单板接收分路取证（2026-11-16）

当前未获得有效场景RAW。本试验是定位措施，不是已验证修复。用户暂时无第二台FireWire主机；不再要求跨机发送已知流。

## 依据与唯一变量

重新核对原厂普通H25：TS8 full32=1、TS10=81000000、TS14 ACK0，然后等首host tag40。未发现CCD-ready独立握手；普通与黑场flags/command已分开。原厂H系列灯态说明：常绿=可拍，拍后闪绿=向电脑传图，故用户描述的闪几秒后常亮不是单独的预位错误证据。见OUTPUT_SELECTION_AND_READY.md和 https://support.phaseone.com/knowledgebase/article/KA-01228/en-us 。唤醒、同步、实际CCD输出是否有效仍未知。

本次只改Linux接收context/header descriptor，显式参数 --iso-header-bytes 248，默认仍8。相机准备/增益/命令/包长/通道/速度、ISO50、Normal0和单张收尾不变；不写软件快门4或黑场5，不换内核、不自动预位下一张。可选calibration-on-connect继续按前轮相同顺序只读。

header248使每包前240字节payload存入OHCI coherent descriptor，并从read(event)返回；其中4字节是厂商tag/序号，236字节是像素样本。其余3856字节从streaming mmap页返回。QUEUE的PAYLOAD_LENGTH及槽跨度仍4096，重组event前缀+mmap有效前缀，排除槽尾未写A5。每个原始event和STOP后完整DMA均保存，不把重组数据冒充独立线侧抓包。对照细节见LINUX_ISO_DMA_REVIEW.md。

实际磁盘OHCI模块SHA c928400980a0eebe2f2cd369a15eeb28ad2311a5c28eebc606bdcf5f7b29be1a，运行build-id与ELF note一致。实际AArch64反汇编已确认header_size>8时额外payload被memcpy进event且无额外bswap，不只依赖公开源码版本名。

## 候选与验收

纯Rust候选830872字节，SHA256 412b3c339767ec06d2add1f789165177131711fa550a4a3688c8c7dbbc93095a，59项离线测试/ARM musl release通过，实际上传新路径phaseone-raw-header-probe。旧1d319源码/ELF已冻结在artifacts/calibration-open。本次同时仅补日志local_node_id文本、armed的readiness_scope/ccd_ready_verified=false，未改变代际保护或相机行为。

先运行相机stream关闭的header248空队列，检查全部A5、零完成包、资源释放；通过且相机确认为当前H25/Normal0后才能请求一张实际快门。实拍待验收，不因离线测试和空队列标记通过。

## 结果如何解释

- coherent事件样本有非零像素而mmap体零：收窄到PPB分拆/streaming DMA/映射/cache或槽解释；不同图像位置也可能不同，不能仅以两区域直方图不同比例直接判坏，需查看重复格局和原始样本。
- coherent事件236字节样本/包和mmap都零：普通payload页缓存解释减弱，但不是整幅线侧独立观测，仍不能证明CCD损坏或排除VIA/PHY链路。
- 完整数据恢复非零：仍需场景有效性验证，不能只根据非零计数宣称照片正常。
- 原厂命令失败/复位：保存部分原始数据及错误，不重发或盲目预位；ROM不可读时按已授权C7断10秒恢复。

## 实机前置结果

header248空队列已通过：实际context header_size248、queued11345/completed0、46,469,120B全A5、cleanup成功。排队时既有dma_alloc_from_pool警告仍存在（记录header248-empty.log及板端完整kernel-after-header248-empty.log），无OOM，swap启用，不能忽略或称完全无内核告警。实际模块布局和Rust重组已独立审阅。

PID10699实际/proc/exe SHA与412b3c33候选相同，H25/Normal0/ISO50，calibration-on-connect完成，generation12，armed elapsed2.464479s；该armed仅host_rx_and_stream_command_ack，ccd_ready_verified=false。等待用户一张有唤醒的明亮场景，30分钟首包窗口。此时尚未通过真实payload/像素验收。

## 实拍结果：仍全零，缓存解释减弱

用户确认“拍完了”，未提供该轮灯态/功耗，不能将软件cleanup成功扩展成物理功耗正常。PID10699收到完整11089包，计数14835→14836，generation12稳定、TS完成、cleanup_ok=true，已退出，无自动重新预位。

coherent event直接返回的像素样本2,617,004字节（11089×236）全部为0；剩余streaming mmap体亦全零。包重组后的wire SHA仍7ad44abc…、sensor SHA仍ac491dd3…。独立板端parser从每个原始event offset20按248分段：每个前缀厂商tag/seq正确，拼接对应DMA有效体与保存wire完全相等；槽尾未写240字节保持A5，未用256槽亦全A5。未发现事件解析或重组丢失非零数据。

完整归档1,508,018字节，SHA256 d7c87b42ca4518dc2b603b9d4a72f7585e09dd58b3d4b68c4b4d16b80e444e47。

该结果削弱“只有streaming payload页cache/mmap错所以像素0”的单一解释；约2.6MiB样本绕过该路径后仍为0。它不证明CCD损坏，不证明线上全部像素0，也不唯一排除OHCI/PHY/共同PCIe层异常；外部唤醒/同步及机内普通图像生成仍需和共同接收层区分。未发现可声称修复的新寄存器写，不追加同条件重复拍摄。

完整证据已下载Mac，SHA匹配，并在Mac以第二个独立脚本复核全部11089事件/槽，样本全0和重组一致结论不变。记录evidence/header248-local/mac-independent-audit.json。
