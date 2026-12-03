# 原厂 HostConnect calibration download（command0x2803）

本轮仅静态分析原厂 `P1CaptureCoreNet32.dll`（SHA256 `40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99`），复用的结论仅来自本次重启调查的新证据。新会话原始记录在 [`../evidence/calibration-open/capturecore/index.json`](../evidence/calibration-open/capturecore/index.json)，可编码字段在 [`contract.json`](../evidence/calibration-open/capturecore/contract.json)，离线编码例子在 [`wire_vectors.json`](../evidence/calibration-open/capturecore/wire_vectors.json)。未运行DLL、未连接相机/板端、未发送命令。

P1驱动侧的独立新恢复见 [`CALIBRATION_DRIVER_TRANSPORT.md`](CALIBRATION_DRIVER_TRANSPORT.md)。本文区分通用CaptureCore描述符、Windows API参数和**驱动最终发送的24字节**，它们不可混用。相机DLA基址、本地主机1394返回地址、CPU buffer指针和内核allocation handle是四个不同对象。

本次native分析会话已正常关闭，原始返回保存在 `evidence/calibration-open/capturecore/close.json`；随后通信进程正常退出。索引保留64项本次原厂分析记录。

## 1. 0x2803在原厂调用链中是读取校准，不是提交校准/固件

`hostconnect_calibration_caller.c` / **`FUN_10250d50`** 读取校准长度、相机checksum与可选identity；若本地缓存不匹配，分配host buffer并清零，记录 `Reading Calibration ...`，调用：

```
DownloadCommand(0x2803, destinationBuffer, destinationCapacity, logicalLength)
```

随后将这个buffer的原始内容放入本地image tag0x110，写入主机缓存，释放host buffer。**`download_calibration_wrapper_a.c` / `0x102348e0`** 也固定调用0x2803。Enhanced HostConnect的独立caller `download_wrapper_d.c` / `0x10248e90` 使用相同读取模式。

这不是凭函数名或opcode猜测：观察到的直接数据流是“清零输出buffer → 接收 → 作为读取到的校准blob使用”。此链没有把用户提供的校准/固件内容当上传payload，也没有提交/保存相机校准的后续命令。可以明确复现为**原厂用户态意图的camera→host calibration read**。它仍会向DLA发送控制write，不能称为“完全没有相机写操作”。未取得camera firmware，不能独立证明opcode handler的全部内部副作用，亦不应将这个generic ASYNC入口拓展成允许任意opcode的上传工具。

驱动0x2220b6本身是双向backing-store接口，可供camera read或write；**驱动的通用能力不改变本次0x2803原厂caller的读取用途**。限定实现只允许这一已恢复的命令值，不猜测固件写/擦除/重新校准命令。

### 原厂读取的校准元数据

| 项目 | 确认的CSR读取 | 新证据 |
|---|---|---|
| blob logical length | CS group0x3a +0x64，full32 | `calibration_length_getter.c` / `0x10230420` |
| cache checksum字段 | CS+0x68，low16 | `calibration_checksum_getter.c` / `0x10230450` |
| cache identity字段 | primary cap bit1允许时CS+0x70，full32 | `calibration_identity_getter.c` / `0x10230480` |

checksum被用来比较旧缓存及记录新缓存；这条调用链没有对新blob计算并验证checksum。不能仅因读到了CS68就宣称校准文件通过checksum验证。该字段的算法、blob内部结构以及正常内容是否应非零仍未恢复。

`calibration_caller_asm.json`在0x10251255..0x10251268可见四个实际数据参数及12字节额外stack空间；callee最终RET0x1c。恢复的calibration路径只读取四个有意义参数，额外12字节没有被这里作为相机协议字段读取。不要依据不完整的反编译C函数签名去调用原DLL ABI；本合同用于独立协议编码。

## 2. 总长度、分块、六quadlet的通用构造

主函数 **`download_command.c` / `FUN_102237d0`**，后续块/收尾位于 **`download_tail.c` / `FUN_10223e59`**。后者不是另一个独立业务调用；它使用原EBP frame并跳回原block loop。原始assembly同时保留。

