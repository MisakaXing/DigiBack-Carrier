# 常驻等待、自动接收与显影

2026-10-24。ARM 已按用户要求保持待机：拍照时无需逐张点页面，RAW 收完自动准备下一张，并在后台显影、更新 JPEG。

2026-10-28最新：3秒间隔、1秒曝光在第二张仍复现6W。现新增默认拍后5秒等待，期间TS关闭、主机RX停止，GPU独立显影。请等待页面再次显示就绪才释放快门；详见[原厂连续流程和延时版](LIGHTPHASE_REARM_DELAY_20261028.md)。以下早期成功记录不能作为当前短间隔稳定性结论。

## 正确的传输方式

2026-10-28更新：近间隔长曝光复现6W卡死，早期两张通过不足以证明稳定。当前版本将图像窗口/增益/种子保持到监听退出，仅逐张重建传输；收满后先关闭传输、完成100ms等待和接收清理，再同步写盘。详见[本轮原厂分析、修复与复测状态](LIGHTPHASE_NEAR_TRIGGER_20261028.md)。以下2026-10-24记录保留为历史证据；其中“每张恢复全部图像参数”已被当前实现替代。

**常驻进程 + 逐张传输握手 + 自动重新准备 + 独立 GPU 显影。**

`phaseone listen` 在空闲时一直等待，没有300秒或其他空闲超时。收满一张后，按已实测的 LightPhase 单张时序停流、恢复参数、重新建立接收并使能下一张；准备下一张不等待 JPEG 显影。Qt 使用独立的接收和显影 QProcess，RAW 入队后按顺序显影并显示。

这不等于让 TS08 永远为1，也不承诺帧间零时隙高速连拍。当前 Legacy 后背需要每张结束后的传输重置；页面会再次收到 `armed`，表示下一张已就绪。曝光由外部机械快门同步触发。2026-10-27用户确认连续拍摄中间没有按唤醒按钮；因此不能再将逐张独立按钮列为本台已证实的必需条件。Rust未发送显式软件唤醒命令，但当前证据尚未确定固件待拍/电源状态由哪些动作维持，详见[唤醒与触发](LIGHTPHASE_WAKE_AND_TRIGGER.md)。

## 曾发现的问题与修正

最初尝试环形 DMA、持续保持 TS08=1，并按固定字节数连续拆帧。实拍出现5段数据，但照片计数全部仍为15770：第一段是正常场景，随后是低信号及错位读出，错误覆盖了页面。这次硬件测试推翻了该模式；合成队列测试通过不代表相机协议成立。

实验代码和坏流保存在 `evidence/continuous/failed-ring/`、`bad-stream.tar.gz`，**当前部署不使用环形连续分帧**。恢复已验证的每张传输握手，并增加两项检查：

- 常驻模式比较准备前后的照片计数；未产生新计数，不把读出作为新照片。
- 对已实测 BB010542 检查第一段非空 payload 的 `fefe` 前导；不满足时拒绝错位 RAW。该检查只针对本序列号，不宣称已恢复所有后背的正式帧头。

失败保留 wire、逐包记录和恢复日志，不生成伪完整 RAW/JPEG。

## 实机重测通过

同一常驻进程、同一会话 `continuous-20261024-031735-235-5892-1`：

|项目|第一张|第二张|
|---|---|---|
|照片计数|15771|15772|
|曝光|7ms|6ms|
|接收|6277包 / 12,855,296字节|6277包 / 12,855,296字节|
|RAW|3120×2060 LE16|3120×2060 LE16|
|RAW SHA256|`8accdb36128ac7fa5d8d1f4c1753eaf5c565ed20900e93eedc9aae98b01048a1`|`1fe4ffe76007090bd710982400a52e96facee58820ff7699cb4c752d7c69262b`|
|JPEG|3072×2047 / Mali-T860|3072×2047 / Mali-T860|
|显影与编码|1234ms|1228ms|
|每张清理恢复|通过|通过|

已经实际查看两张的 JPEG 与 HDMI 页面截图，均为正常建筑/树木场景。两次日志均显示：**下一张 `armed` 早于上一张 `render_complete`**。当前等待第三张，页面显示第二张正常 JPEG，待显影0张。

## 操作与启动

Linux Qt 默认自动探测并持续等待；暂停按钮会请求 SIGTERM，等待 Rust 恢复设备；修改 ISO 时暂停、设置读回，再自动恢复；传输中禁用 ISO 控件。设备重新发现按原 GUID 绑定。

```sh
phaseone listen --device /dev/fw1 --iso 100 --output /path/new-session --frame-timeout 15
```

`--frame-timeout` 从一张照片的第一段非空 payload 开始计时，空闲等待不计时。`--frames N` 收满N张后退出并恢复，0（默认）无限等待。`capture` 仍为单张调试命令；Qt `--paused` 用于离线模式。

当前已安装并启用 `deploy/phaseone-viewer.service` 开机服务，异常退出自动重启；部署在 `/root/phaseone-arm-20261024`，无需登录后手动运行页面。

```sh
systemctl status phaseone-viewer.service
systemctl stop phaseone-viewer.service
systemctl start phaseone-viewer.service
```

日志：`/root/phaseone-arm-20261024/evidence/continuous/service.stderr`。
照片：`/root/Pictures/PhaseOne/continuous-<UTC时间>-<进程>-<会话>/frame-000001/`。

每张保存 `capture.json`、`restore.jsonl`、wire、packets、LE16 RAW、尾部、meta、JPEG和显影报告。会话停止时写 `session.json`；等待中的下一张目录会预先创建，空目录不算照片。

## 软件与边界

- Rust32项测试通过，覆盖两张自动重新准备、恢复、取消信号、半帧失败、generation变化、无新计数和前导错误拒绝。
- 原单帧 C 事件解析通过 ASan/UBSan；Linux 使用目标UAPI头文件。
- Mac与ARM假后端测试验证4张入队、独立硬件GPU显影、显影后接收进程仍活着；真实相机证据以上述两张及 `rearm-valid/` 为准。
- ARM实际停止服务已验证 `cleanup_ok:true`，TS08=0、packet=0、channel=0xff、seed恢复；重启后再次就绪。开机服务已启用，本轮没有通过重启整台ARM做冷启动验收。
- 其他型号、匹配暗场/坏点/ICC及绝对色准不因此自动通过。当前校验针对 LightPhase BB010542，仍不承诺超出后背读出速度的高速连拍或过载下零丢帧。
