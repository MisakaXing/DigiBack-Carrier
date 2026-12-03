# TS1F R414 bring-up

2026-11-07 first on-device build. The supplied hardware manual is preserved in R414-interface-manual.md. TASKS.md retains the complete remaining scope.

The current board runs Debian 12 and kernel 6.1.141. VIA VT6315N 1106:3403 binds firewire_ohci with quirks 0x11. The existing /etc/modules-load.d/ts1f-firewire.conf loads the matching module from /lib/modules/6.1.141/extra. The Rust cdev transport runs unchanged at the FireWire ABI level. LightPhase BB010542 now enumerates, calibration identity matches the cache and ISO50 arms. Complete LightPhase RAW/GPU JPEG frames have been received, including a four-frame controlled run. Subsequent reboot and second-frame tests still reproduced zero-byte captures and bus resets; stable reception remains unresolved.

The ARM64 Rust executable lives at /userdata/phaseone/bin/phaseone. Qt5 builds from /userdata/phaseone/source into /userdata/phaseone/build. Matching Debian Qt5 development files were extracted into /userdata/phaseone/qt-sdk rather than replacing runtime libraries. The cross-build entry point is tools/cross-build-arm.sh. Serial transfer tools verify SHA256 and preserve source permissions.

phaseone-ts1f.service currently uses the existing X11 desktop on HDMI, 1920x1080. Its render workers use xcb/EGL on Mali-G52. The original Mesa surfaceless EGL path remains the default for the ROCK Pi environment. New photos, calibration and settings are directed to /userdata/phaseone. The 1GB swap file is registered in /etc/fstab. The previous fstab is backed up at /userdata/phaseone/fstab.before.

The native GPU self-test passed 11 checks across eight renders, including a full-size LightPhase fixture. The touch shell tests check the 3:2 preview, reparented ISO/WB controls and the history callback. Physical GT911 touch remains pending. Actual LightPhase frames have passed controlled trials, but later capture regressions remain open. The first image and settings-page screenshots are actual captures from the new board, under evidence/ts1f-20261107/arm.

## GPIO correction

The running stock device tree used GPIO3_D4 as an always-on usb20-3v3 output. The real node/phandle was verified before unbinding that regulator and setting D4 to input. No other DT supply consumer references this regulator on the observed tree.

r414-safe-inputs.dtso is a minimal boot patch for the exact observed tree. It disables /regulators/usb20-3v3 and requests C6/D4 as input-only GPIO hogs. It compiled and merged successfully against /sys/firmware/fdt. The DTBO is installed in /boot/overlays and appended to overlays= in /boot/ubootEnv.txt. The 2026-11-07 reboot verified both GPIO118/C6 and GPIO124/D4 as input hogs. The previous file is /userdata/phaseone/ubootEnv.before. Restore that file and sync to remove the pending boot overlay.

This patch does not resolve the physical 3.3V pullups on a 1.8V IO domain. The user confirmed this hardware issue remains. R1011 feeds C6, R1707 feeds D4. C6 reports FireWire port power-good and D4 reports BQ25792 interrupts. Electrical compatibility must be resolved before these status inputs are used for power/charging control.

## RTC

The R414 production BOM lists BT1501 and R1501 for the RK809 backup supply. The TaiShan 1F core schematic shows the RK809 `VCC_RTC` connection, and the vendor's full-feature carrier schematic places the HYM8563S.1. The live vendor tree carries this carrier's `/i2c@fdd40000/hym8563@51` declaration. This board's kernel has the HYM8563 driver enabled and the RK808/RK809 RTC driver disabled.

`r414-disable-hym8563.dtso` disables only the unpopulated external RTC node in the R414 device tree. The overlay is intended for the R414 carrier. RK809 timekeeping requires a kernel with `CONFIG_RTC_DRV_RK808`.

## Remaining board integration

The full R414 device tree remains pending. Stock nodes still occupy A5 as speaker control and D3 as an old DSI supply. A4 must become the panel 5V enable, D3 the 1.8V panel reset, A2/A5 the GT911 reset/interrupt. The actual board currently exposes HDMI, no GT911 input device, no backlight class and no power_supply devices.

