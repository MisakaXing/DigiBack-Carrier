#!/usr/bin/env python3
"""Build, verify and apply a full DigiBack application update."""
import argparse
import contextlib
from datetime import datetime, timezone
import hashlib
import json
import os
import platform
from pathlib import Path
import shutil
import stat
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
import phaseone_update as engine

HERE = Path(__file__).resolve().parent
BOARD, ARCH = "ts1f-r414", "aarch64"
SERVICE = "phaseone-ts1f.service"
HEADER = struct.Struct(">8sIQ32s")
MAGIC = b"DBIN0002"
LEGACY = struct.Struct(">8sQ32s")
LEGACY_MAGIC = b"DBIN0001"
LEGACY_EXTRA = 64
METADATA_LIMIT = 1024
BIN_LIMIT = HEADER.size + METADATA_LIMIT + engine.MAX_ARCHIVE
CHUNK = 1024 * 1024
REQUIRED = {"bin/" + s for s in ("phaseone", "phaseone-viewer", "phaseone-raw", "phaseone-wb",
            "phaseone-full-preview", "phaseone-diagnostic-report")} | {
    "share/tools/" + s for s in ("web/index.html", "web/portal.css", "web/portal.js", "web-control.py",
    "board-diagnostics.py", "album-share.py", "battery_adc.py", "settings-service.py", "wifi-portal.py",
    "wifi-time-sync.py", "photo_storage.py", "capture_spool.py", "display-control.py", "photo_beep.py",
    "port_power.py", "power-policy.py", "mirror_capture.py", "package_h25_iiq.py", "restart_render_bridge.py",
    "software_update.py", "phaseone_update.py", "update_screen.py", "check_runtime.py", "check_release.py")} | {"lib/libraw_r.so.20", "share/components.json", "share/profiles/H25.json",
                              "share/profiles/BB010542.json", "share/boot-splash.jpg",
                              "share/capture-environment.conf", "share/libraw-copyright"}


def check_contents(manifest):
    files = {f["path"] for f in manifest["files"]}
    missing = REQUIRED - files
    engine.require(not missing, "更新包缺少应用组件：" + "、".join(sorted(missing)))
    calibrations = [Path(p).parent for p in files if p.startswith("share/calibration/") and p.endswith("/manifest.json")]
    engine.require(calibrations and all(any(Path(p).parent == folder and Path(p).name != "manifest.json" for p in files)
                                        for folder in calibrations), "缺少校准清单或数据")
    return manifest


def read_header(source):
    info = os.fstat(source.fileno())
    engine.require(stat.S_ISREG(info.st_mode), "更新包必须是普通文件")
    magic = engine.read_exact(source, 8)
    source.seek(0)
    metadata, tag = b"", {}
    if magic == LEGACY_MAGIC:
        _, length, expected = LEGACY.unpack(engine.read_exact(source, LEGACY.size))
        engine.read_exact(source, LEGACY_EXTRA)
    else:
        engine.require(magic == MAGIC, "更新包格式错误")
        _, size, length, expected = HEADER.unpack(engine.read_exact(source, HEADER.size))
        engine.require(0 < size <= METADATA_LIMIT, "更新包构建信息长度错误")
        metadata = engine.read_exact(source, size)
        tag = engine.load_json(metadata)
        engine.require(isinstance(tag, dict) and set(tag) == {"release", "built_at"}, "更新包构建信息无效")
        engine.token(tag["release"])
        engine.require(isinstance(tag["built_at"], str), "更新包构建时间无效")
        try:
            built_at = datetime.strptime(tag["built_at"], "%Y-%m-%dT%H:%M:%SZ")
        except ValueError as error:
            raise engine.UpdateError("更新包构建时间无效") from error
        engine.require(built_at.isoformat(timespec="seconds")+"Z" == tag["built_at"], "更新包构建时间无效")
    engine.require(0 < length <= engine.MAX_ARCHIVE and source.tell()+length == info.st_size, "更新包长度错误")
    return length, expected, metadata, tag


def package_metadata(source):
    return read_header(source)[3]


def pack(source, output, release):
    output = Path(output)
    engine.require(output.suffix.lower() == ".bin", "更新包应使用 .bin 后缀")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as work:
        archive, binary = Path(work)/"payload", Path(work)/"update"
        manifest = check_contents(engine.pack(source, archive, release, BOARD, ARCH))
        tag = {"release": release, "built_at": datetime.now(timezone.utc).isoformat(timespec="seconds").replace("+00:00", "Z")}
        metadata = engine.canonical(tag)
        digest = hashlib.sha256(metadata)
        with archive.open("rb") as data:
            for block in iter(lambda: data.read(CHUNK), b""):
                digest.update(block)
        header = HEADER.pack(MAGIC, len(metadata), archive.stat().st_size, digest.digest())
        with binary.open("xb") as result, archive.open("rb") as data:
            result.write(header + metadata)
            shutil.copyfileobj(data, result, CHUNK)
            result.flush()
            os.fsync(result.fileno())
        os.replace(binary, output)
        engine.fsync_dir(output.parent)
    return {**manifest, **tag}


