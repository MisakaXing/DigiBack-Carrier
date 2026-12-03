# 新后端 transport 独立审阅

审阅日期：2026-11-15。范围仅为本轮新写的`backend/src/{abi,event,rom,transport}.rs`；没有读取旧实现/旧报告，没有更改这四个文件。审阅版本的副本与SHA256在`evidence/driver/transport-review/{*-reviewed.rs,manifest.json}`。板端inventory给出的kernel是6.1.141；参照新下载的upstream stable v6.1.141源码及本轮板端UAPI，不假称public源码等于vendor build。没有操作硬件，没有做真实采集验证。

本轮未发现所列UAPI/GET_INFO/GET_SPEED/partial queue/poll空超时方面的阻断错误；发现下列两项具体错误路径/所有权风险。第二项是公共API允许的生命周期问题，不声称当前CLI一定触发。

## [P2] STOP失败后仍把snapshot标为已停，close不能替代DMA停机证明

定位：`transport.rs:62`（忽略STOP返回）、`:119`（invalidate）、`:753`（stop）、`:769`（snapshot）。

可达链：设备进入shutdown → `Epoch::check`失败并invalidate → `FdInner::stop_iso`与`close`两次STOP均忽略失败 → raw fd被置-1并close → `IsoReceiver::stop`看到fd<0直接把`stopped=true` → `snapshot`以“coherent full-buffer”为前提读取仍在的mmap。

Linux 6.1.141 `core-cdev.c:1642`在所有ioctl处理前检查device shutdown并返回`-ENODEV`，因此这个STOP失败不是仅有理论可能。`mm/mmap.c:2759`对VMA使用`get_file(file)`；映射尚在时，close整数fd不会执行最后的`fw_device_op_release`。而context destroy和`fw_iso_buffer_destroy`位于`core-cdev.c:1767`、`:1770`的release中。现有close-before-unmap注释不能证明此时DMA已经停下。正常STOP成功时，`ohci.c:3128`会context_stop/tasklet_kill，所以正常路径没有此问题。

影响：reset/shutdown错误路径导出的全buffer快照可能变化，却被标为`stopped=true`并声称coherent。这里**没有证据支持Rust use-after-free**：VMA/内核页引用会保持内存；缺的是“DMA已停”的状态证据。

建议：记录STOP成功/失败状态；失败或未知时不要把保留映射快照标为coherent。可以保留best-effort诊断bytes并明确`dma_quiesced=false/unknown`；如果必须保证停机，则先完成能保证context destroy的生命周期，再放弃这段不再可读的映射，不能同时声称停机已确认且继续读取它。

## [P2] receiver没有保留控制锁所有者，提前drop(Device)允许另一控制者进入

定位：`transport.rs:191`（Device拥有control fd）、`:205`（唯一flock）、`:454`（IsoReceiver字段）、`:475`（open只短借用Device）、`:110`（epoch仅存Weak fd）。

以下公共API生命周期被Rust允许：创建Device → `IsoReceiver::open(&device,...)` → drop(Device) → queue/start/poll receiver。receiver只克隆Epoch；Epoch的fd列表为Weak，因此不会保持control fd/其flock。Device析构将关闭control fd并释放锁，而RX和IRM fd仍存在。第二个进程可获得同一控制锁并向同一相机写命令，第一接收器的epoch也没有因此被invalidate。

影响：控制锁不能保证整个RX生命期的独占性；第二控制者可改变CCD/输出/参数，第一采集器仍可能把混杂数据归入原来的capture。原厂接收契约同样把接收与用户层写控制分开，所以总线generation不变不足以检测这种并行命令。

建议：让receiver持有控制fd/专用锁guard的强引用或借用生命周期；或Device drop主动使整个epoch失效并关闭RX。只把Weak列表改成强引用需要注意无环/显式close语义，不建议机械修改。

## 已核对、未列为缺陷的项目

