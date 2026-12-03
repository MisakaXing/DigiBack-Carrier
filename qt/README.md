# Qt viewer and GPU RAW development

Build independently of the Rust CLI:

```sh
cmake -S . -B build/qt -DCMAKE_PREFIX_PATH=/opt/homebrew/opt/qt -DCMAKE_BUILD_TYPE=Release
cmake --build build/qt -j4
PHASEONE_CLI="$PWD/target/release/phaseone" build/qt/phaseone-viewer
```

On Linux ARM install Qt 5/6 development packages including Widgets/OpenGL, an EGL/GLES3 or desktop OpenGL 3.3 driver, and run within the machine's graphical session. Qt does not bundle a hardware driver. ARM defaults to GLES3, with a desktop OpenGL context fallback. macOS uses a core desktop context. Qt 6 / Apple M3 Pro and Qt 6.8.2 / Mali-T860 (RK3399, Panfrost) have been tested. Qt 5 remains unverified. Linux also links EGL/GLES development libraries.

The UI executes `probe`, `set-iso`, and `capture` asynchronously through QProcess. It rejects ISO/capture for devices without `supported:true`. The receiving status asks the user to wait for `armed` before waking/releasing the camera. Cancel sends SIGTERM and waits for the Rust process to finish recovery. It never escalates automatically to SIGKILL. After successful RAW transfer, a separate process develops and encodes the JPEG so the UI stays responsive.

Offline rendering accepts `meta.json` plus the relative `raw_file` as little-endian uint16 Bayer samples:

```sh
build/qt/phaseone-viewer --render artifacts/reference-15739/meta.json --output artifacts/reference-15739/gpu-full.jpg
build/qt/phaseone-viewer --self-test build/qt/selftest
build/qt/phaseone-viewer --preview artifacts/reference-15739/gpu-full.jpg
```

Required metadata: `raw_width`, `raw_height`, `crop:[x,y,w,h]` with a one-pixel surrounding margin, `cfa` (GBRG/RGGB/GRBG/BGGR), `raw_file`, and nine row-major `color_matrix` values mapping camera linear RGB to ROMM. `white_level` defaults to 65532. Only `black_correction:true` **and** `live_bb01:true` **and** a 3120×2060 sensor enable estimated optical-black subtraction. Previously processed factory IIQ samples must use `live_bb01:false,black_correction:false`. This viewer does not decode IIQ itself.

CPU preparation estimates smoothed same-parity optical-black rows. The UI defaults to recovered LightPhase V2012 white-balance math, with original preset/temperature controls and alternative GI/gray methods. The native algorithm retains its original prior behavior for low-signal inputs; report confidence separately from its returned gains. Generic rendering also computes a bounded exposure scale; automatic brightening cannot exceed 8×. The GPU receives an R16UI sensor texture and a per-row black texture, performs full-resolution bilinear demosaic in original sensor CFA coordinates, WB, common highlight clipping, camera→ROMM→linear sRGB, and the sRGB curve into an RGBA8 FBO. Qt reads back the full crop and encodes JPEG quality 95 on the CPU. Software renderers identified as llvmpipe/softpipe/software/SwiftShader are rejected. GPU JPEG entropy encoding is not implemented.

Rendering writes a same-name `.json` report with source sensor SHA256, original metadata path/note, crop, dimensions, WB, black method, signal level, actual renderer/vendor/API, timing, and JPEG encoder. `--self-test` checks WB gains, gray/highlight neutrality, odd crop GBRG coordinates, image orientation, a full 3072×2047 BB01 crop with optical-black estimation, and low-signal behavior. It fails explicitly if a hardware GL context cannot be used. `--snapshot PATH` saves only this app's widget, optionally combined with `--preview JPEG`.

The default generic output retains bilinear interpolation and estimated optical black. The explicit c1-lightphase mode adds original ICC profiles and the validated legacy LUT/CMM parameters, using RGB16 intermediate data. Original matched-dark, full source calibration and demosaic are still being checked; matching the isolated AWB mathematics does not establish same-RAW final-image equivalence. The existing reference-15739 result is a previous factory IIQ, not an ARM test capture.

Linux EGLFS uses a separate native surfaceless EGL worker for GPU development, while the UI retains DRM master. See the [R414 deployment guide](../deploy/ts1f/README.md), [local color resources](../docs/DEVELOPMENT.md) and [white balance algorithms/options](../docs/WHITE_BALANCE.md). The viewer supports algorithm selection, redeveloping an existing frame, and clicking a known neutral surface, including after preview rotation. `--wb R,G,B` and `--neutral-box x,y,w,h` apply only to development; source RAW remains unchanged. `--snapshot PATH --keep-open` records this app and leaves it running.

