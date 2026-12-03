# 应用更新包与回退（2026-11-17）

实现位于 `modules/updater/phaseone_update.py`，只依赖 Python3 标准库。更新范围限应用程序、随应用发布的库和资源；内核、DTB、驱动、照片、机内校准缓存、设置与充电策略独立保留。

## 包结构

`.tar.gz` 第一项必须是 `manifest.json`，schema_version=1，字段固定为 release、board、arch、files。files每项固定记录 path、size、sha256、mode，path只能在bin/lib/share中，mode仅0644或0755。board在本机发布时为ts1f-r414，arch为aarch64。版本ID最多80字符，仅数字/字母/点/下划线/横线。

SHA256验证的是完整性，当前没有数字签名或密钥管理，不能宣称更新来源已认证。打包器不包含任何安装脚本/钩子；检查命令由部署端操作员指定，不从包中读取执行。

## 安装与切换

`install`在同一文件系统的releases/.staging-*目录逐项验证并写入，全部完成并fsync后重命名成releases/<版本>。已有版本不可覆盖。照片和设置不应放入版本目录。

`activate`先校验所有安装文件并执行候选自检，记录transaction.json，停指定应用服务，原子替换previous与current相对软链，再启动服务、执行健康检查。失败自动还原原current/previous；恢复失败时保留事务文件。运行中的服务还需systemctl is-active成功。离线CLI自检或active状态不能替代真实相机/界面ready验收。

中途断电后，开机应在应用启动之前执行`recover --before-app-start`。该模式只恢复链接，不调用systemctl，以免与启动排序形成死锁；在线手动`recover`则会重启记录的应用服务。它依据事务文件恢复旧链接，不自动信任尚未验收的新版本。部署者需安装该启动顺序；工具自身不会更改系统服务。`rollback`通过同一套检查激活previous。正常运行或更新都不会删除旧版本。

## 验证

35项标准库unittest覆盖：完整打包安装激活回退、候选自检失败、健康检查失败、服务启动失败、两种中断恢复时机、启动前恢复不重启排序中的服务、损坏hash、重复/缺少成员、路径穿越/绝对路径、软/硬链接、FIFO、setuid、架构与板型不符、大小上限、不可变版本/安装后篡改、排他锁和路径软链。测试使用临时目录，无板端副作用。

`modules/updater/check_release.py`提供无设备访问的候选检查：新Rust目录schema/60型号，选择性验证WB JSON接口。真实生产健康检查可另行实现服务ready检查，保持与包格式独立。

## 当前边界

这是应用层离线更新基础，不是完整系统A/B OTA。没有压缩根文件系统、内核回滚或bootloader更新；也未提供签名认证。包最多512MiB压缩、1GiB展开、10000文件；拒绝链接、特殊文件、重复路径、PAX元数据及未经声明权限。用户数据目录从未纳入更新。

板上原服务若还引用旧硬编码路径，必须先改成app/current对应程序；仅切换软链接不会切换旧路径程序。部署和实际开机验收另行记录，不以本地测试冒充已在机器运行。

## 第二遍审阅

修复候选损坏时反而无法回退的边界：恢复只要求旧版本/原previous可验证，不要求失败新候选完好。manifest、transaction、lock要求普通文件，拒绝FIFO；root和releases要求当前更新器所有且不可组/其他写；事务临时文件使用随机排他创建；候选自检后再次核对payload。全部生产校验用显式判断，Python -O不关闭。

新增check_runtime.py：--offline只验RAW/WB模块，在线另外检查phaseone-ts1f.service MainPID、/proc实际exe精确匹配版本内viewer、沿实际进程DISPLAY/XAUTHORITY连接X，最后检查PID未改变。暂停拍摄的界面可通过运行健康检查，但输出显式标明相机待拍/图像像素/物理屏幕未验收。检查参数含--选项时使用--check-json/--health-json传递JSON argv，不经shell。

归档读取进一步改为直接验证固定512字节tar头，再有界读取普通文件，不让tarfile先展开PAX/GNU扩展头；恶意TB级扩展长度在读body前拒绝。压缩尾部也有10KiB零填充上限，拒绝附加归档。新增针对扩展头/尾部和健康argv先验验证的回归，35项普通及Python -O测试均通过。
