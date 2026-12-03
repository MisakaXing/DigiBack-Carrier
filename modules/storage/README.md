# Photo storage boundary (schema 1)

`photo_storage.py` is an operator/UI helper, not a network service. Commands
are serialized by `/run/phaseone-storage.lock`. `status` never exports a volume.
`export` is called only after the on-screen consent action. The GUI stops capture
and waits for outstanding render jobs; the helper independently rejects active
capture/render processes and requires successful unmount before binding the LUN.

The dedicated FAT32 photo image is fully allocated in whole GiB, after allowing
4 GiB of system headroom and a 3 GiB capture workspace. Initialization refuses an existing image. The
explicit reset operation rebuilds this regular file and removes the legacy local
photo directory after capture and export have stopped. User photos live under `/mnt/phaseone-internal/photo`; application,
calibration, log and swap paths remain outside the shared volume. FAT32 has a
4 GiB minus one byte per-file limit. The board's current kernel lacks exFAT.

The workspace is a fully allocated ext4 image and mounts before the viewer.
It is outside the exported FAT32 image and has its own free-space accounting.
The viewer needs 2.5 GiB of workspace free per new shot. The single-frame
planning budget uses IQ4 150MP geometry (14204 × 10652, 16-bit), allowing
320 MiB each for captured transport, the unfolded RAW and IIQ, 896 MiB for
a full-size JPEG using a worst-case 4:4:4 encoder bound, and 256 MiB for packet records. Remaining allowance covers file
system overhead and intermediate files. This is a disk budget for one frame,
independent of support for receiving or rendering a particular camera.

On a managed TS1F, install `capture_spool.py` in `/usr/local/lib/phaseone`,
run its `provision` command once, then install
`phaseone-capture-work.service` and the viewer's `120-capture-work.conf`
drop-in. The command needs at least 7 GiB available on the host filesystem
before allocation. Future starts only mount the image. Successful publication
removes the staging session, while the viewer retains recoverable RAW and
the latest incomplete packet stream if it fits alongside the next frame.

Read-only export uses the existing `rockchip` configfs gadget. Original function
links are saved in a root-only journal and temporarily disconnected; only the
photo LUN is linked during export. Failure/end/reboot restore the old links and
local mount. The board bootstrap helper stays in `/usr/local/lib/phaseone` so a
rollback to an older application can still mount the photo volume. UI helpers
are additionally versioned in application `share/tools` for future updates.

SD mounting finds the disk by its kernel-reported MMC card type and mounts a
supported filesystem. The interface mounts recognized cards when they appear.
Unsupported or unmounted media stay unavailable. The UI must not silently write to
the underlying mountpoint directory. Selecting storage is allowed only when
capture and rendering are idle. No SD card was present during initial deployment.

`install_storage.py` is a one-time migration, not an app update hook. Original
photos are preserved, copies are SHA256 checked, and journals are bounded to
256 MiB persistent / 64 MiB runtime. The existing 1 GiB swap remains enabled.

Tests: `python3 -m unittest discover -s modules/storage -p 'test_*.py'`.
