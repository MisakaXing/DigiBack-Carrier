# H25整图能否改走ASYNC（2026-11-16）

**目前没有恢复出一个可以实现的Legacy H25整图ASYNC读出接口。**校准能够用ASYNC准确下载，证明该相机和主机的异步大块通道可用；它不证明同一command能选择照片buffer。原厂Legacy重传`0x84`仍重新使用ISO接收，不构成旁路。

此结论只限本轮相同原厂DLL、已经恢复的下载入口及下列有界调用链；**不能据此证明H25固件绝对没有其他接口**。没有猜测/试发opcode，没有相机或串口操作，没有实现新接口。

目标：原厂 `P1CaptureCoreNet32.dll` SHA256 `40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99`。新证据 `evidence/async-image-feasibility/rea/`；复用本轮 `calibration-open/capturecore`、`capturecore/unsandboxed`、`output-selection`、`capturecore-followup` 的同SHA原始Evidence，全部列于 `async-image-feasibility/index.json`。新REA正常关闭，`rea/close-final.json`。

## 通用下载wrapper的新增核对

| 入口 | 新/已有直接证据 | 实际用途与界限 |
|---|---|---|
| `0x102237d0` generic | 原caller集合 `ev_81fd560883e1340aafad5e0276c5683b68735c003b990ac22d6f592770e99af5` | 原生以command分块下载的传输引擎；已有direct callers恰为a0/c0、102348e0、10234a30、102482e0、10248e90、10250d50。它接受command参数，不能因此假定任意数据来源都存在。 |
| `0x102237a0` | 新callers `ev_b655ab30d0eec911d106faa1f4763c8406a7f11ef53c8e209201c20e5fd59e29`；typed xref `ev_091b1b4f9b329e380e4b7facb5f8eeabf6ef640ce678855ecc28bfbc5ac0f925` | 唯一识别出的直接caller为`0x10234900`，具体callsite=`0x1023495b`。 |
| a0 caller `0x10234900` | 新pseudo `ev_7e89e231a823876086d047b32eb51d11ff8fad9e10cd87233c99e5f1e532e735` | 初始化16B局部buffer，调用a0传`0x2807,buffer,0x10`，另设结尾NUL，交`0x100540a0`转字符串。可确认固定16B文本响应，未恢复字段原名；不是H25完整像素下载调用。 |
| `0x102237c0` | 新instructions `ev_05393cc0b196faa4654505397e393dd2ef0fefc3088c830bb61e6dc2b94c55a1`；incoming refs `ev_ef9d4808e6df473a83090b6b1be4a7c2802e6d2e16dfb156c4e8d9c17d53e9b4` | 9B包装：PUSH/MOV/POP EBP后在`0x102237c4`直接JMP generic；不增加command、buffer地址或图像选择语义。caller与typed incoming refs均未发现。 |
| `0x10234a30`（`0x2820` wrapper） | 已有`ev_60af7b955b5a18fa2337256b19ce485a59fdc4436a0b2e9fc47c1a157556ee18`；新incoming refs `ev_ce5204e33ec4126c4b7c73a816751a3b25e45e0d18b78dded004aab9910df791` | 固定`generic(0x2820,buffer,length,length)`；caller/typed refs同样未发现，未恢复出Legacy H25调用。 |

空caller/typed refs只限定Ghidra识别出的静态引用，不排除未解析的间接调用、动态入口或未恢复固件命令。这里不把空集升级为“功能不存在”。

已有真正`0x2820`使用点是 **Enhanced** 的`0x102482e0`（`download_wrapper_c.json`，`ev_9aed90a0ac593426bd42c2142b1703115f811c5949b71b9e6c6766ed03a99d7e`）：等待TransferStatus，再取得长度、分配独立buffer，直接调用generic，日志明确为`ImageInfoBlock`。本轮H25使用Legacy，这条Enhanced路径不能当作H25整图可替换接口；也没有证据将该block解释成完整sensor像素。

对照Legacy `0x1024fea0`（`output-selection/image_metadata_after_receive.json`，`ev_9686cf1ed80c9b11cca166b16fdf5a1f76a4af9257740fe10a50c3ab33ac6d40`）：是在图像接收和重传之后等待TS完成、读取image tags的阶段，没有转进2820 generic下载。没有发现“先用ISO只取头，再用ASYNC下载真正像素”的原厂Legacy链。

## Legacy `0x84`：ASYNC控制请求，ISO数据重发

这两个层面必须分开：寄存器命令本身经普通ASYNC写发出，但请求重传的图像包仍由StreamingBuffer/ISO通道接收。

1. `0x1024fd50`（`legacy_retransmit.json`，`ev_cb1fc0ebb57401136eaf6f6deb14b90771bb434152f1d78bab7a082552838381`）检查primary capability bit25，调用`0x10266c60`处理缺失frame/packet。
2. `0x10266c60`（`frame_candidate.json`，`ev_bede3a2f825b6123f0a6e2ad99094f6faa06c89aa2e5e75bd372d205e3b91c23`）扫描原stream缓冲里的`0x40`+序号，建立缺包表，准备同一stream缓冲后续区域；每个缺失序号发送`FUN_10224160(0x84,sequence)`，随后Flush并在接收缓冲等`0x40`包，再整理重传结果。没有向generic下载引擎提供图像buffer/command。
3. `0x10224160`（`stream_command.json`，`ev_8797471c5d7b475e1002a9a81a863aceca98d8143cf2a26073b6a17ad4a4bbcb`）写TS命令寄存器：`(0x84<<24)|(sequence&0xffffff)`，再等命令完成。它不是校准DLA六quadlet协议。
4. 新补 `0x10225370`（`retransmit-receive-setup.json`，`ev_b35b61e38ae3d52347157ffe028551c18b4e70778f0f82d0d66276fe18d14cba`）明确要求StreamingBuffer先Start，再Stop/Restart；继续调用`0x10225010`。
5. 同轮已有`0x10225010`（`stream_config.json`，`ev_db5d463f1d778f1297b6975c42ad20162a130547bd4f379c9ced805e792b6e97`）沿原stream资源对象，配置原channel/speed/B、buffer区间并启动接收，调用`0x10223270`重新配置TS channel/speed/B。新补`0x10225690`（`ev_e0b7fc6c5f626f59f84cc75fe3a3e7b37bb1393138bd16d2c585fe9cf3a4b285`）同样明确是StreamingBuffer Flush。

原厂Windows数据接收最终是ISO捕获IOCTL `0x2220ff/0x2220aa`、ISO资源和listen，见本轮 `POST_CAPTURE_PAYLOAD_REVIEW.md` 与 `DRIVER_CONTRACT.md` 的原始Evidence链；校准则为`0x2220b6`+本地主机ASYNC response range，二者分开。重传路径没有切换到后者。以上说明原厂已恢复的重传机制，不能排除未知、未恢复固件路径。

## 对当前可行性的回答

现在能复刻的ASYNC下载有校准`0x2803`、本次补明的16B文本`0x2807`和Enhanced使用的`0x2820` block；没有一个被证明接受Legacy H25完整图像buffer选择、偏移、长度并返回sensor字节。ASYNC transport容量足够传大blob，与相机是否提供该数据源是两个问题。

因此，**当前不能把拍照数据简单改成“像校准那样下载”并宣称接口已恢复**；也不能把2803/2820的长度改为整图大小、或凭猜测换opcode当作实现。可行性仍为“尚未找到原厂支持的H25整图ASYNC入口”，不是“已证明硬件永远不可能”。本轮有界核对到此结束。