设总logical字节数为T：

- `alignedTotal = (T+3)&~3`；拒绝溢出或超过 `0xfbff0400`。
- caller buffer容量至少 `alignedTotal`。原厂HostConnect以CS64作为长度；若实现独立接收，应实际分配对齐容量而只返回logical内容。
- 每块最大logical长度 `0xfc00 = 64512`。
- `totalBlocks = ceil(T/0xfc00)`，可放入u16，首块index=1。
- 每块 `N=min(remaining,0xfc00)`，`C=(N+3)&~3`。
- 成功后caller buffer指针前进N，remaining减N，index加1。**不按C推进或把C加入blob长度**。

原厂generic代码对T=0有特殊构造，但Windows驱动expected=0不能正常完成；有限实现应明确拒绝T=0。更严格的内存/总长度上限属于实现选择，不应伪称原厂协议上限。

Generic六个host数值quadlet为：

| Q | 通用CaptureCore值 |
|---|---|
| Q0 | SetupAsync返回地址的高32位（含destination node/address high16的通用表示） |
| Q1 | SetupAsync返回地址的低32位 |
| Q2 | `((asyncSpeed&7)<<24) | ((maxRequestLog&15)<<20) | C` |
| Q3 | `(0x2803<<16) | blockIndex` |
| Q4 | `(totalBlocks<<16) | N` |
| Q5 | `0` |

`maxRequestLog`由native循环选择：最大request不小于`4 << maxRequestLog`。cached speed及request来自host/camera支持交集；这些generic字段不应被误当成Windows最终wire取值。

**Windows `SetupAsync`在Q0/Q1对应返回位置填 `ffffffff/ffffffff`占位**（`async_setup_actual.c` / `0x102409c0`）。主函数会将该占位放入generic Q0/Q1；它们不是可发送目标。Windows driver随后替换它们。不得把这些FFFFFFFF、相机DLA基址或CPU指针放进Linux DLA返回目标字段。

Q3..Q5的逻辑构造在main与tail中一致；本次命令Q5是零，未恢复/授权任何非零reserved含义。`download_descriptor_transform.c`临时文件名误导：实际`FUN_10103400`只是本地计时器restart，不是数据或描述符byteswap。

## 3. Windows IO映射：为什么不能直接发送generic描述符

### Setup

**`async_setup_actual.c` / `FUN_102409c0`**（CameraIO vtable+0x2c）：

1. 检查非零长度不能配NULL CPU buffer，以及当前无其它ASYNC事务；
2. 保存event对象、CPU buffer指针、buffer容量与剩余容量；
3. reset event；给通用address输出填FFFFFFFF/FFFFFFFF；
4. state=1（setup）。

这些CPU指针只给Windows IOCTL输出buffer，不是相机看到的1394地址。

### DLA写拦截

**`camera_write_actual.c` / `FUN_1023faa0`**（IO vtable+0x1c）比较请求地址与IO对象缓存的完整DLA地址；匹配时转 **`async_start.c` / `FUN_10240ae0`**，而非逐quadlet写通用CSR。DLA缓存地址由 **`windows_refresh_cached_addresses.c` / `0x1023f490`** 从本次ROM directory值`*4 + 0xfffff0000000`发现。该相机物理CSR地址只用于控制命令目的地和拦截识别，不是host buffer。

Start要求恰好6quadlet、state=1；验证：

```
round_up(Q4.low16,4) <= host_async_capacity
Q2.low16 <= host_async_capacity
round_up(Q4.low16,4) <= Q2.low16
```

它把Q3..Q5转成以下**12字节Windows API staging参数**：

| input offset | 编码 |
|---|---|
| 0..1 | command，BE16（28 03） |
| 2..3 | blockIndex，LE16 |
| 4..5 | totalBlocks，LE16 |
| 6..7 | N，LE16，**未对齐logical长度** |
| 8..11 | 本命令reserved=0 |

