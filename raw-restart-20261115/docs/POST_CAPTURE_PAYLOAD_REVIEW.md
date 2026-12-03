# capture-02 后：输出来源与 payload 布局独立复核

日期：2026-11-15。只使用本轮新原厂驱动/CaptureCore反编译、本轮新后端源码、本轮capture-02日志、公开Linux stable v6.1.141源码。没有引用旧诊断结果，没有操作板端、没有修改内核或后端。为缺失的Windows host转换函数单独新开REA/Ghidra会话；已正常close。新证据保存在`evidence/driver/post-capture-rea/`。

## 结论

1. 在已恢复的Windows host capability→ISOCH_PARAMS→driver接收链，没有“把CCD像素源换成另一来源”的写操作，也没有把零编码恢复成真实非零像素的额外解码。host能力只改变DMA组织方式、允许/拒绝返回ISO头、buffer分块数与速度编码。已见的数据操作是头部处理、字节交换、拷贝、序号校验与每packet首DWORD哨兵初始化。
2. stream begin**确实含相机写控制**，所以不能把整条begin链称为纯host配置：正常参数路径可以发送stream command `0x81, argument=0`；另一显式路径写`0xf8040004=0x10`。目前没有证据把这些操作中的任一隐藏位定义为CCD源、模拟链唤醒或sensor-vs-test输出选择；更不能自行补一个值。
3. 公开6.1.141实现可以明确排除**标准cdev/PPB布局下**“header_size=8意味着mmap里只有8字节头、像素留在未读的另一个标准缓冲”这个解释：8字节总线头/时间戳走内核专用header区；payload走mmap页的独立DMA descriptors。当前后端按这个契约读取，没有遗漏标准第二像素区。
4. 本轮日志进一步记录：11089个4096字节payload的首DWORD恰为`0x40000001..0x40002b51`，其余4092字节全零；停止DMA的原始对应slot与iso-payload逐slot一致，未接收尾部保持A5。这个结果与“读到了cdev事件头、错了统一stride、file writer才把像素变零”不相容。**但没有独立链路抓包，仍不能从公开源码证明板端特定vendor kernel/控制器实际发出的DMA等于线上的全部数据，也不能证明CCD一定在输出有效场景信号。**

## 原厂目标身份

- 驱动：`p1c1394_xp_x86.sys` SHA256 `0e909f652d850bcde2c3e26e4c564959d7682313b511369c6ab6552531455fc1`，image base0x10000。
- DLL：`P1CaptureCoreNet32.dll` SHA256 `40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99`，image base0x10000000。
- 下文VA与各自原始镜像绑定；pseudocode不是原始源码。对于关键寄存器参数及尾部，另读assembly核对，未依据函数候选文件名推断语义。

## Windows host能力转换：只配置接收组织

链：DLL `0x102416f0` → `DeviceIoControl 0x2220b0` → driver `0x11b36` → IRB0x13 level2 → host capability输出至48字节host信息的+0x18。另有speed查询、最大异步长度等字段；这些是1394主机信息，不是相机pixel source寄存器。

新恢复的DLL `0x102418d0`（证据09、assembly17）把TransferSetup转换成0x5c ISOCH_PARAMS：

| 已确认赋值/分支 | 效果 |
|---|---|
| memset(output,0,0x5c)，`output.flags=0` | 默认不启用driver软件16-bit swap、去vendor头、sequence校验；这不意味着应用上层不处理头 |
| channel=TransferSetup首byte | 选择ISO接收channel |
| speed=`0x102415e0`转换 | host code0..5分别转成1/2/4/8/0x10/0x20 |
| B=TransferSetup+8的u16；T=+0xc的u32 | packet容量和总包数 |
| HostCapabilities bit2置位（stream） | P=0x418，N=ceil(T/0x418)；N==1时P=T |
| bit2清零（packet） | P=0x100，N=4，mode=0 |
| packet且cap bit0x10，或stream且(cap&0x14)==0x10 | 抛出“不支持返回ISO头”的错误 |

这个函数没有camera register read/write、没有用户命令发送、没有传感器像素算术。assembly`0x1024197a`置flags=0，成功分支一直到`0x10241b2e RET`，尾部没有被省略的source切换。native limitations中的terminal calls包括实际throw与INT3断言，不在正常成功路径。

