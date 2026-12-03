# Display-independent white balance module

`phaseone-wb` exposes the existing camera-specific Capture One 9 mathematical
reconstruction through a versioned JSON interface. It links QtCore only, starts
no window server, reads no camera registers, writes no image, and exits after
one request. The UI and this module share `qt/white_balance.cpp` and the same
factory catalogue; no second approximate algorithm was introduced.

Build and test:

```sh
cmake -S modules/white-balance -B build/wb-module -DCMAKE_BUILD_TYPE=Release
cmake --build build/wb-module -j2
ctest --test-dir build/wb-module --output-on-failure
```

Send one JSON object on stdin, terminated by EOF. Stdout is one JSON object;
exit 0 means success, exit 1 has `error`. Requests are limited to 1 MiB. A Rust
caller can launch the release-relative executable with piped stdin/stdout.
Prefer passing the verified numeric model ID plus original file Make/Model
when a variant is ambiguous. No unknown model is silently assigned LightPhase.

Examples:

```json
{"schema_version":1,"operation":"presets","model_id":80}
```

```json
{"schema_version":1,"operation":"kelvin","model_id":80,"kelvin":5500,"tint":0}
```

```json
{"schema_version":1,"operation":"auto","model_id":80,"input_domain":"linear-camera-rgb16-before-wb","width":512,"height":341,"rgb16le_file":"/userdata/phaseone/work/proxy.rgb16le","iso":50,"exposure_seconds":0.0666667}
```

Operations: `catalog`, `resolve`, `presets`, `preset`, `kelvin`, `temperature`,
`auto`, `calibration`. The `calibration` operation only reads the carrier and does
not require a model. Other operations except `catalog` accept `model_id`, `model`, `file_make`, and
`file_model`. `preset` requires `preset`; `temperature` requires
`camera_rgb_gains` with three positive numbers. Auto accepts optional
`reference_gains`, `f_number`, `exposure_seconds`, `iso`, `flash_fired` (-1
unknown, 0 no, 1 yes). Leave unknown mechanical-aperture metadata absent.

The Auto proxy must be little-endian interleaved RGB16 in linear camera space,
**before photographic WB, colour matrix, film or output ICC**. It is not a JPEG,
sRGB image, packed Bayer stream or white-level-normalized display image. Exact
file length must equal width × height × 6. The bounded API permits at most
4,500,000 pixels; this is a resource limit, not an original C1 algorithm claim.

Results include both the estimator's `camera_rgb_gains` and
`render_gains_min_normalized` for the separately verified default render
parameter convention. Use only the relevant result once. The output retains
model identity, source DLL SHA, confidence and source-proxy limitations.

Per-body temperature calibration is supported in module 1.1.0. Pass an absolute
`calibration_file` pointing to the device-downloaded CAF or an original IIQ,
plus `expected_serial` and `expected_calibration_sha256` from capture metadata.
The SHA is of the CAF blob (IIQ tag 0x110), not the enclosing IIQ. Both byte orders
are supported for CAF. Version-4 tag 0x414 floats at payload +76/+80 take
precedence over tag 0x41c; absence of both retains the factory constructor's
[1,1]. Serial, bounds, relevant duplicates, finite scales and optional digest
are checked. Wrong serial/hash is rejected rather than mixing two bodies.

```json
{"schema_version":1,"operation":"presets","model_id":80,"calibration_file":"/userdata/phaseone/calibration/CC001454.bin","expected_serial":"CC001454"}
```

`calibration` also returns IIQ tag 0x107 as-shot gains when present. Auto uses
that reference if no explicit `reference_gains` is supplied. As-shot is already
in camera domain and is not multiplied by the body scales again. Alternatively,
`per_body_red_blue_scales: [1.3,0.7]` supplies explicit factors, mutually exclusive
with `calibration_file`; it makes no serial-verification claim. Missing both
inputs retains backward-compatible unity processing and explicitly reports
`unit-assumption-no-calibration-supplied`, not a verified calibration.

Forward Kelvin multiplies R/B before native clipping; the inverse divides
before native clipping. Named non-shot priors and Auto's converter calls use
the same factors. Non-unit tests execute the original isolated x64 converter
and Auto instructions for 33,560 conversions and 512 scenes. The Qt renderer
reads the same calibration via frame metadata `calibration_fullblob`, `serial`
and `calibration_sha256`; calibrated manual/as-shot gains are not reapplied.

LP/H25 mathematics have original-instruction regression fixtures. Other
resolved models use their original tables with shared mathematics; full-scene
runtime comparisons are not established. The module intentionally always
reports `whole_image_capture_one_equivalence: false`. Full output depends on
source calibration, proxy construction, demosaic, ICC/film and other stages.

Deployment: include this executable and its QtCore runtime in the same versioned
application release as the UI. The schema and module version are independent
of kernel/board firmware; validate before switching the application's current
release. This directory does not implement package installation or rollback.
