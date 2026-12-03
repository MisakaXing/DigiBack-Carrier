#!/usr/bin/env python3
"""Provision and mount the private, physically reserved recording workspace."""
import argparse
import fcntl
import os
from pathlib import Path
import shutil
import stat
import subprocess
import tempfile

GIB = 1024**3
SYSTEM_RESERVE = 4 * GIB
CAPTURE_CAPACITY = 3 * GIB
BASE = Path('/userdata/phaseone')
IMAGE = BASE / 'storage/capture-work.ext4'
MOUNT = Path('/mnt/phaseone-capture-work')


def run(*args):
    return subprocess.run(args, text=True, check=True, timeout=90,
                          stdout=subprocess.PIPE).stdout.strip()


def validate_image(path):
    info = path.lstat()
    if (not stat.S_ISREG(info.st_mode) or info.st_uid != 0 or info.st_mode & 0o077
            or info.st_size != CAPTURE_CAPACITY or info.st_blocks * 512 < CAPTURE_CAPACITY):
        raise RuntimeError('拍摄暂存卷未完整预分配，或文件权限异常')


def provision():
    # Recover only abandoned candidates from this helper. The final image is
    # installed by a hard link after mkfs and fsync, under the same lock.
    for candidate in IMAGE.parent.glob('.capture-work-*'):
        info = candidate.lstat()
        if stat.S_ISREG(info.st_mode) and info.st_uid == 0 and not info.st_mode & 0o077:
            candidate.unlink()
    if os.path.lexists(IMAGE):
        validate_image(IMAGE)
        return
    if shutil.disk_usage(BASE).free < CAPTURE_CAPACITY + SYSTEM_RESERVE:
        raise RuntimeError('无法分配 3 GiB 拍摄暂存并保留 4 GiB 系统空间')
    IMAGE.parent.mkdir(exist_ok=True)
    fd, name = tempfile.mkstemp(prefix='.capture-work-', dir=IMAGE.parent)
    path = Path(name)
    try:
        os.posix_fallocate(fd, 0, CAPTURE_CAPACITY)
        # mkfs discard would punch holes and undo the physical reservation.
        run('mkfs.ext4', '-q', '-F', '-m', '0', '-L', 'DB_CAPTURE',
            '-E', 'nodiscard,lazy_itable_init=0,lazy_journal_init=0', path)
        validate_image(path)
        if shutil.disk_usage(BASE).free < SYSTEM_RESERVE:
            raise RuntimeError('拍摄暂存建成后无法保留至少 4 GiB 系统空间')
        os.fsync(fd)
        os.link(path, IMAGE)
        directory = os.open(IMAGE.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
    finally:
        os.close(fd)
        path.unlink(missing_ok=True)


def mount():
    validate_image(IMAGE)
    MOUNT.mkdir(mode=0o700, exist_ok=True)
    if MOUNT.is_symlink():
        raise RuntimeError('拍摄暂存挂载路径异常')
    if not os.path.ismount(MOUNT):
        # Keep the ext4 loop image fully allocated for the life of the volume.
        run('mount', '-t', 'ext4', '-o', 'loop,rw,nodev,nosuid,noexec,nodiscard', IMAGE, MOUNT)
    source, filesystem, options = run(
        'findmnt', '-nro', 'SOURCE,FSTYPE,OPTIONS', '--mountpoint', MOUNT).split()
    if (filesystem != 'ext4' or 'rw' not in options.split(',')
            or 'discard' in options.split(',')
            or run('losetup', '-n', '-O', 'BACK-FILE', source) != str(IMAGE)):
        raise RuntimeError('拍摄暂存实际挂载与预分配卷不符')
    frames = MOUNT / 'frames'
    frames.mkdir(mode=0o700, exist_ok=True)
    if frames.is_symlink() or not frames.is_dir():
        raise RuntimeError('拍摄暂存目录异常')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=['provision', 'mount'])
    args = parser.parse_args()
    with open('/run/phaseone-capture-work.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if args.command == 'provision':
            provision()
        mount()


if __name__ == '__main__':
    main()
