# Calibration / ASYNC：原厂 P1C1394 传输契约

2026-11-15。原厂目标`Drivers/FireWire/Phase One/p1c1394_xp_x86.sys`，SHA256 `0e909f652d850bcde2c3e26e4c564959d7682313b511369c6ab6552531455fc1`，image base0x10000。新独立REA证据只写`evidence/calibration-open/driver`。只读原二进制，不操作板端；本文不猜测camera内部地址。CaptureCore六quadlet及command2803由peer的本轮`calibration-open/capturecore`证据独立核对。

## 结论与关键区别

- `0x2220b6`是**有本地1394 address-range backing store的双向ASYNC事务**。24B命令写成功，只表示命令包已完成；用户IRP仍pending，直到相机对本地范围的操作通知累计覆盖预期字节数。
- 相机向主机write的内容由Windows bus driver先写入backing MDL，`0x10bae`再收到通知。该函数不读取camera payload头，不做swap，不拼接Windows packet header；它只按通知的nLength递减remaining，并在恰好0时复制整个原始expected-length buffer给caller。
- 24B中前8B是**本地主机1394返回地址**，不是camera DLA、更不是CPU虚拟地址。Q2在wire上是`0x0170fffc`。反编译的LE u16 `0x7001/0xfcff`是这个wire编码的内存表现，不是另外两个相机寄存器值。
- Linux cdev没有Windows backing-MDL自动处理：收到REQUEST2后必须校验来源/地址/长度，把数据按请求offset写到本地Vec，并对每个request handle调用SEND_RESPONSE；外发命令的RESPONSE与camera回写REQUEST2是两类独立事件。

## 入口、状态与精确调用链

`0x14b06` dispatch `0x2220b6` → 先`0x10a98`取消旧pending命令 → 映射caller输出MDL并要求非NULL → `0x12dfa(extension,&irp)`。

`0x12dfa`要求InputBufferLength=12且SystemBuffer非NULL；若扩展+0x5d没有注册本地地址，先`0x11f4a`；再`0x11910`查询local node ID；构造24B；安装cancel routine `0x10b16`；把原用户IRP存入扩展+0x168并标pending → **调用点`0x12fb6`调用`0x127e0(...,6,extension+0x2b0)`**。

`0x127e0`必要时重新ROM发现，再构造IRB FunctionNumber=1 async write，目的offset来自ROM第五区（扩展+0x88低DWORD/+0x8c高word），length=nBlockSize=6*4=24，flags=0，generation=扩展+0x14。Mdl仅描述这24B主机内存；destination node由对应device stack确定，不能从MDL中读取。原生reserved nSpeed/tCode字段被写2/1；现代Linux应使用明确block-write tcode，不移植这些Windows reserved字段作为camera协议字节。

`0x11170`封装IRP_MJ_INTERNAL_DEVICE_CONTROL和下层IOCTL0x22021d，完成`0x1085e`只发event并返回STATUS_MORE_PROCESSING_REQUIRED。它等下层status；status0x102时最多约17次尝试、失败间隔40ms。**该重试属于原厂下层请求实现，不是建议Linux重发结果未知的相机写命令。**

## 本地主机地址注册，不是camera存储地址

`0x11f4a`先`0x11d72`释放之前范围，再申请IRB FunctionNumber=0x11。IRB32 union从+0x48开始：

| IRB绝对offset | AllocateAddressRange字段 | 原厂赋值 |
|---|---|---|
| +0x48 | Mdl | 描述扩展+0x218指向的0xfffc字节nonpaged pool |
| +0x4c | fulFlags | 0（返回ADDRESS_RANGE为native小端结构） |
| +0x50 | nLength | 0xfffc |
| +0x54 | MaxSegmentSize | 0xfffc |
| +0x58 | fulAccessType | 3（标准READ/WRITE组合；无LOCK） |
| +0x5c | fulNotificationOptions | 3（READ/WRITE完成通知组合） |
| +0x60 | Callback | `0x10bae` |
| +0x64 | Context | device extension |
| +0x68/+0x6c | Required1394Offset | high16=0xffff，low32=0xf0df0000 |
| +0x70/+0x74 | FifoSListHead/FifoSpinLock | NULL/NULL |
| +0x78 | AddressesReturned | 初始化0 |
| +0x7c | p1394AddressRange | extension+0x21c |
| +0x80 | hAddressRange | 初始化0，成功后保存到extension+0x2ac |
| +0x84 | DeviceExtension | extension |

0xfffff0df0000是**主机本地1394空间的原厂请求地址**，不是本报告猜测的camera内部地址。完成后从返回ADDRESS_RANGE重新取实际high16/low32；不应跳过返回值而永远假定原请求地址未变。

