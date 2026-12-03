# 2026-11-18 触摸UI与照片卷

用户提供5张示意图；以其文字要求为准：左右六胶囊只在主页显示，设置和相册均为全屏，触摸跟手并有切页动画，隐藏光标。

## 实现

- `qt/touch_shell.cpp`：六胶囊、等待第一张、快速设置、全屏模块设置、后台缩略图相册。手势阈值14px，拖动过程中页面位置跟随；松手260ms OutCubic到位/撤销。快速面板180ms滑入。采用子控件移动，避免无窗口合成器时windowOpacity无效。触摸滚动不采用鼠标按下延迟，60Hz滚动配置。实际帧率仍需实屏验收。
- `qt/preview_assist.cpp`：1280px上限预览代理上的Sobel峰值和JPEG任一RGB通道≥250的斑马线；只做屏幕叠加，不修改照片。这不是实时取景，也不是RAW饱和度测量。预览缩放缓存避免拖动时反复缩整张JPEG；放大不分配8倍图像。
- 应用全局BlankCursor，保留触摸、鼠标、键盘。上划相册、下划设置；Ctrl+Up/Ctrl+Down与可点导航作为替代，Esc/返回收起。
- 胶囊读真实状态；板上没有可靠电量百分比时显示“—”，不显示示意图虚构的86%。

## 存储与USB

当前内核有loop和USB mass storage，但CONFIG_EXFAT_FS未启用。保持已验证内核，建立64GiB预分配FAT32照片镜像，单文件上限4GiB-1；不格式化或调整eMMC现有分区。固定镜像`/userdata/phaseone/storage/internal-photos.img`，挂载`/mnt/phaseone-internal`，照片在photos下。初始化要求剩余空间扣除卷后≥16GiB，保留原1GiB swap；日志上限256MiB/运行日志64MiB。既有照片复制并逐文件SHA验证，原目录保留。

`modules/storage/photo_storage.py`使用文件锁串行化。导出必须由前台每次连接后的同意按钮触发：停止监听并等待显影队列结束，服务复核无capture/render进程，sync+umount照片卷，取消原gadget绑定，临时只链接只读mass_storage照片LUN再绑定。导出期间没有本地照片卷挂载，程序/标定/swap/日志不在导出卷内。结束/拔线后解除LUN、恢复原gadget链接并重新挂载照片卷；不自动重新拍摄。状态写盘用于断电后恢复。

SD只接受`/dev/mmcblk1`及其分区，不允许将eMMC作为SD挂载，不自动格式化。没有SD或文件系统驱动不支持时明确报错，不回落写进挂载点目录。当前内核不能直接挂exFAT SD卡，需另行增加驱动/FUSE支持；不把它写成已支持。

## 依据与验收边界

- Linux USB mass-storage文档：https://kernel.org/doc/html/v5.19/usb/mass-storage.html
- Linux configfs：https://www.kernel.org/doc/html/latest/usb/gadget_configfs.html
- Qt触摸滚动参数：https://doc.qt.io/qt-6/qscrollerproperties.html
- 软件UI离屏交互测试已覆盖全屏布局、过渡中间位置、相册回调、手势进入与返回；存储测试覆盖容量保留、禁止eMMC、活动写入阻止导出、无电脑阻止导出、导出卷禁止挂载、先卸载后LUN/只读后绑定顺序。
- 板端构建、迁移、实际部署和电脑OTG读取结果继续记录；不能仅凭离屏测试声称实屏流畅或电脑已识别。

## 实装结果

- 2026.11.18-2在ARM构建及UI/辅助测试通过后，由更新器激活，previous为2026.11.18-1；实际GUI PID6283，ELF SHA256 `9698da0852b372382f8c3995a4a15acba8958e4fc1787906a60911614230217c`，启动参数paused，NRestarts0。
- 照片迁移744个文件、2,367,821,419字节，逐文件SHA验证；原`/userdata/phaseone/photos`未删除。新卷可用66,314,469,376字节，系统空间约37GB，1GiB swap保留。构建期间swap曾使用17MiB，没有观察到OOM。
- 本地与ARM均通过触摸UI测试和预览辅助测试；Python存储8项通过。相册按100张分页，后台解码，可取消，避免一次持有所有缩略图。设置/相册覆盖全屏，快速面板保持胶囊所在主页背景。
- 中途发现另一会话同时用串口发送BQ充电I2C命令，命令混杂；已停止操作，请用户暂停另一调试，用户确认后恢复。未将混杂命令当作成功安装，恢复后重新SHA上传、构建和健康检查通过。
- 未重启主板、未改变内核/DTB/火线模块、未操作后背12V，未请求新拍摄。充电实验由另一会话处理，本轮不修改其设置。
- 当前无SD卡、USB host未连接；实屏触摸与电脑授权读取已向用户发起验收，不能预先记为成功。