DLL `0x10240620`（证据06）直接调用转换器，校验caller输出buffer至少B*T，然后把**同一个caller pointer**传入`DeviceIoControl 0x2220ff`（CAPTURE_IMMEDIATE2），input size0x5c，output sizeB*T；等待pending。这里没有另一个“先收头、后下载像素”的指针转换。

驱动对应链是`0x14b06 → 0x13b90/0x14344 → 0x133c0`：分配IRM带宽/channel、资源、挂接buffers、listen。packet资源flags0x45，stream flags1或9，cap bit4时nQuadletsToStrip=1。它们影响**总线接收缓冲呈现**；不能当作CCD数据源选择。IRM维护可能写总线资源管理器，这与写相机CCD CSR是不同的操作。

## 原厂接收buffer里的数据操作

完整原始driver证据在`evidence/driver/rea-live`，本次重新对照如下：

- packet `0x13632`：从staging copy至caller；flags4可交换每个16-bit字相邻bytes。
- packet mode1 `0x138a2`：验证首DWORD高8位0x40/低24位序号；flags8可去4字节vendor header；flags4可swap；不做加偏移、移位还原、压缩解码或把某种全零值映射成亮度。
- stream `0x13042`：直接caller DMA，可能原地swap16；`0x131ae`另外可以bswap32序号头并检low28递增。两者都没有另一图像来源指针。
- Windows host返回ISO头时的packet staging有+8起点、B+12 stride。这不是Linux payload必须加的偏移；当前DLL converter还直接拒绝不支持剥离的host组合。

本次另查到DLL `0x10266330`（证据04/10/assembly11）名为日志上的ClearFrames。仅看pseudocode容易误读为清图：assembly`0x102662de..0x102662ed`的caller把buffer pointer装ECX、B/4装EDX、packet_count压栈；callee`0x102663e4`只写`DWORD[packet_start]=0`，下一次地址加`4*EDX=B`。**它只清各packet首DWORD，完全不遍历每packet剩余像素。** 没有证据用它解释45,374,784个像素byte变零。

DLL `0x10265f30`（本轮已有frame_first_decode证据）对带头与无头buffer作tag/序号解释：有vendor头时从首DWORD取tag/sequence；无vendor头时以buffer位置合成序号并根据首DWORD非零合成tag0x40。这是完成检测，不是像素解码。该事实也说明必须区分“协议头valid”与“像素有场景信号”。

## source buffer / stream begin：实际camera写与未知语义

本轮CaptureCore已恢复：

`0x1024f6a0 legacy BeginTransfer` → `0x102660e0 SetupTransfer` → `0x10224c30 / 0x10225010 StreamingBuffer SetupAndStart` → host receiver准备 → `0x10223270 SetTsStream`写packet size和channel/speed → `0x102305a0 HostCapture(1,...)` → `0x102664e0(0)`。

`0x10225010`里的host start offset（TransferSetup+0x1c）和host allocation/output pointer是**本机receive pool中的存放偏移**。它校验host allocation可用长度，按B或B-4计算T，必要时扩容，再通过虚方法将host buffer区传入平台I/O。这里没有发送一个从host源地址读取像素的camera命令，不应把这个offset任意解释为sensor source selector。

独立新查`0x102664e0`（证据14）：

- param=0：若camera对象+0x122条件为真，调用`0x10224160(0x81,0)`；正常BeginTransfer明确传0。
- param!=0：写token`0xf8040004`值0x10。这是不同的显式调用路径，不是从Windows host能力转换自动产生。

`0x10224160`（证据15）写token`0xf8380010`值`(opcode<<24)|(argument&0xffffff)`，然后`0x10224200`（证据16）读group0x38/+0x14的命令结果并验证0/错误。故normal opcode0x81确为有返回检查的camera控制，并非host memcpy。观察到argument=0；没有从这条函数恢复出传感器/测试源位定义，不能断言0会选错源，也不能推测替代值。

这次检索范围没有发现“Windows-specific begin暗中再打开像素输出来源”的额外独立操作。此结论限定上述已解析链；虚函数跨平台实现、其他相机初始化及固件内含义不因此被全局排除。

## Linux header8/PPB：头与payload地址的直接源码证明

