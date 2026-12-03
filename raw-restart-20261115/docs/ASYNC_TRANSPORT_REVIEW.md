# 新 ASYNC transport 独立审阅

2026-11-15。范围：本轮新`src/async_region.rs`、`transport::write_block/async_transaction`及`abi/event`新增分支。未读取旧实现，未修改源码，未访问板端。审阅副本和SHA256在`evidence/calibration-open/async-review/manifest.json`。参照本轮板端UAPI及公开stable Linux v6.1.141实现；不声称该源码与板端vendor build byte相同。

## [P2] 拒绝read/lock时固定零长SEND_RESPONSE不满足内核契约

定位（本次审阅副本）：`async_region.rs:341`拒绝read/lock但设置错误rcode；`:371`的`prepare_response`对所有tcode固定`length=0,data=0`；实际调用在`:239`。

触发：当前generation的合法read-quadlet、read-block或lock请求到达注册范围。classify决定返回TYPE_ERROR（6），prepare_response构造零长response，随后SEND_RESPONSE会失败，而不会发出预期错误响应。

直接证据：

- Linux6.1.141 `core-cdev.c:809`的`ioctl_send_response`先通过`release_client_resource`消费request handle，然后**无条件**比较`a->length`与`fw_get_response_length(request)`；并不因为rcode非0跳过长度检查。不匹配时返回EINVAL并free request。此后close不能补发这一个已经移除的pending request。
- 同版本`core-transaction.c:637`返回：write请求0；read-quadlet4；read-block为请求数据长度；lock为operand数据长度或其一半。例如4B读请求的零长TYPE_ERROR必然在cdev检查处失败。
- `core-transaction.c:803`的`fw_send_response`本来会对非COMPLETE rcode输出零长wire body；但当前路径到不了这里。不能将“wire错误包body为0”误当成“cdev SEND_RESPONSE.length可以为0”。

影响：正常camera write请求的零长响应是正确的，**没有据此判定2803纯写回正常路径被阻断**；但公开服务承诺的“unsupported request会错误应答后关闭”不成立。如果camera实际发read/lock，它会等不到这个错误response，日志只看到ioctl失败。

建议：为显式错误应答仍提供内核要求的长度及可读backing bytes（wire上仍由内核生成零body错误response）；或者对不支持的read/lock不尝试错误长度SEND_RESPONSE，保留pending request并通过close让内核的`release_request`发CONFLICT_ERROR。不要在EINVAL后重试原handle，它已被消费。测试应覆盖read-quadlet、read-block、至少一种lock的**响应构造长度**；现有测试仅验证reject decision，未覆盖内核的第二阶段检查。

## 其余重点：未发现可报告的阻断缺陷

- REQUEST2 metadata的offset/size正确：offset16、source24、destination28、card32、generation36、handle40、length44、data48；没有sizeof padding误用。header fields为native endian，data原样保存；read请求无入站data也能解析。
- 绑定来自Device的GUID/card/node/local-node/generation；`binding`为private clone，修改public info不能拓宽接受范围。same-card stale generation不作显式SEND_RESPONSE；foreign card/source/destination/closure不会被当成正确camera返回。
- 地址检查使用checked_add并同时限制起点与终点在exact allocated region内。这里只返回每次write，不宣称下载覆盖完成；聚合层仍须按真实offset维护coverage，不能累加length代替。本轮新增calibration调用方已有独立coverage，不在此扩展审阅范围。
- 对accepted write，prepare_response先记录attempt，再只调用一次SEND_RESPONSE；失败会fault+deallocate+close，不能通过再次poll重发同handle。REQUEST2写payload不被换序或丢弃。
- ALLOCATE为精确区间`region_end=offset+length`、返回offset再次校验；allocate后尽早标记allocated，任何后续错误经Drop释放。DEALLOCATE即使失败也关闭独立fd并释放control lease，不重复ioctl。ASYNC fd没有ISO mmap，close会进入内核client release并回收剩余allocation/request。dup control lease保留flock到独立fd关闭后，修复版的锁生命周期设计仍成立。
- deadline使用绝对Instant、poll等待截到remaining lifetime；普通idle返回None；cancel、deadline、parse/I/O失败均关闭service，保留已有events/records。没有自动重新开region或重新发相机命令。
- write_block发送一个tcode1 block request，长度需quadlet对齐并受remote max_payload、4096、`512<<path_speed`限制；不拆包。caller提供的wire bytes原样传入SEND_REQUEST，未二次bswap。closure单调递增；ACK事件要求同closure、rcode0、data length0，检查前后generation；不因未知结果自动重试。

