# CaptureCore follow-up: zero sensor payload and the actual PowerMode mapping

This pass uses the original `P1CaptureCoreNet32.dll` (SHA-256 `40d2d17accc9274a5c1d6f69e7dcf11a96be1a91a6c0c0a3fe137d7d47b75c99`) and evidence created during this restart. No earlier project reports or old backend code were consulted. No camera or board was accessed. The native analysis session was closed successfully with `close_binary` (`capturecore-followup/close.json`). Fresh REA/Ghidra records are in [`../evidence/capturecore-followup/index.json`](../evidence/capturecore-followup/index.json); machine-readable conclusions and links to Evidence IDs are in [`../evidence/capturecore-followup/findings.json`](../evidence/capturecore-followup/findings.json). Adjacent `.c` files preserve unmodified returned pseudocode. Discovery filenames can be misleading; actual native addresses below control interpretation.

The parent supplied this hardware observation: model `0x50`, primary caps `0x1b82b6ff`, secondary caps `1`, IS208 decoded mode `0`, generation9 unchanged, count14831→14832, tag40 sequences1..11089 at4096 wire bytes, 45,374,784 sensor bytes all zero with no A5 sentinel, TS30 and cleanup successful. This establishes a completed transport with zero-valued sensor payload, **not a successful photograph**. This pass does not independently remeasure that run.

## What the newly followed native code establishes

### There is no hidden Legacy StartMonitor preparation

`legacy_startmonitor.c`, `FUN_1024cc40`, is a direct `return`. `legacy_startcapture.c`, `FUN_1024cc70`, allocates two streaming agents, starts transfer/process threads, and sets local shutter/transfer flags. The constructors (`capture_agent_ctor.c`, `stream_manager_ctor.c`, `stream_agent_ctor.c`, `stream_buffer_ctor.c`) allocate/reset local mutexes, pools, state, pointers and registration lists; `stream_buffer_register.c` (`0x102214d0`) only inserts a local list item. No extra camera register or DLA command was found in those bodies.

`legacy_enable_shutter.c` (`0x1024d800`) and `legacy_enable_transfer.c` (`0x1024d9b0`) set local flags after state checks. Their names do not justify inventing a hardware-enable register. `legacy_reset_state.c` is also local state reset.

### Black reference management is after the ordinary transfer

The order in `full_capture_transfer_chain.c` (`0x1024f350`) is Prepare → BeginTransfer → first frame → last frames → status → optional retransmission → image metadata → **EndTransfer** → `post_image_create_output.c` (`0x10250080`) → `post_image_black_needed.c` (`0x10250140`). Both black-reference decisions occur after the original ordinary image has been received and ended.

`black_reference_init.c` (`0x10251dd0`) initializes local reference/geometry/time parameters. `black_reference_needed.c` (`0x10251ee0`) is a sensor/type-dependent decision; `black_requirement_call_asm.json` proves its input is the Legacy object's field `+0x134`, not the capability word. The exact type value was not supplied for the H25 run, so this report does not assert its boolean outcome.

`black_reference_match.c` (`0x10251f80`) compares cached reference state, including a mode field and other local geometry/exposure parameters. If no matching reference is available, `post_image_black_needed.c` obtains integration time from the just-received image's tag0x101 and recursively starts a **black** capture through `0x1024f350`. The black preparation branch writes integration IS100 and the black trigger path writes IS1fc=5; the ordinary branch does not. These are post-ordinary actions, not a missing pre-first-frame CCD preparation sequence.

`black_calibrate.c` (`0x10252060`) obtains local image pointers and calls a local pixel calibration routine (`0x1026a8d0`); it does not fetch a second scene image through DLA. `black_reference_timestamp.c` updates local reference age/state. Missing black reference can affect later Capture One image processing, but the inspected control order does not support blaming its omission for all-zero **incoming ordinary ISO payload**.

### Native scene pixels come from the ISO bodies already being saved

`copy_image_data.c`, `FUN_10250900`, imports local tags, allocates image storage and invokes **`copy_stream_payload.c`, `FUN_10267690`**. For the current tagged path it scans received packet starts, accepts tag0x40 and image sequence1..N, and performs:

```
copy_size = wire_packet_size - 4
memcpy(destination + (sequence-1)*copy_size,
       packet_start + 4,
       copy_size)
```

It then swaps bytes within each copied16-bit word. It does not issue a DLA image request, choose another image buffer as the pixel source, or obtain a second scene plane after the sequence headers. All-zero bodies remain all zero under that copy and swap. This is a fresh closure of the actual native extraction path, not a conclusion based only on packet labels.

