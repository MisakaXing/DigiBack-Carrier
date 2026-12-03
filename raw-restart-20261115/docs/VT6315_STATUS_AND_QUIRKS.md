# VT6315 接收状态与quirk核对（2026-11-16）

**当前保存的PPB事件不能验收CRC/overrun/data-write状态。未发现已证实的VT6315协议配置不一致足以解释零像素；发现的是有效完成状态没有导出到cdev的观测缺口。**

只读范围：本轮 `header248-local` 事件、匹配运行build-id的原始OHCI/core ELF、公开规范/厂商手册；未操作串口，未改后端或内核。新证据目录 `evidence/vt6315-status-review/`。用户提供的“RK3399也曾接收H25”作为本任务背景保留，本文不以旧LP记录推断整个RK系列的能力。

## 1. timestamp高位不是PPB完成状态

直接从 `header248-local/capture-header248-01/iso-events.jsonl` 的原始字节重新统计（不依赖packets.jsonl已解码字段）：

| 字段 | 新统计 |
|---|---|
| 原始events文件SHA256 | `7ae5c126ac7b901f4e87d8c224388de8526497cab709f54c9deda1f29122f3d7` |
| 248字节record数量 | 11089 |
| ISO data_length | 全部4096 |
| timestamp_raw高16位 | 全部`0x8451` |
| 厂商word | 精确`0x40000001`至`0x40002b51`连续 |
| 有效cycle_count范围 | 全部<8000 |
| cycle时间差（按8秒回绕） | 10780次1周期，308次2周期 |

统计保存为 `header248-timestamp-audit.json`。周期推进支持该接收过程中有持续时序；它不测量完整cycle-start线上时钟质量。

