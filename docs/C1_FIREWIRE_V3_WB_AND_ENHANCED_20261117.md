# Capture One FireWire v3: 硬件白平衡、能力位与 Enhanced 协议

日期：2026-11-17。范围：Capture One **9.0.1** 的 `P1CaptureCoreNet32.dll`，SHA256 `40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99`。不代表当前所有 Capture One 版本。

本轮重新启动独立 REA/Ghidra 12.1.4 会话，重新分析 **44 个函数**；完整 JSON、汇编、伪代码、原始证据限制及 Evidence ID 保存于 `evidence/software-models-20261117/rea-v3/`，索引 `index.json`。会话已经关闭，未修改原始 DLL。本轮无串口、无后背通信、无驱动变更。

## 1. 已完成的 v3 实现

后端目录 `raw-restart-20261115/backend/`。候选独立保存，未覆盖 v2：

- `artifacts/software-models-20261117-v3/phaseone-raw`（相对于 raw-restart-20261115）
- ARM64 musl，1,041,656 bytes。
- SHA256 `d1aa6020d68400265fb13d77aac16e78651c1a579de50c06f5b686633fa14ec2`。
- 82 项 Rust 测试通过（80 lib + 2 link），host 与 ARM64 构建通过。日志 `evidence/software-models-20261117/tests-v3.log`。
- 新分支只通过 Mock 验证；并未声称新型号已实拍。

`catalog.rs` 从已校验的原厂 48-byte 型号记录中读取 +32/+36/+40 的三个 little-endian f32，作为 `factory_white_balance` 输出。别名继承父型号 RGB，与 `10237fc0` 一致。不是从型号名称猜测，更不是通用场景自动白平衡。

`connection.rs::write_legacy_white_balance` 实现 Legacy 硬件 WB 写入。`policy.rs` 用 **live CS48 bit4 且非 Enhanced** 决定该功能；去掉这一路“未实现”的 blocker。Enhanced 不因此开放。

`main.rs` / `camera.rs` 对新增硬件 WB 分支执行：窗口/seed → 当前或指定 mode → ISO/gain → host capacity → hardware WB → 可选机内校准。普通 LP/H25 原有默认顺序保持不变。

### 原厂来源与事务

| 函数 | 本轮直接观察 |
|---|---|
| `10255300` | WB 初始化。虚函数 +0x88 支持后，若 CS48 bit8+bit5 同时存在则跳过；否则读取型号行三浮点，若缓存键 0x67 存在则取缓存 RGB |
| `102554a6` | 将初始化 RGB 交给虚函数 +0x80 |
| `10254e50` | 本 agent 的 WB API 支持返回值；不能解释为硬件 CSR 支持位 |
| `10254e60` | 无硬件支持时更新主机 RGB 缓存；硬件分支调用 `102311c0` |
| `102311c0` | Legacy 写 `IS+0x298`、`IS+0x29c`、`IS+0x2a0`，描述符 `f8390298/029c/02a0`，值是 RGB 的 IEEE754 bits |
| `10233050` | Enhanced WB 模式读取；其硬件 setter 只接受模式 5/6/7 |
| `10222d40` | 描述符解析/写入路径；上述浮点作为 32-bit bit pattern 传递 |
| `10237fc0` | 型号查表与别名父行继承 |

原厂每个分量独立判断 `!NaN && value > FLT_EPSILON`，不满足则不写该通道。没有从这些寄存器看到 Q13/Q16 转换、绿色归一化或通道交换。实现额外在所有写入之前拒绝 Infinity，这是明确的本地输入校验，不声称原厂同样拒绝。

新后端没有 Capture One 会话缓存键 0x67，因此使用型号行默认值，并在 journal 注明来源。没有假装读取到“相机当前场景白平衡”，也未将这些系数自动应用于存储 RAW。

例如 LightPhase 默认行 [1.25,1,1.6]、H25 [1.97,1,2.54]；**这两台现场设备 CS48 分别是 0/1，均没有 bit4，所以不会写硬件 WB**。主机白平衡 API 存在和机内 WB 寄存器存在是不同事实。

## 2. 能力位使用审计

`1022e850` 直接读 group0x3a +0x44，缓存至对象 +0x10；`1022e8f0` 直接读 +0x48，缓存至 +0x14。本轮重新取得这两个函数的原码，因此不能把两个能力字混用。

