# Capture One 按后背选择通信流程：2026-11-14 复核

用户已确认屏幕故障为焊接问题，要求停止显示排查，优先完成后背接收。本轮重新通过 REA/Ghidra 分析 Capture One 的原二进制，而非只复述旧报告。

## 目标与证据边界

目标为 Capture One 9 的 `P1CaptureCoreNet32.dll`，SHA256 `40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99`。17个函数完整的 REA Evidence、反汇编和伪代码保存在 `evidence/c1-communication-20261114/rea/`，索引为 `index.json`。这是静态代码证据，不代表观察到 Capture One 本身的实时火线事务；未知间接调用与缺少原始类型的限制保留在每份 Evidence。分析完成后已关闭原生分析会话。

## 已确认的分流

| 项目 | LightPhase BB010542 | H25 CC001193（历史实读，本轮换机后须重读） | 原厂依据 |
| --- | --- | --- | --- |
| provider | Phase One CSR | Phase One CSR | ROM/provider识别；不能由外观或同为火线推定协议 |
| agent | Legacy | Legacy | CS48 bit8选择Enhanced；H25不是因为较新就走Enhanced |
| 尺寸 | 3120×2060 | 4134×5488 | 实读CS04/08及CS38格式；不能复用另一型号的RAW长度 |
| 总线参数 | S200，payload2048 | S400，payload4096 | CS6c上限与已实现的型号路线 |
| 厂商头 | 无 | 每包4字节；type+BE24序号 | CS44 bit23决定stream构造参数；后续解析见既有H25逐包证据 |
| BeginTransfer 0x81 | 不发送 | 发送TS10=0x81000000并检查应答 | 设备缓存+0x122；既有证据将该缓存闭合到CS44 bit23 |
| 完成状态 | 原厂返回0xff，不读取TS18 | 轮询TS18至0x30 | CS44 bit23；10ms轮询，约10秒期限 |
| 丢包重传 | 未声明支持 | 历史本机CS44 bit25支持 | 原厂另有重传流程；当前Rust尚未完整实现，不能把缺包当成功 |
| ISO | 50/100 | 50/100/200/400 | 型号表结合实读硬件gain；H25高ISO含软件倍率，并非四档硬件gain |

CS48 bit8置位时，工厂创建 `EnhancedCaptureAgent`，构造代码包含notify/stop/monitor/transfer/process线程。这证明它是另一条实现，尚不证明该分支已被完整恢复或移植。P20/P25等应以实读能力选择路线，不能把型号名直接等价为Enhanced。Leaf Aptus/AFi/Valeo的SBP2/vendor-CDB路线来自既有独立分析，本轮没有重逆向Leaf库，不把Phase One CSR命令发送给它们。

## 新证据中的关键调用