Linux now starts a persistent `phaseone listen` process after discovery. It repeats the validated per-frame transfer handshake and rearms automatically, while a separate QProcess consumes a JPEG development queue. The experimental always-enabled unframed DMA ring failed actual camera validation and was removed. Idle has no timeout. Pause and ISO changes stop the listener with SIGTERM and wait for restoration. Use `--paused` for offline mode. See [continuous capture](../docs/CONTINUOUS_CAPTURE.md) for startup service and actual test evidence.

### ISO startup and keyboard operation (2026-10-28)

A new viewer session selects ISO 50 even if discovery reports that the back was
left at ISO 100. Before the receiver starts, the viewer runs `set-iso` and waits
for its successful exit/readback. A failed ISO operation leaves reception stopped.
After the user applies another ISO, receiver retries and pause/resume keep that
selection. `--capture-iso 100` explicitly overrides the initial 50 selection.
White balance and display controls do not restart the receiver.

Tab / Shift+Tab follow the visible control order and skip disabled controls.
Combo boxes and spin boxes use their normal arrow keys. Enter or Space activates
a focused button. The page also shows these shortcuts:

| Key | Action |
| --- | --- |
| Ctrl+I | Focus ISO; select with arrows, then Tab and Enter to apply |
| Ctrl+B | Focus the white-balance preset |
| Ctrl+Space | Pause or resume continuous reception |
| Ctrl+Enter | Redevelop the current RAW |
| Ctrl+0 / Ctrl+1 | Fit image / actual pixel size |
| Ctrl+R | Rotate the preview 90 degrees |
| Ctrl+G | Pick a neutral surface using a visible crosshair |
| F11 | Toggle full screen |

In neutral picking, arrows move the crosshair by 16 display pixels; Shift+arrows
move by one pixel. Enter confirms the point and Escape cancels. A mouse click
can also confirm a point. Ordinary text/numeric editing keys retain their normal
meaning; receiver control uses the explicit Ctrl+Space combination.

The isolated keyboard/backend test needs no physical back or GPU rendering:

```sh
python3 tools/build-wb-ui-test.py --build-dir build/qt \
  --source tests/keyboard_ui.cpp --output build/qt/phaseone-keyboard-test
QT_QPA_PLATFORM=offscreen build/qt/phaseone-keyboard-test keyboard-report.json
```

It verifies the real command order against a mock backend that reports ISO100,
ISO changes and pause/resume through key events, failure of the initial ISO
write, Tab/Shift+Tab, preset arrows, button Enter/Space, preview shortcuts and
keyboard neutral picking. ARM hardware/keyboard testing remains separate.

### Mouse preview controls (2026-10-28)

The preview now supports wheel zoom centred on the pointer, from 5% to 800%.
Drag with the left mouse button to pan when scrollbars are present; double-click
to fit the image. The right-click menu provides fit, 100%, rotation, neutral-point
picking and redeveloping. Fit/100% buttons and keyboard shortcuts share the same
zoom state. Native controls retain their usual mouse operation.

In neutral-point mode, left click confirms the selected surface instead of
starting a drag. The keyboard crosshair remains available. The cursor stays
visible and changes between arrow, open/closed hand and crosshair. The preview
paints the original image through the visible viewport, avoiding allocation of
a huge 800% bitmap on the ARM machine.

```sh
python3 tools/build-wb-ui-test.py --build-dir build/qt \
  --source tests/mouse_ui.cpp --output build/qt/phaseone-mouse-test
QT_QPA_PLATFORM=offscreen build/qt/phaseone-mouse-test mouse-report.json
```


2026-10-28 ARM deployment update: persisted UI options now select `c1-lightphase` after a same-RAW comparison showed stronger cyan in the generic matrix-only output. The generic developer remains selectable. The C1 branch is still under validation: native AWB, source Q13 map, default proxy geometry, main LUT, matrix and CMM have targeted original-code comparisons, while full demosaic/highlight/detail and final exported-image equivalence remain incomplete. This is a deployment setting; the library/API generic fallback is unchanged.

The final ARM setting now selects `c1-lightphase-v9`. This separate engine900 branch uses an RGBA32F GPU attachment, preserves signed/above-one matrix outputs, evaluates original FilmV9 endpoint extrapolation and default gamma, and quantizes only for RGB16 ICC input. Mac and Mali GPU signed-range fixtures passed; native Film/Gamma fixtures passed582 comparisons. The legacy branch remains available. Detailed evidence/remaining limits: `docs/C1_V9_FLOAT_PIPELINE_20261028.md`.
