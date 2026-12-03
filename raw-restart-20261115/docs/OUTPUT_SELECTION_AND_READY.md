# H25 普通输出、黑场与 ready 边界复核

本次继续使用本轮重启调查的原厂 `P1CaptureCoreNet32.dll`，SHA256 `40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99`。新的独立 REA/Ghidra 证据位于 `evidence/output-selection/`，相邻 `.c` 保留原始返回伪代码；`index.json` 保存 Evidence ID。只读静态分析，未执行 DLL、未访问相机、未操作串口、未修改后端。

本次保存60项新 REA 分析记录（含未定义函数/未解码的失败证据）；native 会话已正常 `close_binary`，返回见 `close.json`，通信进程随后正常退出。

适用对象限定为本轮实际 H25：model `0x50`，cap1 `0x1b82b6ff`，cap2 `1`。主代理报告，补齐 connection calibration 后读取的 1,005,888 字节与原生 IIQ 校准一致，但随后普通 ISO 11089 包仍全零。这里不重新测量该现象，也不将校准下载或完整传输称作照片成功。

本次没有发现可具体指认为遗漏的普通图像输出选择或 CCD-ready 握手。当前 `camera.rs` 中下列寄存器宽度、RMW 与普通 flags 与原厂一致。这个结论覆盖已追踪的 HostConnect、普通 Prepare、BeginTransfer、first-frame 等待及黑引用分支；不证明相机固件内部状态、物理曝光/唤醒接口或所有应用回调均已闭合。

## 1. 普通/黑场选择发生在哪里

`capture_context_ctor.c` / **FUN_10252480** 调用 `capture_flags_reset.c` / **FUN_10252620**，明确将 context `+0x1c` 清零，并将 `+0x20` 积分参数清零。`capture_chain.c` / **FUN_1024f350** 仅在第二参数不是 NULL（黑引用积分时间指针）时将 `+0x1c` 改成 1，并记录 Black Transfer；普通传入 NULL，记录 Image Transfer。

`legacy_prepare.c` / **FUN_1024f660**：

- `+0x1c == 0`：调用普通 ApplySettings **FUN_1024e700**。
- 非零：调用 **FUN_10230f70** 写黑参考积分时间，不调用该普通设置路径。

`transfer_arm_flags.c` / **FUN_102305a0** 及其新汇编证明，TS8 使用 descriptor `0xf8380008` **full32 写**，数值为：

```
(enable != 0 ? 1 : 0)
| (black != 0 ? 0x00008000 : 0)
| (closed_requested && cap1.bit28 ? 0x00010000 : 0)
```

`legacy_begintransfer.c` / **FUN_1024f6a0** 的普通分支调用 `(1,0,0)`，所以 TS8 精确写 `0x00000001`。黑场分支传 `(1,1,cap1.bit28)`，当前 H25 的 bit28 为 1，所以写 `0x00018001`。这是控制 flags 的可观察区别；不能把黑场 flags 加到普通预位中。当前后端 `enable_transfer()` full32 写 1 会清除两个黑场 flag，符合原厂普通分支。

同一 BeginTransfer 函数在 stream start 后，仅黑场 context 写 **IS1fc low16=5**。普通 first-frame 等待 **FUN_1024f880** 仅在本地软件 shutter event 被消费时写 **IS1fc low16=4**，并记录 Requesting remote capture。该 event 来自 ShutterRelease；它不是每次普通外部快门前必发的唤醒/预位命令。当前后端不发 4 或 5，符合其外部快门普通单张范围。

`generic_capture_trigger.c` / **FUN_10230db0** 是另一个参数化 IS1fc low16 wrapper，恢复的直接 callers 为空。不能据此猜测其它命令值或要求普通捕获调用它。

黑参考积分 **FUN_10230f70** 写 `0x78390100`：由 CS 时间因子求向上取整的 tick 值，限制 u16。`post_ordinary_black_branch.c` / **FUN_10250140** 在已完成普通接收/EndTransfer 后才决定递归进行黑参考。没有建立“普通第一帧前必须先走黑场”的链。

## 2. 已恢复写操作与后端编码核对

`descriptor_write.c` / **FUN_10222d40** 的真实算法是：descriptor 高 5 位不是 31 时，先读原 quadlet，以编码宽度/shift 掩码合并；高 5 位是 31 时直接写完整值。`0x7839....` 是 group39、shift0、width16；`0xf839....` 是 group39、shift0、width32。当前 `protocol.rs` 和 `camera.rs` 对以下合法值行为一致。

| 原厂写 | 宽度/合并 | 当前 H25 分支与判断 |
|---|---|---|
| IS104=`1`，descriptor `78390104` | low16 RMW，保留 high16 | HostConnect 无条件。后端一致。未建立该 offset 的精确语义名，不能据“1”命名测试源/普通源。 |
| IS108/10c/110/114=`0,width−1,0,height−1` | 每项 low16 RMW，顺序同表 | HostConnect 的全传感器 inclusive window。后端一致。 |
| IS200=`0` | full32 | 需要 cap1.bit8，当前为 0，不执行。 |
| IS150=容量 | low16 RMW | 需要 cap1.bit16，当前为 0，不执行。 |
| IS14c=ISO | low16 RMW | 需要 cap1.bit14，当前为 0，不执行。 |
| IS208=完整 supported mode | full32 | 当前 supported mask4。后端读/保存模式再同值 Prepare；本次不重做 PowerMode 解释。 |
| IS12c=gain | low16 RMW | cap1.bit17 为 1；base50/selected50 给 0，后端一致。 |
| IS1fc=`4/5` | low16 RMW，保留 high16 | 仅软件触发/黑场分支；当前普通外部分支不写。 |
| TS0=packetBytes | low16 RMW | 后端一致。 |
| TS4=channel \| speed<<16 | full32 | 后端一致。 |
| TS8=ordinary1 / disable0 | full32 | 普通分支一致；disable 后 Sleep100ms。 |
| TS10=`81000000` | full32 | 当前 tagged protocol 普通 start 命令，后端一致。 |