调用`DeviceIoControl(handle, 0x2220b6, input12, 12, cpuBuffer, C, &returned, overlapped)`。返回FALSE仅在GetLastError=`0x3e5`（IO_PENDING）时被接受；其它错误抛出。然后state=2（started）。outBuffer capacity是C，**不等于driver expected长度N**。

### 最终真实wire24（由独立driver证据闭合）

参见driver报告的`0x12dfa`及assembly。设L是当前完整16-bit **local** node ID；A是分配API**返回**的48-bit host本地1394地址：

```
BE32((L<<16) | (A>>32))
BE32(A & 0xffffffff)
BE32(0x0170fffc)
BE32((0x2803<<16) | blockIndex)
BE32((totalBlocks<<16) | N)
BE32(0)
```

这是相机实际得到的六quadlet，**与generic Q2.low16=C不同**。Windows driver固定Q2为`0x0170fffc`（speed1、maxRequestLog7、registered capacity65532），覆盖generic前12字节。`0xfffc`是主机返回range容量，Q4.low16才是本块logical请求数据量。

原厂请求本地range起点 `0xfffff0df0000`、容量0xfffc，成功后使用返回的实际A。它不是相机内部地址，也不应被cast为CPU指针。Linux allocation handle、event closure、Vec指针均不能放入Q0/Q1。

离线交叉例子：L=ffc0、A=fffff0df0000、index1、blocks2、N12，Windows input12=`2803010002000c0000000000`，最终wire：

```
ffc0ffff f0df0000 0170fffc 28030001 0002000c 00000000
```

仅离线验证，没有发送到设备。

## 4. 每块执行顺序、完成与长度

主函数对每块执行：

1. 建立本块host ASYNC接收状态，capacity=C、destination CPU offset按已完成logical字节累计；
2. 外发24B DLA命令（Windows是B6完成这一动作）；
3. 等待ASYNC接收event；
4. 接收event完成后，轮询camera **DLA group0x3c +0x18 low16** 的命令返回状态；
5. ReleaseAsync（检查overlapped结果并取消/清理driver pending状态）；
6. logical offset += N，开始下一块；全部logical数据完成后返回blob。

### Tcode、payload、pad边界

driver的`0x10bae`不解析校准payload头、序号或opcode，也不做byteswap；它接收Windows bus backing-store完成通知，累计nLength，恰好N时memcpy**N原始字节**到caller MDL，Information=N。它不是把Windows metadata拼在校准数据前面。

所以可以确认：**API交付及blob长度为N，没有额外的8/12/16字节数据头；对齐pad不属于校准body。** CaptureCore tail也只累计N而不累计C。blob不能按ISO规则去tag，也不能按CSR数值规则作16/32-bit swap。

未取得camera firmware或总线抓包，不能仅从这两份binary证明最后一个1394 packet物理padding的具体形态。Linux应按REQUEST2声明的有效长度与`request.offset - allocated.offset`覆盖logical区间`[0,N)`，只返回N字节；**不能等待额外的C−N字节才完成**。若观察到范围内的额外pad，需独立记录，不纳入blob；若请求越出实际allocated range或身份/epoch不符，应拒绝。不要把这个尚未观察的物理pad分支写成既成事实。

### 三种独立完成

- 外发DLA write的RESPONSE成功：只确认控制write完成，未确认收到校准数据。
- camera对host range的每次请求/响应：Linux须对其request handle发送对应response；与外发命令response可交错。
- logical `[0,N)`接收覆盖完成并已应答、camera DLA状态完成：才是本块下载成功。

不要用外发命令ACK替代数据完成，也不要只凭buffer内出现非零字节认定完成。

## 5. DLA状态、超时、retry与关闭

**`download_status.c` / `FUN_10223f70`**读取DLA+0x18并取low16：

| status | 含义/动作 |
|---|---|
| 1 | busy，返回false |
| 0 | 完成，返回true |
| >1 | `CameraDownloadCommandError`，module code=`0x012e0000 | status` |

