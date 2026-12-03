# 原厂 FireWire 驱动接收契约（从零静态分析）

日期：2026-11-15。范围：原厂 `Drivers/FireWire/Phase One/p1c1394_xp_x86.sys`，26,624 字节，SHA-256 `0e909f652d850bcde2c3e26e4c564959d7682313b511369c6ab6552531455fc1`。PE image base `0x10000`；下文地址均为此镜像的 VA。版本资源自述 `1.77.0.0`。未读取本仓库过去报告、过去反编译或后端实现；只使用通用 `tools/rea_session.py` 启动全新 REA/Ghidra 12.1.4 会话，直接读取原厂驱动。没有运行驱动，没有访问板端。

## 结论与适用边界

- RAW 接收是明确的 ISO 资源协议：分配带宽、分配通道、分配资源、挂接 DMA buffers、启动 listen、回调校验/拷贝、停止及释放。不能用普通异步读写替代。
- `IRP_MJ_CREATE`（open）只有清理驱动扩展的 closed 标志，无相机 CSR 写。PNP start 确实做额外工作：刷新总线 generation、注册 bus-reset 回调、查询 host capabilities、读取/解析相机 configuration ROM，识别 `unit specifier = 0xe058` 并恢复寄存器区基址。但所检查的完整 start 调用链没有 CCD 初始化、唤醒或输出开关写入。
- 上述“没有写”只限定已恢复的驱动调用链，**不能据此断言相机不需要额外初始化**。这些动作若由用户 DLL 发起，会走通用 register-write/command IOCTL，必须在用户层另行恢复。
- 两条 ISO 实现按 **host capability `0x2`（stream-based）** 分流，不按相机型号，也不直接按 OS 新旧分流。本文称 packet 路径 / stream 路径。
- Windows bus buffer 中可选的 `+8` 起点、`+12` stride 开销，不是 Linux wire payload 的必有厂商头。用户 flags 中的去首 DWORD 是另一机制。
- 没有真实 packet capture 或运行时观测，字节顺序、有效 packet 长度、传感器数据本身格式仍需与实际接收记录关联验证。

## 从入口到分派

`entry 0x15a3e → 0x14f4e` 注册：

| DRIVER_OBJECT 项 | 处理函数 | 已观察行为 |
|---|---|---|
| DriverExtension.AddDevice | `0x10e26` | 创建 `P1CAM_nn` 设备、0x548 字节扩展、分配通用 IRB 与 0xfffc 命令响应缓冲 |
| MajorFunction[CREATE] | `0x10962` | 成功完成，扩展+0x5e清零；没有 bus request |
| MajorFunction[CLOSE] | `0x122c6` | 中止在途 ISO、扩展+0x5e置1 |
| MajorFunction[DEVICE_CONTROL] | `0x14b06` | 下表 IOCTL 分派 |
| MajorFunction[PNP] | `0x12a3a` | start/stop/remove/bus 状态 |

`0x14b06` 要求 major function=0x0e，以扩展+0x20互斥串行化。扩展+0x544 removed 或+0x5e closed 时拒绝。

| IOCTL | 处理/语义 |
|---|---|
| `0x222084/88/8c/90/94` | `0x12662`，从 ROM 解析的五个寄存器区读取一个 quadlet |
| `0x222098/9c/a0/a4` | `0x12720`，分别向扩展+0x68/+0x70/+0x80/+0x88所存寄存器区写一个quadlet（没有此处恢复出的+0x78写入分派） |
| `0x2220e8/ec` | `0x12662/0x12720`，第六个 ROM 区+0x90 |
| `0x2220b8` | 读固定基址 `ffff:f0000400` 加 byte offset |
| `0x2220d4/d8` | 写/读 `ffff:00000000` 加 byte offset |
| `0x2220aa`（METHOD_OUT_DIRECT）, `0x2220ff`（METHOD_NEITHER） | 0x5c 接收描述符，`0x13b90` packet 或 `0x14344` stream → `0x133c0` listen |
| `0x2220ac` | 读取扩展+0x120驱动错误号（4字节） |
| `0x2220b0` | `0x11b36`：0x30 host info / speed 查询；会更新 host capability |
| `0x2220b6` | `0x12dfa`：12字节相机命令 + caller MDL data；不是 ISO RAW 接收 |
| `0x2220c0` | 取消在途命令（`0x10a98`） |
| `0x2220c4` | 停止/中止 ISO（`0x122a2 → 0x121e0`） |
| `0x2220cc` | 返回扩展+0x2d8 当前接收序号，4字节 |
| `0x2220d0` | 返回ROM unit software version，4字节 |
| `0x2220dc` | `0x11a32`：host info level3，8字节 |
| `0x2220e0` | 返回扩展+0x2d4 ROM字段，4字节 |
| `0x2220e4` | `0x11e48`：IRB request0x19，flags1（bus reset请求，未运行） |
| `0x2220f0` | `0x11eae`：IRB request0x1b PHY配置；不是CCD输出开关 |