| 来源 | 使用 | 当前代码边界 |
|---|---|---|
| CS44 bit8 | scrambling seed | IS+0x200=0 |
| CS44 bit14 | direct ISO | live CS78 bitmap；IS+0x14c；曝光后读 base/gain/ISO |
| CS44 bit16 | host image capacity | IS+0x150=1，仅一张 |
| CS44 bit17 | hardware gain | IS+0x12c 的 0/1；与软件 gain 分开 |
| CS44 bit23 | streaming/private packet header | Legacy 私有包头与 0x81 路由；Enhanced 也要求此位但有独立开始命令 |
| CS44 bit25 | retransmission 广告 | 明示 `advertised=true, implemented=false`，不假装恢复丢包 |
| CS44 bit26/31、CS48 bit0/1 | CameraMode 四个位 | 与 power mask 0x6、latency bit0x8 分开 |
| CS48 bit2 | storage handshake | CS+0x80 状态，0/1/0x80/0x81；CF 模式拒绝 host acquisition |
| CS48 bit3 | HostPresent | Legacy=1 / Enhanced=2；不能共用常量 |
| **CS48 bit4** | **Legacy hardware WB** | 与 CS44 bit4、主机 WB API 完全区分；新增 Mock 覆盖 |
| CS48 bit8 | Enhanced agent | 仍不允许代用 Legacy 接收流程 |
| CS48 bit8 AND bit5 | Enhanced hardware WB | group4+0x104/108/10c，需先检查 WB mode；初始化函数特意跳过 |
| CS48 bit12 | sensor selector | IS+0x2b4=0 在几何/baseISO/bitmap getter 前执行 |
| CS48 bit17 AND bit8 | Enhanced 特定格式配置支持 | `10231f80`；只用于解释原厂，未当作旧传感器支持位 |

上表已有的其它位依据 v1/v2 证据；本轮“新 REA”不冒领未重开的全部 getter。完整引用分别在 `C1_FIREWIRE_SOFTWARE_MATRIX_20261117.md` 与 `rea-followup/index.json`。

原厂 CS38 四个字节的非零位置用于 bytes-per-sample，不是 WB/解码支持位。ROM 的型号 ID、INF 支持表、模型 ISO 表、机内动态能力、CFA/crop/色彩 profile 五者独立。当前 backend 不读取 renderer 的 `source_calibration` / ICC / grayness AWB 开关来决定 CSR 能力。

## 3. Enhanced 原厂协议骨架：明确区别与待补项

以下描述的是新分析的原码，**尚未发往设备**。group4 地址须从 ROM/原厂 CSR resolver 建立，不能将其写成固定物理地址。

### HostConnect / Start

1. `10244280`：检查 CS48 bit8 和 CS44 bit23；若有 storage capability，先拒绝 CF 状态1。
2. 若 HostPresent 支持，`102304f0(2)` 写 `TS+0x24=2`，而 Legacy 是1。等待 storage 0或0x80，每100ms，最多5s。
3. `10231f80` 为 false 时，从缓存键0x65或对象默认值设置 `group4+0x24`；随后 `10231c60` 写 `group4+0x00` 的对象配置值。该两个值仍需要完整构造/调用方数据流追踪，不硬填0/1。
4. 读取 width/height、几何与 bytes-per-sample；内部接收容量按 `width*(height+8)*bytes_per_sample`。之后 mode/WB/校准初始化，状态进入3。
5. `10244db0` StartCapture 检查已经连接，启动独立 transfer worker `10246f70` 和 process worker `102472a0`，随后 EnableShutter(true)、EnableTransfer(true)，状态4→5。
6. `102459d0` EnableShutter：普通分支 `group4+0x30=1/0`；另一受 +0xb8 虚函数能力判定的分支修改缓存 control 的 bit1，再由 `10232350` 写 `group4+0x50`。后者还有 bit0 从0→1时额外准备调用，不能直接用常量覆盖。
7. `10245c70` EnableTransfer 是主机线程事件开关，**本身没有直接发送 TS enable CSR**。

### 逐图传输

`10247700` 的实际调用链：