来源以正式OHCI1.1为准：[官方PDF](https://download.microsoft.com/download/1/6/1/161ba512-40e2-4cc9-843a-923143f3456c/ohci_11.pdf)由[Linux FireWire维护者规范索引](https://ieee1394.docs.kernel.org/en/latest/specifications.html)直链。原始PDF SHA256 `2adec44d4cba783bfee233602ce58ac836442d9812efd4fb18386f48617945b0`，文本抽取与页图已保存。

**§10.6.2.1、Figure10-13，印刷p145/PDF第163页**：PPB或dual-buffer模式，timestamp前面的16位是`INVALID`；可能随timestamp写入的xferStatus不具有有效含义。图和正文已直接视觉核对，见 `OHCI11-page163.png`，对应抽取文本 `OHCI-1.1-official.txt:6414–6430`。目标机实际UAPI也在 `board-headers/headers/linux/firewire-cdev.h:256` 明写“16 bits invalid”。这不是Linux parser丢掉了一个已承诺有效的CRC字段。

故即使把`0x8451`按ContextControl形状拆成低5位0x11、speed形状2、run/active形状1，也只得到**无效字段的位形状**；不能将它命名为本包有效ACK、S400或CRC成功状态。没有找到VT6315N手册保证此无效PPB字段在该芯片上升级为可靠per-packet状态。

实际ELF也保留了这一区别：OHCI `.text+0x1280–0x1288` 将完整原始timestamp quadlet REV后写事件，不校验其高16位；`.text+0x1200–0x120c` 扫描descriptor.transfer_status是否非零，找到已完成描述符后即交付，**没有把有效descriptor状态码写入事件**。该二进制身份见 `linux-dma-review/actual-module-binding.json`，OHCI SHA256 `c928400980a0eebe2f2cd369a15eeb28ad2311a5c28eebc606bdcf5f7b29be1a`；同目录 `ohci-disassembly.txt` 是原始指令/relocation证据。

## 2. 真正的接收错误状态在哪里

正式OHCI1.1 §10.2.2.1，印刷p135/PDF153，抽取文本:5988起：PPB有效`Command.xferStatus`属于**接收最后一个包字节的那个descriptor**，不是固定首descriptor，也不是timestamp高位。描述符应先清零；active位标示状态已被写回。当前cdev没有导出该descriptor存储区，任务结束关闭后descriptor已回收，无法从已保存mmap或event补回本轮的有效完成码。

有效xferStatus/ContextControl低16位的精确字段由Figure10-7/Table10-4（印刷p138–139）和Table3-2（p18–19）定义：

| 有效status16字段/码 | 掩码或值 | 能说明什么 |
|---|---|---|
| event code | `status16 & 0x1f` | 应与下列枚举比较。 |
| speed | `(status16 >> 5) & 7` | 0/1/2对应S100/S200/S400；VT6315N手册把bit7列reserved，6:5同样编码0/1/2。 |
| active/dead/run | bit10/11/15 | 状态/控制快照；不应硬编码整个status16等于0x8451。 |
| ack_complete | `0x11` | 有效IR完成码。ISO没有线上接收ACK，这个名称不表示相机收到主机ACK。 |
| ack_data_error | `0x1d` | PPB CRC或data_length错误，二者共用此码，不能进一步分出CRC计数。 |
| evt_long_packet / overrun | `0x02` / `0x05` | 容量不足丢弃额外字节 / 接收FIFO溢出。 |
| descriptor-read / data-write / unknown | `0x06` / `0x08` / `0x0e` | 对应DMA错误/未分类错误。 |

VIA原厂[VT6315N preliminary rev1.0 datasheet](https://spacehopper.org/mirrors/ftp.vtbridge.org/Docs/1394/DS_VT6315N_100_CCPL.pdf)印刷p44–45给出相同IR寄存器模式/字段。其Table6同时列“01/11 short packet”与“11 Ack Complete”等冲突条目，不能据此把0x11解作短包。正式OHCI1.1保留0x01、明定0x11成功；匹配Linux头文件 `ohci-v6.1.141.h:141–155` 的事件枚举亦未定义short_packet=0x11。本文不从该手册歧义猜一个替代错误掩码。

### 不改内核的有效下一步：buffer-fill独立trailer

MC/type2的物理buffer-fill记录结尾不同于PPB：正式OHCI1.1 §10.6.1.1、图10-11/Table10-6，印刷p144/PDF162，定义 **trailer高16位为有效xferStatus、低16位为timestamp**。该模块直接DMA到mmap页，没有经过PPB的重排。当前构建可按LE32读取trailer：`status16=trailer>>16`，再按上表检查有效event。Linux UAPI只承诺timestamp形式，不应把此原始硬件细节扩成所有未来cdev实现的通用保证。

buffer-fill会撤回CRC/data_length/overrun坏包，因此成功包的0x11不提供全局“线上从无坏包”计数。必须同时核对H25全部11089个连续序号和完整长度；出现缺包或不完整record时保留原始数据，不把后续包静默拼上。BF成功trailer+连续序号比“IRQ到过/PPB8451”多一层有效完成证据，仍不独立证明后端每字节与线缆相同。

## 3. 实际VT6315 quirk没有被参数0关闭

新解析实际OHCI ELF的`.rodata+0x298`，16条、每条8字节（vendor/device/revision/flags均u16），结果保存 `actual-quirk-table.json`：

* `1106:3403 rev<=0`→`0x11`（CYCLE_TIMER|NO_MSI）；其后同device任意rev→`0x10`；顺序取首个匹配。
* 实际 `.text+0x5db0–0x5e14` 完成表匹配并存ohci->quirks；`+0x5e18–0x5e1c` 只有param_quirks非零才覆盖。**sysfs quirks=0是自动选择，不是ohci->quirks=0。**
* `+0x60f8–0x60fc` 检查NO_MSI bit4，未设置才走 `+0x6294 pci_enable_msi`。实机 `kernel-identity-fresh/.../proc_interrupts:52` 是IRQ77 `rk-pcie-legacy-int ... firewire_ohci`，与禁用MSI一致。

Linux维护者[2014年原始补丁说明](https://lkml.iu.edu/1407.2/06189.html)记录VT6315在MSI下大ISO包可能停止产生中断，恢复NO_MSI；同时说明rev0保留cycle timer workaround、rev>=1不需该timer workaround。当前ELF已经包含这些选择。持续完整11089包也不像该补丁描述的“停止IRQ”表型；没有证据将此erratum解释为静默清零body。本文没有建议启用MSI试错。

CYCLE_TIMER是对MMIO计时器读数的稳定读取workaround，不是“打开ISO/cycle master”的开关。公开6.1.141 `ohci.c:1764–1784`仅据此重复读timer、检查差值；不能因为sysfs参数0就推断时钟未启用。

## 4. 模式/cycle master/async对照：未找到明确配置违约

| 核对项 | 实际ELF/本轮证据 | 结论与检查界限 |
|---|---|---|
| PPB vs BF模式 | `ohci_start_iso .text+0x1c00` 对type1用`0x40000000`；type2在`+0x1b68`用`0xd0000000`。 | 对应isochHeader；或bufferFill+isochHeader+multiChanMode。未把PPB误设成BF/dual-buffer；context_run `.text+0x1ab0–0x1adc` 先向ControlClear写全1，再以模式|RUN启动，也没有依赖上个context遗留mode。 |
| cycle timer/master | `ohci_enable +0x46e8–0x46f4` 向LinkControlSet(0xe0)写`0x300000`（bit20/21）。 | 与VIA手册p35规定相符；cycle master只在PHY认为本节点为root时发cycleStart。 |
| 当前root | header248 `device.json:5–11` 本地/root/IRM/BM都是ffc1，camera=ffc0，generation12。 | 本次本地是root，未见角色相反证据。cycle低16连续推进，但不能替代线上cycleStart测量。 |
| cycleTooLong恢复 | 基线 `ohci.c:2123–2124`先clear已捕获事件，:2180–2184才重设cycleMaster。 | 没发现违反VIA“clear事件后才能重启master”的顺序。此项为基线辅助，未对整个实际IRQ函数逐指令认证。 |
| RX speed参数 | 实际RX start分支使用tags/sync/channel，没有使用base.speed限制接收；该字段用于TX。 | cdev创建RX时speed=0不等于“只接S100”。不能用PPB无效高位作实际线速证明；MC有效trailer可核实。 |
| AR校准成功 | 本轮1,005,888B非零blob与原生IIQ相同。 | 是AR路径实际正确数据证据，不代表IR控制器/FIFO/包错误状态已验收。 |

有证据的差异是PPB只判断descriptor完成而未向cdev导出event code；它造成错误可见性不足，但不是已发现的VT6315配置不兼容。当前检索范围内未找到可绑定本芯片revision和全零表型、尚未应用的VIA专用IR quirk。这个有界否定不等于排除未知芯片缺陷。

单板优先方案是上述MC有效trailer+序号完整性对照；已有只读数据还可复核legacy IRQ归属/数量、实际build-id和root/generation，但既有dmesg没有逐包IR event-code，默认debug开关亦不导出PPBdescriptor错误码。读完本次保存文件无法创造缺失字段。

不要单独把相机链路降到S200而仍发送4096B ISO包作为“速度对照”：Linux cdev的stream发送上限按 `1024<<speed` 校验（公开core-cdev.c的ioctl_send_stream_packet），S200为2048B，S400为4096B；若要做速率/包长实验，需要先恢复并验证相机端受支持的包长控制。本任务没有得到这一授权/证据，也未执行改变。

## 附：MC实际ELF完成边界（已发实现peer）

* core `fw_iso_buffer_lookup .text+0x8264–0x8274`：只匹配 `0<completed-page_dma<=4096`，返回`page_index*4096+offset`。页尾及最终buffer-end可返回mapped_len，不是回绕0；0表示未匹配（也可能callback无推进，使用者应保留这一歧义而不能解作整圈完成）。
* core `iso_mc_callback +0x3774`调用lookup，`+0x377c`写event+12，队列事件16字节。
* OHCI `handle_ir_buffer_fill +0x750–0x79c`用req_count-res_count记完成范围，完整页后对completed做CPU同步；`+0x7b0`回调data_address+completed。
* OHCI `ohci_flush_iso_completions +0x207c–0x20a8`对partial的mc_buffer_bus/mc_completed同步，再回调bus+completed并清累计值。消费新范围`[prev,completed)`，允许重复completed；保留跨chunk未完成record，最终以STOP确认后的flush/drain为界。部分record不是可验收包。