第六ROM区为扩展+0x90；五区为+0x68/+0x70/+0x78/+0x80/+0x88。`0x12662` input/output 均4字节：输入 byte offset，右移2后经`0x10c94`还原为quadlet对齐地址；输出 bswap32后的值。`0x12720` input8字节：offset,value；value先bswap32再以四字节 async write送出。直接 xrefs 显示`0x12070`（quad write）只有`0x12799`，`0x127e0`（block write）只有`0x12fb6`。这些不是 start/create 的调用点。

## PNP start：确有ROM/主机初始化，无已发现的CCD写

精确链：`0x12a3a` minor=0 → 约300ms延迟、清本地枚举/ready状态 → 转发lower start并等待 → IRB0x1a更新generation → IRB0x1d注册`0x109f2` bus-reset回调 → `0x119c2` IRB0x13 level2填扩展+0x1c8 → 最多9次`0x12526`、失败间隔40ms。

`0x12526`：IRB0x1a generation → `0x1212a` async-read `ffff:f0000414` 4字节 → bswap32 → upper16为root目录项数 → 逐项读。遇 key字节`0xd1`，按相对quadlet位移定位 unit directory，调用`0x1233a`。

`0x1233a` 读取目录头和每个quadlet，提取：

| ROM key（去bit7后） | 驱动扩展存储 | 已确认用途 |
|---|---|---|
| `0x12` | +0x98 | unit specifier，必须`0xe058`才置ready(+0x5c) |
| `0x13` | +0x9c、+0x2dc | unit software version |
| `0x38/0x78` | +0x68 | 第一区基址 |
| `0x39/0x79` | +0x70 | 第二区基址 |
| `0x3a/0x7a` | +0x78 | 第三区基址 |
| `0x3b/0x7b` | +0x80 | 第四区基址 |
| `0x3c/0x7c` | +0x88 | 第五区基址，命令block写目标 |
| `0x01` | +0x90 | 第六区基址 |
| `0x3e/0x7e` | 递归 | 子目录 |
| `0x3f/0x7f` | +0x2d4 | 仅保存24位值，语义未知 |

寄存器区基址计算为 `ffff:f0000000 + 4*(entry & 0xffffff)`；高word由`0x10c94`保留，低DWORD相加。目录遍历是相对目录地址运算，不能一概按寄存器区公式处理。

`0x1212a`是IRB function0、length4 的 async read；`0x12070`是function1、length4 write。`0x12526/0x1233a`均只调用前者。**目前没有从驱动证据得到任何特定CCD初始化寄存器、唤醒opcode或输出开关值。**

## 0x5c 接收描述符

以下为32位LE用户缓冲中已实际读取的offset。名称是分析用语，不是恢复出的原始字段名。完整23 DWORD保存于扩展+0x2e0。

| offset | 类型 | 观察到的语义 |
|---|---|---|
| +0x00 | u32 flags | bit0x4：每16-bit像素/数据字交换相邻字节；bit0x8：仅packet mode1路径每包去4字节；bit0x10：stream路径检查首DWORD序号；其他位未知 |
| +0x04 | u32 | 原样传入ISO带宽/资源请求的fulSpeed |
| +0x08 | u32 B | 每packet字节数 / nMaxBytesPerFrame |
| +0x0c | u32 | 请求ISO channel，原样传入allocate-channel |
| +0x10 | u32 P | 每buffer packet数；stream必需；packet仅mode1直接使用，否则由0x107ca规划 |
| +0x14 | u32 N | buffer数；stream必需；packet仅mode1直接使用 |
| +0x18 | u32 T | 总packet数，完成阈值、名义输出长度B*T；必须非零 |
| +0x1c | u16 mode | packet：1选0x138a2并要求块序号；非1选0x13632；0会初始化staging每packet首8字节为ff哨兵 |
| +0x1e | u8 flags | bit0：stream序号DWORD做bswap32，并写回调用者buffer；其余位未知 |
| +0x20 | u32 first | packet初始化当前块序号=first；stream初始化packet序号=first-1 |
| +0x24 | u32 terminal | packet当前块序号>=terminal或packet总数够则完成；stream首DWORD low28==terminal可提前完成 |
| +0x28..+0x58 | 13 DWORD | 在已恢复接收链仅复制保存；没有恢复出独立语义，不能填入推测控制值 |

