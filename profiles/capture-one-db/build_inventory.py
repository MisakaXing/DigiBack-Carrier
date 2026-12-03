#!/usr/bin/env python3
"""Stage and verify the camera ICCs from a supplied Capture One 9 package."""

import argparse
import ctypes
import ctypes.util
import hashlib
import json
import struct
from pathlib import Path


ROOT = Path(__file__).resolve().parent
SRGB = "sRGB Color Space Profile.icm"
P25_CURVES = ("PhaseOneP25-Auto.fcrv", "PhaseOneP25-Film Standard.fcrv")


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def fourcc(data):
    return data.decode("ascii", errors="replace").rstrip("\x00 ")


def u32(data, offset):
    return struct.unpack_from(">I", data, offset)[0]


def read_icc(data):
    if len(data) < 132 or data[36:40] != b"acsp" or u32(data, 0) != len(data):
        raise ValueError("Invalid ICC header or declared size")
    count = u32(data, 128)
    end = 132 + count * 12
    if end > len(data):
        raise ValueError("ICC tag directory extends beyond the profile")
    tags = {}
    for signature, offset, size in struct.iter_unpack(">4sII", data[132:end]):
        if signature in tags or offset < end or size < 8 or offset + size > len(data):
            raise ValueError(f"Invalid ICC tag {signature!r}")
        tags[signature] = data[offset:offset + size]
    desc = tags.get(b"desc", b"")
    if len(desc) < 12 or desc[:4] != b"desc":
        raise ValueError("The profile lacks an ICC v2 textDescription tag")
    size = u32(desc, 8)
    if not 0 < size <= len(desc) - 12 or desc[11 + size] != 0:
        raise ValueError("Invalid ICC ASCII description length")
    override = tags.get(b"P1FC")
    if override is not None and override[:4] != b"text":
        raise ValueError("Expected P1FC text tag")
    result = {
        "class": fourcc(data[12:16]),
        "color_space": fourcc(data[16:20]),
        "pcs": fourcc(data[20:24]),
        "version": f"{data[8]}.{data[9] >> 4}.{data[9] & 15}",
        "description": desc[12:12 + size - 1].decode("latin1"),
        "rendering_intent": u32(data, 64),
    }
    if b"A2B0" in tags:
        transform = tags[b"A2B0"]
        result["a2b0"] = {"type": fourcc(transform[:4]), "sha256": sha256(transform)}
    if override is not None:
        result["film_curve_override"] = override[8:].rstrip(b"\0").decode("latin1")
    return result


def read_p25_curve(data):
    orders = {b"II": "<", b"MM": ">"}
    order = orders[data[:2]]
    version, count = struct.unpack_from(order + "II", data, 2)
    if version != 4 or count != 9:
        raise ValueError("Unexpected P25 v4 curve layout")
    position = 10 + 8 * count
    knots = list(struct.iter_unpack(order + "II", data[10:position]))
    position += 4
    strings = []
    for _ in range(2):
        length, = struct.unpack_from(order + "I", data, position)
        position += 4
        value = data[position:position + length]
        if len(value) != length:
            raise ValueError("Truncated film curve label")
        strings.append(value.rstrip(b"\0").decode("latin1"))
        position += length
    flags, flow, sensor, product = struct.unpack(order + "IfII", data[position:])
    if product != 0x52 or sensor != 0x022000CE:
        raise ValueError("Unexpected P25 sensor or product identifier")
    return {
        "version": version,
        "byte_order": "little" if order == "<" else "big",
        "knots_u32": knots,
        "description": strings[0],
        "label": strings[1],
        "flags": flags,
        "flow_adjust": flow,
        "sensor_type": sensor,
        "product_id": product,
    }


def stage(source, destination):
    payload = source.read_bytes()
    target = ROOT / destination
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(payload)
    return payload, {
        "filename": source.name,
        "path": destination,
        "sha256": sha256(payload),
        "bytes": len(payload),
    }


def stage_profiles(app, collection, directory):
    groups = {}
    originals = app / "Color Profiles" / collection
    for source in sorted(originals.iterdir()):
        if not source.is_file() or source.suffix.lower() not in {".icm", ".icc"}:
            continue
        prefix, separator, name = source.stem.partition("-")
        if not separator or not prefix or not name:
            raise ValueError(f"Invalid camera resource name: {source.name}")
        payload, entry = stage(source, f"{directory}/{source.name}")
        entry.update(read_icc(payload), name=name)
        if (entry["class"], entry["color_space"], entry["pcs"]) != ("scnr", "RGB", "Lab"):
            raise ValueError(f"Unexpected input profile: {source.name}")
        groups.setdefault(prefix, []).append(entry)
    if not groups:
        raise ValueError(f"No input ICCs in {originals}")
    return groups