`download_error_construct.c` / `0x10220cf0`确认错误类型与code。状态轮询Sleep100ms。等待data event与随后状态轮询共用同一块剩余timeout，不各自重新赠予完整timeout。

**`download_timeout.c` / `0x102235a0`**计算：

```
bytesPerMs = min(cached_min_async_bandwidth * 8, 200)  // nonzero assertion
wholeTimeoutMs = 2 * (alignedTotal / bytesPerMs + totalBlocks * 5000)
blockTimeoutMs = wholeTimeoutMs / totalBlocks
```

整数除法。`async_wait_asm.json`在0x10240f36将caller timeout放到EDX、event对象放ECX，再调`event_wait.c` / `0x1015a1a0` → `WaitForSingleObject`。`WAIT_TIMEOUT`返回false；主函数抛module0x12c0004并携带block/index/bytes信息。

原厂catch与tail已单独保存：`download_catch_c.c`仅在还有retry budget且`totalBlocks==1`时允许重试；初始budget2，最多两次追加尝试。`download_catch_resume_bytes.json`补上EH resume gap，原字节含`mov byte [ebp-0x2d],al`，将retry标志传到tail；tail重置原buffer pointer/remaining及index，再重跑。多块命令没有这个重试条件。不要因为generic原厂存在retry，就给结果未知的任意相机写添加盲目重发；首版是否禁用自动retry应明确记录为工程选择。

### Windows ReleaseAsync

**`async_release_actual.c` / `0x10241020`**：setup state1或started state2都可释放；started时调用 **`async_complete_or_cancel.c` / `0x102410d0(1)`**。它先`GetOverlappedResult(..., FALSE)`观察结果；IO_INCOMPLETE0x3e4允许继续清理，其它错误映射/记录；之后调用 **IOCTL0x2220c0**（CANCEL_RW_NONVOLATILE），最后清state0、overlapped与CPU pointer/length/event字段。它不会向camera发送“写回校准/保存校准”的命令。

driver取消pending IRP不保证camera不再向旧range写，也不释放原registered address range；P1 driver释放range发生在其释放/PNP路径。Linux应释放本次local allocation并隔离旧closure/epoch，防止迟到数据被纳入下一块。若generation变化、source不匹配、offset越界、重复/重叠覆盖不满足严格规则，不能接受旧数据充当新下载。不同block index只在外发命令中，返回blob没有已证实的block header可供再次辨认。

## 6. 供独立Linux实现审查的最小边界

以下是根据两侧证据制定的实现边界，不是已经上板验证：

- 先只读发现本次ROM DLA/CS基址并取CS64/68/70；要求身份、generation、长度界限有效。
- 只允许command0x2803；每块N<=0xfc00，分配真实host local range并使用返回A和当前local node L；通过BE24字节编码控制命令。
- 接收buffer可有C或更大容量，但完成覆盖与输出blob按N；保留完整原始请求事件、地址、tcode、有效length、response、coverage、DLA状态以及最终SHA256/字节分布。
- REQUEST2与本机外发RESPONSE分别处理，响应每个camera request；不建立ISO mmap，不加Windows header，不进行像素处理。
- data coverage完成后在剩余timeout内检查DLA+18；清理并释放host range；不调用任何firmware/校准写/commit命令。
- 校准blob非零可以作为新增的大块camera→host ASYNC诊断证据，不能直接证明ISO零帧已修复。blob全零也不能在未知校准格式下仅凭字节分布断言有效/无效。

## 7. 未闭合项

已闭合六quadlet、Windows占位与实际wire差别、logical/aligned长度、host注册地址与CPU指针区别、Setup/B6/Wait/Status/Release链、block循环、超时与单块retry、原厂读取方向及无payload变换。

未闭合：camera firmware opcode handler的内部副作用、物理packet pad形态、校准blob内部格式/checksum算法、现代Linux接收器的实际运行与大块校准内容。此合同不声称已下载任何校准文件，更不声称它会修复普通RAW全零。