总输出buffer必须至少`B*T`；两路径在分配前检查这个名义长度，stream还要求`B/P/N/T`非零及单buffer不超过`0x3ff8bff`，并参考host info level7 DMA上限调整P/N。

## host能力与ISO资源

`0x119c2`返回`GET_LOCAL_HOST_INFO2`的HostCapabilities/MaxAsyncReadRequest/MaxAsyncWriteRequest到扩展+0x1c8/+0x1cc/+0x1d0。`0x14b06`检查HostCapabilities bit2：清零走`0x13b90`（packet）；置位走`0x14344`（stream）。这是**主机驱动能力**而非相机数据格式标志。

两路径均依次向lower提交0x158字节IRB：

1. function3 allocate bandwidth：B、speed → 保存handle(+0x148)。
2. function4 allocate channel：requested channel → 保存实际channel(+0x150)。
3. function5 allocate resources：speed/channel/B、buffer数、单buffer最大长度；packet flags=`0x45`；stream flags=`1`，若HostCapabilities bit4则flags=`9`, nQuadletsToStrip=`1`。
4. 每个32位ISOCH_DESCRIPTOR为0xac字节；Mdl+4，ulLength+8，B+0xc，Callback+0x1c，Context1=device extension+0x20，Context2=buffer index+0x24，status+0x28初始化`0x103`。
5. function6 attach全部buffer；每个descriptor state置1。
6. `0x133c0` function0xb listen，flags=0/startTime=0；用户IRP保持pending，保存到扩展+0x164。

所有lower request由`0x11170`封装`IRP_MJ_INTERNAL_DEVICE_CONTROL`，IOCTL=`0x22021d`，完成回调`0x1085e`发event。lower的listen“成功”只代表已安排接收，不代表像素已到达。[Microsoft ISOCH_LISTEN](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/1394/ns-1394-_irb_req_isoch_listen)

## packet路径数据整理

`0x13b90`分配独立staging pool。mode1时每buffer P个packet、N个buffer；其他mode尝试1..4个buffer并由`0x107ca`计算每buffer packet数量。staging DMA后由回调复制到caller MDL。

HostCapabilities bit0x10清零：packet记录stride=B，payload起点0。置位：stride=B+12，payload起点+8；这属于返回ISO header的Windows DMA布局，不应移植为Linux payload前缀。此能力含义参见[Microsoft GET_LOCAL_HOST_INFO2](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/1394/ns-1394-_get_local_host_info2)。

- `0x13632`：遍历buffer内记录，跳过ff哨兵/长度判定的空记录，复制B字节；flags4调用`0x10884`交换相邻字节；累计已接收packet。达到T后以Information=`B*T`完成。
- `0x138a2`（mode1）：每个buffer首packet DWORD必须`(word & 0xff000000)==0x40000000`，且`low24==current`；本buffer后续packet仅要求`low24==current`。buffer回调末current++。flags8时复制从payload+4开始，单packet复制B-4，caller目标步长也是B-4；否则复制B。flags4对复制内容做16-bit字节交换。
- 成功退出仍报告Information=`B*T`，即使flags8已经把实际compact拷贝量降为`(B-4)*received_packets`。Linux实现应显式区分wire bytes、pixel bytes和名义IRP长度，不能把未写尾部当像素。
- `0x138a2`缺失packet/错误序号使用driver error`0x1d`, status=`0xc0000001`, Information=0。

**反直觉分支已核对assembly，未擅自改写**：当host返回ISO头时，`0x138a2`的`0x139b3..0x139c9`从记录+2读u16，与B相等时跳错误分支；`0x13632`相同判定相等时跳过。没有真实DMA样本时不能把这里擅自解释为“等于B表示有效包”，也不能确定这个字段直接对应wire data_length。原始assembly保留于45/46证据。

## stream路径数据校验