def get_bindings(groups, supplemental):
    registry_path = ROOT.parent / "models-captureone9.json"
    leaf_path = ROOT.parent / "leaf-models-captureone9.json"
    registry = json.loads(registry_path.read_text())
    leaf = json.loads(leaf_path.read_text())
    bindings = []
    unresolved = []
    names = {
        "H 5": "PhaseOneH5", "H 10-6M": "PhaseOneH106M", "H 10-11M": "PhaseOneH1011M",
        "H 101": "PhaseOneH101", "H 20": "PhaseOneH20", "H 25": "PhaseOneH25",
        "IQ3 50MP": "PhaseOneIQ350MP", "IQ3 60MP": "PhaseOneIQ360MP", "IQ3 80MP": "PhaseOneIQ380MP",
        "iXU150": "PhaseOneIXU150",
        "M18": "MamiyaM18", "M22": "MamiyaM22", "M31": "MamiyaM31",
        "Credo 50": "LeafCredo50", "Credo 60": "LeafCredo60", "Credo 80": "LeafCredo80",
    }
    for record in registry["models"] + registry["aliases"]:
        model = record["name"]
        if model in {"No model", "Unknown model"}:
            continue
        identity = {"model": model, "model_id": record["model_id"], "provider": "phase-one-csr"}
        prefix = names.get(model, "PhaseOne" + model.replace(" ", ""))
        if model == "P30":
            for variant, variant_prefix in (("P30", "PhaseOneP30"), ("P 30 CM00", "PhaseOneP30_CM00")):
                if variant_prefix not in groups:
                    raise ValueError(f"Missing P30 variant group {variant_prefix}")
                bindings.append(dict(identity, variant=variant, prefix=variant_prefix, collections=["DB"],
                                     requires_variant=True, evidence="Exact RAW file factory model and ICC prefix"))
            unresolved.append(dict(identity, reason="Hardware ID 0x53 requires the original P30 RAW file/variant selector"))
            continue
        collections = [name for name, index in (("DB", groups), ("CH", supplemental)) if prefix in index]
        if collections:
            entry = dict(identity, variant=None, prefix=prefix, collections=collections,
                         evidence="Camera model table and matching packaged ICC filename prefix")
            if model == "P25":
                entry["evidence"] += "; P25 Film Standard resource product ID 0x52"
            bindings.append(entry)
        else:
            unresolved.append(dict(identity, reason="No model-specific input ICC in supplied DB/CH collections"))
    for record in leaf["models"]:
        unresolved.append({"model": record["name"], "sdk_model_type": record["sdk_model_type"],
                           "provider": "leaf-sbp2", "reason": "Original LF family/embedded-profile selector pending"})
    bound_groups = {entry["prefix"] for entry in bindings}
    unbound_groups = sorted(set(groups) | set(supplemental))
    return {
        "bindings": bindings,
        "unresolved_models": unresolved,
        "unbound_groups": [prefix for prefix in unbound_groups if prefix not in bound_groups],
        "binding_sources": {
            "phase_one_model_table_sha256": registry["source_sha256"],
            "leaf_sdk_sha256": leaf["source_sha256"],
            "p30_factory_reference": "evidence/model-wb-catalog-20261104/wb-device-model-bindings.json",
        },
    }


def stage_inventory(app, installer):
    groups = stage_profiles(app, "DB", "icc")
    supplemental = stage_profiles(app, "CH", "icc/ch")
    output, output_record = stage(app / "Color Profiles" / "Common" / SRGB, f"icc/{SRGB}")
    output_record.update(read_icc(output))
    curves = []
    for name in P25_CURVES:
        data, record = stage(app / "Film Curves" / name, f"curves/{name}")
        record.update(read_p25_curve(data))
        curves.append(record)
    source = {
        "application": "Capture One 9 Pro for Windows, 9.0.1",
        "capture_one_exe_sha256": sha256((app / "CaptureOne.exe").read_bytes()),
        "img_core_dll_sha256": sha256((app / "ImgCoreDll.dll").read_bytes()),
        "input_collections": {"DB": "Color Profiles/DB", "CH": "Color Profiles/CH"},
        "output_profile_source": "Color Profiles/Common/" + SRGB,
        "p25_curve_source_directory": "Film Curves",
    }
    if installer is not None:
        source["installer_filename"] = installer.name
        source["installer_sha256"] = sha256(installer.read_bytes())
    digest_paths = {}
    for collection in (groups, supplemental):
        for members in collection.values():
            for entry in members:
                digest_paths.setdefault(entry["sha256"], []).append(entry["path"])
    manifest = {
        "schema_version": 1,
        "source": source,
        "groups": groups,
        "supplemental_groups": supplemental,
        "output_profile": output_record,
        "curves": {"PhaseOneP25": curves},
        "byte_identical_input_profiles": {digest: paths for digest, paths in digest_paths.items() if len(paths) > 1},
        **get_bindings(groups, supplemental),
    }
    temporary = ROOT / "manifest.json.tmp"
    temporary.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n")
    temporary.replace(ROOT / "manifest.json")


