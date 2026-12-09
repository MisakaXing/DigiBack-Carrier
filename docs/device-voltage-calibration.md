# Battery voltage calibration belongs to the board

The application reads the existing host-local file
`/etc/phaseone/battery-voltage-calibration.json`; it does not ship a copy of
that file. Both app updater implementations restrict release payloads to
`bin/`, `lib/` and `share/`. Updating the Qt executable and switching between
release directories do not rewrite a host calibration. A whole-disk reimage
is different: back up the local file before reimaging the same board.

New boards without a calibrated record use 1.0. Every consumption requires
both the same serial displayed by About and a SHA-256 digest of the full
canonical silicon ID from the Rockchip driver. Unknown identity, foreign or
missing records, bad permissions, damaged or out-of-range measurements give
1.0 without changing the file. The protected pair stores integer millivolts,
not a rounded factor. Qt uses the helper to write the host record only during
an explicit meter calibration while running on battery.

## One-time migration before activating on an existing calibrated board

Never automatically bind an untagged legacy file. First back up its original
bytes with restricted permissions. Independently check the intended board's
display serial, full chip digest (hash the 32 lowercase hex digits with no
newline), the previous on-device file's SHA-256 and the two measurements.
Via the staged new helper, run as the same service user:

    python3 <staged-helper>/battery_adc.py --bind-legacy-calibration DISPLAY_SERIAL CHIP_SHA256 OLD_FILE_SHA256

This opt-in conversion uses the normal battery lock, rechecks the exact
old file immediately before atomically replacing it, and does not talk to I²C
or configure the charger. On failure, stop the update and investigate rather
than discarding a known calibration. Match and back up the data before the
new release first polls; a generic image must never include a unit's factors
or binding arguments.

The tagged format nests the two measurements. Old R37 and earlier unbound
readers will safely default to 1x on rollback, even on the original device;
they cannot mistakenly apply this format to a second board. The on-disk
calibration survives rollback; reinstalling the newer helper restores it.
Do not perform manual recalibration on the old firmware: an explicitly
requested old-format write could replace the protected record. Old firmware
also retains its own charger policy; an application rollback is not
a verification of charger configuration or pack chemistry.