| 函数 | 本轮结论 | Evidence ID |
| --- | --- | --- |
| 10231bc0、1022a080 | CS48 bit8与Legacy/Enhanced工厂分流 | ev_cddbb5bb592345e5c3d1121febf8b080a7605e566d2e4d744210cee81e9bc57a；ev_e43317b3df7c7e37bc2d9ef26cd77c064bf4a5ac60265e06ffd8490db22aa073 |
| 1024cc70、10265c30 | CS44 bit23传入stream，保存为+0x70；中间构造调用链结合既有H25证据 | ev_92c58f1117d768d9914cf0c552d4cbaeb5a14bd7efdcb5d287ddadc2afa69781；ev_0568cc800be014ce305b2661a9a0d808d4a1f814f635b21125dea3f236c2b164 |
| 1024f6a0 | SetupTransfer后启用TS，再BeginTransfer；有头容量减4 | ev_17abd49870d6b9ebbf3c1bbcb8edf74f26f1a963cab7c9ccd28e21bcc2f3b5b0 |
| 102664e0、10224160 | 普通BeginTransfer按能力发0x81，经TS10命令与应答路径 | ev_3a06b6d7ce16363245075ae1186206af4b4a657a70ed96598cd269c55ca93369；ev_3656e2844dce2568c2ab33f2913b467368769d7421fef1f26ecf0a15767b9d41 |
| 10230630、1024fc00 | 无bit23立即返回ff；有bit23读TS18；30或ff完成 | ev_06872bd2c458efcfce17f03ba3caf260f485ec05a840a59372f8f5852bf2c889；ev_3f8d81afad3835e99ca541e86a7b6884866938c70d5249de0ff21c55e6aa5d9c |
| 1024fd50 | bit25才进入缺包检测/重传；有超时与取消分支 | ev_3aa6812a984b71556bc152f10f4383f928d90f51acfa7cf1abb1229f63e9d4b2 |
| 10250480、102305a0 | 正常结束先TS08=0并Sleep(100)，再主机结束/释放 | ev_b8903209a461e7eb7a72f022291fe7185b59f6c783bb8bd202e5dcc08e9a77ec；ev_d7f0ed3524963a3d49d3e689a6a3a9a207600ef09cc10c6b47ec5016df109df2 |
| 102257a0、10223270 | ReleaseChannel调用参数ff/0/0；TS00低16归0，TS04归ff | ev_7cfe4d1a2f6bfccef0fc4dbf48cae3029358435221da22275c53deed80c7cc90；ev_383f0cb35c497bee3d5ad17b56312b09925a84af6d1ad88011bdafcc01824d11 |
| 10243820 | Enhanced独立对象及线程构造，未声称完整实现 | ev_7e8075035507923f7346e86a21009779e86596cd608c82e1c4cb0e019ef1a0f3 |

## 与已部署代码的对应

`src/capture.rs`按live header能力选择0/4字节、S200/S400、0x81与TS18轮询，`Session::cleanup`包含TS08关闭、100ms等待、主机RX停止和TS参数归中性值。`src/device.rs`的身份恢复路径不再因完整CS44读取失败而拒绝停止。逐帧gain、首次及拍后5秒等待保持。

这不是逐条事务完全一致的复刻：当前还有额外的写后读回、取消/异常保护、无H25重传、严格包序检查等区别。5秒是本项目保护间隔，本轮未在原厂代码中证明该固定值。不能把LightPhase的无状态查询分支改成H25命令来猜修复，也不能从“原厂有结束函数”直接推导当前高功耗就是缺少结束命令。

## LightPhase 本轮单张对照：失败

