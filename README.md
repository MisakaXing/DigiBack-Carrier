# DigiBack Carrier

DigiBack Carrier 是一个面向 Phase One FireWire 数码后背的 Linux ARM 采集终端。这个仓库包含 Rust 采集后端、Qt 触屏应用、热点网页控制和 TS1F/R414 板端系统服务。

## 功能与兼容性

- **拍摄与显影**：通过 Linux `/dev/fw*` 接收原始像素，支持单张和连续采集、ISO 和白平衡、显影及图库浏览。LightPhase BB01 和 H25 已有实机采集记录。
- **板端应用**：支持 MIPI/HDMI、Wi-Fi 和热点、手机及电脑浏览器控制、全分辨率图库预览，以及内部存储和 SD 卡的 JSON 诊断报告。
- **更新**：应用程序更新使用携带构建时间和 SHA-256 的 `.bin`，更新器先校验完整性，再切换版本。它保留上一版并在启动时执行失败恢复。
- **Enhanced**：主采集 CLI 根据后背实时能力选择 Enhanced，可保存完整的传输图像和逐张 IIB，并为已识别格式输出 IIQ。P45、P45+ 等后背的实机采集和板端图形流程待验证。[Enhanced 收图说明](docs/ENHANCED_CAPTURE.md)

## 仓库结构

| 路径 | 内容 |
| --- | --- |
| [src/](src/) | Rust 主程序 `phaseone`，负责后背识别、FireWire 通信、Legacy/Enhanced 采集、显影输入和 IIQ 输出。 |
| [native/](native/) | C 语言 FireWire 桥接、Linux ABI 检查和底层测试。`rk809-rtc/` 和 `dsi-status-diagnostic/` 分别存放 RTC 驱动及 DSI 诊断模块。 |
| [qt/](qt/) | Qt 触屏主页、设置、相册、诊断、更新界面，以及 EGL 显影、白平衡和全分辨率预览代码。 |
| [modules/](modules/) | 板端服务和独立模块。各子目录见下表。 |
| [deploy/](deploy/) | systemd 服务和板卡部署文件。`ts1f/` 包含 R414 配置，`ts1f/display-touch/` 包含显示、触摸及开机画面，`ts1f/uboot-r414/` 包含 U-Boot 蜂鸣补丁及验证工具。 |
| [raw-restart-20261115/](raw-restart-20261115/) | 独立 RAW 采集工程。`backend/` 是有独立 Cargo 清单和锁文件的 `phaseone-raw` 后端，`docs/` 记录协议与传输实验，目录根部存放对照和测试工具。 |
| [profiles/](profiles/) | 后背型号、协议及解码覆盖表，还有 H25、LightPhase 示例配置。`capture-one-db/` 存放资源清单和索引生成工具。 |
| [fixtures/](fixtures/) | 用于离线测试的少量 ROM 样本，例如 LightPhase 和 H25 的设备识别数据。 |
| [tests/](tests/) | 采集协议、收图回归、Qt 界面和触摸交互、图库、热点网页、设置与电池的测试代码。 |
| [tools/](tools/) | Linux 和 ARM64 构建入口，以及显影对照、火线诊断、抓包分析和板端维护工具。 |
| [docs/](docs/) | 开发说明、机型兼容性、采集协议、显影与白平衡、板端运行和软件更新记录。 |
| [LICENSES/](LICENSES/) | 独立许可组件使用的许可证文本。项目主许可证在根目录 `LICENSE`。 |

| `modules/` 子目录 | 内容 |
| --- | --- |
| [appliance/](modules/appliance/) | 电池、网络、显示、诊断、远程存储和相册分享等板端服务。手机和电脑使用的热点网页位于 `web/`。 |
| [storage/](modules/storage/) | 内部照片卷与 SD 卡、拍摄暂存与镜像写入、USB 只读共享及相关服务。 |
| [updater/](modules/updater/) | `.bin` 打包和校验、应用安装与回退、更新进度和健康检查。`v2/` 包含板端主机更新器及 `release-tools/` 转发入口。 |
| [white-balance/](modules/white-balance/) | QtCore 白平衡命令行模块 `phaseone-wb`，有独立的 CMake 构建入口。 |