`0x14344`直接把caller MDL拆成每buffer P*B字节的DMA buffers，不做staging拷贝。cap bit4可请求硬件strip1 quadlet；软件的desc flags8在此路径没有读取。

- desc flags0x10清零→`0x13042`：可原地16-bit字节交换，按本buffer packet数累计，达到T成功。
- desc flags0x10置位→`0x131ae`：每packet第一个DWORD保留为头；其余B-4字节可按flags4做16-bit字节交换。若desc+0x1e bit0置位，头DWORD单独bswap32并写回。头low28应依次递增：预置first-1，每packet先++，再比较；失败锁存扩展+0x1e1，最后返回`0x1d / 0xc0000001 / 0 bytes`。头low28==terminal或累计T时完成。成功Information仍为B*T（包括每packet首DWORD）。
- 因而packet flags8去头与stream flags0x10检头不是同一种输出布局。RAW解析器必须由明确的接收profile处理，不能总去4字节。

## 完成、取消、超时与重置

任一接收回调先`0x1068c`对本buffer提交function7 detach，避免同时释放仍attached的MDL。最终`0x1291a`阻止后续回调，若在DISPATCH_LEVEL则排work item→`0x121e0`。

`0x121e0 → 0x11584`发function0xc stop listen→`0x112e6`等待detach在途计数归零、detach剩余buffers、释放MDL和descriptors、function0xa free resources、function9 free channel、function8 free bandwidth→移除cancel routine→完成保存的用户IRP。close、remove和IOCTL0x2220c4共享此清理。

第一个已处理packet/buffer触发timer，due time为`-(T*10)*10000` 100ns，即T*10ms；后续没有滚动续期。`0x129d8`超时以driver error8（已有序号错则0x1d）、status0xc0000001、0 bytes收尾。**在首次callback以前没有这里的timer**，用户层必须自行处理“完全没有首包”的deadline与取消。

bus-reset回调`0x109f2`清ready(+0x5c)与命令地址注册状态(+0x5d)，唤醒本地枚举等待。后续register操作会重新走ROM发现。Linux后端不能复用reset前generation/node/channel资源。

## 命令接口与CCD初始化的边界

`0x2220b6 → 0x12dfa` input固定12字节。首次命令`0x11f4a`使用IRB0x11 allocate address range：MDL长度0xfffc、required offset `ffff:f0df0000`，回调`0x10bae`；实际返回地址保存在扩展+0x21c等。并查询本地node ID(`0x11910`)。

驱动构造24字节block：前8字节编码返回node/address、随后两个u16常量`0x7001/0xfcff`（注意是LE内存中的赋值，不直接等价于wire数值），然后用户12字节命令，部分u16被逐字段换序。input+6的u16作为数据长度，从caller MDL拷贝数据到通用0xfffc缓冲；响应计数也设为此值。`0x127e0`发送6个quadlet、即24字节的async block write到第五ROM寄存器区。

`0x10bae`被本地响应地址写入通知触发，按本次write长度减去remaining，直到0才把0xfffc缓冲中的expected length复制回caller MDL，Information=expected length。IOCTL保持pending；`0x2220c0`可以取消。

因此Linux可复刻语义需要**本地可被相机async-write的响应地址及其通知处理**，不能只把命令write发出便视为执行完成。具体CCD初始化、唤醒、曝光与ISO输出开关的用户12字节内容，以及操作顺序，都不在这段驱动通用契约中；未知，交由原厂用户DLL独立恢复。

## Linux重构建议（设计选择，非原厂执行事实）

1. 分离ROM发现/异步控制/ISO接收/数据解包，所有厂商寄存器基址来自新ROM解析；不要以既有3xxx常量代替证据。
2. 输出接收profile显式包含B、T、sequence width、first/terminal、vendor header保留策略、16-bit swap和header swap；根据相机命令层传入的模式选择，不能从Windows host capability推测传感器输出格式。
3. Linux ISO event的传输header与payload分别处理；Windows staging的+8/+12不直接移植。先保留完整wire payload和packet长度，再做可审计解包。
4. 捕获完成须区分已排listen、首包、所有预期packet、厂商terminal、丢包/序号错；记录实际输出字节，避免套用原厂名义Information。
5. 设置独立首包timeout、整帧timeout，明确cancel与bus-reset恢复；不要移植Windows无首包timer的等待缺口。

## 未知/尚未回答

