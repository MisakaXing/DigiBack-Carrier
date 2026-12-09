# GT911 bring-up 2026-11-11

实机 Debian12 / RK3566 / kernel6.1.141，ATK-MD0550 V1.4。
用户确认：亮度正常，触摸有响应且位置正确。当前原生竖屏1080×1920，横屏尚未配置。

- I2C1 / 0x5d，ID911，固件版本0x1060。
- RESET GPIO3_A2(98)，INT GPIO3_A5(101)，控制脚默认上拉。
- 模块内部3.3V固定稳压器以LCD受控5V为上游，驱动先开启供电再复位，解决首次启动探测早于面板供电的问题。
- Goodix源码来自gregkh/linux v6.1.141 drivers/input/touchscreen/{goodix.c,goodix.h,goodix_fwupload.c}，GPL-2.0；仅驱动注册名改为Goodix-TS-ts1f，避开内置CONFIG_TOUCHSCREEN_GT9XX的旧驱动注册名。不改触摸固件，不写未经验证的配置文件；使用芯片原有配置。
- 模块 /lib/modules/6.1.141/extra/goodix_ts.ko；/etc/modules-load.d/ts1f-touch.conf。
- /boot/overlays/ts1f-gt911.dtbo，加载顺序：r414-safe-inputs、ts1f-atk-md0550、ts1f-gt911。
- 背光默认索引11，最大11；PWM周期50000ns，最高亮度占空比100%。
- 本次重启自动探测成功，evtest记录4111条EV_ABS，触摸IRQ1273，DSI connected，界面服务active。详见final-check.txt。
- 本次重启PCIe火线控制器未枚举。为避免界面被前置脚本阻止，原脚本增加“控制器缺失则不请求12V并正常退出”的分支；实际后背电压未测。此问题未在触摸适配中解决。
- 备份：板上/root/ts1f-before-touch-20261111/，含原ubootEnv和显示dtbo及火线电源前置脚本。移除ubootEnv中的ts1f-gt911.dtbo可回退触摸overlay；恢复备份脚本可撤销界面前置检查修复。

## MIPI 与 HDMI 同时输出

`ts1f-hdmi-vp1.dts` 可在原有面板覆盖层后加载。MIPI 的 VP0 使用 Smart0，HDMI 的 VP1 使用 Esmart0。RK3566 的 Smart1、Esmart1、Cluster1 各自和对应的 0 号图层共用帧缓冲。双屏的逻辑画面相同，但内屏旋转后需要不同布局的扫描缓冲，因此两路都必须使用有独立帧缓冲的图层。两个端口分别使用 VPLL 和 HPLL。Linux 重新设置 HDMI 模式，避免沿用 U-Boot 在 VP0 写入的画面状态。

`tools/ts1f-display-config.py` 在相机界面启动前配置 MIPI，再调用 `modules/appliance/display-control.py` 选择 HDMI 模式。开机时已经接入的外屏沿用自动选档。运行中由 `phaseone-hdmi-hotplug.service` 监听 DRM 事件，先保留内屏单屏输出，再在相机界面打开与 OTG 共用的确认框。通过 `/run/phaseone-hdmi.json` 保存连接身份和待确认状态。插拔期间失效的确认无法用于下一台显示器。该辅助程序安装到 `/usr/local/lib/phaseone/display-control.py`，界面通过 `110-display-control.conf` 使用同一份程序。

先尝试 EDID 首选原生模式，再尝试同分辨率的其他刷新率。VP1 不支持原生 4K，有 1080p 模式时优先回退到它。镜像按比例居中，较窄外屏上下留黑边，超宽屏左右留黑边。每次改动桌面画布后同步更新 Goodix 坐标矩阵。板端会比对 VP1 像素时钟与 HDMI 时序，拒绝实际时钟不匹配的模式。所有候选模式都失败时保留 MIPI。

2026-11-23 在泰山派复现 RandR `BadMatch`，分离 VP 后镜像配置成功。采用 Smart1 作为 HDMI 主图层的试验在实屏出现花屏。改用 Esmart0 后，用户确认 1920×1080、60 Hz 镜像正常，设备树已写入开机配置。