`import_image_tags_virtual.c` (`0x10255d20`, fresh Legacy vtable slot+d8) only repairs/imports local image tags, with an orientation getter returning a local value. The result is used to build the output file (`image_create_file.c`). It is not an unimplemented hardware image selection handshake.

`clear_frames.c` (`0x10266330`) clears the **first quadlet at each host packet slot**, not the entire sensor body. Tagged readiness uses that quadlet's tag0x40. The constructor's tagged flag is distinct from the protocol/start argument: for current primary bit23, tag parsing stays enabled while ordinary `BeginTransfer(0)` still issues streaming command0x81. There is no evidence that a headerless/tagged mode transition replaces zero body data later.

### First-frame notification has an explicit callback boundary

`capture_pending_flag.c` (`0x10252710`) invokes `notify_capture_pending.c` (`0x1024dd10`) after the first frame: increment a local pending count, enqueue notify10. `legacy_notify.c` / `legacy_notify_thread.c` (`0x1024e960` / `0x1024ea20`) dispatch the event through `notify_application_dispatch.c` (`0x10254320`) and `notify_member_invoke.c` (`0x10242ea0`). Those generic function-object virtual/member targets are an explicit application callback boundary; not every possible registered target was resolved here.

The inspected high-level provider notification body `power_notify.c` (`0x101369a0`) handles capturing-started and pending-count events by logging/posting application events. Its digital-back-mode notification refreshes property IDs rather than directly inventing a new output-source register. The callback boundary prevents claiming the entire application's arbitrary user/settings behavior is closed, but no direct camera or DLA write was found in the first-frame dispatch bodies.

## Substitute the actual H25 capability words

Primary set bits are `0,1,2,3,4,5,6,7,9,10,12,13,15,17,23,24,25,27,28`. Secondary has only bit0.

| Preparation branch | Actual condition | Outcome for this run |
|---|---|---|
| Enhanced agent / Enhanced StartMonitor | secondary bit8 | absent; Legacy |
| Host Present | secondary bit3 | absent |
| Host Image Capacity | primary bit16 | absent |
| Scrambling Seed | primary bit8 | absent |
| Direct ISO write | primary bit14 | absent; local model ISO/gain path |
| Gain | primary bit17 | present; baseISO50/chosenISO50 gives0 |
| Sensor-mode/read selectors | secondary bit12 | absent |
| Hardware white balance | secondary bit4 | absent; local RGB only |
| Storage-mode transition | secondary bit2 | absent |
| Tagged framing / stream0x81 | primary bit23 | present |
| Retransmission | primary bit25 | present, but backend deliberately does not implement repair |
| Closed/black HostCapture flag | primary bit28 | present only for the separate black-reference branch |
| Supported CameraMode flags | cap1bit26→1, cap1bit31→2, cap2bit0→4, cap2bit1→8 | supported mask4 |

The provider's additional body-control refresh is now closed too: `control_refresh_support.c` (`0x10233450`) requires **secondary bit8 and bit14**, then group4+110 bit9. Only then `control_refresh_write.c` writes group4+154=1. Both required secondary bits are clear, so this actual write branch does not apply. `camera_control_support.c` uses the same prerequisite bits and is also false. A discovered write in that other path must not be applied to this H25.

Original HostConnect can still read/download calibration before capture: under these caps the optional calibration identity primary bit1 is present. As established in the first report, a local calibration cache hit skips DLA0x2803; a miss reads calibration into local image tags. This remains a difference from a minimal raw-receive backend. No newly inspected Start/Prepare body ties that calibration download to arming the ordinary CCD or selecting the streamed output source. Its possible undocumented firmware side effects remain unknown; it is not demonstrated as a fix for the zero frame.

## CameraMode4 is PowerMode “Ultra Low”; it is not Zero Latency

The raw property-name table is **[numeric ID, name pointer]**, not the reverse. `property_name_ids.json` proves:

| Core property ID | Name |
|---|---|
| `0x0516012c` | SafeMirrorUp |
| `0x0516012d` | PowerMode |
| `0x0516012e` | ShutterLatency |
| `0x05160132` | CameraMode |

`property_mode_bit_mapping.c`, **`FUN_101443a0`**, maps SafeMirrorUp to mode mask1, **PowerMode to mask6**, and **ShutterLatency to mask8**. `power_init_candidate.c` actually contains the complete static initializer `FUN_10002350`, which binds PowerMode and ShutterLatency property rows to the common read/write callback `0x10141f00` and choice factory `0x10142160`.

