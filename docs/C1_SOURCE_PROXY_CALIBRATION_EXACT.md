# LightPhase original source calibration and AWB proxy

2026-10-28. This follows `C1_AWB_EXACT_FOLLOWUP.md`. Same-proxy AWB agreement does not establish same-RAW Capture One output agreement.

## Original artifacts and execution boundary

ImgCoreDll.dll SHA256 `8dc3788fa14ec1c1f3fee552a0a2d2a358aeeba807d4cfe3c9da87815937fe62`, matched public PDB inventory `evidence/c1-color/native/pdb-publics.json`. Probes map its original PE sections in a disposable x64 Rosetta process, never modify the DLL on disk and never call DLLMain. Host substitutes are explicitly limited to allocation, bitmap accessors, timing and serial OpenMP execution. The isolated native math executes original machine code.

All new evidence is under `evidence/c1-color/proxy-exact-20261028`. `native-calibration-probe.c` and `native-proxy-probe.c` retain the exact harnesses. Full-DLL REA native decompilation timed out after 900 seconds. A focused ApplyCalibration native slice subsequently decompiled successfully (`rea-slice/apply-decompile.json`, Evidence `ev_6122ef6d7a4f2b6f8019a3498cd0e2b222fa4fe73806d93d68814c2652471d85`); its exact slice SHA256 is `7589663aa48ff415e53226b687bca5dd27e1d55e1460231cfbcae117d4b278bf`. Managed REA inspection succeeded and its complete retained records are in `managed-rea/export4.json`. Annotated native disassembly is supplementary exact-byte evidence, not a claim to have executed all of StaticCalibration::Run.

## Proxy source and original default size

The original `CTileExecutionManager::CreateFileProxy` at `0x180ccda90` obtains the raw object's maximum crop width/height, computes scale from requested long edge, caps that scale at 0.5 when requested resolution <= 2880, and rounds the resulting dimensions. Its base preview is distinct from the IIQ embedded 512-pixel thumbnail.

REA managed evidence finds `ProxyCreate.StartThread` calling `ApplicationSettings.get_PreviewSizeInPx`. That getter reads `SettingsBase["PreviewSizeInPx"]`; the property is `0x1700113b` in CaptureOne.exe. Its `DefaultSettingValueAttribute` (`MemberRef 0x0a001991`) has exact blob `01 00 04 32 35 36 30 00 00`, i.e. default **2560**. It is a user-scoped setting and can be overridden. `read_preview_setting_attribute.py` independently reads the property and attributes without loading a CLR. The default for this LightPhase is consequently **1528 x 1016** from a 3056 x 2032 maximum crop.

`GetAutoWhiteBalanceV2012` obtains the base `CCacheProxyPreview` image at offset +24 after quality-2 acquisition. The separate `getBestPreviewLevel` mechanism does not prove that this AWB call consumes a reduced 512-pixel level.

## Physical crop: why the earlier x=34 candidate was wrong

The supplied original IIQ tags are raw 3120x2060, activeLeft=22, activeTop=5, activeWidth=3072, activeHeight=2048. The LightPhase raw virtual `GetActiveLeftOffset` returns 26 for this legacy layout. That raw getter must **not** replace the decoder's bitmap coordinates.

The complete path is:

1. `CPhaseOneImageRep::GetBitmapImageFromFile` (`0x180612070`) passes maximum crop offsets 8/8 and dimensions 3056/2032 into `CPhaseOneDecoder::DecodeRawImageData`.
2. `DecodeRawImageData` (`0x180608960`) reads **tags 0x10a/0x10b directly**, i.e. 22/5. It passes those into `DecodeScrambledRawImageData` (`0x180608f20`) for this sample's raw format 0.
3. `POBitmapImageRep` constructor (`0x180721b30`) and `init` (`0x180722310`) store those active offsets into bitmap +52/+48. Frame padding is separate.
4. `setSourceFromPOBitmap` (`0x180ce1840`) adds bitmap active offsets and maximum crop offsets. The Phase One branch creates an active reference plus an inner region at 8/8. `CreateBaseProxy::Run` reads that inner top-left.

Thus the default source ROI in the original decoded sensor coordinate system is **[30,13,3056,2032]**, not the preliminary [34,13,...] candidate and not the application's wider LibRaw-derived JPEG crop. `lightPhaseNativeProxyGeometry` exposes this recovered default while leaving full-resolution JPEG crop policy to the caller.

## CFA evidence

Original `CPhaseOneImageRep::GetCFAPattern` at `0x180611c90` was directly executed. It returns 2x2 values `[0,1;1,2]`, the original worker's R,G/G,B ordering. It is a constant function. `CreateBaseProxy::Run` uses the maximum-crop offsets' parity for the Phase One branch; both offsets are 8, hence the ROI remains **RGGB**. Combined with odd physical top=13 this corresponds to **global GBRG**. This establishes original channel interpretation, but does not independently prove live FireWire transport row arrangement; that remains a separate acquisition question.

The first worker comparison manually supplied the application's GBRG source offsets. Its scope is therefore the resampler formula, not decoder selection. Original AVX2 worker `0x1808408dc` and LightPhase SSE worker `0x180842911` both reproduced all **523,776 channel values** of the application's 512x341 RGB16 area proxy exactly (zero unequal values, zero maximum error). See `original-worker-comparison.json`. A further comparison on the corrected [30,13] factory-cache source at the actual default **1528x1016** size matches all **4,657,344 RGB16 channel values** exactly; see `default-proxy-comparison.json` and `native-proxy-default-compare.cpp`.

