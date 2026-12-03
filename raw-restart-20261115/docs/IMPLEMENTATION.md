# 新后端实现与验收界限

实现来源是本目录的CaptureCore和P1C1394新REA取证，原厂文件由original-artifacts.json绑定。代码没有链接旧C采集桥、调用旧CLI或读取旧校准缓存；原项目没有被覆盖。

相机读取ROM unit specifier/version和各CSR基址。cap2 bit8选择Legacy/Enhanced；第一版只实现Legacy。CS04/08给几何，CS38非零byte位置给每像素字节数，当前只处理两字节样本；实际能力决定HostPresent、容量、模式、增益、包头、BeginTransfer81及状态检查。ISO默认50；支持mode的相机先读机内当前值，按原厂getter把ffffffff映射0，每帧重写同值；不强制猜测模式名称。没有软件快门/黑场/重传的隐藏补发。

暂未实现的能力分支在任何准备写入之前明确拒绝：Enhanced、storage CS80切换、sensor query selector初始化、硬件白平衡初始化。DLA校准下载、Capture One本地标签、用户持久化设置与输出格式不属于本次RAW字节采集；缺少这些时能否形成正确场景须由新实拍验证，不能把静态接口恢复等同端到端复制。

Linux实现采用标准cdev UAPI，独立控制/RX/IRM句柄；ROM CPU-endian与wire-endian分开。所有控制操作检查内核缓存代际；发生复位永久失效，STOP/关闭并保留已收到的数据，不自动重放。两个独立审阅问题（未确认STOP却快照、控制锁提前释放）已经修复，新增真实文件锁和失败STOP边界测试通过。

原始输出为逐包payload、ISO头/时间戳/长度、只去协议头的sensor.u16be.raw，以及确认STOP后的整个DMA映射。RAW不做字节交换或图像校正；result.json声明大端。完整性和像素内容分别记录，所有0或仅0/A5组合不会被视为成功场景；非零仍需人像/场景或独立工具验证，代码不会自称Capture One效果一致。

单张有限采集的主机工程取舍：独占4915带宽单位，图像包数外256槽，每槽完成中断；首包最多30分钟，首个有效image packet后按原厂驱动T×10ms设读出上限。没有5秒自动连拍或循环恢复。确认相机清理后停止主机并释放资源，退出时清除本次HostPresent/Capacity；部分准备失败亦进入对应清理。

构建使用已有离线Rust依赖和ARM64 musl目标，最终链接采用随Rust工具链的rust-lld（稳定ld.lld flavor）；曾尝试Zig linker不支持Cortex-A53链接参数，已更换构建链接器，未为此改采集或内核。最终命令由build.py记录，tests.log/build.log与build-manifest.json绑定源/二进制。31项离线测试通过；目标机识别、空队列及新实拍验收另列TASKS.md，不能由离线测试代替。

## 本轮板端前置验收

实际ELF 746712字节、SHA256 `2a12d6ed50154142f6e24a765b269fbbf76fdd1e3f661267a7f60a3a5034da45`。板端C/Rust ABI JSON完全相同。新probe读model0x50、GUID00e05800008405ae、cap1=0x1b82b6ff、cap2=1、4134×5488×2、mode0，以上均为本轮新读取。S400/4096空队列11345槽、4915带宽单位通过，2秒无完成包，46469120字节全部A5不变，cleanup成功。

当前首张PID5186，实际/proc/exe SHA与新ELF一致，generation9，ISO50，已收到程序armed记录；旧service inactive。已请求用户正常唤醒/快门一张，等待实拍结果，尚不构成修复成功。板端RTC显示2025年，文件日期采用客户端2026-11-15；日志相对时序使用程序elapsed_us。
