# 飞思专用相机软件与Linux：2026-11-17

## 目标与支持范围

本轮继续维护 raw-restart-20261115/TASKS.md，工作分为型号/采集、白平衡、显影接口、系统、更新包。原始内核/DTB和成功采集ELF未替换。

原厂历史火线范围：Capture One 9.0.1 DLL中60项身份，INF中55项真实相机ID全部覆盖。现版官方说明14.2开始不再支持火线联机，所以RAW文件支持、历史联机支持和本项目硬件验收分开记录：
https://support.phaseone.com/knowledgebase/article/KA-01227/en-us

详见 C1_FIREWIRE_SOFTWARE_MATRIX_20261117.md、C1_FIREWIRE_V3_WB_AND_ENHANCED_20261117.md、C1_WB_SOFTWARE_AUDIT_20261117.md。

## 模块边界

| 模块 | 责任 | 接口与状态 |
|---|---|---|
| raw backend | ROM/CSR/能力/校准下载/帧接收 | Rust单帧CLI，JSON及不可变原RAW；catalog/policy/connection独立 |
| renderer bridge | 端序、布局和校准身份绑定 | Python标准库；LP/H25；原RAW不变，不伪造EXIF |
| white balance | 原厂型号表、V2012、Kelvin/tint和单机R/B | QtCore-only stdin/stdout schema1，模块1.1.0 |
| renderer | 源校准、GPU插值/色彩、JPEG编码 | GUI独立子进程；与C1完整整图一致仍待验证 |
| UI | 全屏触摸、状态、设置、历史 | 1920×1080 QWidget，无XFCE依赖；暂保留旧listen兼容后端 |
| updater | 版本包校验/原子切换/回退 | Python标准库；不更新内核、不触碰照片/标定/设置 |
| board layer | GPIO/显示旋转/输入/驱动 | 保留当前板级实现，与应用版本分开 |

不是把所有旧试验脚本打包进生产：诊断工具与历史记录保留在开发区，不设为开机任务。Enhanced不能直接复用Legacy包头或0x81；尚未完成的实机路线必须显示具体原因。

## 本机基线与精简

系统Debian12，RK3566，6.1.141 #9，约1957MiB RAM、1023MiB swap，root5.9GiB、userdata110GiB。首次基线boot6fbe5ec8…：free used551MiB，available1405MiB；systemd kernel2.207+userspace13.117=15.325秒。该数字不包含BootROM/U-Boot，且不是从上电到照片就绪时间。

初始同时运行XFCE session、xfwm4、xfdesktop、panel、Thunar、托盘和锁屏。现已切为专用LightDM登录会话，不启动XFCE。LightDM/Xorg、input-event-daemon、NetworkManager、串口、日志、swap保留。界面保留真实触摸映射和GPU驱动，不以linuxfb替换GPU路径。

第一次尝试整组停用VPN/蓝牙/input-event-daemon、mask console setup并改变默认target被自动审批拒绝，未执行。已采用更窄的会话替换。不得把未执行的direct-X方案当现状。

空闲同口径新GUI running：used283MiB、available1673MiB；比551MiB下降268MiB（约49%）。这不是精确PSS差值或峰值保证。最终冷启动数据另行记录。

更新后的相机窗口已通过X树核对1920×1080，实际进程/proc/exe对应版本目录；随后用户明确确认重启后页面显示、触摸正常，物理验收完成。

## 发布与回退

板端 /userdata/phaseone/app/releases/2026.11.17-baseline 保留旧GUI；2026.11.17-1为新GUI/WB及独立RAW v2。应用service通过current路径启动。默认paused，不自动重新预位。更新后校验实际/proc/exe、服务PID、X连接和RAW/WB离线接口。

已在真实板端注入健康检查失败，自动回到新版本；手动回退旧GUI再激活新GUI也通过。开机recover服务在应用之前恢复未完成事务。SHA256校验只证明完整性，不替代发行者签名；当前只用于操作者明确选择的本地包。

恢复XFCE会话：删除新增 /etc/lightdm/lightdm.conf.d/90-phaseone-session.conf 与 /usr/share/xsessions/phaseone-appliance.desktop（若已有文件则由备份恢复），重启LightDM。配置备份位于 /userdata/phaseone/backups/camera-session-20261117。应用服务drop-in备份位于 backups/versioned-application-20261117。

## 剩余验收

- Enhanced完整流接收、重传和其它型号硬件实拍，不以目录测试代替。
- 新单帧后端对接UI持续拍摄协调器；目前仍保留旧listen兼容接口。
- 同一RAW完整C1输出对照，GPU去马赛克/源校准/曲线仍有差异。
- 多次冷启动和连续拍摄稳定性；此次不请求拍摄。
- 触摸/实际屏幕已由用户确认；准确时钟持久化、充电控制持久化与板级电源服务另行闭环。
- 全新只读rootfs/系统A/B更新并未实现；本轮是现有Debian上的相机专用配置和应用更新。