参照保存在`evidence/driver/transport-review`的公开stable v6.1.141源码；它与本轮板端版本号相同，但不是板端vendor build的byte身份。

1. 新后端`abi::receive_control`设置HEADER_LENGTH=8、PAYLOAD_LENGTH=slot_size；context type=RECEIVE(1)、header_size=8。没有把vendor header设置为额外strip header。
2. `core-cdev.c:1094`以`a->data-client->vm_start`计算**mmap payload offset**，检查其位于已映射页内。`ioctl_queue_iso`每接受一个descriptor，payload += packet.payload_length；调用者queue与slot逻辑使用相同的固定slot_size。
3. `ohci.c:3004`单channel RECEIVE明确选择`handle_ir_packet_per_buffer`。`queue_iso_packet_per_buffer`（3343）：packet_count=HEADER_LENGTH/context.header_size=1；header_size=max(8,8)=8；payload_per_buffer=slot_size/1。
4. `ohci.c:3381..3384`首descriptor的req_count为8，data_address指向`d_bus+z*sizeof(descriptor)`，即**内核descriptor/header storage**。不是caller mmap地址。
5. `ohci.c:3386..3404`为剩余slot_size建立payload descriptors，每个data_address=`page_private(buffer->pages[page])+offset`，覆盖mmap对应payload页面；跨页时继续下一页。没有第二个未导出的payload区。
6. completion `handle_ir_packet_per_buffer`（2809）对payload范围做`dma_sync_single_range_for_cpu`，之后`copy_iso_headers`（2782）只把内核header区转换为事件bytes。header[0]是ISO总线头，header[1]是timestamp；仅当header_size>8时才把payload quadlets追加进event header。当前为8，**vendor首DWORD留在mmap payload**。
7. backend `poll_batch`按header个数pop pending slot，offset=slot*slot_size，复制整slot；`packet_from_slot`仅按event.data_length裁剪，不补零。当前source没有把payload误指向事件Vec、header storage或page padding。

