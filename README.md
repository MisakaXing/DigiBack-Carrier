# DigiBack Carrier

DigiBack Carrier 是一个面向 Phase One FireWire 数码后背的 Linux ARM 采集终端。这个仓库包含 Rust 采集后端、Qt 触屏应用、热点网页控制和 TS1F/R414 板端系统服务。

## 功能与兼容性

- **拍摄与显影**：通过 Linux `/dev/fw*` 接收原始像素，支持单张和连续采集、ISO 和白平衡、显影及图库浏览。LightPhase BB01 和 H25 已有实机采集记录。
- **板端应用**：支持 MIPI/HDMI、Wi-Fi 和热点、手机及电脑浏览器控制、全分辨率图库预览，以及内部存储和 SD 卡的 JSON 诊断报告。
- **更新**：应用程序更新使用携带构建时间和 SHA-256 的 `.bin`，更新器先校验完整性，再切换版本。它保留上一版并在启动时执行失败恢复。
- **Enhanced**：主采集 CLI 根据后背实时能力选择 Enhanced，可保存完整的传输图像和逐张 IIB，并为已识别格式输出 IIQ。P45、P45+ 等后背的实机采集和板端图形流程待验证。[Enhanced 收图说明](docs/ENHANCED_CAPTURE.md)

## 目录

| 路径 | 内容 |
| --- | --- |
| [src/](src/) · [native/](native/) | 主采集 CLI、C FireWire 桥接和板端辅助驱动 |
| [qt/](qt/) | Qt 触屏、设置、相册、显影和诊断工具 |
| [modules/](modules/) | 板端服务、热点网页、存储、更新和白平衡 |
| [deploy/ts1f/](deploy/ts1f/) | R414 部署配置、systemd 单元、显示与 U-Boot 文件 |
| [raw-restart-20261115/backend/](raw-restart-20261115/backend/) | 独立 `phaseone-raw` 采集后端及 Enhanced 协议实验 |
| [profiles/](profiles/) · [fixtures/](fixtures/) · [tests/](tests/) | 型号和协议配置、小型测试夹具及测试代码 |
| [tools/](tools/) · [docs/](docs/) | 构建、调试工具和开发文档 |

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

## 参考资料

- [本地资源和测试](docs/DEVELOPMENT.md)
- [软件更新格式](modules/updater/README.md)
- [Enhanced 协议完成度](docs/C1_ENHANCED_PROTOCOL_MODULE_20261118.md)

## 开源许可证

本项目的原创软件源码和文档采用 [GNU General Public License v3.0](LICENSE)（`GPL-3.0-only`）。分发该许可证涵盖的软件或修改版时，须遵守 GPLv3，并按照许可证提供对应源码。

已有独立许可声明的文件沿用其声明。RK808 RTC 驱动和 DSI 诊断内核模块采用 [GPL-2.0-only](LICENSES/GPL-2.0-only.txt)，针对 Linux 和 U-Boot 的补丁按各自上游文件的许可分发。Phase One 和 Capture One 是各自权利人的商标，本项目是独立开发项目。