ADDRESS_RANGE布局为high16、length16、low32，共8B，保存在extension+0x21c/+0x21e/+0x220。它不是64-bit CPU指针，第二个u16也不是address的一部分。原始分配buffer的CPU指针另在extension+0x218；handle另在+0x2ac。标准IRB语义参见[Microsoft AllocateAddressRange](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/1394/ns-1394-_irb_req_allocate_address_range)。

`0x11910`使用IRB0x14、fulFlags=1（USE_LOCAL_NODE）取完整16-bit本地NODE_ADDRESS；没有把camera node ID放进return address。参见[Microsoft Get1394AddressFromDeviceObject](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/1394/ns-1394-_irb_req_get_1394_address_from_device_object)。

## 24B wire构造：可直接实现的字节表

设input12B为U[0..11]；N=`u16_le(U[6..8])`；local node为L；实际返回48-bit本地地址为A。

| wire offset | 字节/值 | 身份 |
|---|---|---|
| 0..3 | `BE32((L<<16)|(A>>32))` | 返回node ID + address high16 |
| 4..7 | `BE32(A&0xffffffff)` | 返回address low32 |
| 8..9 | `01 70` | 原厂协议控制u16=0x0170 |
| 10..11 | `ff fc` | 原厂协议容量u16=65532，与registered backing store容量一致 |
| 12..13 | U0,U1 | 命令两byte保持原顺序 |
| 14..15 | U3,U2 | input+2的u16从LE转BE |
| 16..17 | U5,U4 | input+4的u16转BE |
| 18..19 | U7,U6 | input+6的N转BE |
| 20..21 | U9,U8 | input+8的u16转BE |
| 22..23 | U10,U11 | 最后两byte保持原顺序 |

关键assembly：`0x12ea4..0x12ed0`分别构造node/address并BSWAP；`0x12ed6`明确MOV 0x170，`0x12edf`MOV 0xfffc，再逐u16换序；所以应说wire Q2=0x0170fffc，不应把反编译里的0x7001当wire值。

peer当前CaptureCore六quadlet公式将Q2解释为`((asyncSpeed&7)<<24)|((maxRequestLog&15)<<20)|rounded_capacity`；driver的数值正对应speed1、maxRequestLog7、capacity0xfffc。**协议子字段命名与取值依据应以peer DLL证据为准；driver本身仅能直接证明固定0x0170/0xfffc及其wire字节。** 这里没有把0x0170武断当作payload长度368。

离线例子（不是板端实值）：L=0xffc0、A=0xfffff0df0000、input=`28 03 01 00 02 00 0c 00 00 00 00 00`，构造结果六个BE DWORD为：

`ffc0ffff f0df0000 0170fffc 28030001 0002000c 00000000`

对应expected=12B。例子验证代码/结果在`wire-encoding-example.json`，未发到任何设备。

## expected、预填buffer、camera返回与Windows元数据

`0x12e59`从input+6读取N；若N非零、caller MDL映射非NULL且N<=0xfffc，先把caller output buffer的N bytes复制到nonpaged backing store（extension+0x218）。之后无论是否复制，设：

- extension+0x2c8 = remaining = N。
- extension+0x2cc = expected = N。
- extension+0x168 = pending用户IRP。

因此这个接口本来是双向：对“camera从主机read”的命令，预填buffer是要发给camera的数据；对“camera向主机write”的下载命令，camera写入替换预填buffer。`command2803`的下载方向需要由CaptureCore命令构造/调用用途确认，而不是仅凭driver看到MDL就猜方向。

**没有额外数据包片头解析**：用户12B命令只是外发24B的尾部；相机后续返回内容从backing store的offset0开始原样复制N bytes，driver不去8B/12B/16B、也不16-bit swap。Windows IRB/MDL/NOTIFICATION_INFO的字段均不属于返回calibration bytes。若Linux给REQUEST2的data再加一层Windows记录头偏移，将丢数据。

原厂没有在入口统一拒绝N=0或N>0xfffc；这些值可以进入pending却无法正常完成或无法正确复制。Linux应把可复刻支持域限定为`1<=N<=0xfffc`且本机buffer/请求范围实际足够，不复刻这些未校验边界。

## `0x10bae`通知：只累计length，不解析payload

32位NOTIFICATION_INFO关键布局：

| offset | 字段 | callback用途 |
|---|---|---|
| +0x00 | Mdl | callback未读取；bus层使用的backing store |
| +0x04 | ulOffset | 本次请求在MDL里的byte offset；callback未读取 |
| +0x08 | nLength | 本次操作影响byte数；用于remaining递减 |
| +0x0c | notification type | callback未读取 |
| +0x10 | Context | 取得device extension |
| +0x14以后 | Fifo/RequestPacket/Response*等 | callback未读取/未修改 |