窗口 setter `window_write.c` / **FUN_10231710** 的恢复直接 caller 只有 HostConnect。对原 DLL 的原始 LE32 descriptor 扫描另外发现地址 **0x102316f0** 的小片段：`8b09 6a01 6804013978 e84216ffff c20400`。它的候选解码也写 IS104=1；Ghidra 未定义此处函数且 xrefs 为空，故保留为 raw gap evidence，不将它冒充完整 native 函数或其它选择路径。原始记录 `selector_gap_bytes.json`、`selector_function_boundary.json` 和失败/未解码结果一并保留。

raw constant/PUSH-shaped 扫描只用来找候选，不证明所有动态 descriptor 或间接写都已覆盖。扫描到的其它 sensor-mode selectors 已重新获取原生主体：**FUN_10230b20** 写 IS2b0 full32，**FUN_10230cc0** 写 IS2b4 full32；两者首先强制要求 **cap2.bit12**，否则抛 Sensor mode is not supported。当前 cap2=1 不支持，不能把它们作为未证实的输出源尝试写入。硬件 WB 需要 cap2.bit4，storage 需要 bit2，Enhanced 需要 bit8；当前都不适用。

## 3. TS8+81 后原厂怎样等待第一帧

`legacy_begintransfer_asm.json` 的实际顺序：

1. host StreamingBuffer SetupAndStart；本地 buffer pointer、packet/frame count 准备；清每个 host packet slot 首 quadlet。
2. **FUN_1024f630** 读 TS18 并记录日志。
3. **FUN_102305a0(1,0,0)** 写普通 TS8=1。
4. **FUN_102664e0(0)**：当协议支持标志有效，调用 **FUN_10224160(0x81,0)** 写 TS10=81000000。
5. **FUN_10224200** 读 TS14 完整 quadlet一次；0接受，非0进入错误处理。没有 busy 循环、settle delay、CCD-ready 等待或第二个命令。新汇编亦保留。
6. 再次 **FUN_1024f630** 读 TS18 记录；进入 **FUN_1024f880** 的首次图像等待。

**FUN_1024f630 没有 ready 状态分支**；它调用 **FUN_10230630** 检查 TS18 属于 0/10/20/30/40 后仅记录。原厂这里没有要求先等某个状态再向用户表示 CCD-ready。后端目前没有这两次早期 TS18 诊断读，是一项可观测性差别；不能把它说成已发现缺少的像素使能操作。

`wait_first_capture_events.c` / **FUN_1024f880** 每次调用 **FUN_10266740(...,1000)**；未收到首帧则检查取消、本地 settings-change event 和可选软件 shutter event，再继续等。settings-change 才走 TS8=0→Sleep100→ApplySettings→TS8=1；不是每次正常 start 后的自动准备步骤。

`wait_first_frame.c` / **FUN_10266740** 在 host 首 slot 上等待 tag `0x40`，内部 Sleep10ms；超时返回 false，由上层继续等。`decode_first_packet.c` / **FUN_10265f30** 在 tagged 路径只提取 tag 和24-bit sequence，不检验像素非零。headerless 路径才用首 pixel quadlet 非零合成 tag40，此 H25 不走它。

因此须区分：hostRX 已启动、TS8 写成功、81 ACK0，以及 CCD/曝光是否有效。原厂 native 在这里提供前三者和随后实际图像 tag 到达；**没有恢复到独立的 CCD-ready CSR 判据**。后端 armed 日志只能代表传输已启用并接受 start command，不能升级为 CCD-ready 已验证。

**FUN_1024fc00** 的 TS18=30 是收到图像后的 transfer-done 等待，不是 arm 前的 ready 握手。把此后置状态用作首次曝光前置条件没有本次证据支持。

## 4. 绿灯现象的原厂说明与边界

Phase One 官方知识库 [Setting up the Hardware: Understanding the LED Indicator Lights](https://support.phaseone.com/knowledgebase/article/KA-01228/en-us) 明确适用于 H/P/P+ 系列：绿灯常亮表示后背有电并可捕获；曝光后绿灯闪烁表示向电脑传图。页面摘要与本轮查询记录保存在 `official-led-sources.json`。

所以“按快门后快闪数秒再常亮”与曝光后数秒 ISO 传输相容；这只是依据官方说明的有限推断，不能单凭灯判定预位模式错误，也不能据此判定像素来自有效曝光。该页面未给出 TS 寄存器、81 命令、CCD电源内部状态、线缆脉冲或具体闪烁频率的映射，本报告不补猜。

## 5. 尚不能闭合的部分

未恢复到当前普通分支另有 test-pattern/black 输出选择写；IS104 的业务语义仍未知，但原厂数值、宽度与后端一致。原厂固件里的曝光路径、外部快门/唤醒电气时序、CCD/ADC内部故障或状态、应用所有动态回调均未由这些静态函数证明。完整 tag/seq/transfer state、计数增加和校准下载成功不能排除这些边界。

本次证据不支持增加 command4/5、黑场 flags、cap2.bit12 selectors 或其它猜测寄存器来盲试。没有新发现可编码为修复的遗漏写操作。
