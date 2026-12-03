# MC buffer-fill 独立源码审阅（2026-11-16）

本轮当前源码中**未发现阻断本次H25 S400/4096有限buffer-fill诊断的P1/P2问题**。未修改代码、未操作硬件，按要求没有重复运行已有68项库测试。审阅文件哈希/行数保存在 `evidence/mc-code-review/reviewed-sources.json`；以下行号属于此快照。

本审阅核对 `iso_stream.rs`、`mc_receiver.rs`、`diagnostic_rx.rs`、`main.rs`，并读取新ABI与共享transport生命周期实现。硬件合同依据本轮已绑定运行build-id的OHCI/core ELF，以及正式OHCI1.1；详见 `VT6315_STATUS_AND_QUIRKS.md`，没有沿用PPB无效8451字段作MC成功状态。

| 审阅项 | 当前源码 | 结论 |
|---|---|---|
| BF trailer状态 | `iso_stream.rs:114–126,163–185` | 按LE32读trailer，高16取status；event低5位要求0x11、dead bit11=0、speed bits7:5=2。run/active不硬编码为8451；cycle_count<8000。与OHCI1.1 BF合同一致，PPB高16INVALID没有混用。 |
| 接收模式和channel | `mc_receiver.rs:145–163` | 创建type2，SET_ISO_CHANNELS=1，失败不改成更宽mask；caller限制channel0、S400、H25/4096。 |
| 原始completed事件 | `mc_receiver.rs:492–507` | 精确16字节、原生端序closure/type/completed+12；单调不超finite capacity，重复offset合法，final==capacity合法，零不当wrap。与实际core +0x3720/+0x8230一致。 |
| 4104有限chunk | `diagnostic_rx.rs:39–48`，`mc_receiver.rs:165–180,242–278` | 每chunk容量4096+8且IRQ，不设置PPB HEADER_LENGTH；总数是image packets+256。物理页边界和chunk边界均不假设packet边界；mmap向页取整，多出尾页不算可消费capacity。 |
| 跨chunk/partial record | `iso_stream.rs:75–157` | 仅追加新完成字节，header不足4B则等待；完整record需payload+pad+trailer齐全才输出；禁止像素中重新扫描找header。保留真实padding与raw record，payload不带LE头或trailer。 |
| partial FLUSH与尾包 | `diagnostic_rx.rs:79–82`，`mc_receiver.rs:388–400` | poll闲置后FLUSH，再poll0；实际驱动FLUSH同步扫描descriptor并queue callback，故不依赖下一包把尾部chunk填满。若FLUSH仅完成partial record，仍保留，继续等待。 |
| short QUEUE | `mc_receiver.rs:267–285,520–527` | 返回个数/指针/长度均核对；accepted不足即invalidate，不START、不重试suffix。符合BF逐page append后可能中途ENOMEM的实际驱动风险。 |
| 同epoch交付 | `mc_receiver.rs:337–382` | 读取事件前、copy前、parse后检查epoch；BUS_RESET先观察再碰mmap；非法completed或parse故障invalidate共享epoch并停止/关闭fd。坏batch不交FrameWriter。 |
| STOP/close/unmap/lease | `mc_receiver.rs:402–477,480–487` | STOP不依赖成功GET_INFO，失效后仍可执行；snapshot必须确认STOP，IRM释放另验epoch。RX/IRM close后unmap，最后释放control flock lease，复用共享FdInner的独立STOP确认。 |
| main接线 | `main.rs:266–284,326–345,360–408` | RX模式变化未改相机configure_stream参数；向原FrameWriter送已解码完整payload，packet index为连续stream序号，不误用MC chunk号。FrameWriter继续核对H25图像序号和sensor总长。 |
| 收尾顺序 | `main.rs:432–456` | 先camera disable，再STOP/snapshot、IRM release、finish；坏epoch使控制写入失败并记录cleanup error，不能悄悄切换generation继续。 |

实际模块与合同对应的关键事实：

* type2在OHCI `.text+0x1b68` 使用`0xd0000000`（bufferFill+isochHeader+multiChanMode），`context_run +0x1ab0–0x1adc` 先clear旧控制位再启动。
* BF完成函数`.text+0x750–0x79c`以req_count-res_count同步已完成范围；partial FLUSH `.text+0x207c–0x20a8`先sync，再callback bus+completed。
* core lookup `.text+0x8264–0x8274`接受`0<page_offset<=4096`，包括页末和完整mapping末端；MC callback把结果写用户event+12。
* 正式OHCI1.1 §10.6.1.1印刷p144/PDF162定义BF尾部有效status；§10.6.2.1的PPB/dual-buffer INVALID格式不适用于本type2分支。

证据界限：main以完整图像sensor字节到齐结束获取，STOP/snapshot本身不再FLUSH/drain/decode所有随后到来的stream尾部。因完整MC image packet只有在完整trailer通过后才交付，这不妨碍本次image验收；但报告中的parser records/partial_record只描述已消费的completed事件，不能声称最终DMA快照所有尾部记录都经过状态验收。完整RAW成功仍应同时满足acquisition_error为空、transport_complete、11089连续图像序号与清理结果；只看MC success trailer或有IRQ均不充分。BF坏CRC/length/overrun包会back-out，成功record不提供线上全局错误计数。
