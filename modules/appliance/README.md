# TS1F application appliance profile

The applied profile is **install-session.py**: it replaces only
the XFCE login session with a dedicated camera session, keeping LightDM/Xorg,
input services, network, storage, system logs and swap. The broader direct-X
profile was not applied after approval review rejected its combined service
changes. The unused direct-X installer/units have been removed from this module; they
are not a supported deployment procedure.

`assemble-release.py` builds two application packages from already compiled ARM
artifacts: original GUI fallback and new GUI/WB/RAW modules. All runtime code is
versioned under `/userdata/phaseone/app/releases/`; `current` selects it. Persistent
photos, calibration and settings stay outside releases. No kernel, DTB or GPIO
configuration is included in application packages.

The GUI still speaks the legacy `listen` protocol through `bin/phaseone`. The
new evidence-based `bin/phaseone-raw` is a separate single-frame CLI and must not
be substituted blindly. `tools/restart_render_bridge.py` adapts verified complete
LP/H25 RAW results into the renderer's endian/layout/metadata format. This bridge
does not fabricate unavailable EXIF or turn incomplete captures into pictures.

`phaseone-wb` is a QtCore-only service; the GUI links the same mathematical
implementation. `phaseone-viewer --render` provides the existing isolated GPU
render worker. JPEG encoding remains CPU/Qt. A future continuous coordinator
must supervise the finite RAW worker, preserve the tested 5-second rearm delay,
apply per-frame calibration, and emit the UI's events before the old compatibility
backend can be retired.

Deployment checks: `verify-update.py` exercises automatic failed-health rollback,
manual rollback, and return to the latest release on the actual board while
capture is paused. `render-check.py` checks the latest saved valid H25 frame.
`backup-desktop.py` only creates local `.deb` backups; it removes nothing.

An application default of `--paused` is deliberate during software acceptance.
It prevents GUI update/restart from arming a back unexpectedly. This does not
prove camera reception or physical panel/touch acceptance.