## Calibration is upstream of CreateBaseProxy

`SetSourceFromQuality` (`0x180cea250`) calls `acquireRawData`, `setSourceFromPOBitmap`, then (raw virtual +2200 permits it) `calibrateBayerData` (`0x180ce1280`). The latter constructs `CImgOpStaticCalibration`, initializes calibration data, calls SetParameters, and runs on the source buffer in-place. A chain containing only `CreateBaseProxy` does not mean this source was uncalibrated.

`initializeCalibrationData` (`0x180cf3f90`) obtains raw calibration data for quality 2, then calls `CCalibrationData::SetData` (`0x18076a790`). Direct original constructor+SetData execution on this unit's 395,748-byte 0x110 succeeds. It decodes six luma grids and one each of red/blue chroma grids. `native-calibration-object.bin.grids` contains the source-independent decoded headers and Q13 values, not pixel values from a photograph.

The serial is **BB010542** and calibration blob SHA256 is **e2562ac312d0fde38d39707ee71ab6851786ac49416dba26b943db3b8a4969f0**. These are required together for production use.

### Default cached path versus diagnostic direct path

`CreateFlag(0,2)` returns `0x7fdfb`. In the chroma portion of Run, the direct `ChromaCalibration` branch is selected only when object +1000298 is true. `DecodeProcessingOptionsFromNameAndPath` (`0x180b38200`) sets that flag for the filename diagnostic token **P1#RAW-CHM#**. The ordinary branch instead runs `CalculateCalibration` (`0x180b77af0`) / `ApplyCalibration` (`0x180b79aa0`); it combines compatible grids and clears the later independent luma flag. Consequently the earlier directly executed Chroma→Luma experiment is a useful branch comparison, not proof of the default pipeline.

The implemented default cache is generated by original `CalculateCalibration(bitmap,cache,true)`, with a 3072x2048 map initialized to 8192, BG2=false, bitmap active origin [22,5]. Its SHA256 is **eabf3a6b67e05bc33d5a8fac77e0e407c8f48f048dd132115dcdf2ae2a1bc50c**. Rebuilding the cache with a real RAW and with unrelated zero/constant/full-range synthetic data yields the exact same bytes, proving source independence. Changing host frame padding also yields the same cache and native output. Both values of CalculateCalibration's fourth boolean yield the same cache and output for this unit (the decoded G2-grid counts are zero); this boolean is not evidence for universal BG2 behavior.

This is the original program's own static calibration cache, not a baked photographic result. `qt/bb010542_calibration_cache.inc` stores it losslessly using row-minus-two prediction and Qt compression. The implementation checks its canonical uncompressed SHA256 before use.

Original Apply computes `min(65535, (input * gainQ13 + 4096) >> 13)` at the active 3072x2048 region, leaving the other sensor pixels untouched. Original machine code and the port match all **6,427,200 sensor samples** of the synthetic validation frame exactly, including zero, saturation and the full input-level range. Native output SHA256 is `0667ccabfc2ee4b66951edcc7f7d6731d6b3a1357a83d59bed85f00192a047fc`. `tests/source_calibration.cpp` recreates the input analytically, checks that independent original-output digest and tests serial/SHA/enable guards.

The new `applyLightPhaseSourceCalibration` input is explicitly **already black-corrected full sensor U16**; it performs no further black subtraction. This reproduces the cache stage only. Full native BlackClamp/BlackClean, matched dark/row correction, 0x400 defect/column/spot repair, G2 and other conditional operations are not claimed reproduced, and the runtime report lists those limitations.

## Effect on the actual ISO50 frame

For raw SHA256 `fff70f9a3d295ed471ad3315a97249589ee0d16f2c6a7cb5d1ab0ee90634029b`, retaining the application's optical-edge black correction then using original default cache Apply, the recovered [30,13,...] ROI and original full AWB yields:

| RGB16 proxy | Original complete AWB R,G,B |
|---|---|
| 512x340 | 1.305134535, 1, 1.186214805 |
| 1528x1016 default | 1.270901799, 1, 1.149926305 |

Full-image CFA median calibration ratios are [00=.997075, 01=.998428, 10=.998899, 11=.997279], with P10..P90 approximately .975..1.027. No hidden 20% global red/blue scale appears in this factory cache. Details are in `iso50-native-default-cache-awb.json`. This stage is necessary for fidelity but does not by itself resolve the observed cool/cyan result. No claim is made that the original AWB is guaranteed neutral on this scene, nor that all remaining source differences have been excluded.

## Actual automatic WB entry

REA managed `AutoAdjustHelper.CalculateAutoAdjustments` (`CaptureOne.exe MethodDef 0x06002297`, IL2054) invokes the `db.a(processingSettings, out ColorRGB)` signature; Common MethodDef `0x06000af4` is its unique match and calls `l.ICP_GetAutoWhiteBalance` (`0x06000bb2`). Native `ICP_GetAutoWhiteBalance` → `CImgCore::GetAutoWhiteBalance` (`0x1808d1480`) translates settings then directly calls V2012 (`0x180ce63d0`). The Ex export directly reaches the same method. No LightPhase-specific old-AWB selection appears along this actual API path. Subsequent setting assignment and ApplyWhiteBalance are audited separately by the output-pipeline investigation.
