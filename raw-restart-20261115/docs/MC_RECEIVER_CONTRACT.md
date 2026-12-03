# 单 channel buffer-fill 独立接收器

新增 `backend/src/mc_receiver.rs` 和 `backend/src/iso_stream.rs`；由 `lib.rs` 注册。`abi.rs` 增加实际 UAPI 的 type2 事件/SET_ISO_CHANNELS 编码；`transport.rs` 只向同 crate 暴露现有 mapping、epoch、STOP、lease、IRM 验证和队列验证原语，没有改 PPB 行为。没有改 `camera.rs` 或 `main.rs`；主代理负责显式选项接线。本次没有部署、运行板端、操作串口或覆盖已有 artifacts。

## 依据

- 本轮实际头文件 `evidence/board-headers/headers/linux/firewire-cdev.h`：event type9，16字节 `{u64 closure,u32 type,u32 completed}`；context type2；SET_ISO_CHANNELS 是 nr0x17，reprC `{u64 channels,u32 handle}`，64位 sizeof16，ioctl `0x40102317`。MC 的 context header_size/channel 被忽略，必须另设 mask。
- `evidence/linux-dma-review/drivers/firewire/{core-cdev,core-iso,ohci}.c` 是公开 v6.1.141 基线。core callback 通过 `fw_iso_buffer_lookup` 得到线性 completed offset；OHCI 每页 buffer-fill descriptor，全部包含 header/payload/trailer，完成范围进行 for-CPU sync。
- fresh_driver 对本轮运行 build-id 匹配 ELF 的复核：core `fw_iso_buffer_lookup .text+8230` 以 `0<offset<=4096` 匹配页，允许最终 offset=mapped_len；`iso_mc_callback +377c` 写 event+12。OHCI `handle_ir_buffer_fill .text+730` 和 flush `+207c..20a4` 的 sync/callback 与基线相符。完整绑定/汇编见 `docs/LINUX_ISO_DMA_REVIEW.md` 和 `evidence/linux-dma-review/`。
- 官方 OHCI1.1 §10.6.1.1 图10-11：buffer-fill trailer 高16位是有效 xferStatus，低16位 timestamp；图10-7/Table3-2 定义 event/status。原始官方 PDF/TXT与截图见 `evidence/vt6315-status-review/`。**不能把 PPB timestamp 的 invalid high16 解释套用到 MC，也不能反向用 MC 证明 PPB 的8451状态有效。**

## 固定诊断边界与 API

只允许 channel0、max_payload4096、tags15，path 至少 S400；host 不发送相机 CSR/命令。建议与已有相机协议完全相同的 H25/ISO50/S400/4096 对照配置：

```rust
use phaseone_raw_backend::mc_receiver::{McConfig, McReceiver};
let config = McConfig {
    channel: 0, bandwidth: 4915,
    chunk_count: image_packets + 256,
    chunk_size: 4104, max_payload: 4096, tags: 15,
};
let mut rx = McReceiver::open(&device, config, timeout)?;
let queue = rx.queue_all()?;
assert!(queue.complete);
let ready = rx.start()?;
// 只有取得 ready 后，由既有相机层按原顺序配置TS/arm；此接收器不做。
```

`open` 固定 type2、header_size0，`SET_ISO_CHANNELS.channels=1`。不回退到其它通道或所有空闲通道。独立 RX/IRM fd 均绑定同 Device GUID/card/node/local-node/generation；IRM 使用 fd-owned allocation，另持 control fd 的 flock lease。

`queue_all()->QueueProgress`：每 chunk descriptor 的 payload length 是完整存储容量，包括 LE header/payload/pad/LE trailer；不写 PPB HEADER_LENGTH。每条设置 interrupt，全部排队成功才允许 `start()->McReady`。chunk_size 必须4字节对齐且<=65532；有限映射工程上限256MiB；无重排、循环、槽复用。4104正好容纳一条普通4096 payload 记录，但短包仍可能使记录跨 chunk，parser 不依赖一包一chunk。

**short QUEUE 必须失败并停止关闭**：基线 `queue_iso_buffer_fill` 逐页 append descriptor，若中途分配失败，一个未计入 core accepted count 的 chunk 可能已有部分 descriptor 前缀。原厂回滚语义未建立，因此 MC 不能安全重试 partial suffix。此处与既有 PPB 的队列 API 行为有意不同：实际返回 short count 后 invalidate，禁止 START/重试。