The HX8399-C vendor initialization sequence must be obtained and bound to DSI1 with the documented native 1080x1920 mode. Landscape rotation must match touch coordinates. BQ25792, PD isolation, controlled FireWire C7/PG recovery, buzzer, Wi-Fi, PMIC keys/RTC and storage export remain on TASKS.md. The hardware configuration records 3S batteries and a total charging limit of 1A. No charger register initialization has been performed in this bring-up.

## EEPROM-less VT6315 GUID trial

`ohci-guid-fallback.patch` adds an opt-in `guid` module parameter, used only for a VIA VT6315 whose hardware GUID is zero. It writes both GUID registers before link enable and refuses initialization if they do not read back. Existing nonzero hardware GUIDs are preserved. The tested build uses the board's matching 6.1.141 headers; this is a local board initialization patch, not an upstream kernel fix. It has received complete camera frames, but has not solved every capture/reset failure.

The VT6315N preliminary 1.0 data sheet (pp.29, hardware GUID registers) requires those fields before link enable and explicitly describes EEPROM-less operation. Source: https://spacehopper.org/mirrors/ftp.vtbridge.org/Docs/1394/DS_VT6315N_100_CCPL.pdf . A zero host GUID is a confirmed initialization defect; its causal relationship to the missing images remains unproven.

Initially the user explicitly approved single boot trials on 2026-11-07. Later, after four complete captures, the user explicitly approved permanent installation and reboot verification. Original module: `/userdata/phaseone/backups/guid/firewire-ohci.ko`, SHA256 `f6c5b5a68aa88603e4c1b0e13be71df3c564e9295c96db118b29afed33e1d0d0`. Trial module SHA256: `c928400980a0eebe2f2cd369a15eeb28ad2311a5c28eebc606bdcf5f7b29be1a`. `phaseone-guid-trial-rollback.service` restores the original **on-disk** module and removes the trial modprobe file after 55 seconds; it never hot-unloads a module and does not restore the running kernel after a probe stall. The unchanged original module returns at the following boot. Do not treat this protection as guaranteed recovery from a kernel hang.


## Current deployment and isolated RX experiment

The GUID module above is now the installed boot default; the one-boot rollback service is disabled.
The original backup remains available. `guid=0x96ca152ae9cb276e debug=0` is the persistent configuration.
Temporary passive debug settings during diagnosis do not replace the module. See
`docs/TS1F_REBOOT_ROM_BUSY_20261107.md` for successful and failed restart outcomes.

`15-firewire-power-request.conf` restores the documented C7 request at service start. It does not
verify actual port voltage or repair C6/D4 voltage compatibility. `25-display-ready.conf` disables
DPMS/screensaver and invokes a bounded foreground recovery helper; the delayed-greeter correction
has passed a live X-server regression check, with its next full boot check still pending.

The production CLI is `/userdata/phaseone/bin/phaseone` (SHAb829d115… after the local topology-generation guard); `phaseone.before-local-generation` retains SHA6c0aa9…. An independent
`phaseone.rx-context-reuse` candidate is selected only by a runtime `/run/systemd/system` drop-in.
Its runtime selection has been removed after a first-frame failure; the retention step was not exercised. The source is isolated under `artifacts/ts1f-rx-context-reuse/`, and is not in the production bridge. It experimentally retains the stopped host RX context after a complete BB01 frame; camera
single-frame TS handshake, 100ms shutdown and 5-second rearm remain unchanged. It is not a proven
Capture One kernel-driver reconstruction and is not a boot default. Offline tests passed;
physical validation did not establish its effect. Current reception is paused. See `docs/TS1F_RX_CONTEXT_REUSE_EXPERIMENT_20261107.md`.


The installed local generation guard queries only cached Linux GET_INFO metadata (no camera CSR/PHY
polling). It closes the reset-notification blind spot during failed ROM refresh and rejects further
old-generation restores after RCODE_GENERATION. It does not fix the back's initial reset or 9W hang.
Evidence, validation and rollback are in `docs/TS1F_LOCAL_GENERATION_GUARD_20261107.md`.