```
10247ad0 setup/begin
→10247c80 wait first
→10247d80 wait last
→10248020 wait transfer done
→Sleep(10)→10248530 stop EOS→Sleep(10)
→102481a0 retransmit/check
→102482e0 image info block
→102486a0→enqueue process worker
```

具体原厂事务：

| 阶段 | 事务/时序 |
|---|---|
| SetupTransfer `10247ad0` | 先 `102660e0` 建立主机 streaming buffer，写 `group4+0x14=0x44c`，读取状态 |
| BeginTransfer `102664e0(true)` | **写 `group4+0x04=0x10`**；false Legacy 分支才可能走 `0x81`。这不是可替换的同一命令 |
| 首帧 | 100ms 等待切片，可取消；约每秒读 transfer status |
| 等待末帧 | 3s 后开始状态辅助判断，后续每秒；10s 上界；camera done 可提前终止等 EOS |
| TransferStatus `10232090` | 读 `group4+0x08`；low8 必须0/0x10/0x20/0x30；bits8..15 必须0或0x10（IIB ready）；bits16..23 pending |
| 等待 done `10248020` | status low8=0x30，10ms poll，最多10s；随后读 `group4+0x18` last-frame number并检查范围 |
| Stop EOS `10248530` | 条件成立写 `group4+0x20=1`，前后各10ms |
| 重传 `102481a0` | 对非另一图像模式走 `10266c60`；超时按末帧数×10ms；重传线编码与全部恢复路径尚未实现 |
| ImageInfoBlock `102482e0` | 等待 done + IIB-ready，10ms poll /10s上界；读 `group4+0x10` 长度，再用DLA命令 **0x2820** 下载块 |
| 通知监测 `102321f0` | 读取 group4+0x0c；通知语义/清除与共享线程同步必须独立实现 |

本轮明确了 Enhanced 的命令和流程，而不是仅写“未实现”。剩余闭合项：group4 resolver/ROM fallback 的全部条件、对象 +0xd4/+0xd8 初值及缓存覆盖、+0xb8分支能力、streaming frame layout与压缩/metadata区分、retransmit 与 cancellation/error teardown 的完整事务、ImageInfoBlock解析与每图校准/ISO/WB绑定、各型号硬件验证。`10248e90` 原厂连接校准函数也已完整导出，但其中全部参数表尚未转成实现。

在这些步骤完成前，不把 Enhanced 当作 LP/H25 的别名；识别支持与可安全完整采集的状态继续分别公开。

## 4. 独立 renderer 桥接模块

`tools/restart_render_bridge.py` 只读新后端证据，另建 renderer 输入目录。不接硬件、不修改 RAW、不改变现有 GUI 的 CLI 协议。

```
python3 tools/restart_render_bridge.py \
  --capture CAPTURE_DIR --out NEW_RENDER_DIR --profiles profiles
```

默认读取 `CAPTURE_DIR/connection-calibration/`；独立校准目录可显式指定 `--calibration`。

- 核对 complete frame、错误状态、geometry、native u16be长度与SHA；分块另存u16le，不缩放样本。
- 校准必须完整、长度/SHA一致、同一GUID/model；从真实tag0x407取得serial。不会自动选旧缓存。
- H25 采用已存在 H25 profile 的CFA/crop/参考matrix及其限制；LightPhase仅开放已有matrix证据的 BB010542。
- 校准tag0x400缺陷直接生成renderer profile，fullblob另存供body WB/校准读取；保留未知defect类型。
- v2 ISO/software_gain直接映射；较早固定ISO50记录只有在journal唯一 image_prepared/armed=50 且gain0写入ACK成立时才恢复50/1。
- 不填未知曝光时长、物理快门时间戳、相机当前as-shot WB或测量方向；没有生成或宣称C1等同EXIF。
- `calibration_available=true` 表示下载/结构/身份通过；显式保留 `device checksum algorithm not verified`，不声称原厂checksum已验证。

8项独立工具测试通过。真实 RK3399 H25 CC001454 资料转换后，全图 **22,687,392 个样本逐一字节对核验数值相同**，原RAW SHA未变；解析 **4918** 条当前blob缺陷。证据 `evidence/software-models-20261117/bridge-real-h25-verification.json`，可渲染输入 `bridge-h25-ppb/meta.json`。这是桥接验证，不等于 GPU 输出或色彩与 C1 已相同；板端 GPU/WB 图像验证由主线程继续。
