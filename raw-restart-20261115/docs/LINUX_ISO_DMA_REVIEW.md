# Linux ISO DMA 只读复核（2026-11-15，本轮新证据）

## 结论与证据边界

目前没有发现公开 Linux 6.1.141 接收路径会有意只保留 H25 每包的四字节序号、丢掉后面像素，或只对前四字节执行 cache 同步。单通道 ISO 接收使用 packet-per-buffer（PPB），完整 payload 的 DMA 描述符都在完成后执行 CPU 同步。它与异步校准读取使用不同 OHCI 接收上下文、不同缓冲分配和不同用户态交付路径；异步 1,005,888 字节与原生 IIQ 完全相同，并不能单独证明 ISO payload DMA 正确。

最有判别力且不需要第二台主机、不需要改内核的下一项检查，是将 PPB `header_size` 从 8 显式改为 16、248：把各包前 8 或 240 字节 payload 转到驱动的 **coherent 描述符存储区 → read(event)** 路径，和普通 **streaming DMA 页 → mmap** 路径比较。`header_size=16` 包含厂商四字节头及四字节像素；248 包含厂商头及236字节像素。源码和目标机实际 UAPI 都明确允许这种布局。此检查仍不能独立断定相机上总线的所有像素内容，尤其采样仍全零时。

本报告没有操作串口/硬件，没有修改内核或后端。H25 完整11089包头连续、body全零是主任务本轮观测；这里独立复核其 Linux 数据路径，不将旧诊断结论作为证据。

## 实际运行身份与公开源码的关系

实际只读快照目录：`evidence/kernel-identity-fresh-local/kernel-identity-fresh/`；采集原始日志：`evidence/kernel-identity-fresh.log`。

* `proc_version` 和新日志：aarch64 Linux `6.1.141 #9 SMP Wed May 6 17:42:43 CST 2026`。
* PCI：VIA VT6315 `[1106:3403] rev00`，`0000:01:00.0`，驱动 `firewire_ohci`，streaming/coherent DMA mask 都是32位；`power/control=on`。`remote_dma=N`、模块参数`quirks=0`、`debug=0`。参数0表示自动匹配quirk表；后续实际ELF核对为rev0默认flags0x11，见 `VT6315_STATUS_AND_QUIRKS.md`，不可把参数0读成有效quirks被关闭。
* 系统支持 IOMMU（`config.txt:6061–6081`），但不代表 PCIe 设备接入了 IOMMU。本次 VIA 设备没有 `iommu_group` symlink；日志的 `Path.resolve()` 输出只是不存在路径的正规化结果，不能当成 IOMMU 组证据。
* `/usr/src/linux-headers-6.1-rockchip` 存在，`/lib/modules/*/build` 无匹配项。已采到的是实际 UAPI 和内核配置，尚未采到可证明来自此运行内核的完整厂商源码。后续已新采到实际FireWire ELF模块，并按运行build-id绑定，见末节；构建来源仍不完整。
* `config.txt:1894` 是 `# CONFIG_FIREWIRE is not set`，而新 `kernel-before-capture.log:451` 显示 `firewire_ohci(O) firewire_core(O)`。这是额外构建/加载模块的直接证据；不能声称公开同版本 FireWire 源码与此模块逐字节相同。`O` 本身也不能说明模块有 bug。