用户实屏确认 720p60 画面正常。泰山派的合成 720p 首选 EDID 测试选中 720p60，合成 4K 首选 EDID 测试回退到 1080p60。逻辑断开及重新探测后，HDMI 自动恢复到当前屏的首选 1080p60，MIPI 持续启用。完整重启同样自动选中 1080p60，Goodix 坐标读回正常。1280×1024@60.02 有 VP1 时钟偏差，1280×1024@75.02 实际扫描为 135 MHz。5:4 黑边的实屏观感和物理拔插另行确认。

板端取证和原配置备份位于 `/userdata/phaseone/diagnostics/hdmi-vp1-20261123/`。回退时恢复其中的 `ubootEnv.original` 到 `/boot/ubootEnv.txt`，恢复 `display-config.original.py` 到 `/userdata/phaseone/ts1f-display-config.py`，同步磁盘后重启。

只回退 HDMI 自动模式时，在 `/userdata/phaseone/diagnostics/hdmi-auto-20261123/` 取 `ts1f-display-config.original.py`，恢复到 `/userdata/phaseone/ts1f-display-config.py`，禁用并停止 `phaseone-hdmi-hotplug.service`，移除 `110-display-control.conf` 并重新加载 systemd 后重启相机服务。

[Linux VOP2 驱动中的 RK3566 镜像图层说明](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/rockchip/rockchip_drm_vop2.c#L2320-L2342) · [RK3568 像素时钟源](https://github.com/rockchip-linux/kernel/blob/develop-6.1/drivers/clk/rockchip/clk-rk3568.c)

## MIPI 启动画面

`phaseone-boot-splash.service` 等待 Linux DRM 枚举 DSI，关闭面板输出并等待 2 秒，再按原生时序初始化，直接显示已确认的 `digiback-boot-splash.jpg`。圆圈由原生程序单独刷新，其余图像沿用原稿。释放 DRM master 后，程序仍持有扫描缓冲并更新圆圈，直到 X11 已画出接续帧。LightDM 通过 `95-phaseone-boot-splash.conf` 调用 `boot-splash-x11`。Qt 首帧完成后释放 X11 加载层，继续转动圆圈并用 360 ms 淡出露出主页。三段都按同一单调时钟计算旋转相位。`60-phaseone-dsi.conf` 让 Xorg 用横屏方向起步，避免在启动交接时再次进行方向切换。

原生加载器可在本目录用 `cc -O2 boot-splash.c -o boot-splash $(pkg-config --cflags --libs libdrm libjpeg x11) -lm` 构建。动画位置和时钟共享工程内的 `qt/boot_spinner.h`。板级服务引用 `/usr/local/lib/phaseone/boot-splash`、`/usr/local/lib/phaseone/boot-splash-x11` 和 `/usr/local/share/phaseone/boot-splash.jpg`。早期启动失败会交由 LightDM 继续启动。回退记录位于 `/userdata/phaseone/diagnostics/boot-ui-20261123/`，其中 `deploy-before` 保留旧显示助手。退出启动页时禁用 `phaseone-boot-splash.service`，移除对应的 LightDM 和 Xorg 配置、相机服务的 `111-boot-splash.conf`，再加载 systemd 配置。

`95-phaseone-boot-splash.conf` 通过 LightDM 为 Xorg 加上 `-nocursor`，从 Xorg 启动时就隐藏系统指针。安装到 `/etc/lightdm/lightdm.conf.d/` 后，在下一次启动 Xorg 时生效。

`route-dsi1` 仍缺少由 U-Boot 填入的 `logo,offset`。这套启动页由 Linux 接管后绘制。

2026-11-23 泰山派在 2026.11.23-3 上完成两次重启。首次网络初始化超过原有的启动帧保留时间，已改为等待 X11 首帧后释放。最终启动记录包含 DRM 首帧、X11 接管、相机主页就绪和淡入完成。VOP 日志在交接期间没有第二次关闭、启用记录。HDMI 确认框的板端测试触发了取消、同意和断开流程。完整日志位于 `/userdata/phaseone/diagnostics/boot-ui-20261123/` 的 `boot-final.log`、`boot-final-panel.log` 和 `hdmi-postboot-check.log`。

[Rockchip DRM 启动画面交接](https://github.com/rockchip-linux/kernel/blob/develop-6.1/drivers/gpu/drm/rockchip/rockchip_drm_logo.c)