`poll_batch(timeout)->Option<McBatch>`：正常空闲返回 None。batch 保留原始 event、`completed_start/end`、本次新完成的全部 `completed_bytes` 和完整验证后的 `McPacket`。completed 是16字节 native-endian cdev event 的 offset，不是包数、不循环；重复 offset 不推进，回退/越过已排队 capacity 拒绝，final==capacity 合法。只复制 `[previous,completed)`，之后再次验证 epoch；reset期间的 batch 不交付。

`McPacket`：`index`、全局 record `offset`、`record_bytes`、host数值 `header_word`、`data_length/tag/channel/tcode/sy`、原始 `payload`、`padding`、`trailer_word`、`transfer_status/event_code/speed`、`timestamp` 低16及 cycle 字段。它是独立类型，不调用 PPB `IsoHeader::parse` 或 `packet_from_slot`。帧写入层应取 `header_word/payload/timestamp`，并保留完整 record/status 诊断；不能把 record envelope 写进 RAW。

## 完整记录与错误门禁

记录：

```
LE32 ISO header
data_length 个原始payload字节
0..3 padding（不解释其数值）
LE32 trailer
record_size=round_up(data_length,4)+8
```

channel必须0、tcode必须10、data_length<=4096、timestamp cycleCount<8000。MC status 从 trailer 高16提取：`event=status&31` 必须0x11；dead bit11必须0；`speed=(status>>5)&7` 必须2（本次S400）。run/active其它快照位保留，不要求整个status等于8451。失败会 poison decoder 并 invalidate epoch，不扫描 pixel 字节寻找下一个看似 header 的位置。

只有 header、payload、pad、trailer 都处于已完成范围且校验通过才产出 packet。半条 header/payload/trailer 留在 decoder.pending，下一 completed 续接；`require_record_boundary()` 可显式要求最终无残缺记录。停止时 partial_record 是诊断证据，不作为 truncated Packet 交给 frame writer。

OHCI buffer-fill 可以 back-out CRC/data_length/overrun 错包。成功 trailer 只证明交付的该包状态；仍需 H25 tag/序号1..11089完整，不能由所有已收状态成功推导线上没有丢包/坏包。

## 尾包、FLUSH、停止与证据

固定 chunk 不足填满时没有普通 chunk IRQ。`None` 后可调用 `flush()`，再进行下一次有界 `poll_batch()`，以便最后一条记录在没有下一张图的情况下可见。内核先运行 context tasklet，仅 `mc_completed!=0` 时 flush，sync该部分并生成 completed event。即使 partial offset 位于记录内部，也只保留尾部等待下一次推进；不越过 completed 猜 trailer。

`flush()` 在 START 后允许，包括 STOP后尚未释放 fd 时。最终调用次序由相机协调器控制：原有相机 disarm/100ms/TS neutralize → `stop()` → 可选 flush/drain → `snapshot()` → `release_resources()` → `finish()`。不要等待下一张填满尾chunk；无重启/再arm。

STOP 是共享 `CdevFd` 的确认状态，关闭fd不冒充STOP成功。`snapshot()` 必须已确认STOP，只作为稳定的原始 mmap 快照；未 completed 范围仍不能视为有效 packet/cache验收。快照含每个映射字节/A5/页尾、原始events、解析/完成offset、partial记录、parser/epoch错误和IRM记录。主代理负责新目录落盘。

所有退出路径（包括constructor/IRM超时、queue/start失败、reset/parse失败、显式finish与Drop）都保持：尝试 STOP → close RX → close IRM → unmap → 最后释放 control lease。STOP失败拒绝全buffer snapshot，但仍关闭/unmap，不让下一控制进程在旧VMA存在时抢锁。epoch失效后不通过旧身份申请新相机操作/接收。

## 离线验证与限制

离线记录在 `evidence/mc-receiver-offline-20261116/`。新增测试覆盖每个split位置的 header/payload/pad/trailer、4104记录跨4096 chunk、partial flush、残缺尾、不完整记录不产Packet、CRC/dead/speed/错误header拒绝、有限容量/不wrap/reset poison、16B事件offset/closure/type、映射终点、short queue拒绝、chunk容量与 ABI。既有PPB/共享STOP/epoch/lease测试一并运行。

这是新的静态源码一致实现与离线测试结果，不是板端 MC/DMA 验收。主代理接线与实际运行需另审；如果 PPB 与 buffer-fill 都零，仍共享 streaming mmap/cache/控制器层，不能据此证明相机线缆 payload 全零。
