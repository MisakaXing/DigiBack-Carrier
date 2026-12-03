#!/usr/bin/env python3
"""Compare stored IIQ fields and uncompressed samples, not rendered equivalence.

Compression and native rendering need independent decoders/application checks.
No output from this tool implies Capture One whole-pipeline equivalence.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path
from package_h25_iiq import private_tags


def digest(data):
    return hashlib.sha256(data).hexdigest()


TIFF_WIDTHS={1:1,2:1,3:2,4:4,5:8,7:1,9:4,10:8}

def tiff_directories(data):
    """Stored TIFF/EXIF values: offsets excluded from semantic comparison."""
    if data[:4]!=b"II*\0":raise ValueError("only little-endian IIQ TIFF is supported")
    def read_ifd(offset):
        if offset<8 or offset+2>len(data):raise ValueError("TIFF IFD outside file")
        count=struct.unpack_from("<H",data,offset)[0]
        if count>4096 or offset+2+12*count+4>len(data):raise ValueError("truncated TIFF IFD")
        result={}
        for i in range(count):
            tag,kind,n,value=struct.unpack_from("<HHII",data,offset+2+12*i)
            if tag in result:raise ValueError("duplicate TIFF field")
            if kind not in TIFF_WIDTHS:raise ValueError("unsupported TIFF field type")
            size=n*TIFF_WIDTHS[kind]
            if size<=4:payload=struct.pack("<I",value)[:size]
            else:
                if value+size>len(data):raise ValueError("TIFF payload outside file")
                payload=data[value:value+size]
            record={"kind":kind,"count":n,"sha256":digest(payload)}
            if kind==2:record["text"]=payload.rstrip(b"\0").decode("ascii",errors="replace")
            elif size<=16:record["bytes_hex"]=payload.hex()
            # Pointer fields carry physical offsets, not semantic scalar data.
            if tag in (273,34665):record={"kind":kind,"count":n,"pointer_field":True}
            result[tag]=(record,value)
        return result
    root=read_ifd(struct.unpack_from("<I",data,4)[0]);exif=read_ifd(root[34665][1])if 34665 in root else {}
    def clean(rows):
        result={}
        for tag,(record,_)in rows.items():
            # MakerNote hash includes the complete raw/private region and its
            # byte layout. Keep it explicit; do not pretend offset changes equal.
            result[f"0x{tag:04x}"]=record
        return result
    preview=None
    if 273 in root and 279 in root:
        offset=root[273][1];size=root[279][1]
        if offset+size>len(data):raise ValueError("TIFF preview outside file")
        preview={"bytes":size,"sha256":digest(data[offset:offset+size])}
    return {"root_ifd":clean(root),"exif_ifd":clean(exif),"tiff_preview":preview}

def field_comparison(a,b):
    return {"only_left":sorted(set(a)-set(b)),"only_right":sorted(set(b)-set(a)),
            "differences":{k:{"left":a[k],"right":b[k]}for k in sorted(set(a)&set(b))if a[k]!=b[k]}}

def summary(data):
    tags = private_tags(data)
    fields = {}
    for tag, (kind, size, value) in sorted(tags.items()):
        if isinstance(value, bytes):
            fields[f"0x{tag:03x}"] = {"kind": kind, "size": size, "sha256": digest(value)}
        else:
            fields[f"0x{tag:03x}"] = {"kind": kind, "size": size, "value": value}
    samples = None
    if tags.get(0x10e, (None, None, None))[2] == 0:
        w, h = tags[0x108][2], tags[0x109][2]
        raw = tags[0x10f][2]
        if not isinstance(w, int) or not isinstance(h, int) or not isinstance(raw, bytes):
            raise ValueError("invalid uncompressed image tags")
        if w <= 0 or h <= 0 or w * h > 128 * 1024 * 1024 or len(raw) < w * h * 2:
            raise ValueError("uncompressed sensor payload length mismatch")
        samples = {"width": w, "height": h, "sample_bytes": 2,
                   "sensor_sha256": digest(raw[:w * h * 2]), "padding_bytes": len(raw) - w * h * 2}
    return {"file_sha256": digest(data), "private_tags": fields, "uncompressed_sensor": samples, **tiff_directories(data)}


def compare(left, right):
    a, b = summary(left), summary(right)
    at, bt = a["private_tags"], b["private_tags"]
    common = set(at) & set(bt)
    differences = {tag: {"left": at[tag], "right": bt[tag]} for tag in sorted(common) if at[tag] != bt[tag]}
    ar, br = a["uncompressed_sensor"], b["uncompressed_sensor"]
    raw_equal = None if ar is None or br is None else all(ar[k] == br[k] for k in ("width", "height", "sample_bytes", "sensor_sha256"))
    cal_equal = None if "0x110" not in common else at["0x110"] == bt["0x110"]
    return {"left": a, "right": b, "byte_identical": left == right,
            "private_tags_only_left": sorted(set(at) - set(bt)),
            "private_tags_only_right": sorted(set(bt) - set(at)),
            "private_tag_differences": differences,
            "tiff_preview_equal":a["tiff_preview"]==b["tiff_preview"],
            "root_ifd_comparison":field_comparison(a["root_ifd"],b["root_ifd"]),
            "exif_ifd_comparison":field_comparison(a["exif_ifd"],b["exif_ifd"]),
            "uncompressed_sensor_equal": raw_equal, "factory_calibration_equal": cal_equal,
            "capture_one_render_equivalence": "not-established",
            "limits": "Compares stored samples only when tag0x10e=0; identical samples and calibration do not establish matching metadata, black processing, previews or Capture One output"}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("left", type=Path)
    p.add_argument("right", type=Path)
    p.add_argument("--output", type=Path)
    a = p.parse_args()
    if a.output and a.output.resolve() in {a.left.resolve(), a.right.resolve()}:
        raise ValueError("comparison output cannot replace an input IIQ")
    result = compare(a.left.read_bytes(), a.right.read_bytes())
    text = json.dumps(result, indent=2) + "\n"
    if a.output:
        a.output.write_text(text)
    else:
        print(text, end="")


if __name__ == "__main__":
    main()