根目录的 `Cargo.toml`、`Cargo.lock` 和 `build.rs` 管理 Rust 主程序及 C 桥接，`CMakeLists.txt` 管理 Qt 程序和测试。`build/`、`target/`、`.toolchains/` 和 `output/` 是本地构建、工具链或发布产物目录，由 `.gitignore` 排除。

## 构建和测试

真实火线采集需要 Linux、可用的 OHCI FireWire 控制器及 `firewire-ohci`、`firewire-core`。构建需要 Rust 1.85 或更新版本、C/C++17 编译器、CMake 3.16 或更新版本、Qt 5.15 或 Qt 6 的 Widgets/OpenGL 模块。Linux Qt 构建还需要 pkg-config、EGL 和 GLESv2 开发包。安装 LibRaw 开发包可以同时构建全分辨率预览工具。

```sh
cargo build --release --locked
cmake -S . -B build/qt -DCMAKE_BUILD_TYPE=Release
cmake --build build/qt --parallel
cargo test --locked
ctest --test-dir build/qt --output-on-failure
```

单独构建和测试独立 RAW 后端：

```sh
cargo test --locked --manifest-path raw-restart-20261115/backend/Cargo.toml
cargo build --release --locked --manifest-path raw-restart-20261115/backend/Cargo.toml
```

在已就绪的 Linux 板端图形会话中启动应用：

```sh
target/release/phaseone probe
PHASEONE_CLI="$PWD/target/release/phaseone" build/qt/phaseone-viewer
```

`probe` 用于确认实际设备节点及能力。显示与拍摄服务配置见 [R414 部署说明](deploy/ts1f/README.md)。macOS 可以构建 Qt 和运行离线测试。

## 构建 TS1F/R414 的 ARM64 `.bin` 更新包

以下命令从仓库根目录执行。完整发布使用 TS1F 板端或与目标板系统匹配的 ARM64 Linux 构建环境，另外需要 Python 3、LibRaw 开发包及 `file`、`readelf` 工具。Mac 上的 [tools/cross-build-arm.sh](tools/cross-build-arm.sh) 使用项目本地 Rust/Zig 工具链，生成 `target/aarch64-unknown-linux-musl/release/phaseone`。完整发布还需要 Linux ARM64 的 Qt、RAW 和白平衡程序。

### 1. 编译发布程序

[tools/build-linux.sh](tools/build-linux.sh) 编译主采集 CLI 和 Qt 应用，并执行 FireWire ABI 检查。`/usr` 适用于装有目标版 LibRaw 开发包的 Debian ARM64 环境，使用独立 SDK 时改成该 SDK 的路径。发布预览组件须链接 `libraw_r.so.20`，与包内库保持一致。

```sh
cmake -S . -B build/qt -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF -DPHASEONE_LIBRAW_ROOT=/usr
tools/build-linux.sh
test -x build/qt/phaseone-full-preview
readelf -d build/qt/phaseone-full-preview | grep -F '[libraw_r.so.20]'

cargo build --release --locked \
  --manifest-path raw-restart-20261115/backend/Cargo.toml \
  --target-dir "$PWD/build/release-raw" --bin phaseone_raw_backend
cmake -S modules/white-balance -B build/release-wb \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build/release-wb --parallel 2
```

### 2. 组装完整发布目录

用一份已验证、与目标板兼容的应用发布目录作基线。板端可以使用 `/userdata/phaseone/app/current`，在其他 ARM64 Linux 环境中把 `base` 改为已备好的发布目录。基线提供 `lib/libraw_r.so.20`、LibRaw 版权声明、开机图、校准文件及清单、采集环境配置、组件描述和与目标机匹配的更新助手。这些资源有一部分保存在本地或板端。校准数据应与实际后背匹配，资源说明见 [开发与本地资源](docs/DEVELOPMENT.md)。

