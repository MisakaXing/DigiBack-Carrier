# 开发与本地资源

日常板端采集入口是根目录 Cargo 工程的 `phaseone`。Qt 通过 `PHASEONE_CLI` 定位该程序。独立的 `phaseone-raw` 用于有限单帧采集和协议验证，拥有独立的 Cargo 锁定文件。固件镜像和更新包由部署、打包工具生成。工作区中已有的构建产物、测试抓包、原始固件、第三方程序和照片作为本地资料保留。

## 显影资源

启用开机画面服务时，将本地部署资源 `digiback-boot-splash.jpg` 安装到 `/usr/local/share/phaseone/boot-splash.jpg`。

没有原厂 ICC 的克隆可构建 Qt，并使用基础显影。具备使用权的本地 Capture One 色彩资源可放回 [Qt 资源清单](../qt/c1-resources.qrc) 指定的路径。LightPhase 和 sRGB 配置位于 `qt/c1-resources/`，H25 位于 `profiles/h25-icc/`，P25 位于 `profiles/capture-one-db/icc/`。路径和文件名需匹配资源清单，包括空格。复制后重新运行 CMake 配置及构建。原厂兼容的 ICC 显影运行时还需要 LittleCMS 2。

机内校准应与实际后背身份匹配。单台机身的历史工厂校准位于本地 `profiles/calibration/`、`profiles/h25-CC001454-defects.json` 和 `qt/bb010542_calibration_cache.inc`。缺少这些本地文件时，相应的历史校准不会应用。

## 测试范围

仓库包含离线协议、接收和 UI 测试。依赖原厂 ICC 或真实机身数据的对照测试，仅在所需文件存在时登记。主要依赖包括 `evidence/c1-color/` 的对照样本、`evidence/model-wb-catalog-20261104/wb-device-model-bindings.json` 和对应机身的校准。恢复文件后重新配置 CMake，再运行 CTest。实机验收需确认 PCIe/OHCI、火线等时接收、快门触发和整帧长度。

```sh
python3 -m unittest discover -s modules/updater
```