[Linux core-cdev.c](https://github.com/gregkh/linux/blob/v6.1.141/drivers/firewire/core-cdev.c)、[Linux ohci.c](https://github.com/gregkh/linux/blob/v6.1.141/drivers/firewire/ohci.c)是上述行为的直接源码。

因此标准实现里header8应读作“event每包回8B metadata + mmap每包slot_size的payload”，不是“mmap每包8B”。如果实际packet较短，UAPI约定未写满区域不会由下个packet紧挨覆盖，必须按slot_size前进；当前代码正这样做。header8=12或16才会改变payload额外剥离量，当前没有这样配置。

## 与capture-02记录的对应及证据限度

本次本机能读到的是`evidence/capture-02-result.log`与`capture-02-independent-audit.log`，包含本轮板端审计命令及输出；本子任务没有重新访问板端、没有独立重新读取45MB原始文件。因此以下数字归因于**日志记录的本轮审计**，不伪装成子任务重新算出的hash：

| 记录事实 | 排除的普通解释 |
|---|---|
| 11089个4096B payload，头完全递增0x40000001..0x40002b51 | 不是统一8B cdev事件头被错误当作每包payload；普通错stride会破坏此位置关系 |
| 每个4092B body连padding都为0，总45,376,188B | 不是仅最终sensor裁切造成全零 |
| iso-payload与dma-stopped对应slot逐slot一致，mismatch=[] | 不是后续像素文件序列化单独把非零DMA像素改零 |
| sensor去vendor头并截取45,374,784B后全0、A5=0 | 去4B头/16-bit swap不能产生这些零；交换字节对全零恒等 |
| 未接收尾部所有bytes仍A5 | 地址/映射整体仍可区别已处理与未接收区域；不能把全映射初始零误称像素 |

wire SHA256 `7ad44abc93be72cda9bd810ce753fd540d824f6880b14331c04b3009f4ee7faf`；sensor SHA256 `ac491dd305ad39912f8509751e11faad4f9465745ed95c1445722c4f7243f750`。

严格结论是“标准布局与用户copy路径未发现漏像素区；本轮mmap被归档的body是零”。不能再推出“相机线上发出的body必定全零”或“CCD/模拟电路已确认损坏”：这还缺独立bus packet/控制器实际DMA证据及固件/相机状态的关联观测。也不能把单纯没有A5当作图像有效；正确私有序号加完整长度只证明传输协议完成。

## 复核清单

- host capability到驱动flags是否改变camera source：已回答，所查转换链无相机写；仅host组织。
- 除swap/去头外还有何数据变换：已回答，包括seq头bswap、拷贝、host头strip、首DWORD哨兵初始化；无已见的像素数值恢复。
- begin是否额外camera操作：已回答，有0x81/arg0及另一显式路径写，语义边界明确。
- Linux header8是否只收头：已按6.1.141 PPB源码否定标准布局解释。
- 能否绝对排除板端特有DMA/内核问题：不能；没有访问板端或独立抓线数据。
- 根因是否已经确定：没有。此次结果支持继续恢复/核对相机初始化和固件状态，不支持再靠不明flags猜值解释或改写证据。

## 新REA证据索引

- `02-host-limits-dossier.json` — `ev_0e53b50997cfc1adc1c7a182b709fdd400609dd687cf91d39abed91e2931c7a7` — `{'procedure': '0x102416f0'}`
- `03-host-conversion.json` — `ev_6bdb788e8f4b0df805fd4a04682f2696c1676d1e6e978ca2e29301073addc8de` — `{'procedure': '0x10241eb0'}`
- `04-clearframes.json` — `ev_7bed1aa14e9b396275d9d8e14a69e88d0f71bbd8232a83d3b578aaf6c1380c89` — `{'procedure': '0x10266330'}`
- `05-buffer-flags.json` — `ev_031105cb92fd254a6b2485ce81d7c916bf1bc93ec577342f38d40b9ba8315bb9` — `{'procedure': '0x10266410'}`
- `06-win-queue-thread.json` — `ev_47c37713822468a667eccb3a2d1c9086695cd5e65b92d52eea587fc0307c8455` — `{'procedure': '0x10240620'}`
- `07-host-bandwidth-conversion.json` — `ev_a32d591d566cf421b6a2b756f9e26893acf8558880dd9300bec78a31e5e983c1` — `{'procedure': '0x10241350'}`
- `08-host-capability-conversion.json` — `ev_5455829b54d5a30ffda72e8b06dc107b81ca7cef25af85c0b714cdaad04eec1e` — `{'procedure': '0x10242810'}`
- `09-iso-params-conversion.json` — `ev_55877212a4bbf9917dabaed470a4d79a7d7925615f281f4a3b15b9c42cff9bab` — `{'procedure': '0x102418d0'}`
- `10-clearframes-confirm.json` — `ev_7bed1aa14e9b396275d9d8e14a69e88d0f71bbd8232a83d3b578aaf6c1380c89` — `{'procedure': '0x10266330'}`
- `11-clearframes-registers.json` — `ev_0d148ede54cbbee73c1835cc5a940137d7b285f0026cce134acd69d56522b53b` — `{'procedure': '0x10266330'}`
- `12-stream-nearby.json` — `ev_bef9a5bad39f52539be5e70ea3958b9831b5141e98adcf2c3bc71a58356e0834` — `{'procedure': '0x102661f0'}`
- `13-streamsetup-registers.json` — `ev_5708a71a6742d327af15404ce8fb7c401ec2b3d4fb553f19d4bd192776c9e724` — `{'procedure': '0x102660e0'}`
- `14-begin-source-command.json` — `ev_f0cff29cbd12945eeab5dfeff9dbb957937fad52040441b495d23b44f17eacd9` — `{'procedure': '0x102664e0'}`
- `15-stream-command.json` — `ev_8797471c5d7b475e1002a9a81a863aceca98d8143cf2a26073b6a17ad4a4bbcb` — `{'procedure': '0x10224160'}`
- `16-stream-command-wait.json` — `ev_11db84119693b82cbc37cf7246aa6c772e649ba81fa06523fcd43debfa2a8f99` — `{'procedure': '0x10224200'}`
- `17-conversion-assembly.json` — `ev_e1d5baec8f55787c81bfd77450572c2c3420168e3140afb968ba2dbbfcf52cdd` — `{'procedure': '0x102418d0'}`

此外复用本轮CaptureCore的`driver_host_limits / stream_config / stream_setup_and_start / legacy_begintransfer / set_ts_stream / frame_first_decode`完整Evidence，及本轮driver callback/资源证据；未读取旧轮次分析。