入口持扩展spinlock；若remaining==0或pending IRP==NULL，直接返回。否则：

1. remaining -= notification.nLength。
2. remaining恰好0时，将backing buffer的expected bytes memcpy至原caller MDL（可复制域为1..0xfffc）。
3. 原子移除pending IRP，释放spinlock。
4. 清cancel routine，Status=0，Information=expected，IofCompleteRequest。

它不检ulOffset是否连续、不查coverage、不拒绝重复块、不验证source node、不看opcode或checksum、也没有基于REQUEST2的用户层记录头。地址范围归属与request合法性主要依赖Windows bus层；原厂“总长度恰好N”不等价于严格coverage证明。重叠/重复通知可能提前完成；多出来的长度会下溢并不能恰好归0。Linux应按实际request.offset作coverage，而不是照抄不带offset的盲减计数。

标准MDL模式是bus层处理读写后通知；不是把原始IEEE packet交给这个函数。参见[Microsoft NOTIFICATION_INFO_W2K](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/1394/ns-1394-_notification_info_w2k)。

## ACK、命令完成、下载完成是三个阶段

- 主机外发24B命令：`0x127e0 → 0x11170`等待lower IRB write结果，成功后`0x12dfa`仍返回STATUS_PENDING。它没有因外发write ACK就完成用户下载。
- camera对本地地址范围read/write：Windows bus层依据注册MDL执行操作与总线应答，之后调用`0x10bae`。callback没有设置ResponsePacket、ResponseLength、ResponseEvent或ResponseCode，也没有发一个额外厂商ACK命令。
- 全部N bytes操作通知累计完成：`0x10bae`最终完成用户IRP。只有这里Information=N才对应caller可取得的buffer。

没有Windows bus-driver内部二进制/运行捕获，不能从P1驱动独自恢复精确link ACK字节、ACK_PENDING与write response调度时刻；可以确定P1 callback**没有**生成它们。Linux要依自己的cdev契约send response，不能因为Windows callback看不到ACK就省略应答。

## Cancel、错误与释放

- 外发命令失败：`0x12fc2..0x1301f`取回pending IRP、清cancel、Status=lower error、Information=0并完成；上层函数仍按自身pending协议返回0x103。不能把0x103当camera下载成功。
- 系统CancelIo触发`0x10b16`，或下一命令/IOCTL0x2220c0调用`0x10a98`：匹配并清pending IRP，driver error=0x18，Status=0xc0000120（CANCELLED），Information=0。没有向camera发送“停止下载”的CSR命令。
- cancel不释放已注册address range，不清物理backing bytes，也不保证camera不会晚写。晚通知看到pending NULL会忽略，但bus层仍可写旧backing store；开始下一命令前需防止迟到块被记到新remaining。
- `0x11d72`的释放路径保存range/handle、清registered(+0x5d)，发IRB0x12 FreeAddressRange，count1。PNP remove链调用取消命令与释放范围。bus-reset回调`0x109f2`清ready(+0x5c)及registered(+0x5d)，后续重建；旧node/generation/return address不可跨reset复用。
- `0x10bae`没有等待超时timer；超时与CancelIo由用户DLL负责（peer负责核对具体数值）。

## Linux等价实现边界（建议，不是已经执行）

本轮板端UAPI `firewire-cdev.h`的ALLOCATE/REQUEST2/SEND_RESPONSE足以实现软件backing store：

1. 分配合法的**local 48-bit地址范围**；用ALLOCATE返回offset和当前local_node_id构造Q0/Q1。分配handle是内核资源句柄，不能放进Q0/Q1。不要把camera DLA/物理地址转成本机CPU指针。
2. 注册范围/创建接收状态后再发24B命令；为本次transaction固定card/generation/source_node、expected N和closure。无需为ASYNC数据建立ISO mmap。
3. REQUEST2.data从事件offset48开始；这只是Linux事件metadata后的camera请求数据。实际buffer index是`request.offset - allocated.offset`，校验范围、source/card/generation、tcode/length，并记录coverage。
4. 每个request使用其request handle调用SEND_RESPONSE；成功write通常rcode COMPLETE、response length0。若支持camera read，则从相应backing range提供响应bytes，长度按request。
5. 命令write RESPONSE与入站REQUEST2可能交错，event loop需要两类都处理。expected range覆盖且每个请求应答完成，才可称transport完成；另按DLL语义检查camera命令返回。
6. 错误、超时或reset后不盲目重发camera写；取消/释放本地range并隔离迟到请求。原厂没有sequence字段可让driver去区分旧/新下载，不能假设已有。