The PowerMode branch in `power_property_factory_asm.json` (`0x101427d7` onward) tests overall mask6 support with “any supported” semantics, adds value0, and conditionally adds2 and4 only if each mode flag is supported. It attaches label callback **`power_mode_label_lookup.c`, `FUN_10144780`**. The exact table `0x10386eb0` (`power_mode_label_table.json`) and original UTF16 bytes (`normal_mode_label_string.json`, `power_latency_label_strings.json`) decode to:

| Mode bits selected by PowerMode | Shipped label |
|---|---|
| `0` | Normal |
| `2` | Low |
| `4` | Ultra Low |

For actual supported mask4, the valid PowerMode choices are **Normal0 and Ultra Low4**; Low2 is not supported. This is an actual value→label→property→mask chain, not a guess from the words “Power” or “latency”.

ShutterLatency is a separate **mask8** property. Its choice tables label0/8 as Long/Short or Normal/Zero, selected by secondary capability bit15 in the property factory. This property is unsupported by the current mask4. Therefore setting4 must not be called ZeroLatency, Short latency, or a documented wake-up command.

The separately named public CameraMode property0x05160132 was found in the global name table but has no exact-ID code reference in the bounded raw search. It has not been established as an alias of PowerMode or IS208. The native library's internal CameraMode bitfield and that public property's name must not be conflated.

## Exactly what selecting Ultra Low4 does in the native client

`mode_property_refresh.c` is actually **`FUN_10141f00`**, the common property read/write callback. For PowerMode it reads the current native mode and calculates:

```
new_mode = (old_mode & ~0x00000006) | selected_power_value
```

Thus it preserves **mask0x1 SafeMirrorUp** and **mask0x8 ShutterLatency**, as well as other bits outside0x6. Selection4 sets the Ultra Low bit and clears the Low bit. Selection0 clears both PowerMode bits. The final complete `new_mode` must pass the native strict mode-support predicate; unsupported pre-existing bits are not a reason to force them onto a camera.

The setter wrapper `camera_mode_get_wrapper.c` is actually `FUN_1022ca60` (setter; the temporary filename is reversed). It invokes Legacy vtable+8c → **`mode_save_and_apply.c`, `FUN_1024e4c0`**. That body:

1. Validates the requested complete mode;
2. updates the local chosen-mode field;
3. saves persisted setting0x68 in the local cache;
4. if not currently capturing, calls **`mode_register_write.c`, `FUN_102308b0`**, which writes **IS+208 full32**;
5. if currently capturing, signals a local settings-change event instead. `settings_change_wait_loop.c` (`0x1024f880`) then performs TS8=0 → Sleep100ms → normal Prepare(mode/ISO/gain) → TS8=1 while waiting for a first frame.

**In this native property-setting chain there is no other direct camera write, no idle-path delay, no DLA command, and no mandatory pre-first-frame black capture.** A mode mismatch can affect the **post-ordinary** black-reference cache decision. This does not establish how firmware internally implements Ultra Low power.

`mode_write_callers.json` records the only recovered direct native callers of the IS208 setter: `0x1024e4c0` (user property change), `0x1024e700` (normal Prepare), and `0x102554f0` (cached mode application). No automatic “always choose4” branch was established. HostConnect loads a supported persisted setting0x68 when available and subsequently reads current mode. This run's corrected backend reads and preserves decoded0; it must not be described as still hardcoding0.

## Boundary for a diagnostic0↔4 comparison

The evidence supports encoding an explicitly labelled **PowerMode Normal / Ultra Low comparison**, using the masked formula above and keeping all other acquisition parameters fixed. It does not establish a repair or predict a nonzero result. Make the idle-path mode change before arming; avoid the running-capture rearm path when the goal is a single-variable comparison. Preserve/journal the original raw IS208 and its native decoded value (`0xffffffff` decodes to0), target mode, write/readback and generation.

A bounded restoration is: finish/disarm the finite transfer (TS8=0 plus100ms), stop receive and neutralize TS0/TS4 as already implemented, then restore the original supported **decoded** mode while the same device/generation remains valid. Do not write0xffffffff merely because that was a pre-normalization raw value. Do not blindly restore through stale CSR bases after disconnect/reset; report that restoration could not safely be completed. This is an implementation/test boundary, not an instruction from this subtask to operate hardware.

## What remains unknown

No new missing pre-frame write has been established that explains the all-zero image. Native code now rules out a required Legacy StartMonitor write, a black-reference image necessarily preceding the ordinary exposure, and a later DLA/second-buffer scene-pixel source. The firmware meaning of Ultra Low beyond its confirmed PowerMode label remains unknown: static client code cannot prove that only wake delay changes, that CCD output source is invariant, or that it will resolve zeros. Physical exposure/wake conditions and host receive implementation remain separate possible causes requiring evidence. The application callback target set and portable calibration-download implementation are not exhaustively reconstructed here.
