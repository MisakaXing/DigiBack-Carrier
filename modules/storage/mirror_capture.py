"""Publish developed photos and optionally copy the same outputs to SD."""
import errno
import fcntl
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
import time

from photo_storage import SD, MOUNT, mounted, sd_device, sd_identity, sd_mount_format


def mirror(source, root):
    if root != SD / "photos" or not mounted(SD) or not root.is_dir():
        raise RuntimeError("SD 照片卷未挂载")
    with os.scandir(source) as entries:
        files = [Path(entry.path) for entry in entries if entry.is_file(follow_symlinks=False)]
    if not (source / "meta.json").is_file():
        raise RuntimeError("缺少照片描述文件")
    target_session = root / source.parent.name
    target_session.mkdir(exist_ok=True)
    final = target_session / source.name
    with tempfile.TemporaryDirectory(dir=target_session, prefix=".copy-") as stage:
        staging = Path(stage) / "frame"
        staging.mkdir()
        for path in files:
            with path.open("rb") as inp, (staging / path.name).open("xb") as out:
                shutil.copyfileobj(inp, out, length=1024 * 1024)
                out.flush()
                os.fsync(out.fileno())
        staging.rename(final)
        fd = os.open(target_session, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)


def photo_root(root):
    if root not in (MOUNT / "photo", SD / "photo"):
        raise RuntimeError("无效的照片卷")
    info = mounted(root.parent)
    if not info or "rw" not in info["options"].split(","):
        raise RuntimeError(f"照片卷当前不可写：{root.parent}")
    if root.parent == SD:
        disk = sd_device()
        if disk is None:
            raise RuntimeError("SD 卡已拔出")
        sd_mount_format(info, disk, sd_identity(disk))
    if root.is_symlink() or not root.is_dir():
        raise RuntimeError("照片目录不可用")


def publish(source, iiq, jpeg, roots, directory, stem):
    from package_h25_iiq import publish_without_replacement
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,128}", stem):
        raise RuntimeError("无效的照片名称")
    if not re.fullmatch(r"(?:\d{6}|\d{4}|\d{4}/\d{2}|\d{4}/\d{2}/\d{2})?", directory):
        raise RuntimeError("无效的照片日期目录")
    files = [(source / iiq, ".IIQ")]
    if jpeg:
        files.append((source / jpeg, ".jpg"))
    if any(not path.is_file() or path.is_symlink() or path.parent != source for path, _ in files):
        raise RuntimeError("缺少拍摄输出文件")
    saved = []
    for root in roots:
        photo_root(root)
        target = root
        for component in directory.split("/") if directory else ():
            target = target / component
            target.mkdir(exist_ok=True)
            if target.is_symlink():
                raise RuntimeError("照片日期目录异常")
        pending = []
        with tempfile.TemporaryDirectory(dir=target, prefix=".saving-") as staging:
            for path, suffix in files:
                final = target / (stem + suffix)
                if final.is_symlink():
                    raise RuntimeError(f"照片目标异常：{final.name}")
                if final.exists():
                    with path.open("rb") as a, final.open("rb") as b:
                        while True:
                            data = a.read(1024 * 1024)
                            if data != b.read(1024 * 1024):
                                raise RuntimeError(f"照片名称已存在：{final.name}")
                            if not data:
                                break
                    continue
                intermediate = Path(staging) / final.name
                with path.open("rb") as inp, intermediate.open("xb") as out:
                    shutil.copyfileobj(inp, out, length=1024 * 1024)
                    out.flush()
                    os.fsync(out.fileno())
                pending.append((intermediate, final))
            photo_root(root)
            for intermediate, final in pending:
                try:
                    publish_without_replacement(intermediate, final)
                except OSError as error:
                    # Old FUSE volumes do not implement renameat2 flags. The
                    # storage lock serializes our writers and USB is read-only.
                    if error.errno not in (errno.EINVAL, errno.EOPNOTSUPP, errno.ENOSYS, errno.EPERM):
                        raise
                    if os.path.lexists(final):
                        raise FileExistsError(final) from error
                    os.rename(intermediate, final)
            fd = os.open(target, os.O_RDONLY | os.O_DIRECTORY)
            try:
                try:
                    os.fsync(fd)
                except OSError as error:
                    if error.errno not in (errno.EINVAL, errno.EOPNOTSUPP, errno.ENOSYS):
                        raise
                    from photo_storage import run
                    run("sync", "-f", target)
            finally:
                os.close(fd)
        saved.append(str(target / (stem + (".jpg" if jpeg else ".IIQ"))))
    return saved


if __name__ == "__main__":
    try:
        if sys.argv[1] == "publish":
            _, _, source, iiq, jpeg, primary, secondary, directory, stem = sys.argv
            roots = [Path(primary)] + ([Path(secondary)] if secondary else [])
            with open('/run/phaseone-storage.lock','w') as lock:
                deadline = time.monotonic() + 5
                while True:
                    try:
                        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
                        break
                    except BlockingIOError as error:
                        if time.monotonic()>=deadline:
                            raise RuntimeError("照片卷忙，原始数据仍保存在接收缓存") from error
                        time.sleep(.05)
                print(json.dumps({"saved":publish(Path(source),iiq,jpeg,roots,directory,stem)}))
        else:
            mirror(Path(sys.argv[1]), Path(sys.argv[2]))
    except (OSError, RuntimeError) as exc:
        print(str(exc), file=sys.stderr)
        sys.exit(1)
