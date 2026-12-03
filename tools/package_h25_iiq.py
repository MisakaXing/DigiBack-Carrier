#!/usr/bin/env python3
"""Package H25 or LightPhase sensor samples with their own factory calibration.

An independent uncompressed IIQ writer, not a claim of native Capture One parity.
Verified H25 model constants are built in; an optional reference only validates
the model format. Its per-shot data and unit calibration are never copied. Static defects remain in tag 0x110 for the RAW decoder to fix.
"""
from __future__ import annotations

import ctypes
import errno
import hashlib
import argparse
import json
import math
import os
import re
import struct
import sys
from datetime import datetime, timezone, timedelta
from zoneinfo import ZoneInfo
import calendar
import tempfile
from pathlib import Path

def private_tags(data: bytes):
    if len(data) < 20 or data[:4] != b"II*\0" or data[8:16] != b"IIIICwaR":
        raise ValueError("not a Phase One IIQ file")
    base = 8
    directory = base + struct.unpack_from("<I", data, 16)[0]
    if directory > len(data) - 8:
        raise ValueError("IIQ directory outside file")
    count = struct.unpack_from("<I", data, directory)[0]
    if count > 65536 or directory + 8 + count * 16 > len(data):
        raise ValueError("invalid IIQ directory length")
    tags = {}
    for i in range(count):
        tag, kind, size, value = struct.unpack_from("<IIII", data, directory + 8 + 16 * i)
        if size > 4:
            at = base + value
            if at + size > len(data):
                raise ValueError("IIQ tag payload outside file")
            value = data[at:at + size]
        if tag in tags:
            raise ValueError(f"duplicate IIQ tag {tag:#x}")
        tags[tag] = (kind, size, value)
    return tags


def int_tag(value: int):
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 0xffffffff:
        raise ValueError("IIQ integer must be uint32")
    return (4, 4, value)


def validate_calibration(blob: bytes, meta: dict, profile: dict) -> dict:
    """Check the downloaded/imported full CAF and its serial-bound profile."""
    width, height = meta["raw_width"], meta["raw_height"]
    expected = {"serial": meta["serial"], "model_id": meta["model_id"],
                "raw_width": width, "raw_height": height, "cfa": "GBRG"}
    if any(profile.get(k) != v for k, v in expected.items()):
        raise ValueError("calibration identity/geometry/CFA differs from this frame")
    digest = hashlib.sha256(blob).hexdigest()
    if profile.get("calibration_sha256") != digest:
        raise ValueError("factory calibration checksum mismatch")
    if meta.get("calibration_sha256") not in (None, digest):
        raise ValueError("frame calibration version differs from supplied blob")
    if len(blob) < 12 or len(blob) > 32 * 1024 * 1024 or blob[:4] != b"IIII":
        raise ValueError("unsupported factory calibration layout")
    directory = struct.unpack_from("<I", blob, 8)[0]
    if directory > len(blob) - 8:
        raise ValueError("factory calibration directory outside blob")
    count = struct.unpack_from("<I", blob, directory)[0]
    if count > 65536 or directory + 8 + count * 12 > len(blob):
        raise ValueError("invalid factory calibration directory")
    serials, defects = [], []
    for i in range(count):
        tag, size, at = struct.unpack_from("<III", blob, directory + 8 + 12 * i)
        if not size:
            continue
        if at + size > len(blob):
            raise ValueError("factory calibration payload outside blob")
        if tag == 0x407:
            serials.append(blob[at:at + size].split(b"\0", 1)[0].decode("ascii"))
        if tag == 0x400:
            if size % 8:
                raise ValueError("invalid factory defect record size")
            for p in range(at, at + size, 8):
                r = list(struct.unpack_from("<4H", blob, p))
                if r[0] >= width or r[1] >= height:
                    raise ValueError("factory defect outside sensor")
                defects.append(r)
    if not serials or any(s != meta["serial"] for s in serials):
        raise ValueError("factory calibration serial differs from frame")
    # The consumer JSON must describe the bytes actually embedded, not another
    # unit's table with a corrected serial label.
    if profile.get("defects") != defects:
        raise ValueError("defect profile differs from original factory blob")
    return {"sha256": digest, "records": len(defects),
            "unhandled_defect_types": sorted({r[2] for r in defects} - {129, 131, 137})}


# Float32 constants present in both native H25 files, independent of body SN.
H25_MATRIX = (1.26, -.24, -.02, -.07, 1.13, -.06, .06, -.41, 1.35)


