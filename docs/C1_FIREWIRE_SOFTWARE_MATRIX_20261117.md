# Capture One 火线型号与后端模块化：2026-11-17

本轮范围是用户提供的 **Capture One 9.0.1** Windows 原始安装产物；没有把该历史版本表格冒充现版 Capture One 的所有相机清单。原始 `P1CaptureCoreNet32.dll` SHA256 为 `40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99`。

> v3 后续已补齐 Legacy 硬件 WB 初始化，并新增44个原函数的新REA证据及Enhanced具体协议骨架；详见 [v3补充](C1_FIREWIRE_V3_WB_AND_ENHANCED_20261117.md)。下文v2测试/构建记录按版本保留，不覆盖其artifact。

## 本轮直接核验

- 重新读取原 DLL 的 PE 节映射、主表/别名表，49 个物理主型号＋11 个别名共 60 项，与旧提取逐项一致。No model/Unknown model 已排除。
- 重新解析原 p1c1394.inf：56 个硬件 ID，排除 Factory Reset 后 55 个相机 ID，全部在目录中。另 5 项只有原 DLL 身份记录，不能视为已注册火线采集设备。
- 重新按原 DLL 文件字节验证动态 ISO 表 VA 0x103c8d98 的全部 54×8 字节。bit31 是选择另一组映射，不能直接当一个 ISO 档位。
- 重新阅读完整留存 REA 伪代码：1024e700 逐帧准备顺序、10254b00 ISO 本地/直接分流、10230dd0 直接 ISO、1022ffd0 动态 ISO、10251660 元数据倍率，以及10231bc0 agent门控。首版仅复用留存证据；随后新增私有REA/Ghidra会话，对16个原函数重新分析，补齐storage、selector与direct ISO元数据，完整Evidence在 `rea-followup/`，会话已关闭。未执行原 DLL或相机，静态证据不冒充动态观测。

## 新后端实际实现

`raw-restart-20261115/backend/src/catalog.rs` 只负责版本化型号/ISO表，`policy.rs` 只做能力和设置策略，`connection.rs` 实现可独立测试的原厂寄存器流程，`camera.rs` 执行原CSR写入，`main.rs` 管理单帧生命周期。原 transport/ROM/帧装配/校准模块继续独立。配置表已放在 backend/profiles，构建不再依赖工作区外部原 DLL。

新增：`phaseone-raw models` 输出可机读目录及范围；`inspect-rom ROM_FILE` 离线校验CRC并识别所有目录型号；`capture --iso N` 默认50。probe/result中的camera含型号、原厂ISO表、实际能力与明确未实现流程。型号名称不能覆盖实时能力。

H25 ISO50/100/200/400对应IS12c的gain0/1/1/1及software_gain1/1/2/4；软件倍率写入result与armed元数据，不修改原始像素。LightPhase仅50/100。动态直接ISO使用实读CS78位图和IS14c低16；v2在收帧后按原厂顺序读取实际base ISO、gain、selected ISO，写入exposure_iso并计算最终software_gain。拍前iso_plan的软件倍率仍为null（尚未实读），不能将拍前计划当作已观测元数据。

默认ISO50保留现有LP/H25硬件序列：连接准备→可选机内校准→direct ISO（如支持）→当前mode（如支持）→每帧gain0→原主机RX→TS配置→TS08=1→有bit23才0x81/ACK→完整RAW→原结束顺序。没有新增LP/H25额外能力轮询，没有自动连拍，没有改变现用内核或已验证ELF。