- ABI：aarch64/x86_64的repr(C)大小与ioctl编码正确；BusReset copy长度36，但sizeof40；response/ISO flexible data实际从20开始，代码未错误使用sizeof24。
- GET_INFO：`core-cdev.c:448`直接复制缓存`config_rom[]`；`core-device.c:489`在读取时已`be32_to_cpus`。`Rom::from_cdev_native_bytes`正确，重建wire_bytes再转BE也正确。
- GET_SPEED：`core-cdev.c:1454`返回`device->max_speed`作为ioctl返回值；当前代码使用返回值，不把它当output参数或ROM max_rec。
- IRM：使用fd-owned ALLOCATE_ISO_RESOURCE，不使用ONCE；内核close会自动回收、reset会自动重分配。allocation失败/超时经过已经构造的RAII owner关闭IRM fd。`release_resources`校验原closure/type/handle/channel/bandwidth与内核事件构造吻合。异步回收并非close返回时已经完成，但目前没有“close即已收到deallocation完成”之类返回值承诺。
- partial queue：`core-cdev.c:1069`同时修改size/packets/data并返回count；当前校验四者相互一致，累加accepted，不把partial当full。每descriptor HEADER_LENGTH8恰好一个packet，pending FIFO的slot索引和DMA固定stride匹配。
- mmap：在创建context后按页向上对齐映射；单个映射由Mapping持有并最终munmap；finite slots不重用，completion读取对应已完成slot；ohci packet-per-buffer callback在发header事件前执行dma_sync_for_cpu。没有发现正常路径读未完成slot的问题。
- reset：generation/node/card检查会永久invalidate共享epoch，先尝试STOP所有RX再逆序close fd。正常STOP成功时安全；失败路径的状态证明问题见第一项。
- poll：空超时返回None且不invalidate，ZERO timeout也实际poll一次；EINTR/EAGAIN按剩余deadline处理。正常空闲不再被当作采集失败。

## 证据

本轮新下载的primary source及本地副本：

- [Linux v6.1.141 core-cdev.c](https://github.com/gregkh/linux/blob/v6.1.141/drivers/firewire/core-cdev.c)：GET_INFO432、QUEUE_ISO1069、GET_SPEED1454、dispatch shutdown1642、release1754。
- [Linux v6.1.141 core-device.c](https://github.com/gregkh/linux/blob/v6.1.141/drivers/firewire/core-device.c)：ROM字节序489。
- [Linux v6.1.141 ohci.c](https://github.com/gregkh/linux/blob/v6.1.141/drivers/firewire/ohci.c)：PPB完成2809、停止3128。
- [Linux v6.1.141 mmap.c](https://github.com/gregkh/linux/blob/v6.1.141/mm/mmap.c)：VMA持file引用2759。
- 本轮板端header：`evidence/board-headers/headers/linux/firewire-cdev.h`。
- 原厂从零证据：`DRIVER_CONTRACT.md`及`evidence/driver/rea-live`，只用来检查协议边界，没有用旧项目结果。

## 修复后复核（2026-11-15，后续结论优先）

复核对象为当前修复版`transport.rs`，SHA256 `a7f3b15c943f8e114b89c42acbb97b758e98f9e5de443860dcbb9c8b0bbbda87`；副本为`evidence/driver/transport-review/transport-fixed-reviewed.rs`。上文两项与其行号保留为首次审阅历史，**不再作为当前缺陷**。

1. **STOP失败后的snapshot状态：已修复。** 当前`StopStatus`（46）独立记录confirmed/last_error；`stop_iso`（88）仅在STOP ioctl成功后置confirmed，关闭且无确认会返回错误；`mark_started`（126）清除旧确认。`stop`（810）在该确认通过后才置高层stopped；`snapshot`（824）先检查`ensure_stop_confirmed`再检查stopped。故STOP失败→invalidate关闭fd→重复stop，或人为遗留stopped=true，都不能绕过检查读取“coherent”全映射快照。已经确认STOP的关闭fd仍可安全读取保留映射。Drop仍继续关闭与unmap，不因STOP错误泄漏mapping。
2. **提前drop控制Device丢失flock：已修复。** `control_lease`（68）通过`F_DUPFD_CLOEXEC`复制相同open-file-description，保持原flock而不创建新cdev client；`IsoReceiver::open`（531）获得lease，receiver字段（510）保留强所有者。`finish`（896）和Drop（905）均按RX fd→IRM fd→mapping→control lease的语句顺序释放。Device提前drop及epoch关闭原control fd后，receiver仍持同一flock；最后unmap之后才释放lease。

复核了新增三个边界测试的断言：失败STOP与强制stopped=true仍拒绝snapshot；成功STOP确认跨fd关闭保留；实际flock竞争在Device drop/epoch invalidation之后仍被阻止、receiver析构后才放行。它们覆盖本轮指出的两条具体风险链，没有要求运行目标相机。

**当前结论：两项P2均已关闭，本次复核范围内无仍待解决的代码缺陷。** 该结论限于新transport代码、Linux引用语义和上述边界；真实FireWire设备的STOP/接收仍需硬件验证，未冒充本次已执行。

独立验证补记：使用本轮workspace内Rust toolchain执行`cargo test --offline transport::tests -- --nocapture`，12项transport测试通过（0失败），其中包含上述3项新增边界。未访问FireWire硬件。