def uint32(value, label):
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 0xffffffff:
        raise ValueError(f"{label} must be uint32")
    return value


def image_counter(meta):
    value = meta.get("image_counter", meta.get("camera_status", {}).get("registers", {}).get("image_counter"))
    return None if value is None else uint32(value, "image counter")


def native_unique_id(serial, model_id, variant, counter):
    """CaptureCore 1025f281..37f; format at 103d0198, scan at 103d013c."""
    match = re.fullmatch(r"([A-Z])([A-Z])(\d{2})(\d{4})", serial)
    if match is None or counter is None:
        return None
    a, b, prefix, number = match.groups()
    packed = (((((ord(a)-65) & 31) << 5) | ((ord(b)-65) & 31)) << 6 | (int(prefix) & 63)) << 11 | (int(number) & 2047)
    return f"{0xE058:06X}{model_id & 0xffffff:06X}{variant & 0xffffff:06X}{packed:08X}{counter & 0xffffff:06X}"


def capture_time(meta, timezone_name=None, offset_minutes=None):
    value = meta.get("captured_at_unix_ms")
    if value is None:
        return None, None, {"source": "missing", "mechanical_shutter_edge": False}
    if isinstance(value, bool) or not isinstance(value, int) or value < 0:
        raise ValueError("captured_at_unix_ms must be a nonnegative integer")
    name = timezone_name or meta.get("captured_at_timezone") or os.environ.get("PHASEONE_EXIF_TIMEZONE")
    if offset_minutes is not None:
        if not isinstance(offset_minutes, int) or not -1439 <= offset_minutes <= 1439:
            raise ValueError("invalid timezone offset minutes")
        zone = timezone(timedelta(minutes=offset_minutes))
        zone_source = "explicit-offset"
    elif name:
        zone = ZoneInfo(name)
        zone_source = str(name)
    else:
        zone = None  # astimezone(None) uses this machine's actual local zone.
        zone_source = "system-local"
    local = datetime.fromtimestamp(value / 1000, timezone.utc).astimezone(zone)
    text = local.strftime("%Y:%m:%d %H:%M:%S").encode("ascii") + b"\0"
    # Observed legacy tag112/EXIF convention: local civil components are
    # represented as an epoch and then formatted without another zone shift.
    civil_epoch = uint32(calendar.timegm(local.timetuple()), "legacy civil timestamp")
    return text, civil_epoch, {"source": meta.get("captured_at_source", "metadata-captured_at_unix_ms"),
        "timezone": zone_source, "utc_offset_seconds": int(local.utcoffset().total_seconds()),
        "unix_ms": value, "civil_datetime": text[:-1].decode(),
        "tag112_convention": "local-civil-components-as-UTC-epoch", "mechanical_shutter_edge": False}


def resolve_wb(meta, render_report, raw):
    if render_report is not None:
        if render_report.get("raw_sha256") != hashlib.sha256(raw).hexdigest():
            raise ValueError("render report does not describe this sensor checksum")
        shot, source = render_report.get("wb"), "matching-render-report.wb"
    else:
        shot, source = meta.get("as_shot_wb"), "metadata.as_shot_wb"
    if shot is None:
        return None, "missing"
    if not isinstance(shot, (list, tuple)) or len(shot) != 3 or not all(
            isinstance(x, (int, float)) and not isinstance(x, bool) and math.isfinite(x) and x > 0 for x in shot):
        raise ValueError("as-shot WB must contain three positive finite gains")
    return list(shot), source