- 生产CLI SHA256 `4a4a70ed2476447f2318e54aab7ad3d0e48a8e6a0999c257ef168aaed02b4e51`，Qt `d0c10def8aeaaadd9922b5ab9a97a02e593972a2a46183104f0689e8262723fe`，内核/GUID模块保持当前生产版。未更改DMA、带宽、包长；无额外待拍CSR轮询。
- BB010542实读CS44=0x00163bbf、CS48=0；ISO50，6277槽、2048字节、S200。校准身份匹配，SHA e2562ac312d0fde38d39707ee71ab6851786ac49416dba26b943db3b8a4969f0。
- 会话为 `/userdata/phaseone/photos/continuous-20261114-154054-740-3443-1`。用户按本轮请求唤醒并释放一次快门，报告无JPEG、整板约11W。不能把这次11W与以前仅后背轨的6W直接等同。
- RAW实际0字节、accepted_packets=0，generation3→4，随后内核进行了gap优化；首错保护已自动暂停。故障发生在解码/JPEG之前，功耗本身不能判定CCD具体内部状态。
- 复位后原generation的TS停止写入被保留的保护逻辑拒绝，主机RX停止成功；`cleanup_ok=false`已明确记录，未把它称为正常结束或恢复成功。
- 排队阶段已有两次`dma_alloc_from_pool`告警（内核1576秒之后的1586秒，曝光复位约1877秒），调用链到ohci描述符分配。该告警历史已存在，不能称新发现或直接证明它导致零包；最终host_rx_ready确实完成。背景扩容/重试与曝光时DMA推进仍须分开取证。参考[上游pool.c](https://linux.googlesource.com/linux/kernel/git/torvalds/linux/+/6c790212c588fddeb0d852f2790840753bb604b1/kernel/dma/pool.c)，本板内核仍以实际构建源码为准。
- 完整归档已下载 `evidence/ts1f-20261114/lightphase-model-review-20261114.tar.gz`，47625字节，SHA256 `6ed92cdc201e85bd32cdadb11ba103249f0c362070a556cbaa32f627cbc7627d`，成员清单与哈希校验通过。

## 换 H25 的对照边界

用户已授权换背。先停止整个服务、C7低至少10秒并保持，实读gpio119=0且总线仅fw0；用户确认H25接入后才恢复12V。新SN必须独立读取ROM、CS44/48/6c、几何和校准身份，不沿用BB010542缓存。首张成功也只证明该张，不代表连续拍摄验收。H25若同样失败，可增加主机公共接收路径的嫌疑，但仍不能单凭换背排除线缆、供电或PHY问题。

本轮未宣称已支持所有Capture One相机；Enhanced、Leaf、H25重传、跨型号完整验证以及白平衡/原生IIQ/EXIF的原待办继续保留。

## H25 CC001454 实测追加（当地日期已进入2026-11-15）

实际换入的是CC001454，不是上表历史CC001193。GUID00e05800008405ae，CS44=0x1b82b6ff、CS48=1，几何与传输参数相符。新从机内下载1005888字节校准，ID37772、extra1793864698，SHA256 e3021a0dcb1573e9419f53934bc1b1d99fdcde4b99b512cc8d8f83dce263cff6；未借用另一SN的校准。

会话`continuous-20261114-155621-600-4274-1`：

| 帧 | 接收/停止 | 曝光有效性及后续 |
| --- | --- | --- |
| 1 | 11089图像包、RAW45374784字节、计数14817→14818；TS18=0x30；TS08关闭100ms、RX stop、TS00/04释放全部成功；generation8未变 | RAW全零；JPEG5455×4096生成。用户表示曝光参数不对，故不当作有效场景验收 |
| 2 | 同样完整11089包、RAW45374784字节，计数14818→14819，cleanup_ok=true；用户报告功耗正常回落 | RAW仍全零，需继续区分曝光操作、后背状态及源数据问题，不能仅凭包数认为有效成像 |
| 3（未请求用户拍摄） | 自动再预位的mmap DMA buffer返回ENOMEM，TS尚未启用，cleanup_ok=true | 首错guard停止整个服务，打断第二张尚未结束的显影；不是第三次曝光卡死，也不是ROM busy |

内核明确记录`fw_iso_buffer_alloc → __kmalloc_large_node`的order5分配失败，即申请128KiB连续内核内存时没有可用块。失败时空闲约24MiB、无128KiB及更大空闲块，swap仍约962MiB可用；“再开swap”无法直接等价解决连续物理内存压力。此前排队描述符的atomic-pool warning是另一处分配，不混为本次mmap栈。

旧显影的全图H25浮点target及CPU副本各约341MiB，加上RAW、CMM、JPEG、父界面预览与再次接收叠加，存在可修复的峰值。当前修复方向是在实际Qt/XCB和独立EGL路径中均按256行处理浮点target/readback，逐条复用相同Film/Gamma/ICC，保留全幅sensor纹理以跨条采样；不通过缩图降低输出分辨率。代码构建/真实GPU像素一致性与连续实拍结果须另行记录，不预先称此改动修好LightPhase零包复位。

IIQ导出还发现板上缺少Pillow，原始错误已保存；JPEG生成与RAW保存不依赖这一步。依赖补齐后需重新导出验证，仍不能宣称IIQ已与Capture One逐字节一致。