这些是源码审阅结论。尚未上板运行新接口；不能用单元测试证明camera ACK与回写的实际时序、带宽或下载内容。

## 独立验证

使用本轮workspace Rust toolchain执行：

- `cargo test --offline async_region::tests -- --nocapture`：9通过，0失败。
- `cargo test --offline request2 -- --nocapture`：1通过，0失败。
- `cargo test --offline block_write -- --nocapture`：1通过，0失败。

这些测试通过不覆盖上面的SEND_RESPONSE错误长度契约，故不关闭该P2。没有写新测试、没有修改被审阅源码。

## 证据

- 新下载[Linux core-transaction.c v6.1.141](https://github.com/gregkh/linux/blob/v6.1.141/drivers/firewire/core-transaction.c)，本地`evidence/calibration-open/async-review/core-transaction-v6.1.141.c`：637响应长度、803实际wire response构造。
- [Linux core-cdev.c v6.1.141](https://github.com/gregkh/linux/blob/v6.1.141/drivers/firewire/core-cdev.c)，本轮本地`evidence/driver/transport-review/core-cdev-v6.1.141.c`：651关闭时回收pending、666 REQUEST2构造、762注册范围、809消费handle和检查response长度。
- 本轮板端`evidence/board-headers/headers/linux/firewire-cdev.h`：REQUEST2/ALLOCATE/SEND_RESPONSE结构及职责。
- 当前四个源码审阅副本及hash：`evidence/calibration-open/async-review/*-reviewed.rs`与manifest。

## 修复复核（2026-11-15，后续结论优先）

当前`async_region.rs` SHA256 `36986688c5269d8b8e257c2ff7d55e81153538b2014e679193d07659dd47f481`，快照为`evidence/calibration-open/async-review/async_region-fixed-reviewed.rs`。首次P2与其旧行号保留为历史，**当前已修复，无本次复核范围内的剩余缺陷**。

已重新检查当前路径：

- `classify`（325）在closure/身份/地址错误应答之前硬门控所有非write tcode（342），返回accepted=false、rcode=None。故read-quadlet/read-block/lock，包括身份不匹配的同类请求，都不会先走零长显式SEND_RESPONSE。
- `poll_write_inner`先保存raw event/request/rejection记录（231），rcode=None跳过应答；拒绝分支（264）调用deallocate，后者关闭独立fd（302）。address-range DEALLOCATE不消费独立pending-request handle，关闭fd时内核`release_request`仍能以CONFLICT_ERROR回收。ASYNC fd无VMA，控制lease复制的是另一个control open-file-description，不阻止此独立ASYNC fd的最终release。
- `prepare_response`（384）在写入response attempt记录之前再次要求tcode0/1（389），防止后续调用者绕过分类对read/lock消费handle。
- 正常write的零长度response没有改变；其内核期望长度正为0，仍是一次attempt且不重试。

独立只重跑针对修复的`cargo test --offline kernel_ -- --nocapture`：两项通过，0失败、50项未选。它们覆盖read-quadlet4B、read-block512B、FETCH_ADD lock8B在内核先消费handle再校验length模型下的旧失败/新close清理，以及正常write零长度只应答一次。测试与源码均未访问硬件；本复核未修改生产源码。
