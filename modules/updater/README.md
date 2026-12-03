# Application update module

## 板端软件更新

把单个 `.bin` 放在 SD 卡根目录或 `updates/`。进入「设置 → 系统 → 软件更新」，读取 SD 卡，点选文件。验证通过后可以点「安装更新」。拍摄、保存及 USB 共享结束后才能开始安装。更新画面会显示进度，完成后自动返回主界面。

BIN 包含 Qt 界面、热点网页、采集与显影程序、白平衡、校准资源，以及网络、存储、显示、诊断和更新助手。Linux 内核、引导程序、系统依赖与用户照片属于独立的系统或数据卷。使用旧版 tar 更新页的设备需要先部署支持新版 BIN 的界面。

### 打包与验证

准备一棵完整的 `bin/`、`lib/`、`share/` 发布目录。把本目录的 `software_update.py`、`phaseone_update.py`、`update_screen.py`、`check_runtime.py`、`check_release.py` 放入 `share/tools/`。开机图置于 `share/boot-splash.jpg`。构建时间按打包时的 UTC 写入包头，板端以本地时间显示并以该时间排序。

```sh
python3 -B modules/updater/software_update.py pack STAGE DigiBack-Carrier-VERSION-ARM64.bin VERSION
python3 -B modules/updater/software_update.py verify-file DigiBack-Carrier-VERSION-ARM64.bin
python3 -m unittest discover -s modules/updater -p 'test_*.py'
```

文件头使用 8 字节 `DBIN0002`、大端 32 位构建信息长度、64 位载荷长度和 32 字节 SHA-256，再跟构建信息 JSON（版本和 UTC 构建时间）及 gzip/USTAR 载荷。SHA-256 同时覆盖构建信息和载荷。清单记录目标板、架构、版本，以及每个文件的路径、大小、权限和 SHA-256。读取器检查长度、包尾、整包摘要、清单、完整组件和逐文件哈希。DBIN0001 继续按原格式读取载荷和逐文件哈希。该版缺少构建时间。安装时从 SD 卡重新取得私有快照，并核对其摘要与用户确认时一致。

独立的 systemd 更新服务显示开机图和实际写入进度，持有 logind 电源键抑制锁。新文件写入同一文件系统的新版本目录，文件和目录同步落盘后才发布。切换前持久化事务记录。通过新服务及 RAW/WB 健康检查后提交。写入失败会保留旧版，切换后失败会恢复旧指针并启动旧服务。启动时 `phaseone-update-recover.service` 在读取版本目录的服务之前恢复未提交事务。写入时意外掉电留下的暂存目录可以在下次安装时清理。

### 旧版维护工具

下面的 tar 命令用于开发、基础镜像引导与维护。此旧格式提供逐文件完整性检查，板端交互安装入口接受 BIN。

Build and verify on a workstation:

```sh
python3 modules/updater/phaseone_update.py --board ts1f-r414 --arch aarch64 pack staging release.tar.gz --release 2026.11.17-1
python3 modules/updater/phaseone_update.py --board ts1f-r414 --arch aarch64 verify release.tar.gz
```

Board deployment example (all global flags precede the command):

```sh
python3 /usr/local/lib/phaseone/phaseone_update.py --root /userdata/phaseone/app --board ts1f-r414 --arch aarch64 install release.tar.gz
python3 /usr/local/lib/phaseone/phaseone_update.py --root /userdata/phaseone/app --board ts1f-r414 --arch aarch64 activate 2026.11.17-1 --check /usr/bin/python3 /usr/local/lib/phaseone/check_release.py '{release}' --health /usr/bin/python3 /usr/local/lib/phaseone/check_release.py '{release}' --service phaseone-camera.service
```