- 本驱动未提供CCD初始化/唤醒/输出开关具体命令；不能证明其不需要。
- 未解析0x5c尾部13 DWORD的用户层含义；仅确认本接收链未读取。
- packet路径host头长度判定为何反直觉，需要真实Windows DMA记录或host驱动语义进一步解释。
- 此驱动支持哪些具体相机/固件组合、何时选择mode1或flags8/16，不能仅由这份驱动判定。
- 原始像素位宽、Bayer排列、行列/active区域、黑电平和RAW文件编码不属于本驱动证据覆盖。
- 无硬件执行验证；不声称可以稳定采集或已经采到图像。

## 证据文件

所有以下REA JSON为全量原始tool回复；同名`.c/.asm`只是normalized_result便读导出。初次沙箱阻止Unix socket的失败记录在上级evidence/driver，成功独立会话在`evidence/driver/rea-live`。分析程序socket提升后仅读取二进制，没有加载目标驱动。

- `02-procedures.json` — `ev_8381bfceda886145fc52292780d3bfbd6bad8c5b8791fd09c372fb158143e246` — `list_procedures {}`
- `03-overview.json` — `ev_aa72bfdfc66f9569032622056fb7f7e32f63ed1700a1db7725912a393b37731c` — `binary_overview {}`
- `04-entry.json` — `ev_bb1971dfd85ba20dbb0b7d1fc7641966d34ec3765fd05746c0d6aeaf3143d702` — `procedure_pseudo_code {'procedure': '0x15a3e'}`
- `05-strings.json` — `ev_fceffae1a4396b9d1b11641a541d8a7ac7dec19cff9dbc674961b17b9ca469eb` — `search_strings {'pattern': '.', 'mode': 'regex', 'case_sensitive': False}`
- `06-driver-entry.json` — `ev_783189b913049667035fb9bf63d4c00d6b52be78a87525d83cc9af03ec826634` — `procedure_pseudo_code {'procedure': '0x14f4e'}`
- `07-f14b06.json` — `ev_8b08e00dc3312a7f553ebaba1f8d82d24c75a7656ca5759add9bcf915bebf734` — `procedure_pseudo_code {'procedure': '0x14b06'}`
- `08-open-dispatch.json` — `ev_ce88c38fc506c4dee8ca22623fb457c6f45f5dc14fbda433f14213d754bcf035` — `procedure_pseudo_code {'procedure': '0x10962'}`
- `09-iso-setup.json` — `ev_658d1a95a8e0f07081da5cd187c74c161ba5750da7236c61cea649dac83bbd06` — `procedure_pseudo_code {'procedure': '0x13b90'}`
- `10-iso-setup-alt.json` — `ev_00b446cf6a0bb2156a9a8a4f1e33b38c9ddf3603ff90952e60e94501f63d3c33` — `procedure_pseudo_code {'procedure': '0x14344'}`
- `11-submit.json` — `ev_d6e1a91951e25447c4108fb94071ed80f076822a445d04e25fa43f8eb85fcad5` — `procedure_pseudo_code {'procedure': '0x133c0'}`
- `12-read.json` — `ev_58ba7eaaa7a6c3a4476bbb579de412fd40e8ad0241d4477b0714f33453567888` — `procedure_pseudo_code {'procedure': '0x12dfa'}`
- `13-add-device.json` — `ev_5a26247a0f4d809162fd953edfb339e7bd6021a1f9a9f0cff2cfb57122a2dbba` — `procedure_pseudo_code {'procedure': '0x10e26'}`
- `14-callback-copy.json` — `ev_6b0258ea1be197a891c2bdb5ab9741d75a4c97cc246e3c41691941f1eaf3b726` — `procedure_pseudo_code {'procedure': '0x13632'}`
- `15-callback-direct.json` — `ev_2b4072b6fb428b7d04c9aaa89c1c323a8a5e9142c804487a30d0968f846946e9` — `procedure_pseudo_code {'procedure': '0x138a2'}`
- `16-callback-alt.json` — `ev_d9a9f90e17ef0a7ce33bf501d36e7b69aad5f34ce935e8c8af3e5048e696984f` — `procedure_pseudo_code {'procedure': '0x13042'}`
- `17-callback-alt-check.json` — `ev_490b46b57622179dc41b4ffb0bfb1442addda109ef547002b1c71508dd9c9f3b` — `procedure_pseudo_code {'procedure': '0x131ae'}`
- `18-pnp.json` — `ev_f5b8061c0c334f75c469da78c1b8cd15df2134ff2a14749cb12b5f79238a59f9` — `procedure_pseudo_code {'procedure': '0x12a3a'}`
- `19-control19.json` — `ev_b67dd52b776368139ecf04103b5964e83aa0c774a017ed63340494f9dcafa048` — `procedure_pseudo_code {'procedure': '0x11b36'}`
- `20-control20.json` — `ev_fb20b1f8be930189604c424ece929fbfa7993ce2fc7302161864eeda093e1d56` — `procedure_pseudo_code {'procedure': '0x11a32'}`
- `21-control21.json` — `ev_b107e43689cdcb7b82ad517d0edf749668fe4117eb9c925451b5147cb706b66c` — `procedure_pseudo_code {'procedure': '0x11e48'}`
- `22-control22.json` — `ev_c27317669b6b3ad6f87e437207b931ff50f302075a53f77191c33e75cbaa84a4` — `procedure_pseudo_code {'procedure': '0x11eae'}`
- `23-isreuse.json` — `ev_d54c8f65f8276256319974011ec207ac54c7d5365ae0cfd46c867a145efcfd84` — `procedure_pseudo_code {'procedure': '0x105b0'}`
- `24-pnp-initialize.json` — `ev_5d84809acb96646232f7cda25f7b1878bfa149b90d18a8ba5e5f17284919c34d` — `procedure_pseudo_code {'procedure': '0x12526'}`
- `25-get-generation.json` — `ev_8d5c4967ec11fc5ab703146f64f935d4283b8eb0fa93204ee3d257d268b48d4b` — `procedure_pseudo_code {'procedure': '0x119c2'}`
- `26-async-read.json` — `ev_5beaca4bba1d07f755114b1dbb73b48334860d189b17ceee84c53f485b272c32` — `procedure_pseudo_code {'procedure': '0x12662'}`
- `27-async-write.json` — `ev_db25c679cda8c0b1d8d9a90b5bee3ee5ae259b2b97a408368b638915ea36b92a` — `procedure_pseudo_code {'procedure': '0x12720'}`
- `28-complete.json` — `ev_c8f0e068145c9ef60ca682fa3357cf57541186dd976098b0a5248614b6713c78` — `procedure_pseudo_code {'procedure': '0x1291a'}`
- `29-transform.json` — `ev_d91518895386717548a855fdc7109bfe238f58f73301a50d113839edbad43d28` — `procedure_pseudo_code {'procedure': '0x10884'}`
- `30-close.json` — `ev_603069e1c710d2421cb819c1df29f3a4216a58a9f54d068fffe9407d964abf32` — `procedure_pseudo_code {'procedure': '0x122c6'}`
- `31-cleanup.json` — `ev_a1877476f13d889658b9ca305c0976d7839f442d03c1360ee3d1380ceef3304d` — `procedure_pseudo_code {'procedure': '0x112e6'}`
- `32-lower-submit.json` — `ev_6036daaf93fa2b81f924597a7e672893a3210e22713444527057a0c51f45b849` — `procedure_pseudo_code {'procedure': '0x11170'}`
- `33-discover-registers.json` — `ev_e49c04c0630b64e330d19f9545163a4a4343520bb6cd81fd46e2098aef136d92` — `procedure_pseudo_code {'procedure': '0x1233a'}`
- `34-read-quad.json` — `ev_86e96eac846b27aed59006730fc5be87711d65874665cc131565266287c0d3f2` — `procedure_pseudo_code {'procedure': '0x1212a'}`
- `35-write-quad.json` — `ev_a9de7a265428d785aa06d7d1f475258308eec9bbdb2971bca68c6e2e230ce86c` — `procedure_pseudo_code {'procedure': '0x12070'}`
- `36-complete-worker.json` — `ev_1cccd5c48017947bad6dfb4f568796b203fdc598737588a0124582ededb30a16` — `procedure_pseudo_code {'procedure': '0x121e0'}`
- `37-detach-callback.json` — `ev_4615fa61955f258aee8ab8589c177203a9672c4dcb471afbb62cb4bdd5e1cac6` — `procedure_pseudo_code {'procedure': '0x1068c'}`
- `38-status.json` — `ev_d0703c5b26cbffbc2ceb04a6db8e0e11a496a316fa22a634f405a775cc56bfab` — `procedure_pseudo_code {'procedure': '0x10cba'}`
- `39-partition.json` — `ev_b3cbbec0e0feefaca28c8315cac46e187975f8772685e47141c37deb200cb54e` — `procedure_pseudo_code {'procedure': '0x107ca'}`
- `40-control-release.json` — `ev_8a6f25d84632d044644e26738242db019fb7778c9f10a0279695e56eef635835` — `procedure_pseudo_code {'procedure': '0x122a2'}`
- `41-control-error.json` — `ev_4825983eb5dd80aaffa889207cade4643633b33d2bbb3cff30c2cf912fe6ebc2` — `procedure_pseudo_code {'procedure': '0x108ba'}`
- `42-stop-listen.json` — `ev_3e9c0c36cc2482c68a7de185262c924858c835e6757bdf7c54f13e3f2005cfb2` — `procedure_pseudo_code {'procedure': '0x11584'}`
- `43-bus-reset.json` — `ev_792478049eb48302d9b82851c428b7fd8c77754db0e09c54c1ffc268a0324ef4` — `procedure_pseudo_code {'procedure': '0x109f2'}`
- `44-timeout.json` — `ev_3fd63e9e6efd82086ac9eb497ce17bf1ad86c6bd9e4f4455a4029a651d2d7c2a` — `procedure_pseudo_code {'procedure': '0x129d8'}`
- `45-legacy-seq-assembly.json` — `ev_4819c9a01a95febbe7bc940b2518ea25e423be53b989d57e11fd8e87f8ee6691` — `procedure_assembly {'procedure': '0x138a2'}`
- `46-legacy-copy-assembly.json` — `ev_9acc3068b5b5d431ca5cc208ae085437694ce2d2c49deae6e79fd2ed155b8fed` — `procedure_assembly {'procedure': '0x13632'}`
- `47-offset-address.json` — `ev_cef83aab2d180571890dfdfcba018481bbd86b604efa2eae70cd958bc9918072` — `procedure_pseudo_code {'procedure': '0x10c94'}`
- `48-write-callers.json` — `ev_bda52c9e85ef008755d978edd6d312ef24af09f6abd6747eb43c8f9e8bab4363` — `xrefs {'address': '0x12070'}`
- `49-block-write-callers.json` — `ev_d4e87f10bdad0d82733fd538c92b77127a3d8f5b2ba0d6cee70393226b3ac782` — `xrefs {'address': '0x127e0'}`
- `50-cancel-command.json` — `ev_459be8a5a16d6c4cd14bdf9c50f36d50e2481675a662c59bad554cf91aa3354e` — `procedure_pseudo_code {'procedure': '0x10a98'}`
- `51-command-initialize.json` — `ev_5352216b2d7c4dfbbace62eeca1534357f71cd59a570aa3c4c9aa78636926c23` — `procedure_pseudo_code {'procedure': '0x11f4a'}`
- `52-command-write.json` — `ev_45f2cacbc68b501da13e04e10c98f4dacde6a4a9c49f05069d7dbc4147d6a03c` — `procedure_pseudo_code {'procedure': '0x127e0'}`
- `53-command-release.json` — `ev_5eca9dd471f8ee87d5c3d952a86e93d1d893c8358d67193ee2a235984770c8e5` — `procedure_pseudo_code {'procedure': '0x11d72'}`
- `54-statistics.json` — `ev_cf608e7882ccbb9b2d32bc74c199b1f96c201364f76ecd043c490fe08b878f6b` — `procedure_pseudo_code {'procedure': '0x1090e'}`
- `55-reset-check.json` — `ev_b107e43689cdcb7b82ad517d0edf749668fe4117eb9c925451b5147cb706b66c` — `procedure_pseudo_code {'procedure': '0x11e48'}`
- `56-command-response-callback.json` — `ev_bc95fc6753b9299d8d24d39fb6eefa769e405a71a7e4e1a871742f7e341a78f1` — `procedure_pseudo_code {'procedure': '0x10bae'}`
- `57-devicecontrol-assembly.json` — `ev_4c6707ef39ee7bcf7008b0b00d5365e21aaa15201261181e3446581fffeed8b6` — `procedure_assembly {'procedure': '0x14b06'}`
- `58-local-node.json` — `ev_de86c672fca7ca38ec780b8c7c625d65a1d36fe4b2f91d8279784be3aca3ee20` — `procedure_pseudo_code {'procedure': '0x11910'}`