本报告所有内核函数与行号，除特别注明实际 UAPI/配置外，指 **公开 stable tag v6.1.141 的基线**。全新证据目录 `evidence/linux-dma-review/` 保存源码与 SHA256/原始URL：`upstream-manifest.json`。主要入口是 [Linux stable v6.1.141 OHCI 源码](https://github.com/gregkh/linux/blob/v6.1.141/drivers/firewire/ohci.c)、[core-iso](https://github.com/gregkh/linux/blob/v6.1.141/drivers/firewire/core-iso.c)、[ARM64 DMA](https://github.com/gregkh/linux/blob/v6.1.141/arch/arm64/mm/dma-mapping.c)。下面是对这份基线结合实机配置的条件性解释，不冒充实际模块源码认证。

## 实机 DT/config 对非一致性 DMA 的约束

本轮原始启动 FDT：`sys_firmware_fdt`，SHA256 `ea2892b6de1334c3874bfaff206d12fd09073cb2fc0e1a8ac229c00fb03a334b`。直接解析结果保存为 `evidence/linux-dma-review/actual-dt-summary.json`。

* 根节点 compatible=`lckfb,tspi-v10`, `rockchip,rk3566`；model=`lckfb tspi V10 Board`。
* `/pcie@fe260000` compatible=`rockchip,rk3568-pcie`, `snps,dw-pcie`，status=`okay`。其第一段 `reg` DBI 地址为 `0x3c0000000`，与实际 sysfs PCIe 主桥路径一致；不要因 DT unit-address 是 `fe260000` 而认成另一个主桥。
* 原始 FDT 整棵树没有 `dma-coherent`、`dma-noncoherent`。PCIe 节点无 `dma-ranges`、`iommus`、`iommu-map`。有 PCI `ranges` 不等于有 `dma-ranges`。本次保存的是启动 FDT，并非完整 live OF tree dump；若存在运行期 overlay，需要另行只读确认。
* `config.txt:7610–7617`：`ARCH_HAS_SYNC_DMA_FOR_DEVICE=y`、`ARCH_HAS_SYNC_DMA_FOR_CPU=y`、`SWIOTLB=y`、`DMA_NONCOHERENT_MMAP=y`、`DMA_COHERENT_POOL=y`、`DMA_DIRECT_REMAP=y`；未定义 `CONFIG_OF_DMA_DEFAULT_COHERENT`。页大小4KiB（:258、:371）。`DMA_API_DEBUG` 关闭（:7630），所以不能要求不存在的 DMA debug error_count 作为验收。

公开基线调用链：

1. `drivers/pci/pci-driver.c:1648–1658` 的 `pci_dma_configure()` 对 PCI 设备使用 host bridge parent 的 OF node 调 `of_dma_configure()`，不要求 VIA endpoint 自己有 `of_node`。
2. `drivers/of/device.c:201–217` 使用 `of_dma_is_coherent()`，配置 OF IOMMU，再调用 `arch_setup_dma_ops()`。
3. `drivers/of/address.c:1098–1117` 从 `CONFIG_OF_DMA_DEFAULT_COHERENT` 出发，沿 DMA parent 查询 coherent/noncoherent 属性。按本次配置/FDT，它应返回 false。
4. `arch/arm64/mm/dma-mapping.c:64–77` 将该结果存入 `dev->dma_coherent`，仅在有 IOMMU 时安装 IOMMU DMA ops。

因此，本次 **配置/启动DT/无IOMMU组证据与非一致性 direct DMA 一致**。尚未直接读取运行中 `dev->dma_coherent`、DMA ops、逐页是否经 SWIOTLB，也未证明厂商实现完全保留上述链；不能把 RK3566 型号本身当最终 runtime 字段证明。32位 mask 与2GiB RAM让普通页面可寻址性看起来合理，但不能由此断言每次映射都未 bounce。

## cache 所有权与 A5 的含义

公开基线中，非一致性 direct DMA 的同步链是：

| 操作 | 新源码证据 | 含义 |
|---|---|---|
| map page / 交给设备 | `kernel/dma/direct.h:84–110` | 地址能力/必要时SWIOTLB检查；非coherent时执行 for-device 同步。 |
| 后续 for-device 同步 | `kernel/dma/direct.h:55–64` | DMA地址转物理地址；必要时bounce同步；执行架构cache维护。 |
| ARM64 for-device | `arch/arm64/mm/dma-mapping.c:16–21` | `dcache_clean_poc()`，不是只丢弃CPU dirty行。 |
| 后续 for-CPU 同步 | `kernel/dma/direct.h:67–81` | 非coherent架构同步、必要时bounce复制。 |
| ARM64 for-CPU | `arch/arm64/mm/dma-mapping.c:24–32` | `DMA_FROM_DEVICE` 执行 `dcache_inval_poc()`。 |
| cache 指令实现 | `arch/arm64/mm/cache.S:144–160,174–175` | invalidate覆盖范围，边界部分行clean+invalidate，中间行invalidate，带完成屏障；clean走PoC。 |

ISO mmap 页在初分配时清零；如果用户先写 A5、排队前驱动正确清cache并交给设备、完成后正确invalidate，未被DMA写入的尾部应仍保留 A5。**没有A5**与“DMA确实写入了零”相容，但不能排除实际模块同步/映射不匹配、CPU读到了原来的清零页等路径。必须先确认填充在排队之前、没有CPU访问设备拥有的范围、截取的是对应完成槽。不能单凭A5消失定位相机。

`DMA_NONCOHERENT_MMAP=y` 不会自动把任意驱动 mmap 变成 uncached。这里 `core-cdev.c:1673–1714` 直接 `vm_map_pages_zero()`；没有为该路径改成 uncached pgprot，也没有调用 `dma_mmap_coherent()`。正常 cacheable mmap 的可见性依赖驱动在所有权交接时调用DMA API。普通内存栅栏、volatile、`msync()` 或指令缓存清理均不是独立的DMA cache同步证据。

## 单通道 ISO PPB：头与像素到底进入哪里

`core-iso.c:29–68` 用 `alloc_page(GFP_KERNEL|GFP_DMA32|__GFP_ZERO)` 分配payload页，逐整页 `dma_map_page()`，DMA地址存入 `page_private`。销毁时 `:94–106` 对每页unmap并释放。`core-cdev.c:1702–1714` 将同页映射到用户空间。

上下文类型1 RECEIVE：`ohci.c:3004–3013` 选择 `handle_ir_packet_per_buffer`；`3481–3498` 排队选择 `queue_iso_packet_per_buffer`。`3083–3117` 启动时设置 ISOCH_HEADER，**没有**设置 BUFFER_FILL；BUFFER_FILL 属于多通道类型2分支。

PPB排队 `ohci.c:3344–3419`：

1. `packet_count=HEADER_LENGTH/context.header_size` (:3360)。每条entry只放一包时二者必须相等。
2. 第一个 INPUT_MORE 描述符请求 `max(header_size,8)` 字节 (:3381)，其 DMA 地址指向描述符程序页后的存储 (:3384)。程序页由 `context_add_buffer():1140–1154` 的 `dma_alloc_coherent()` 分配。
3. 其余描述符按页分割覆盖 `PAYLOAD_LENGTH/packet_count` 的 mmap容量，地址来自mapped页 (:3386–3402)，每段都对完整 `length` 执行 `dma_sync_single_range_for_device()` (:3404–3406)。
4. 完成 `handle_ir_packet_per_buffer():2809–2838` 检查descriptor状态后，对每个payload descriptor的完整 `req_count` 执行 `dma_sync_single_range_for_cpu()` (:2825–2832)，再复制事件头。这段没有“只同步首quadlet”的分支。
5. `copy_iso_headers():2782–2806` 将OHCI ISO header和timestamp转成事件中的两个BE quadlet；超过8字节的部分直接从coherent存储区复制payload原字节，不对像素额外swab。

目标机实际头文件 `evidence/board-headers/headers/linux/firewire-cdev.h:246–254` 同样规定：事件前4字节是ISO header，再4字节timestamp，header_size>8再附带payload quadlets；data_length是完整ISO payload长度。`:774–782` 规定mmap容量是额外payload空间，不足容量时丢弃超出部分，短包剩余槽不写。因此 header_size=8 时厂商0x40/序号头和全部像素都在mmap，不存在另一块需要额外寻址的隐藏像素区。

这证明公开基线布局正确；后续末节已用运行build-id匹配的模块复核PPB关键布局/同步/复制分支。静态分析仍不证明硬件每次确实依契约执行。

## ASYNC 大块正确不等于 ISO 已正确

异步接收 `ohci.c:1014–1054`：AR页由 `dma_alloc_pages(...DMA_FROM_DEVICE)` 分配，初始for-device同步，再以 `vmap(PAGE_KERNEL)` 给内核解析；descriptor位于独立的coherent misc buffer。`ar_sync_buffers_for_cpu():816–832` 对已完成整页和最后部分页执行for-CPU同步，然后 `handle_ar_packet():842起` 解析事务，经过core请求/响应路径复制到用户事件。

ISO PPB的区别是IR接收上下文、header/payload分离descriptor、`alloc_page+dma_map_page`、用户cacheable mmap直接读取。二者都对接收payload使用 streaming/noncoherent DMA API，不能简单描述为“异步全coherent，ISO才noncoherent”。

本轮校准证据 `evidence/fresh-calibration-native-iiq-comparison.json`：1,005,888字节，SHA256 `e3021a0dcb1573e9419f53934bc1b1d99fdcde4b99b512cc8d8f83dce263cff6`，与原生IIQ中完整blob逐字节相同。这强力支持同控制器的AR DMA/CPU解析/用户事件复制能够交付非零且准确的数据；它削弱“整条PCIe DMA或所有cache维护都坏”的泛化说法，但没有验证IR DMA或用户mmap的所有权交接。

## 无第二主机时的可判别检查

以下仅是基于源码的检查设计，本子任务未执行。

### 1. PPB coherent payload 前缀检查（优先）

保持相机命令、带宽、B值、通道、总包数和4096字节槽容量不变。只用显式诊断选项修改 `CREATE_ISO_CONTEXT.header_size` 和每条 `QUEUE_ISO.HEADER_LENGTH`，二者同时设16或248。事件解析stride也必须同时改变，不能沿用8字节硬编码。实际UAPI的HEADER_LENGTH只有8位（头文件:727–740），248是本诊断采用的合法4字节对齐值，不是声称最大值只能248。

设 `N=header_size-8`，`L=event.ISO_header.data_length`：

* event每包前8字节仍为ISO header+timestamp，后N字节为payload前缀。
* mmap槽头是原始payload的第N字节开始，正常4096字节包写入 `4096-N` 字节；槽尾N字节不计入本包，不应用于RAW。
* 重组必须是 `event_prefix[N] + mmap_slot[..L-N]`，再统一验证厂商头/序号/图像体。短于N的包只取 `min(L,N)` 个事件payload字节，不取mmap，也不引入事件尾部可能未写的存储；本次Rust实现已经采用此边界。
* A5填充必须发生在排队前；设备拥有buffer时不得写/触碰相同范围。保存原始event和STOP确认后的mapped快照，记录header_size、队列容量、槽号、包长度。

判别：coherent事件中的像素前缀非零、相同模式下mmap像素仍为零，将问题收窄到PPB分拆/streaming页/映射cache或用户槽解释；若事件和mmap均零，只证明 sampled pixels 在这两个交付路径上都为零，尚不能证明相机所有线缆字节都零。header248每包直接在事件观察236字节像素，比只看序号多得多，但仍不是整幅图独立采样。

### 2. 类型2 multichannel buffer-fill 对照（次优，需独立parser）

选择 `RECEIVE_MULTICHANNEL` 并只允许相机所在一个channel，不需要第二台主机。`ohci.c:3017–3025,3103–3105` 明确选择buffer-fill；`3425–3475` 是连续页descriptor，header/payload/trailer都在mmap；完成 `2844–2891` 对已完成范围sync并返回completed位置。

目标UAPI头文件:284–300：每记录为LE ISO header、原字节payload、0–3 padding、LE timestamp trailer，总长度 `round_up(data_length,4)+8`；包可以跨chunk，只消费completed之前完整记录，保留未读跨chunk尾部。类型1 PPB parser不能复用为类型2。必须单独设置channel mask；不要同时占用冲突上下文。

若buffer-fill非零而PPB全零，优先检查PPB descriptor/header分离/槽解释或控制器PPB差异；若两者全零，二者共享streaming mmap/cache路径，不能藉此排除该共同层，也不能证明相机输出为零。

### 3. 仅改变host槽跨度的页边界对照

相机包长仍4096，host payload capacity可用4096、4100、8192（四字节对齐）分别采样，事件data_length应仍报告相机真实长度，按新槽跨度索引。4100会使PPB各包跨页位置变化，8192会留下额外未写尾部。比较重组后包/前缀/尾部A5能定位固定页边界或slot算法问题。该检查仍依赖同一IR+DMA+mmap路径，证据强度低于coherent前缀对照，且需要源码匹配/容量和资源限制检查。

### 4. 补齐构建身份，不靠猜测修DT

可只读保存实际 `firewire_ohci`/`firewire_core` 模块路径、文件哈希、vermagic、srcversion、原始构建日志/源revision，以及实际 `/usr/src` headers中generated config与DMA inline helpers；headers能核对ABI/inline代码，不能替代 `.c` 实现。再对照本报告已保存的公开源码。若能读取已有live OF tree，核对PCIe DMA相关属性未被overlay改变。此任务没有要求新内核。

## 单板做不到或不能当硬件DMA验收的项目

* OHCI本地node async自发自收不是物理环回：`ohci.c:1671–1685` 在destination==本node且generation匹配时直接调用 `handle_local_request()`，绕开硬件AT排队。它只能测试软件事件/事务逻辑。
* 未找到此控制器受支持的“本OHCI ISO TX经PHY回到本ISO RX”的已证实配置；不能把双端口同控制器当第二独立FireWire主机，也不能无证据推荐本机ISO环回。
* 单板header248/MC对照仍共享OHCI/PHY和部分PCIe路径；没有第二独立接收器或总线分析仪，就不能从这些结果独立记录H25的完整线缆payload。CCD/相机内部是否输出零与OHCI是否接收错误，某些全零结果仍无法彻底分离。
* STOP后重复读取同一mmap、换进程读取、内存屏障都不是独立DMA观测通道。`/dev/mem`、改DT宣称coherent、热改cache属性不是本只读任务的诊断步骤。
* 新日志 `kernel-before-capture.log:450–477` 的pool警告，经调用栈是 `dma_alloc_from_pool → dma_direct_alloc → dma_alloc_attrs → context_add_buffer → context_get_descriptors → ohci_queue_iso`。公开 `kernel/dma/pool.c:265–280` 表示没有合适atomic coherent pool；`ohci.c:1153` 对应descriptor/program/header存储分配。它值得关联排队ENOMEM/完整性，但不是“像素页cache坏”的直接证据，也不能把已完成11089包的全零body单独归因于它。


## 补证：实际运行模块与新header诊断审阅（2026-11-16）

### 二进制绑定

本轮 `evidence/module-identity-fresh-local/module-identity-fresh/` 新采集的原始ELF与运行sysfs note逐字比较，结果保存为 `evidence/linux-dma-review/actual-module-binding.json`：

| 模块 | 磁盘SHA256 | 与运行note相同的GNU build-id |
|---|---|---|
| firewire-ohci.ko | `c928400980a0eebe2f2cd369a15eeb28ad2311a5c28eebc606bdcf5f7b29be1a` | `97140a3fe27b7fcf8ce709114754755fff9f2a8a` |
| firewire-core.ko | `3851835459aa545e98d501ba2603d05a42273fd9804f480914ecec4cd07af760` | `1e0069e6d7acb0bf1e5bf4d8a91d8d2b3bd70aad` |

两者是AArch64 ET_REL模块；以下 `.text+offset` 是模块section-relative地址，**不是运行时虚拟地址**。完整原始LLVM14.0.3反汇编（含relocation）保存于 `ohci-disassembly.txt`、`core-disassembly.txt`，符号表另存同目录。静态GNU build-id绑定不等于读取了全部运行text或排除了livepatch，但比“版本号相同”更精确。

REA新会话也打开了该OHCI ELF，按明确地址完成两份function dossier：

* `module-rea-verified/handle-ir-ppb-exact.json`，Evidence `ev_4c04ad8e9f41e0b74a70ecec164205397d7b40c84faf9b63d5dcd155b9c63213`，Ghidra地址 `0x101588`（`.text+0x11c8`，跳过函数入口两条NOP），旁存pseudocode `.c`。
* `module-rea-verified/queue-iso-exact.json`，Evidence `ev_507ccd2c5326c758cdc5187be5bf680b5066bcea3f5f486baef423a73573719d`，Ghidra地址 `0x102b88`（`.text+0x27c8`）。导入的 `.text` 基址是 `0x1003c0`。

首次sandbox会话因本地Unix socket bind `Operation not permitted`失败，错误保存在 `module-rea/`。允许本地只读分析的后续会话正常工作；名称查询因DWARF/符号入口重名而返回ambiguity，随后使用明确函数入口成功。最终 `module-rea-verified/close-final.json` 记录正常关闭，原始模块未修改。REA的DWARF局部类型恢复存在误标，下面涉及结构字段的判断以原始指令和调用重定位为准。

### 实际模块中确认的关键分支

| 实际ELF位置 | 直接观察 | 对新诊断的约束 |
|---|---|---|
| OHCI `context_add_buffer .text+0x8c–0xa4` | request4096字节，`dma_alloc_attrs`，attrs=0；其缓冲DMA地址作为descriptor程序存储。 | 符合基线coherent descriptor/header分配，非普通payload页。 |
| OHCI `ohci_queue_iso` 的 `.text+0x28f4–0x2920` | context+24读header_size，取max(size,8)，读取队列HEADER_LENGTH，除以header_size求packet_count，低16位payload再除packet_count。 | 16/248必须同时写context与queue；mmap容量不是预减去prefix。 |
| OHCI `.text+0x299c–0x29d4` | 首descriptor req_count设为上述header_size，data_address设为coherent descriptor程序DMA地址+z*16。 | 超过8的部分确实由第一个coherent header descriptor接收。 |
| OHCI `.text+0x29fc–0x2a30` | 后续descriptor req_count为分段length，地址为mapped page_private+offset，调用 `dma_sync_single_for_device(dev,address,length,2)`。 | direction2为DMA_FROM_DEVICE，传完整分段长度。range-helper编译内联后的实际调用名是single，不是缺失同步。 |
| OHCI `handle_ir_packet_per_buffer .text+0x1214–0x1238` | 逐payload descriptor取data_address、req_count，调用 `dma_sync_single_for_cpu(...,2)`，到BRANCH_ALWAYS终止。 | 实际模块也不是只同步包头四字节。 |
| OHCI `.text+0x1264–0x1288` | 对ISO header与timestamp各执行REV并写入事件header前8字节。 | 前两quadlet按BE解析。 |
| OHCI `.text+0x128c–0x12a4` | 判断header_size>8，len=header_size-8，src=last_descriptor+24，dst=event_header+8，relocation=`memcpy`。 | 额外payload在event+8，原字节序，不逐quadlet swab。 |
| OHCI `.text+0x1244–0x1250,0x12d8–0x1300` | accumulated_header_length+header_size>4096时，检查drop flag，否则先callback+清累计值；再处理本包。 | 大header会增加事件次数；不能假设每次event都有配置的interrupt_every个包。 |
| core `iso_callback .text+0x36dc–0x3700` | header memcpy目标=e+68，interrupt起点=e+48，故header在用户event offset20；queue_event长度=24+header_length。 | 结构自然尾padding的4字节不属于header，不得把offset24误当payload起点。 |
| core `ioctl_queue_iso .text+0x1c40–0x1c60,0x1d10–0x1d1c` | 顶8位提取HEADER_LENGTH，低16位payload；成功后mmap位置只增加payload capacity。 | 改header16/248不改变4096槽stride。 |

以上针对PPB链的反汇编与公开基线语义相符，足以为coherent前缀诊断提供实际运行构建的静态依据。未据此声称整个厂商内核等同公开源码，或实际每次硬件DMA已经验收。

### 新Rust变体审阅结果

本次仅审阅本轮当前 `backend/src/{abi,event,transport}.rs` 和main接线，没有修改源码。未发现阻断header16/248诊断的缺陷：

* `abi.rs:160–179` 检查8位HEADER_LENGTH及4字节对齐；编码保留低16位payload容量。
* `transport.rs:609–637,651–659` 同时配置context与每条queue header_size，默认open仍为8，显式模式仅8/16/248。
* `event.rs:59–67,181–195` 从实际event offset20按动态header_size拆分；extra从每记录+8开始，不进行端序变换。末4字节struct padding不进入记录。
* `transport.rs:842–874` 按每事件实际header数量消费pending槽，不依赖固定IRQ包数；读event缓冲1MiB（:1245），超过本驱动4096字节累计头页和结构开销。CLIENT_VERSION=5（`abi.rs:5`），符合基线auto-flush overflow门槛5（core-cdev.c:45、:1018）；实际OHCI中也确认了该flush分支。
* `transport.rs:1017–1025` 令event_length=min(data_length,extra.len)，body_length=data_length-event_length，只拼接有效event前缀和mmap头部，不把槽尾A5当像素。短包只使用其真实长度，容量不足则truncated。
* `main.rs:355–381` 保留原始event，向RAW writer送重组payload；统计coherent像素时排除H25四字节厂商头。此审阅未扩大为相机命令/RAW writer完整验收。

针对该变体重跑8项测试通过（5项header过滤测试，另外3项明确完整名边界测试）：动态事件stride与BE前缀、8/16/248重组、payload容量/槽stride、短包的stale event尾排除、合并容量截断。记录 `evidence/linux-dma-review/header-tests.log`。日志包含一次缺少模块全名的 `--exact` 过滤导致0项匹配，之后已用完整测试名实际运行通过；未把0项匹配计入8项。