`--check` and `--health` are operator-supplied argument arrays, not package
manifest commands and not shell strings. `{release}` and `{root}` are replaced
with absolute directories. `--check` runs before stopping the service; `--health`
runs after switching and restarting. The optional service must be a
`phaseone-*.service`. `systemctl is-active` is additionally required when one
is supplied. A running service and offline executable checks are **not** proof
of camera/GUI readiness; production health checks should query that service's
readiness endpoint before accepting a release. The supplied check can test WB
as well by adding `--with-wb`. To pass options through the updater, use the
alternative `--check-json` and `--health-json` JSON argument arrays. For example:

```sh
python3 /usr/local/lib/phaseone/phaseone_update.py --root /userdata/phaseone/app activate 2026.11.17-1 --check-json '["/usr/bin/python3","/usr/local/lib/phaseone/check_runtime.py","{release}","--offline"]' --health-json '["/usr/bin/python3","/usr/local/lib/phaseone/check_runtime.py","{release}"]' --service phaseone-ts1f.service
```

`check_runtime.py RELEASE --offline` checks RAW and WB only. Online mode also
requires a running `phaseone-ts1f.service`, verifies the actual MainPID's
`/proc/PID/exe` equals `RELEASE/bin/phaseone-viewer`, connects to its local X
display using its DISPLAY/XAUTHORITY, then verifies it has not restarted.
A viewer launched paused is accepted as a running UI. This does not prove
camera readiness, rendered pixels, physical display output, or real exposures.

The service's ExecStart must resolve binaries under
`/userdata/phaseone/app/current/`. An unchanged legacy unit with hardcoded
`/userdata/phaseone/build/...` paths is not switched by this updater. Service
installation and transition to versioned paths are the deployer's task.

`install` verifies and writes a same-filesystem staging directory, fsyncs it,
and renames it into immutable `releases/<id>`. It never overwrites an existing
release. `activate` retains `previous`, records a transaction, atomically
switches `current`, and automatically restores both old links if health fails.
It retains the transaction if recovery itself fails. First-install failure
removes `current` and stops the optional service. `rollback` activates the
previous release using the same checks; no release files are deleted.

A power loss during activation may leave `transaction.json`. Run `recover --before-app-start`
before starting the application on the next boot; it verifies recorded
releases and restores the old links. Deployment must install this boot recovery
ordering; the module does not install services itself. The boot flag restores
links without calling systemctl, avoiding an ordering deadlock. A manually
invoked `recover` without the flag also restarts the recorded application
service, and must not be used inside an ExecStartPre of that same service. `status` reports the
active/previous IDs and whether recovery is pending. `install` and `activate`
refuse to proceed over a pending transaction. Interrupted staging directories
can remain but are never referenced by `current`; clean them only after
confirming no updater holds the lock.

Limits: 512 MiB compressed, 1 GiB expanded payload, 10,000 files, 4 MiB manifest.
The tar format is deliberately restricted: manifest first, no PAX metadata,
symlinks, hardlinks, directories, devices, FIFOs, duplicate paths, path traversal,
setuid bits, or undocumented permissions. Modes must be 0644 or 0755. Packaging
normalizes ownership and timestamps, while payload hashes, sizes and modes are
verified again during installation and before activation. Root/path components
must not be symlinks. Installation roots must be owned and writable only by the
trusted updater administrator; this is not a defense against another root
process modifying the store concurrently.

No root privileges are needed for a temporary `--root` and omitted `--service`;
this is how integration/rollback tests run. Architecture/board strings are
explicit compatibility declarations, not emulation or a proof that libraries
are present. Candidate runtime self-checks provide the second check.

Second review: the updater rejects writable/unowned store directories and
special manifest/transaction/lock files. Recovery verifies the old release but
does not require a damaged candidate to pass checks before reverting. Candidate
checks are followed by another payload verification. No production validation
uses Python assertions; checks remain enabled under `python3 -O`.

The reader validates 512-byte tar headers directly before consuming member
bodies, so huge PAX/GNU extension metadata is rejected before allocation.
Compressed trailing padding is bounded and must be zero. Both ordinary and
Python `-O` runs pass all 35 regression tests.