以下步骤在 `build/` 新建暂存目录，复制基线的 `bin/`、`lib/`、`share/`，再放入本次编译的程序及仓库中的运行脚本和网页。将示例 `release` 改为目标机尚未使用的版本号。

```sh
release=2026.12.11-67
base=/userdata/phaseone/app/current
stage=$(mktemp -d "$PWD/build/stage-$release.XXXXXX")
cp -a "$base/bin" "$base/lib" "$base/share" "$stage/"

cmake --install build/qt --prefix "$stage"
cmake --install build/release-wb --prefix "$stage"
install -m 0755 target/release/phaseone "$stage/bin/phaseone"
install -m 0755 build/release-raw/release/phaseone_raw_backend "$stage/bin/phaseone-raw"

for helper in album-share.py battery_adc.py board-diagnostics.py display-control.py \
  photo_beep.py port_power.py power-policy.py remote_storage.py settings-service.py \
  web-control.py wifi-portal.py wifi-time-sync.py; do
  install -m 0644 "modules/appliance/$helper" "$stage/share/tools/$helper"
done
for helper in capture_spool.py mirror_capture.py photo_storage.py; do
  install -m 0644 "modules/storage/$helper" "$stage/share/tools/$helper"
done
install -m 0644 tools/package_h25_iiq.py tools/restart_render_bridge.py "$stage/share/tools/"
install -m 0644 modules/appliance/web/index.html modules/appliance/web/portal.css \
  modules/appliance/web/portal.js modules/appliance/web/download.js "$stage/share/tools/web/"

file "$stage"/bin/* "$stage/lib/libraw_r.so.20"
python3 -B modules/updater/check_release.py "$stage" --with-wb
```

检查 `file` 的输出，确认发布程序和库都是 AArch64 ELF，并与目标 Linux 运行时匹配。打包工具会生成新的根目录 `manifest.json`，因此暂存目录只需准备 `bin/`、`lib/` 和 `share/`。库文件须为普通文件，打包器会拒绝符号链接。

### 3. 生成并校验 `.bin`

正式打包入口是 [modules/updater/software_update.py](modules/updater/software_update.py)。它会检查完整组件，写入版本、UTC 构建时间和 SHA-256，目标板和架构为 `ts1f-r414` / `aarch64`。

```sh
package="output/updates/DigiBack-Carrier-$release-ARM64.bin"
python3 -B modules/updater/software_update.py pack "$stage" "$package" "$release"
python3 -B modules/updater/software_update.py verify-file "$package"
```

校验通过后，将 `.bin` 放入 SD 卡根目录或 `updates/`，在板端进入「设置 → 系统 → 软件更新」读取 SD 卡，选择更新包并安装。这个流程更新应用程序，板卡系统、内核和引导程序由部署流程维护。[更新与回退说明](modules/updater/README.md)

## 参考资料

- [本地资源和测试](docs/DEVELOPMENT.md)
- [软件更新格式](modules/updater/README.md)
- [Enhanced 协议完成度](docs/C1_ENHANCED_PROTOCOL_MODULE_20261118.md)

## 开源许可证

本项目的原创软件源码和文档采用 [GNU General Public License v3.0](LICENSE)（`GPL-3.0-only`）。分发该许可证涵盖的软件或修改版时，须遵守 GPLv3，并按照许可证提供对应源码。

已有独立许可声明的文件沿用其声明。RK808 RTC 驱动和 DSI 诊断内核模块采用 [GPL-2.0-only](LICENSES/GPL-2.0-only.txt)，针对 Linux 和 U-Boot 的补丁按各自上游文件的许可分发。Phase One 和 Capture One 是各自权利人的商标，本项目是独立开发项目。