@contextlib.contextmanager
def verified_snapshot(source, scratch, notify):
    length, expected, metadata, tag = read_header(source)
    if scratch == engine.MANAGED_APP:
        engine.require(shutil.disk_usage(scratch).free >= length + engine.SYSTEM_RESERVE, "系统空间不足")
    with tempfile.TemporaryFile(dir=scratch) as copy:
        h = hashlib.sha256(metadata)
        remaining = length
        while remaining:
            block = engine.read_exact(source, min(remaining, CHUNK))
            h.update(block)
            copy.write(block)
            remaining -= len(block)
            notify(5 + 20*(length-remaining)//length, "正在校验整包 SHA-256")
        engine.require(not source.read(1) and h.digest() == expected, "整包 SHA-256 校验失败")
        copy.flush()
        manifest = check_contents(engine.inspect_package(copy, BOARD, ARCH,
            progress=lambda n,t: notify(25+20*n//max(1,t), "正在验证应用文件")))
        if tag:
            engine.require(tag["release"] == manifest["release"], "更新包版本信息不一致")
        yield copy, manifest, h.hexdigest(), tag


@contextlib.contextmanager
def sd_source(name):
    import photo_storage
    compatible = Path("/proc/device-tree/compatible").read_bytes().split(b"\0")
    engine.require(platform.machine() == ARCH and b"lckfb,tspi-v10" in compatible, "更新包与当前板卡不匹配")
    with photo_storage.open_volume("sd") as (mount, root):
        path = Path(name)
        engine.require(path.suffix.lower() == ".bin" and path.parent in (mount, mount/"updates"), "无效的 SD 卡更新路径")
        flags = os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW
        with contextlib.ExitStack() as stack:
            folder = root
            if path.parent != mount:
                folder = os.open("updates", flags | os.O_DIRECTORY, dir_fd=root)
                stack.callback(os.close, folder)
            stream = stack.enter_context(os.fdopen(os.open(path.name, flags | os.O_NONBLOCK, dir_fd=folder), "rb"))
            engine.require(os.fstat(stream.fileno()).st_dev == os.fstat(root).st_dev, "更新包不在所选 SD 卡")
            yield stream


def inspect_sd(name):
    with sd_source(name) as source, verified_snapshot(source, engine.MANAGED_APP, lambda *_: None) as result:
        _, manifest, digest, tag = result
        return {**tag, "release": manifest["release"], "sha256": digest, "files": len(manifest["files"]),
                "active": (engine.MANAGED_APP/"current").resolve().name == manifest["release"]}


def apply_sd(name, expected, notify):
    import photo_storage
    store = engine.Store(engine.MANAGED_APP, BOARD, ARCH)
    with store.lock():
        engine.require(not store.transaction.exists(), "正在恢复上一次更新")
        # A hard power cut may leave private staging directories. No valid
        # release ID starts with a dot and the updater lock excludes live writers.
        for staging in store.releases.glob(".staging-*"):
            if staging.is_dir() and not staging.is_symlink():
                shutil.rmtree(staging)
        with sd_source(name) as source, verified_snapshot(source, store.root, notify) as result:
            snapshot, manifest, actual, _ = result
            release = manifest["release"]
            engine.require(expected == actual, "所选更新包已改变，请重新验证")
            engine.require(store.link("current") != release, "当前已运行此版本")
            # Check recovery ordering before touching the installed application.
            subprocess.run(["systemctl", "is-active", "--quiet", "phaseone-update-recover.service"], check=True)
            engine.require(not photo_storage.writers_running() and not photo_storage.export_pending(),
                           "正在拍摄、保存或共享照片，请完成后再更新")
            if (store.releases/release).exists():
                engine.require(store.verify_release(release) == manifest, "此版本号已被其他内容使用")
            else:
                store.install(snapshot, progress=lambda n,t: notify(45+35*n//max(1,t), "正在写入新版本"))
            notify(82, "正在复核写入并切换版本")
            check = ["/usr/bin/python3", "-B", str(HERE/"check_runtime.py"), "{release}"]
            store.activate(release, check+["--offline"], check, SERVICE,
                           progress=lambda stage: notify(92, "正在启动并检查新版本" if stage=="health" else "正在恢复上一版本"))
        return release


def main():
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest="cmd", required=True)
    verify = sub.add_parser("verify-file")
    verify.add_argument("name")
    build = sub.add_parser("pack")
    for key in ("source","output","release"): build.add_argument(key)
    sub.add_parser("verify-sd").add_argument("name")
    apply = sub.add_parser("apply-sd")
    apply.add_argument("name")
    apply.add_argument("digest")
    a = p.parse_args()
    if a.cmd == "pack":
        m = pack(a.source,a.output,a.release)
        print(json.dumps({"release":m["release"],"built_at":m["built_at"],"files":len(m["files"])}))
    elif a.cmd == "verify-file":
        with open(a.name, "rb") as source, verified_snapshot(source, None, lambda *_: None) as result:
            print(json.dumps({**result[3], "release":result[1]["release"],"files":len(result[1]["files"]),"sha256":result[2]}))
    elif a.cmd == "verify-sd":
        print(json.dumps(inspect_sd(a.name), ensure_ascii=False))
    else:
        from update_screen import run
        return run(lambda notify: apply_sd(a.name,a.digest,notify))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as error:
        print(json.dumps({"error": str(error)}, ensure_ascii=False))
        sys.exit(1)