| 实读条件 | 路线 | 本轮状态 |
|---|---|---|
| CS48 bit8=0 | Legacy | 现有单帧采集保留；不是仅LP/H25名称白名单 |
| CS48 bit8=1 | Enhanced | 可识别/报告；线程/组4协议未完整移植，不冒用Legacy |
| CS44 bit23=0 | 无私有包头、不发81、无TS18完成查询 | LP现有路线 |
| CS44 bit23=1 | 4B私有头、81/ACK、TS18完成 | H25现有路线 |
| CS44 bit25=1 | 可重传 | 能力单独标记；缺包重传未实现，缺包仍失败 |
| CS48 bit12=1 | sensor selector后读几何/base ISO | probe保持只读；capture设置selector0读几何/base/ISO，退出恢复selector0，已移植/未跨型号实拍 |
| CS48 bit2=1 | CS80 storage连接转换 | 原厂100ms轮询/5秒边界、CF模式拒绝、连接/断连握手已移植 |
| CS48 bit4=1、bit8=0 | 硬件RGB WB初始化 | v3已接入原型号行float默认值与三CSR写入；与显影软件AWB不同，未跨型号实拍 |
| Leaf共享SBP2 ID | vendor-CDB，不是E058 CSR | 独立provider尚未移植，不能把unit version当P1型号 |

## 完整目录

ISO列是原厂静态表（别名继承父记录）；支持direct ISO的实机应以CS78为准。空表不等价于“ISO为0”。INF列只表示原驱动声明，不等于本项目已验证采集。所有型号的真实agent/功能仍需读取能力字。

| ROM型号ID | 原厂名称 | 静态ISO | INF声明 | 别名父型号 |
|---|---|---|---|---|
| `0x00004c` | FX | 未列出 | 是 | — |
| `0x000042` | LightPhase | 50/100 | 是 | — |
| `0x000048` | H 5 | 50/100 | 是 | — |
| `0x00004a` | H 10-6M | 50/100 | 是 | — |
| `0x000046` | H 10-11M | 50/100/200/400 | 是 | — |
| `0x000047` | H 101 | 50/100/200/400 | 是 | — |
| `0x000044` | H 20 | 50/100 | 是 | — |
| `0x000050` | H 25 | 50/100/200/400 | 是 | — |
| `0x000051` | P20 | 50/100/200/400/800 | 是 | — |
| `0x000052` | P25 | 50/100/200/400/800 | 是 | — |
| `0x000060` | P20+ | 50/100/200/400/800 | 是 | — |
| `0x000061` | P25+ | 50/100/200/400/800 | 是 | — |
| `0x000055` | P21 | 100/200/400/800 | 是 | — |
| `0x000062` | P21+ | 100/200/400/800 | 是 | — |
| `0x000053` | P30 | 100/200/400/800 | 是 | — |
| `0x000063` | P30+ | 100/200/400/800/1600 | 是 | — |
| `0x000054` | P45 | 50/100/200/400 | 是 | — |
| `0x000064` | P45+ | 50/100/200/400/800 | 是 | — |
| `0x000067` | P45+ BW | 50/100/200/400/800 | 是 | — |
| `0x000068` | ACHROMATIC+ | 50/100/200/400/800 | 是 | — |
| `0x000065` | P40+ | 50/100/200/400/800 | 是 | — |
| `0x000066` | P65+ | 50/100/200/400/800 | 是 | — |
| `0x000070` | IQ140 | 50/100/200/400/800 | 是 | — |
| `0x000071` | IQ160 | 50/100/200/400/800 | 是 | — |
| `0x000072` | IQ180 | 35/50/100/200/400/800 | 是 | — |
| `0x000073` | IQ240 | 50/100/200/400/800/1600 | 是 | — |
| `0x000074` | IQ260 | 50/100/200/400/800/1600 | 是 | — |
| `0x000075` | IQ280 | 50/100/200/400/800/1600 | 是 | — |
| `0x000076` | IQ160 Achromatic | 200/400/800/1600/3200 | 是 | — |
| `0x000077` | IQ260 Achromatic | 200/400/800/1600/3200 | 是 | — |
| `0x000080` | IQ250 | 50/100/200/400/800 | 是 | — |
| `0x000081` | IQ150 | 50/100/200/400/800 | 是 | — |
| `0x000082` | IQ3 80MP | 50/100/200/400/800/1600 | 是 | — |
| `0x000083` | IQ3 60MP | 50/100/200/400/800/1600 | 是 | — |
| `0x000084` | IQ3 50MP | 50/100/200/400/800 | 是 | — |
| `0x000085` | IQ3 60MP Achromatic | 200/400/800/1600/3200 | 是 | — |
| `0x000086` | IQ3 100MP | 50/100/200/400/800 | 是 | — |
| `0x001070` | iXA140 | 50/100/200/400/800 | 是 | — |
| `0x001071` | iXA160 | 50/100/200/400/800 | 是 | — |
| `0x001072` | iXA180 | 35/50/100/200/400/800 | 是 | — |
| `0x001076` | iXA160 Achromatic | 200/400/800/1600/3200 | 是 | — |
| `0x001077` | iXA260 Achromatic | 200/400/800/1600/3200 | 是 | — |
| `0x001080` | iXA150 | 50/100/200/400/800 | 是 | — |
| `0x002071` | iXU160 | 35/50/100/200/400/800 | 是 | — |
| `0x002072` | iXU180 | 35/50/100/200/400/800 | 是 | — |
| `0x002076` | iXU160 Achromatic | 200/400/800/1600/3200 | 是 | — |
| `0x002080` | iXU150 | 50/100/200/400/800 | 是 | — |
| `0x002086` | iXU1000 | 50/100/200/400/800 | 是 | — |
| `0x00006a` | UWone | 未列出 | 否 | — |
| `0x100060` | M16 | 50/100/200/400/800 | 否 | 0x000060 |
| `0x100062` | M18 | 100/200/400/800 | 是 | 0x000062 |
| `0x100061` | M22 | 50/100/200/400/800 | 是 | 0x000061 |
| `0x100063` | M31 | 100/200/400/800/1600 | 是 | 0x000063 |
| `0x100064` | M39 | 50/100/200/400/800 | 否 | 0x000064 |
| `0x100065` | M40 | 50/100/200/400/800 | 否 | 0x000065 |
| `0x100066` | M60 | 50/100/200/400/800 | 否 | 0x000066 |
| `0x200070` | Credo 40 | 50/100/200/400/800 | 是 | 0x000070 |
| `0x200071` | Credo 60 | 50/100/200/400/800 | 是 | 0x000071 |
| `0x200072` | Credo 80 | 35/50/100/200/400/800 | 是 | 0x000072 |
| `0x200080` | Credo 50 | 50/100/200/400/800 | 是 | 0x000080 |