def cmm_verifier(path):
    library = ctypes.CDLL(path)
    pointer, number = ctypes.c_void_p, ctypes.c_uint32
    types = {
        "cmsOpenProfileFromFile": ((ctypes.c_char_p, ctypes.c_char_p), pointer),
        "cmsCreateTransform": ((pointer, number, pointer, number, number, number), pointer),
        "cmsDoTransform": ((pointer, pointer, pointer, number), None),
        "cmsDeleteTransform": ((pointer,), None),
        "cmsCloseProfile": ((pointer,), ctypes.c_int),
    }
    for name, (arguments, result) in types.items():
        api = getattr(library, name)
        api.argtypes = arguments
        api.restype = result
    return library


def verify_cmm(records, output, path):
    library = cmm_verifier(path)
    rgb16 = (4 << 16) | (3 << 3) | 2
    samples = (ctypes.c_uint16 * 12)(0, 0, 0, 32768, 32768, 32768, 43000, 24000, 16000, 65535, 65535, 65535)
    result = (ctypes.c_uint16 * len(samples))()
    output_handle = library.cmsOpenProfileFromFile(bytes(ROOT / output["path"]), b"r")
    if not output_handle:
        raise ValueError("LittleCMS rejected the original sRGB output profile")
    try:
        for record in records:
            input_handle = library.cmsOpenProfileFromFile(bytes(ROOT / record["path"]), b"r")
            if not input_handle:
                raise ValueError(f"LittleCMS rejected {record['path']}")
            try:
                transform = library.cmsCreateTransform(input_handle, rgb16, output_handle, rgb16, 0, 0x440)
                if not transform:
                    raise ValueError(f"LittleCMS could not initialize {record['path']}")
                try:
                    library.cmsDoTransform(transform, samples, result, len(samples) // 3)
                    if max(result[:3]) >= min(result[-3:]):
                        raise ValueError(f"LittleCMS black/white smoke check failed: {record['path']}")
                finally:
                    library.cmsDeleteTransform(transform)
            finally:
                library.cmsCloseProfile(input_handle)
    finally:
        library.cmsCloseProfile(output_handle)


def verify_inventory(lcms):
    manifest = json.loads((ROOT / "manifest.json").read_text())
    camera = [entry for key in ("groups", "supplemental_groups") for members in manifest[key].values() for entry in members]
    output = manifest["output_profile"]
    curves = [entry for members in manifest["curves"].values() for entry in members]
    for records, reader in ((camera + [output], read_icc), (curves, read_p25_curve)):
        for entry in records:
            path = ROOT / entry["path"]
            payload = path.read_bytes()
            if sha256(payload) != entry["sha256"] or len(payload) != entry["bytes"]:
                raise ValueError(f"Asset digest or size mismatch: {path}")
            attributes = json.loads(json.dumps(reader(payload)))
            if any(entry[key] != value for key, value in attributes.items()):
                raise ValueError(f"Asset metadata mismatch: {path}")
    if lcms:
        verify_cmm(camera, output, lcms)
    print(f"Verified {len(camera)} input ICCs, one output ICC and {len(curves)} P25 curves"
          f"{' including LittleCMS RGB16 transforms' if lcms else ''}.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--app", type=Path, help="stage resources from this extracted Capture One app")
    parser.add_argument("--installer", type=Path, help="record the exact original Windows installer digest")
    parser.add_argument("--lcms", nargs="?", const="auto", help="exercise each ICC with LittleCMS")
    args = parser.parse_args()
    if args.installer is not None and args.app is None:
        parser.error("--installer requires --app")
    if args.app is not None:
        stage_inventory(args.app, args.installer)
    lcms = ctypes.util.find_library("lcms2") if args.lcms == "auto" else args.lcms
    if args.lcms and not lcms:
        parser.error("LittleCMS shared library was not found")
    verify_inventory(lcms)


if __name__ == "__main__":
    main()