def make_file(raw: bytes, meta: dict, ref: bytes | None = None, preview_jpeg: Path | None = None,
              calibration: bytes | None = None, calibration_profile: dict | None = None,
              transport_trailing: bytes | None = None, render_report: dict | None = None,
              timezone_name: str | None = None, offset_minutes: int | None = None) -> bytes:
    width, height = meta["raw_width"], meta["raw_height"]
    model_id = meta.get("model_id")
    model_layouts = {
        0x50: ((4134, 5488), [26, 21, 4096, 5456], 0x022000ce, 1, H25_MATRIX, b"H 25\0"),
        0x42: ((3120, 2060), [22, 5, 3072, 2048], 0x0003020c, 0, meta.get("color_matrix"), b"LightPhase\0"),
    }
    if model_id not in model_layouts or meta.get("cfa") != "GBRG":
        raise ValueError("unsupported IIQ sensor layout")
    geometry, active, raw_layout, orientation, matrix, model_name = model_layouts[model_id]
    if (width, height) != geometry or not isinstance(matrix,(tuple,list)) or len(matrix)!=9 or not all(
            isinstance(value,(int,float)) and math.isfinite(value) for value in matrix):
        raise ValueError("IIQ geometry or camera color matrix unavailable")
    if not isinstance(meta.get("serial"), str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,15}", meta["serial"]):
        raise ValueError("invalid camera serial")
    if len(raw) != width * height * 2:
        raise ValueError("raw payload length does not match camera dimensions")
    if meta.get("sensor_sha256") not in (None, hashlib.sha256(raw).hexdigest()):
        raise ValueError("sensor samples differ from recorded capture checksum")
    if transport_trailing is not None:
        if len(transport_trailing) > 4092 or len(transport_trailing) % 2:
            raise ValueError("invalid captured transport tail")
        if meta.get("transport_trailing_sha256") not in (None, hashlib.sha256(transport_trailing).hexdigest()):
            raise ValueError("transport tail differs from recorded checksum")
    if ref is not None:
        tags = private_tags(ref)
        if tags.get(0x300) != int_tag(model_id) or tags.get(0x103) != int_tag(raw_layout):
            raise ValueError("reference does not match the verified model/readout")
    if (meta.get("factory_defects", {}).get("applied") or meta.get("spatial_calibration", {}).get("applied")
            or meta.get("factory_static_corrected") is True):
        raise ValueError("IIQ requires samples before static factory calibration")
    if (calibration is None) != (calibration_profile is None):
        raise ValueError("supply both full calibration blob and its bound profile")
    if calibration is not None:
        validate_calibration(calibration, meta, calibration_profile)
    if meta.get("factory_active_area", active) != active:
        raise ValueError("unverified native active geometry")
    status = meta.get("camera_status", {})
    seconds = status.get("exposure_seconds")
    if not isinstance(seconds, (int, float)) or not math.isfinite(seconds) or seconds < 0:
        raise ValueError("actual frame integration time required")
    exposure_us = status.get("exposure_microseconds", round(seconds * 1_000_000))
    if not isinstance(exposure_us, int) or not 0 <= exposure_us <= 0xffffffff or abs(exposure_us/1_000_000-seconds) > .001:
        raise ValueError("inconsistent frame integration times")
    iso, base_iso = uint32(meta["iso"], "ISO"), uint32(meta.get("base_iso", 50), "base ISO")
    if iso > 65535:
        raise ValueError("ISO does not fit native EXIF SHORT")
    chosen = {0x100: int_tag(orientation), 0x101: int_tag(round(seconds*1000)),
        0x102: (1, len(meta["serial"])+1, meta["serial"].encode("ascii")+b"\0"),
        0x103: int_tag(raw_layout), 0x104: int_tag(base_iso), 0x105: int_tag(iso),
        0x106: (4,36,struct.pack("<9f",*matrix)), 0x108:int_tag(width),0x109:int_tag(height),
        0x10a:int_tag(active[0]),0x10b:int_tag(active[1]),0x10c:int_tag(active[2]),0x10d:int_tag(active[3]),
        0x10e:int_tag(0),0x300:int_tag(model_id)}
    if calibration is not None:
        chosen[0x110] = (1,len(calibration),calibration)
    shot, _ = resolve_wb(meta, render_report, raw)
    if shot is not None:
        chosen[0x107] = (4,12,struct.pack("<3f",*shot))
    counter = image_counter(meta)
    if counter is not None:
        chosen[0x113] = int_tag(counter)
    dt, civil_timestamp, _ = capture_time(meta, timezone_name, offset_minutes)
    if civil_timestamp is not None:
        chosen[0x112] = int_tag(civil_timestamp)
    # Preserve only actual current capture fields, never reference shot values.
    gain_word = status.get("registers", {}).get("gain_word")
    if gain_word is not None:
        chosen[0x20b] = int_tag(uint32(gain_word, "captured gain word") & 0xffff)
    if meta.get("software_gain") is not None:
        gain = meta["software_gain"]
        if not isinstance(gain,(int,float)) or not math.isfinite(gain) or gain < 1 or gain != int(gain):
            raise ValueError("native tag20c requires a positive integral software gain")
        chosen[0x20c] = int_tag(int(gain))
    if meta.get("precompression_gain") is not None:
        chosen[0x21e] = int_tag(uint32(meta["precompression_gain"], "precompression gain"))
    variant = uint32(meta.get("camera_variant_id", 0), "camera variant")
    if "camera_variant_id" in meta:
        chosen[0x304] = int_tag(variant)
    for key, tag in (("capture_agent",0x203),("capture_software",0x204),("camera_firmware_description",0x301)):
        if key in meta:
            value=meta[key].encode("ascii")
            if b"\0" in value:raise ValueError("embedded NUL in capture text metadata")
            chosen[tag]=(1,len(value)+1,value+b"\0")
    # Never replace absent frame tail with another exposure's data.
    payload = raw + (transport_trailing if transport_trailing is not None else bytes((-len(raw))%2048))
    out=bytearray(b"II*\0"+bytes(4)+b"IIIICwaR"+bytes(4));out.extend(payload)
    entries=[(0x10f,2,len(payload),12)]
    if preview_jpeg is None:raise ValueError("actual rendered JPEG is required")
    from PIL import Image
    with Image.open(preview_jpeg) as im:
        im=im.convert("RGB");im.thumbnail((545,409),Image.Resampling.LANCZOS)
        canvas=Image.new("RGB",(545,409),"black");canvas.paste(im,((545-im.width)//2,(409-im.height)//2));preview=canvas.tobytes()
    preview_at=len(out);out.extend(preview)
    for tag,(kind,size,value) in sorted(chosen.items()):
        if size>4:
            while len(out)%4:out.append(0)
            pointer=len(out)-8;out.extend(value)
        elif isinstance(value,bytes):pointer=int.from_bytes(value.ljust(4,b"\0"),"little")
        else:pointer=value
        entries.append((tag,kind,size,pointer))
    while len(out)%4:out.append(0)
    private_at=len(out);out.extend(struct.pack("<II",len(entries),0))
    for entry in entries:out.extend(struct.pack("<IIII",*entry))
    struct.pack_into("<I",out,16,private_at-8);maker_size=len(out)-8
    def alloc(value, align=2):
        while len(out)%align:out.append(0)
        at=len(out);out.extend(value);return at
    def inline(value):return int.from_bytes(value.ljust(4,b"\0"),"little")
    bpp_at=alloc(struct.pack("<II",0,1));unique=native_unique_id(meta["serial"],model_id,variant,counter)
    # Exactly the nine native EXIF fields when time and counter are available;
    # unavailable values are omitted and reported, not fabricated.
    exif=[(34855,3,1,iso),(36864,7,4,inline(b"0220")),(37122,5,1,bpp_at),
          (37500,7,maker_size,8),(40962,3,1,active[2]),(40963,3,1,active[3])]
    if dt is not None:exif.extend([(36867,2,20,alloc(dt)),(36868,2,20,alloc(dt))])
    if unique is not None:exif.append((42016,2,33,alloc(unique.encode()+b"\0")))
    while len(out)%2:out.append(0)
    exif_at=len(out);out.extend(struct.pack("<H",len(exif)))
    for entry in sorted(exif):out.extend(struct.pack("<HHII",*entry))
    out.extend(bytes(4))
    fields=[(254,4,1,0),(256,3,1,545),(257,3,1,409),(258,3,3,struct.pack("<3H",8,8,8)),
        (259,3,1,1),(262,3,1,2),(271,2,14,b"Phase One A/S\0"),(272,2,len(model_name),model_name),
        (273,4,1,preview_at),(277,3,1,3),(278,4,1,409),(279,4,1,len(preview)),
        (282,5,1,struct.pack("<II",300,1)),(283,5,1,struct.pack("<II",300,1)),
        (284,3,1,1),(296,3,1,2),(34665,4,1,exif_at)]
    for i,(tag,kind,count,value) in enumerate(fields):
        if isinstance(value,bytes):fields[i]=(tag,kind,count,inline(value)if len(value)<=4 else alloc(value))
    while len(out)%2:out.append(0)
    ifd_at=len(out);out.extend(struct.pack("<H",len(fields)))
    for field in sorted(fields):out.extend(struct.pack("<HHII",*field))
    out.extend(bytes(4));struct.pack_into("<I",out,4,ifd_at)
    return bytes(out)


def load_capture_metadata(path):
    meta=json.loads(path.read_text())
    if meta.get("captured_at_unix_ms") is None:
        journal=path.parent/"restore.jsonl"
        if journal.exists():
            events=[]
            for line in journal.read_text().splitlines():
                if not line.strip():continue
                event=json.loads(line)
                if event.get("event")=="post_frame_status" and isinstance(event.get("event_unix_ms"),int):
                    recorded=event.get("status",{}).get("registers",{}).get("image_counter")
                    current=image_counter(meta)
                    if current is not None and recorded != current:continue
                    events.append(event)
            if len(events)==1:
                meta["captured_at_unix_ms"]=events[0]["event_unix_ms"]
                meta["captured_at_source"]="recorded-post-frame-status"
            elif len(events)>1:raise ValueError("ambiguous post-frame capture time in restore.jsonl")
    return meta


def validate_existing(existing, requested):
    old,new=private_tags(existing),private_tags(requested)
    for tag in (0x100,0x101,0x102,0x103,0x104,0x105,0x108,0x109,0x10a,0x10b,0x10c,0x10d,0x10e,0x110,0x112,0x113,0x300):
        if old.get(tag)!=new.get(tag):raise ValueError(f"existing IIQ capture/calibration field differs: {tag:#x}")
    size=new[0x108][2]*new[0x109][2]*2
    if old[0x10f][2][:size] != new[0x10f][2][:size]:raise ValueError("existing IIQ sensor differs; refusing overwrite")
    if old[0x10f]!=new[0x10f]:raise ValueError("existing IIQ transport payload differs; refusing overwrite")
    return {"idempotent_existing":True,"stored_wb_matches_requested":old.get(0x107)==new.get(0x107),
            "existing_file_preserved":True,"preview_may_differ":existing!=requested}


def publish_without_replacement(staging: Path, output: Path) -> None:
    """Publish a complete file atomically, including on Linux FAT32/exFAT."""
    try:
        os.link(staging, output)
        return
    except OSError as error:
        if sys.platform != "linux" or error.errno not in (
            errno.EPERM, errno.EOPNOTSUPP, errno.EMLINK
        ):
            raise
    libc = ctypes.CDLL(None, use_errno=True)
    rename = libc.renameat2
    rename.argtypes = (ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_uint)
    rename.restype = ctypes.c_int
    at_fdcwd, no_replace = -100, 1
    if rename(at_fdcwd, os.fsencode(staging), at_fdcwd, os.fsencode(output), no_replace):
        code = ctypes.get_errno()
        raise OSError(code, os.strerror(code), output)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--meta",type=Path,required=True);parser.add_argument("--raw",type=Path)
    parser.add_argument("--reference",type=Path,help="optional validation against this model; no shot fields copied")
    parser.add_argument("--preview",type=Path,required=True);parser.add_argument("--render-report",type=Path)
    parser.add_argument("--calibration-profile",type=Path);parser.add_argument("--trailing",type=Path)
    parser.add_argument("--require-calibration",action="store_true",
                        help="fail export if the current camera calibration cannot be verified")
    parser.add_argument("--timezone",help="override capture IANA timezone")
    parser.add_argument("--timezone-offset-minutes",type=int)
    parser.add_argument("--output",type=Path,required=True);args=parser.parse_args()
    if args.timezone and args.timezone_offset_minutes is not None:raise ValueError("choose timezone name or explicit offset")
    meta=load_capture_metadata(args.meta);raw_path=args.raw or args.meta.parent/meta.get("raw_file","sensor-u16le.bin")
    inputs=[args.meta,raw_path,args.preview]+[p for p in (args.reference,args.render_report,args.calibration_profile,args.trailing)if p]
    if args.output.resolve()in{p.resolve()for p in inputs}:raise ValueError("output cannot replace an input")
    raw=raw_path.read_bytes();render=json.loads(args.render_report.read_text())if args.render_report else None
    ref=args.reference.read_bytes()if args.reference else None
    profile_path = args.calibration_profile
    if profile_path is None and meta.get("calibration_available") is not False and meta.get("calibration_profile"):
        profile_path = args.meta.parent / meta["calibration_profile"]
    blob = profile = calinfo = None
    calibration_error = meta.get("calibration_error")
    if profile_path is not None:
        try:
            profile = json.loads(profile_path.read_text())
            fullblob = meta.get("calibration_fullblob") if args.calibration_profile is None else None
            blob_path = args.meta.parent / fullblob if fullblob else profile_path.with_suffix(".bin")
            inputs.extend((profile_path, blob_path))
            if args.output.resolve() in {p.resolve() for p in inputs}:
                raise ValueError("output cannot replace a calibration input")
            blob = blob_path.read_bytes()
            calinfo = validate_calibration(blob, meta, profile)
        except (OSError, ValueError, KeyError, struct.error) as error:
            if args.calibration_profile is not None or args.require_calibration:
                raise
            calibration_error = str(error)
            blob = profile = calinfo = None
    if args.require_calibration and (not calinfo or meta.get("calibration_sha256") != calinfo["sha256"]):
        raise ValueError(f"current factory calibration unavailable or unbound: {calibration_error or 'missing SHA-256 identity'}")
    trailing_path=args.trailing
    if trailing_path is None:
        candidate=args.meta.parent/meta.get("transport_trailing_file","transport-trailing.bin")
        if candidate.exists():trailing_path=candidate
    trailing=trailing_path.read_bytes()if trailing_path else None
    result=make_file(raw,meta,ref,args.preview,blob,profile,trailing,render,args.timezone,args.timezone_offset_minutes)
    _,_,time_info=capture_time(meta,args.timezone,args.timezone_offset_minutes);shot,wb_source=resolve_wb(meta,render,raw)
    uid=native_unique_id(meta["serial"],meta["model_id"],meta.get("camera_variant_id",0),image_counter(meta))
    written_tag_ids=set(private_tags(result))
    report={"output":str(args.output),"serial":meta["serial"],"sensor_sha256":hashlib.sha256(raw).hexdigest(),
        "factory_calibration":calinfo,"calibration_error":calibration_error,"calibration_status":"present-same-serial"if blob else "missing",
        "static_repairs_baked_into_pixels":False,"transport_tail_preserved":trailing is not None,
        "transport_tail_bytes":len(trailing)if trailing is not None else None,
        "transport_tail_sha256":hashlib.sha256(trailing).hexdigest()if trailing is not None else None,
        "capture_time":time_info,"wb_source":wb_source,"as_shot_wb":shot,"image_unique_id":uid,
        "uid_variant_source":"metadata.camera_variant_id"if"camera_variant_id"in meta else"native-default-zero-for-missing-tag304",
        "black_corrected_input":meta.get("factory_black_corrected")is True,
        "capture_one_byte_equivalence":False,"capture_one_render_equivalence":False,
        "preview":{"dimensions":[545,409],"source":"actual rendered JPEG, Pillow Lanczos fit; original thumbnail mathematics unmatched"},
        "observed_native_private_tags_omitted":[hex(tag) for tag in
            (0x100,0x101,0x102,0x103,0x104,0x105,0x106,0x107,0x108,0x109,0x10a,0x10b,0x10c,0x10d,0x10e,0x10f,0x110,0x112,0x113,
             0x203,0x204,0x20b,0x20c,0x20e,0x210,0x211,0x212,0x213,0x226,0x229,0x230,0x231,0x232,0x233,0x234,0x235,0x236,0x237,0x238,0x239,0x240,0x241,0x300,0x301,0x302,0x304)
            if tag not in written_tag_ids],
        "missing_fields":[key for key,available in [("capture_datetime",time_info["source"]!="missing"),("image_unique_id",uid is not None),("as_shot_wb",wb_source!="missing"),("factory_calibration",blob is not None)]if not available],
        "limitations":["Independent IIQ writer; complete native shot metadata and thumbnail computation not reproduced",
                       "Capture time is host transfer completion when provided by capture metadata, not shutter edge",
                       "Factory per-pixel dark processing is not implied by embedding its separate static CAF",
                       "Current C1 ISO400 can also show the reported line; correct factory-list readout does not prove that list covers all column offsets",
                       "Capture One GUI/render equivalence pending"]}
    sidecar=args.output.with_suffix(args.output.suffix+".json")
    if args.output.exists():
        existing=args.output.read_bytes();report.update(validate_existing(existing,result));result=existing
    else:
        if sidecar.resolve() in {p.resolve() for p in inputs}:raise ValueError("IIQ sidecar cannot replace an input")
        args.output.parent.mkdir(parents=True,exist_ok=True)
        descriptor,temp_name=tempfile.mkstemp(prefix=args.output.name+".tmp-",dir=args.output.parent)
        try:
            with os.fdopen(descriptor,"wb") as f:f.write(result);f.flush();os.fsync(f.fileno())
            # Atomic publication without replacing an existing capture, even
            # if another process completes it during JPEG packaging.
            try:
                publish_without_replacement(Path(temp_name),args.output);report["idempotent_existing"]=False
            except FileExistsError:
                existing=args.output.read_bytes();report.update(validate_existing(existing,result));result=existing
        finally:
            Path(temp_name).unlink(missing_ok=True)
    report.update(bytes=len(result),sha256=hashlib.sha256(result).hexdigest())
    if not report["idempotent_existing"]:sidecar.write_text(json.dumps(report,indent=2)+"\n")
    print(json.dumps(report,indent=2))


if __name__=="__main__":main()