源码清单是协议恢复与实现建议；没有证明任何calibration大块已经成功下载，也没有结论其内容应当非零。

## 新证据索引

- `02-command-send.json` — `ev_58ba7eaaa7a6c3a4476bbb579de412fd40e8ad0241d4477b0714f33453567888` — `{'procedure': '0x12dfa'}`
- `03-command-send-assembly.json` — `ev_6e5dd0ee5c729e555c31321d1335cf6a1b0b8700bd01beb65b11c6f3f8a2c2bf` — `{'procedure': '0x12dfa'}`
- `04-address-allocate.json` — `ev_5352216b2d7c4dfbbace62eeca1534357f71cd59a570aa3c4c9aa78636926c23` — `{'procedure': '0x11f4a'}`
- `05-notification.json` — `ev_bc95fc6753b9299d8d24d39fb6eefa769e405a71a7e4e1a871742f7e341a78f1` — `{'procedure': '0x10bae'}`
- `06-command-cancel-irp.json` — `ev_be1b7d78697b2397ba1bbdf9c4d35626b8d02709aed1975d0b93685dc359a5c6` — `{'procedure': '0x10b16'}`
- `07-address-free.json` — `ev_5eca9dd471f8ee87d5c3d952a86e93d1d893c8358d67193ee2a235984770c8e5` — `{'procedure': '0x11d72'}`
- `08-command-block-write.json` — `ev_45f2cacbc68b501da13e04e10c98f4dacde6a4a9c49f05069d7dbc4147d6a03c` — `{'procedure': '0x127e0'}`
- `09-command-cancel-ioctl.json` — `ev_459be8a5a16d6c4cd14bdf9c50f36d50e2481675a662c59bad554cf91aa3354e` — `{'procedure': '0x10a98'}`
- `10-notification-assembly.json` — `ev_3778b0f6e1b0160dcce536b9aa4f77152ef51f8968df07d7eeb77b4c29b90391` — `{'procedure': '0x10bae'}`
- `11-local-node.json` — `ev_de86c672fca7ca38ec780b8c7c625d65a1d36fe4b2f91d8279784be3aca3ee20` — `{'procedure': '0x11910'}`
- `12-lower-irb.json` — `ev_6036daaf93fa2b81f924597a7e672893a3210e22713444527057a0c51f45b849` — `{'procedure': '0x11170'}`
- `13-lower-complete.json` — `ev_b999d689451b17b52e557d69049c9bec929f0004670ce089376e07673b83b890` — `{'procedure': '0x1085e'}`
- `14-dispatch.json` — `ev_8b08e00dc3312a7f553ebaba1f8d82d24c75a7656ca5759add9bcf915bebf734` — `{'procedure': '0x14b06'}`
- `15-pnp-cleanup.json` — `ev_f5b8061c0c334f75c469da78c1b8cd15df2134ff2a14749cb12b5f79238a59f9` — `{'procedure': '0x12a3a'}`
- `16-bus-reset-callback.json` — `ev_792478049eb48302d9b82851c428b7fd8c77754db0e09c54c1ffc268a0324ef4` — `{'procedure': '0x109f2'}`
- `17-allocation-assembly.json` — `ev_45b38a3ee9d31f8e1d3d9cc5d0f121dbf552e80e0a3cfedcffefb7448155d651` — `{'procedure': '0x11f4a'}`
- `18-local-node-assembly.json` — `ev_ca3723548dd0be3b41337d5f9674722ccd18e8b1740efbb979a298f73fde695e` — `{'procedure': '0x11910'}`

## 与peer本轮CaptureCore恢复的最终对照

peer已确认：Windows`SetupAsync 0x102409c0`给generic两word地址填`ffffffff/ffffffff`占位；`Write 0x1023faa0`匹配ROM缓存DLA基址后走`0x10240ae0`，只把六quadlet尾部12B转成B6参数。input首2B是command BE16；+2/+4/+6分别是blockIndex/totalBlocks/实际blockBytes的LE16；+8..11为reserved（2803路径为0）。输出caller CPU buffer长度来自generic Q2.low16的quadlet对齐容量，driver实际expected及Information仍是input+6的未对齐实际blockBytes。

所以本原厂Windows路线的最终wire前12B必须以driver这里的真实return node/address及固定Q2替换；**FFFFFFFF占位绝不能作为camera目标地址发出**，也不能把generic Q2.low16的本块对齐长度误称原厂driver最终wire Q2容量（后者固定0xfffc）。每块用户层顺序为Setup→B6→Wait event→读DLA+0x18命令状态→Release；具体DLL调用完整证据由peer的`evidence/calibration-open/capturecore`报告负责。本driver报告没有把这些camera DLA地址用作本机指针。