## 验证及未完成项

- v2共79项离线测试通过（77库测试、2链路测试）；新增测试覆盖型号别名/命名空间、INF完整性、动态ISO表组别、LP/H25 ISO、缺少能力/未知型号拒绝。
- 实际执行新CLI，对60个型号逐一构造CRC有效ROM并验证名称/身份；全部通过，不将这项测试称为60台后背实拍。
- ARM64 musl候选构建与SHA在 `raw-restart-20261115/artifacts/software-models-20261117-v2/manifest.json`，包含源代码及嵌入profiles哈希；没有在本分工中操作主板/串口或替换运行程序。
- 新型号实拍、Enhanced完整实现、重传及当前版Capture One新增型号仍待继续；Legacy hardware-WB已在后续v3完成静态/Mock实现。已实现的selector/storage/directISO元数据只有静态协议与模拟测试验收，尚未对应实机验收。全部型号采集兼容目标没有完成，不能用已识别60型号替代该目标。

原始字节复核、目录及CLI校验结果：`evidence/software-models-20261117/`。留存REA Evidence ID及SHA：`retained-rea-references.json`；二进制固定身份上文给出。


## v2 原厂流程闭合与实现细节

- `1024c380`：storage能力存在时先读取CS80；值1立即拒绝CompactFlash占用，未写HostPresent。允许的模式仅0/1/0x80/0x81。HostPresent能力存在时写TS24低8为1；此后每100ms读取CS80，等到0或0x80，5秒后失败。没有CS80写入，不猜测切换命令。
- `1024c870`及拆出的`1024c987/1024c9ea`尾块：退出先清主机容量，再selector0；写HostPresent0，等待200ms；存在storage时每100ms等待不再0x80，限5秒。错误仍保留并尝试其它已启动资源的收尾，generation保护继续生效。
- `10230cc0`：selector仅写IS2b4全32位。本轮正常几何选择0，分别在width、height、base ISO和direct ISO位图读取前设置。没有证明selector getter，所以不构造虚假读回或恢复未知值。
- `10251660/10254cc0/10230e70/10231100`：direct ISO拍后元数据读取CS30低16→按gain能力读取IS12c低16(仅0/1合法)→IS14c低16。软件倍率为`max(1, (selected/base)/(gain==1 ? 2 : 1))`；base0时原厂回退1。软件保留选定ISO和实读ISO两者，二者不同不篡改证据。