## 2026-11-18实装续记

- 最终应用版本2026.11.18-1，已含Rust v4（97测试），Legacy硬件WB、Enhanced独立协议/解析模块；Enhanced完整capture仍保留具体未完成原因。
- 原桌面8包已在模拟核对后卸载：light-locker、task-xfce-desktop、xfce4、thunar、xfce4-panel、xfce4-session、xfdesktop4、xfwm4；释放12.2MB。每包有现机重打包DEB备份及SHA，路径backups/desktop-packages-20261117；没有执行autoremove，未卸载输入/GPU/网络依赖。恢复桌面需先dpkg -i该目录8个DEB再恢复会话配置，不能仅删除会话配置就期待XFCE回来。
- 原始有效H25 RAW（欠压调整01）独立桥接验证后生成5455×4096 JPEG；Mali-G52硬件，camera-auto/H25模型，校准SN CC001454与e3021a0d…摘要验证，R/B[1,1]为原厂缺温度tag时默认。20.747秒、子进程最大RSS296184KiB（约289MiB），JPEG SHA5b20bcafbabed122d6bcf4d83201a83dd2962e802dbcfbc3dcb6e1e816e8a615。JPEG编码仍CPU。
- 首次离线显影测试环境缺xcb_egl而选择llvmpipe，被应用拒绝；补齐与实际service一致的环境后通过，没有改驱动或允许软件GPU冒充硬件。
- 自动失败回退和手动回退/再升级真实板端通过。最终包5012656字节，SHA ea64c8e6025b94e646b472d3d060c824add283db28ad0fd97962f97dde2980ae。
- 原OHCI运行note SHA仍8fa9af5238db18f1bbcfccf13713cf87aa0a9a1e8b17f4052ab63b41ab92193f。

- 已下载并逐块/整包验证 artifacts/software-appliance-20261117/phaseone-ts1f-2026.11.18-1.tar.gz，在Mac再次通过正式更新器verify。
- 本地查看全尺寸JPEG：是真实但失焦、部分高亮饱和的测试场景，不能用它证明色彩准确或与C1全图等价；本次证明端序/校准绑定/原厂AWB数学/硬件显影通路执行成功。
- 原系统已有失败项：SSH缺主机密钥、rockchip启动脚本因没有RTC返回失败、板载网络/WiFi初始化失败。本次只补齐SSH缺失host key；没有更换网络/火线内核或猜测板级GPIO。

## 正常重启验收（2026-11-18）

boot b80fd4d0-c0bc-4274-a0b0-e41936ca2f17；current2026.11.18-1、previous2026.11.17-1、无pending transaction。GUI PID1902，实际ELF来自该release；active、NRestarts0，Goodix仍枚举、X可连接、SSH active且sshd -t通过；原OHCI note摘要未变。

内存：used230MiB、available1726MiB，swap1023MiB未使用。与初始551MiB相比减少321MiB（约58%）；两轮没有实拍负载，不是峰值保证。

启动口径必须分开：
- 原systemd总时间15.325s（kernel2.207+userspace13.117），但相机服务15.27s失败，之后重试，23.51s才出现应用首条启动日志。
- 新systemd总时间18.461s（kernel1.827+userspace16.634）；相机ExecMainStart15.716743s、服务ActiveEnter18.368389s，无重试。
- 总target时间本轮反而增加约3.136s，不能宣称整体boot已加速；应用更早启动且不再首次失败。均不含U-Boot/上电，单次启动对照不足以做长期性能保证。

当前只见fw0主机，无后背节点；GUI默认暂停。这次未请求新快门，也未做新版采集硬件验收。用户随后明确回复“页面显示、触摸正常”。

## 控制台缓存修复（用户确认页面之后）

发现键盘缓存脚本含失效的`loadkeys /tmp/tmpkbd.*`路径。板端日期为2025年，而`/etc/default/keyboard`和`console-setup`配置文件日期为2026年4月，导致新生成的缓存仍被判定过期。单独执行`setupcon --save-only`确实再次生成临时路径，已保留shell跟踪，不能单纯归因于/tmp挂载。

备份到`/userdata/phaseone/backups/console-cache-20261118`后，将系统时间校准至Mac当前UTC并用原装`setupcon --save-only`重建。缓存现在引用持久文件`/etc/console-setup/cached_UTF-8_del.kmap.gz`。`keyboard-setup.service`与`console-setup.service`重新启动均为active/success，相机服务仍active、NRestarts0。保留原键盘布局、X和触摸；没有mask输入服务或改发行版脚本。

证据：`evidence/software-system-20261118-console-cache.log`、`console-regenerate.log`、`console-fixed.log`（后两者同software-system-20261118前缀）。修复后没有再次整机重启，所以不更新此前18.461秒指标；无RTC的准确时间持久化仍是独立未完成项。
