# Per-board battery configuration

`/etc/phaseone/device-power.json` is the single authoritative file for this
release's battery voltage calibration and BQ charge profile. It is not part of
the Qt app or release archive. Both app update engines restrict payloads to
`bin/`, `lib/` and `share/`. A whole-disk reimage is a different operation:
back up the local file before reimaging the same board.

At service startup `battery_adc.py --configure` and `--startup` create a
mode-0600 local config once, using atomic create-if-absent. A new board
records its own identity, uncalibrated measurement (1×), and null charge
profile. A null profile makes **no VREG write**; do not assume the resulting
hardware setpoint is 12.6 V. Existing files, including corrupt, foreign,
newer or explicitly commissioned ones, are never overwritten on startup.
An unreadable hardware ID delays initialization. Both the About-screen serial
and full silicon ID digest must match; unknown/mismatched measurements are
never applied, and do not permit an upward trim.

Schema 2 contains `device_serial`, `chip_id_sha256`, `measurement` (null or
the original integer pair `reference_millivolts` / `adc_millivolts`) and
`charge_profile` (null or the charge controller's settings). Calibrating in
Qt on battery power updates only the measurement and retains other fields;
commissioning evidence for a different pair cannot authorize trim. Upgrading
after calibration does not change the file.

## Calibrated systems still running R37 or earlier

Back up the original calibration and charge files, their hashes and the
specific board's identity. Before activating the new release, with the board
in a safe maintenance state, use the checked staged helper to migrate:

    python3 <staged-helper>/battery_adc.py --migrate-device-power DISPLAY_SERIAL CHIP_SHA256 OLD_CAL_SHA256 OLD_CHARGE_SHA256

The ID digest is over its 32 lowercase hex digits, without whitespace.
A dash may substitute for a hash **only if its corresponding file does not
exist**. An existing unified file blocks migration; an unbound legacy file
blocks automatic first-boot creation. Compare both hashes to separately
collected source records; never ship one device's hashes, identity or records
in a generic image. This operation takes the normal battery lock, rechecks
both source files before creating the destination, changes no registers,
and imports no unverified trim evidence. Never force mode or chmod someone
else's configuration to make it pass the check. The original files remain
unchanged for old-firmware rollback. The *old firmware* cannot perform
identity checks and must not be used as a verified solution for cloned disks.

## Intentional factory reset (not a software update)

The UI warns that the battery voltage calibration will be reset to 1×, along
with normal user preferences. It leaves photographs, stored Wi-Fi and camera
back calibration intact. After confirmation the service checks the current
board identity, refuses to destroy a foreign/corrupt unified profile, and
passes the old applied charge profile through a dedicated safety check. A
required downward VREG correction must succeed and be read back before the
old calibration is retired; this operation must never raise VREG. If that
check fails the operation reports failure and leaves all config files intact.

Once safe, reset first commits a new local device record without calibration
or commissioning, marked as pending. Failure to write that record does not
delete either original. Only after that durable commit does it retire both
old-format files and the old runtime SoC estimate, sync the directory and
clear the marker. Partial cleanup returns an explicit error, never success;
retry or service startup finishes the same transaction. Do not roll back
before the marker is cleared. The blank fallback (no authenticated
factory charge target) is no VREG write; no particular hardware register
value should be inferred from the UI message. The next valid reading
establishes a new estimate. Rollback restores software, not a calibration
deliberately removed by factory reset.