新增流程仅在对应能力位存在时执行。LP/H25已知能力不含selector/storage/direct ISO，新分支没有给它们增加CSR访问。对selector/storage设备，先在capture初始化连接上下文再建立几何/ISO与接收容量，probe不执行任何写操作。与原厂完整HostConnect相比，本项目省略Windows锁/缓存/本地标签构造，并保留自身低内存单帧限制；不是所有调用逐条相同的整程序复刻。

原生分析证据（全部绑定本文固定DLL SHA）：

| 原厂函数 | 本次Evidence ID |
|---|---|
| 0x10251660 / exposure-metadata.json | `ev_f2b63328b8a443d3db9dc0fa356db46df8019340fd3a6029a46ac4903f4a91cc` |
| 0x1022f8c0 / sensor-height.json | `ev_94aba9ab815c29b20f04b16c95fa119b5537b066c203582136186f90514d62cc` |
| 0x10230310 / base-iso.json | `ev_70bc2b66bba706c1da1e8caeb31f18ab164cdd2fcfcebc6a5d6fd2865a73ef5b` |
| 0x1022ffd0 / iso-bitmap.json | `ev_55ae6fd5ce3947b56527785a58bcb030f0ac15dee04a9f75bd946247cd81a20a` |
| 0x10230e70 / direct-iso-getter.json | `ev_48bdda35f86bd84121d071666241e8af2e0cd27af0d5660b63dde49cf034042e` |
| 0x10231100 / hardware-gain-getter.json | `ev_d75307d13ddee82a36559265933aadd99c0bed65dc9abe14b5ed4312e43b1aaa` |
| 0x1024c380 / host-connect.json | `ev_ce6d93181fd5418b366be9fc138403614152e04fdbad7303f96aa4382e51d170` |
| 0x10230d60 / selector-support.json | `ev_069b8d6beaa4f96bf17f7ddd2aa123ff906fa5bf722d58cda0e24fa4b08ee8af` |
| 0x10254cc0 / selected-iso-getter.json | `ev_9f3e14d04304c89848fea6e72be92bcbd129bbfdea9a980c9024d2c8fba5f9ac` |
| 0x1024cb5a / disconnect-storage-tail.json | `ev_50f3eb2eb9ce79fee76aef80be87a837be27258036a6a480e58a531655ff840c` |
| 0x1024c870 / host-disconnect.json | `ev_b15203858b2198edfe4bfcfdb6b6e41b38b327814ebd012f68a78ab945cd1fd1` |
| 0x1022f7d0 / sensor-width.json | `ev_2fd474683e0160f2ceb251a0293c0ab2562163355e038c379029c38133c1e821` |
| 0x10230cc0 / sensor-selector.json | `ev_3d03574aa3076e1be6a9068b208e6176b04fcf1325dd89e5d837d7d9658e4ecc` |
| 0x1024c987 / disconnect-capacity-tail.json | `ev_959b60a7601641f94cc83cdf5a3e17ac776f695d19ae6fb379c19ec33bb02db4` |
| 0x1022f550 / storage-mode.json | `ev_d94c83ed19b21463f983d1609da000f22a001fca5a29d5ceba17e8c87040f6f8` |
| 0x1024c9ea / disconnect-sensor-tail.json | `ev_c79a5c7151ee90b78c0524335eabd0c46965cf1b12a0c19fd49a9a792b30d992` |
