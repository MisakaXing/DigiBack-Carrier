# Capture One 9 数码后背色彩资源

资源来自本地解包的 Windows Capture One Pro 9.0.1。`manifest.json` 记录安装程序、`CaptureOne.exe`、`ImgCoreDll.dll` 和所有资源的 SHA-256。ICC 和 `.fcrv` 均按原字节保存。

| 原目录 | 已收录 | 用途 |
| --- | ---: | --- |
| `Color Profiles/DB` | 310 个，44 个文件名前缀组 | 常规数码后背输入 ICC |
| `Color Profiles/CH` | 59 个，12 个文件名前缀组 | 文物与平面作品复制用的指定灯光输入 ICC |
| `Color Profiles/Common` | 1 个 | Capture One 附带的 sRGB 输出 ICC |
| `Film Curves` | 2 个 | P25 的 Auto 与 Film Standard 原始曲线 |

`groups` 按 `Color Profiles/DB` 原文件名前缀索引。每个条目的 `name` 是前缀后的配置名称，`path` 是相对本目录的路径，`description` 来自 ICC 内部 `desc` 标签。`supplemental_groups` 单独存放 CH 配置。ICC 的 `P1FC` 曲线名称在存在时以 `film_curve_override` 记录。输入空间及配置文件连接空间均通过 ICC 文件头核验。

安装包内个别 ICC 在不同型号名下具有相同的原始字节，例如 IQ3 60MP 与 IQ260 的对应文件。`byte_identical_input_profiles` 记录这些对应路径。选择配置时以原包提供的型号文件名为索引，原始 `desc` 包含共享配置的内部名称。

`bindings` 使用后背的提供者、型号编号和明确的文件型号变体。共有 41 条资源绑定记录，覆盖 P、IQ 及已明确匹配的 Credo、Mamiya 等型号。共享硬件 ID 的 P30 两种变体需继续由已核验的文件型号选择。IQ240、IQ3 100MP、IQ3 60MP Achromatic 和 Credo 40 在本次 DB/CH 搜索范围缺少同名专用 ICC。Credo 60 和 80 只收录了 CH 照明专用资源。

LeafLF2、LeafLF3、LeafLF4、MamiyaLF2 和 MamiyaLF3 资源已保留。已另行核对 Capture One 的 [P、IQ 和 Leaf 原厂默认 ICC 与曲线](../../evidence/p25-captureone-rea-20261123/capture-one-9-p-iq-leaf-defaults.json)。例如 Credo 40/60/80 默认使用 LeafLF3 Product 5，配各自 Auto 曲线。Aptus、AFi 的具体原片内嵌色彩数据仍需样片验证。未确定的型号和前缀集中在 `unresolved_models`、`unbound_groups`。这些匹配记录属于静态资源和配置核验。

## P25

`phase-one-csr` 型号 ID `0x52` 指向 `PhaseOneP25`。该组有 Generic、Generic - Easy Gray、Outdoor Daylight、Portrait Natural、Product Flash、Product Tungsten 六个原版 ICC。P25+ 使用自己的 `PhaseOneP25+` 组。P25 的六个文件皆为 RGB 输入、Lab PCS，均无 `P1FC` 曲线覆盖标签。

`curves.PhaseOneP25` 保存原 FCRV v4 的九对 `knots_u32`、描述、flags、`flow_adjust`、`sensor_type` 和 `product_id`。两份原始资源的控制点相同，Auto flags 为 35，Film Standard 为 3。资源中的 `flow_adjust` 为 1.4179999828338623，`sensor_type` 为 `0x022000ce`，`product_id` 为 `0x52`。原厂现代配置使用 Product Flash ICC、Auto 曲线与 `sensorRangeGain=1.065`，Classic 改用 Film Standard。详见 [P25 REA 证据](../../docs/P25_CAPTUREONE_REA_20261123.md)、[原厂 Film/Gamma 证据](../../docs/C1_ENGINE900_FILM_GAMMA_20261028.md) 和 [FCRV 格式证据](../../docs/C1_COLOR_RESOURCES.md)。

## 核验

```sh
python3 profiles/capture-one-db/build_inventory.py
python3 profiles/capture-one-db/build_inventory.py --lcms /opt/homebrew/lib/liblcms2.dylib
```

第一条重新核验逐文件摘要、ICC 内部描述及曲线字段。第二条额外为所有 369 个输入 ICC 创建 LittleCMS RGB16→原厂 sRGB 转换，运行黑、灰、彩色和白色样本。两项均已在 Mac 通过。传到 Linux 后可将 `--lcms` 的参数换成本机 liblcms2 路径。

使用原始解包目录复建清单可执行 `build_inventory.py --app <解包目录> --installer <原安装器>`。验证阶段只需要本目录，复建型号绑定时同时读取本工程已有的型号目录。
