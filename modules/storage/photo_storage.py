#!/usr/bin/env python3
"""TS1F photo volume, removable SD tools and consent-gated read-only USB export."""
import argparse, contextlib, fcntl, json, os, re, selectors, shutil, stat, subprocess, sys, time, uuid
import errno
from pathlib import Path
BASE=Path('/userdata/phaseone')
IMAGE=BASE/'storage/internal-photos.img'
MOUNT=Path('/mnt/phaseone-internal')
SD=Path('/mnt/phaseone-sd')
STATE=BASE/'storage/export-state.json'
SD_MOUNT_STATE=Path('/run/phaseone-sd-mounted.json')
EXFAT_FUSE=Path('/usr/local/lib/phaseone/exfat/mount.exfat-fuse')
GADGET=Path('/sys/kernel/config/usb_gadget/rockchip')
CONFIG=GADGET/'configs/b.1'
FUNCTION=GADGET/'functions/mass_storage.phaseone'
LINK=CONFIG/'phaseone-photos'
GIB=1024**3
RESERVE=4*GIB
CAPTURE_RESERVE=3*GIB
SIZE=64*GIB
LOG_LIMIT = 8 * 1024**2
INTERNAL_MOUNT_ERROR=Path('/run/phaseone-internal-mount-error')
PACKAGE_LIMIT = 512 * 1024**2 + 1076
PACKAGE_SCAN_LIMIT = 8192
PACKAGE_RESULT_LIMIT = 128

def run(*args,timeout=30,pass_fds=(),env=None):
    return subprocess.run(list(map(str,args)),check=True,text=True,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=timeout,pass_fds=pass_fds,env=env).stdout.strip()
def read(path,default=''):
    try:return Path(path).read_text().strip()
    except OSError:return default

def write(path,value):Path(path).write_text(str(value)+'\n')
def save_state(data):
    STATE.parent.mkdir(parents=True,exist_ok=True)
    temp=STATE.with_suffix('.tmp')
    with temp.open('w') as f:os.fchmod(f.fileno(),0o600);json.dump(data,f);f.flush();os.fsync(f.fileno())
    os.replace(temp,STATE)
    fd=os.open(STATE.parent,os.O_RDONLY);os.fsync(fd);os.close(fd)
def mounts(strict=False):
    try:return json.loads(run('findmnt','--json','-o','TARGET,SOURCE,FSTYPE,OPTIONS,MAJ:MIN'))['filesystems']
    except (subprocess.CalledProcessError,KeyError) as error:
        if strict:
            raise RuntimeError('无法核对系统挂载，已停止格式化') from error
        return []
def flatten(items):
    for i in items:
        yield i
        yield from flatten(i.get('children',[]))
def mounted(path):return next((i for i in flatten(mounts()) if i['target']==str(path)),None)
def exported():return read(FUNCTION/'lun.0/file')==str(IMAGE)
def export_pending():return STATE.exists() or LINK.is_symlink() or exported()
def safe_image():
    s=IMAGE.lstat()
    if not stat.S_ISREG(s.st_mode) or s.st_uid!=0 or s.st_mode&0o022 or s.st_size<GIB or s.st_size%GIB:raise RuntimeError('照片卷文件身份/大小异常，拒绝映射')
def assert_capacity(free, requested=SIZE):
    if free - requested < RESERVE:
        raise RuntimeError('空间不足：必须为系统保留至少 4 GiB')


def image_capacity(free):
    try:
        work = (IMAGE.parent/'capture-work.ext4').lstat()
    except FileNotFoundError:
        work = None
    # The disk-usage reading already excludes a fully preallocated workspace.
    reserved = RESERVE if (work and stat.S_ISREG(work.st_mode) and
                           work.st_uid == 0 and not work.st_mode & 0o077 and
                           work.st_size == CAPTURE_RESERVE and
                           work.st_blocks * 512 >= CAPTURE_RESERVE) else RESERVE + CAPTURE_RESERVE
    size = (free - reserved) // GIB * GIB
    if size < GIB:
        raise RuntimeError('保留系统和拍摄暂存空间后，空间不足以创建照片卷')
    return size


def sd_device():
    # mmcblk numbering can change with probe order. Card type comes from MMC.
    disks = [
        disk for disk in Path('/sys/class/block').glob('mmcblk*')
        if re.fullmatch(r'mmcblk[0-9]+', disk.name) and read(disk / 'device/type') == 'SD'
        and Path('/dev', disk.name).is_block_device()
    ]
    return f'/dev/{disks[0].name}' if len(disks) == 1 else None


def validate_sd(device, fstype, disk=None):
    disk = disk or sd_device()
    if not disk or not re.fullmatch(re.escape(disk) + r'(?:p[1-9][0-9]*)?', device):
        raise RuntimeError('拒绝挂载非 SD 设备')
    if fstype == 'fuseblk':
        fstype = run('blkid', '-p', '-s', 'TYPE', '-o', 'value', device)
        if fstype != 'exfat':
            raise RuntimeError('无法确认 FUSE 存储为 exFAT')
    if fstype not in ('vfat', 'ext4', 'exfat'):
        raise RuntimeError('SD 文件系统不支持，保留原卡数据')
    return fstype

def sd_identity(disk):
    sysfs=Path('/sys/class/block')/Path(disk).name
    return [disk,read(sysfs/'diskseq'),read(sysfs/'device/cid')]


def sd_mount_format(info,disk,identity):
    source=info['source']
    mounted_type=info['fstype']
    expected_type='exfat' if mounted_type=='fuseblk' else mounted_type
    validate_sd(source,expected_type,disk)
    try:
        state=json.loads(read(SD_MOUNT_STATE,'{}'))
    except ValueError:
        state={}
    if isinstance(state,dict) and state.get('source')==source and state.get('filesystem')==expected_type:
        if state.get('identity')!=identity:
            raise RuntimeError('SD 卡已更换，原挂载需要重新建立')
        return expected_type
    # Older releases did not record card identity. Verify the actual device
    # signature instead of trusting the VFS mount that can outlive hot removal.
    actual=run('blkid','-p','-s','TYPE','-o','value',source,timeout=4)
    if actual!=expected_type:
        raise RuntimeError(f'SD 卡已更换，原挂载为 {expected_type}，当前为 {actual}')
    return expected_type


def format_image():
    run('mkfs.vfat', '-F', '32', '-s', '64', '-n', 'PHASEPHOTOS', IMAGE, timeout=120)


def initialize():
    if IMAGE.exists():
        raise RuntimeError('照片卷已存在，不会覆盖或格式化')
    size = image_capacity(shutil.disk_usage(BASE).free)
    if not shutil.which('mkfs.vfat'):
        raise RuntimeError('缺少 mkfs.vfat')
    IMAGE.parent.mkdir(parents=True, exist_ok=True)
    with IMAGE.open('xb') as target:
        os.fchmod(target.fileno(), 0o600)
    try:
        run('fallocate', '-l', size, IMAGE, timeout=120)
        format_image()
    except Exception:
        IMAGE.unlink(missing_ok=True)
        raise
    mount_internal()


def reset_internal():
    """Explicit maintainer command. Drops the allocated photo volume and its old photo tree."""
    safe_image()
    if writers_running() or exported() or STATE.exists():
        raise RuntimeError('请先停止拍摄、显影和 USB 照片导出')
    if not shutil.which('mkfs.vfat'):
        raise RuntimeError('缺少 mkfs.vfat')
    if current := mounted(MOUNT):
        if run('losetup', '-n', '-O', 'BACK-FILE', current['source']) != str(IMAGE):
            raise RuntimeError('照片挂载点被其他卷占用')
        run('sync', '-f', MOUNT)
        run('umount', MOUNT)
    if run('losetup', '-j', IMAGE):
        raise RuntimeError('照片镜像仍由 loop 设备使用')

    # The old layout retained a second copy here after the FAT migration.
    legacy = BASE / 'photos'
    if legacy.exists():
        if legacy.resolve() != legacy or not legacy.is_dir() or any(
            Path(info['target']) == legacy or legacy in Path(info['target']).parents
            for info in flatten(mounts(strict=True))
        ):
            raise RuntimeError('旧照片目录异常')
        shutil.rmtree(legacy)

    size = image_capacity(shutil.disk_usage(BASE).free + IMAGE.stat().st_blocks * 512)
    # Allocate any extra blocks before replacing the FAT tables.
    if size > IMAGE.stat().st_size:
        run('fallocate', '-l', size, IMAGE, timeout=120)
    else:
        os.truncate(IMAGE, size)
    format_image()
    mount_internal()


def check_internal_fat():
    env = {**os.environ, 'LC_ALL': 'C'}
    try:
        run('fsck.vfat', '-n', IMAGE, timeout=60, env=env)
        return
    except subprocess.CalledProcessError as error:
        # dosfstools returns 1 even for a complete scan with only a dirty flag.
        # Accept only that repair, including its matching boot-copy flag difference.
        dirty_only = re.fullmatch(
            r'fsck\.fat [^\n]+\n(?:There are differences between boot sector and its backup\.\n'
            r'This is mostly harmless\. Differences: \(offset:original/backup\)\n'
            r'[ \t]+65:01/00\n[ \t]+Not automatically fixing this\.\n)?'
            r'Dirty bit is set\. Fs was not properly unmounted and some data may be corrupt\.\n'
            r'[ \t]+Automatically removing dirty bit\.\n\s*Leaving filesystem unchanged\.\n'
            r'[^\n]+: \d+ files, \d+/\d+ clusters\n?', error.stdout)
        if error.returncode != 1 or error.stderr.strip() or not dirty_only:
            raise RuntimeError(f'机内照片卷检查失败\n{(error.stdout + error.stderr).strip()}') from error
    if exported() or STATE.exists() or run('losetup', '-j', IMAGE):
        raise RuntimeError('机内照片卷正在使用，无法清除未卸载标记')
    try:
        run('fsck.vfat', '-a', IMAGE, timeout=60, env=env)
    except subprocess.CalledProcessError as error:
        if error.returncode != 1:
            raise RuntimeError(f'机内照片卷恢复失败\n{(error.stdout + error.stderr).strip()}') from error
    run('fsck.vfat', '-n', IMAGE, timeout=60, env=env)


def _mount_internal():
    safe_image()
    if export_pending():raise RuntimeError('请先结束 USB 照片共享，再挂载机内卷')
    MOUNT.mkdir(parents=True,exist_ok=True)
    current=mounted(MOUNT)
    if current:
        backing=run('losetup','-n','-O','BACK-FILE',current['source'])
        if backing!=str(IMAGE):raise RuntimeError('照片挂载点被其他卷占用')
    else:
        check_internal_fat()
        run('mount','-t','vfat','-o','loop,rw,nodev,nosuid,noexec,umask=0077',IMAGE,MOUNT)
    (MOUNT/'photo').mkdir(exist_ok=True)


def mount_internal():
    try:
        _mount_internal()
    except Exception as error:
        try:
            details='\n'.join(filter(None,(str(error),getattr(error,'stderr',''))))
            write(INTERNAL_MOUNT_ERROR,details)
        except OSError:
            pass
        raise
    with contextlib.suppress(OSError):
        INTERNAL_MOUNT_ERROR.unlink(missing_ok=True)


def retry_internal_mount():
    if export_pending() and not exported():
        end_export()
    else:
        current=mounted(MOUNT)
        if current and 'ro' in current.get('options','').split(','):
            if writers_running():
                raise RuntimeError('机内照片卷为只读，请等当前写入结束后重试')
            safe_image()
            if exported() or run('losetup','-n','-O','BACK-FILE',current['source'])!=str(IMAGE):
                raise RuntimeError('无法安全重挂载机内照片卷')
            run('umount',MOUNT)
        mount_internal()
def mount_sd():
    disk = sd_device()
    if not disk:
        raise RuntimeError('内核尚未枚举 SD 卡')
    identity=sd_identity(disk)
    if current := mounted(SD):
        try:
            sd_mount_format(current,disk,identity)
            os.statvfs(SD)
        except (RuntimeError,subprocess.CalledProcessError):
            # Only reclaim the application's own mount path and verified SD
            # device. Normal umount refuses when any file handle is still open.
            validate_sd(current['source'],'exfat' if current['fstype']=='fuseblk' else current['fstype'],disk)
            run('umount',SD)
            SD_MOUNT_STATE.unlink(missing_ok=True)
        except OSError as error:
            if error.errno!=errno.ENOTCONN or current['fstype']!='fuseblk':
                raise
            # A FUSE mount can remain listed after its server has exited.
            validate_sd(current['source'],'exfat',disk)
            run('umount',SD)
            SD_MOUNT_STATE.unlink(missing_ok=True)
        else:
            state={'source':current['source'],'filesystem':'exfat' if current['fstype']=='fuseblk' else current['fstype'],
                   'identity':identity}
            SD_MOUNT_STATE.write_text(json.dumps(state))
            (SD / 'photo').mkdir(exist_ok=True)
            return
    info = json.loads(run('lsblk', '-J', '-p', '--tree', '-o', 'PATH,FSTYPE,TYPE', disk))
    devices = info.get('blockdevices', [])
    candidates = devices[0].get('children', []) or devices if devices else []
    for candidate in candidates:
        fstype = candidate.get('fstype')
        if fstype not in ('vfat', 'ext4', 'exfat'):
            continue
        path = candidate['path']
        if sd_device() != disk or sd_identity(disk)!=identity:
            raise RuntimeError('SD 卡在挂载前已拔出')
        validate_sd(path, fstype, disk)
        if any(m['source'] == path for m in flatten(mounts())):
            raise RuntimeError('SD 卡已挂载到其他位置')
        SD.mkdir(parents=True, exist_ok=True)
        try:
            flags = 'rw,nodev,nosuid,noexec'
            if fstype == 'exfat' and EXFAT_FUSE.is_file() and 'exfat' not in read('/proc/filesystems').split():
                run('systemd-run','--quiet','--collect',
                    '--unit=phaseone-sd-exfat-'+uuid.uuid4().hex,
                    '--service-type=forking',
                    '--setenv=LD_LIBRARY_PATH='+str(EXFAT_FUSE.parent),
                    EXFAT_FUSE,'-o',flags,path,SD)
            else:
                run('mount', '-t', fstype, '-o', flags, path, SD)
        except subprocess.CalledProcessError as error:
            raise RuntimeError(f'SD 卡挂载失败（{fstype}）\n{(error.stderr or error.stdout).strip()}') from error
        if sd_device()!=disk or sd_identity(disk)!=identity:
            run('umount',SD)
            raise RuntimeError('SD 卡在挂载期间已拔出或更换')
        if not mounted(SD):
            raise RuntimeError('SD 卡挂载进程退出，照片卷未就绪')
        SD_MOUNT_STATE.write_text(json.dumps({'source':path,'filesystem':fstype,'identity':identity}))
        (SD / 'photo').mkdir(exist_ok=True)
        return
    raise RuntimeError('SD 卡未找到支持的文件系统（FAT、exFAT 或 ext4）')


def device_number(number):
    return f'{os.major(number)}:{os.minor(number)}'


def sd_format_target():
    disk = sd_device()
    if not disk:
        raise RuntimeError('内核尚未枚举 SD 卡')
    block = Path('/sys/class/block') / Path(disk).name
    cid = read(block / 'device/cid')
    # MMC creates and removes the block device itself when the card changes.
    # Its generic "removable" flag need not be set even for a physical SD card.
    if not re.fullmatch(r'[0-9a-fA-F]{32}', cid):
        raise RuntimeError('无法确认可移动 SD 卡身份')
    topology = json.loads(run('lsblk', '-J', '-p', '--tree', '-o', 'PATH,TYPE,MAJ:MIN,PTTYPE', disk))['blockdevices']
    if len(topology) != 1 or topology[0]['path'] != disk or topology[0]['type'] != 'disk':
        raise RuntimeError('无法确认 SD 卡的块设备拓扑')
    devices = topology[0].get('children', [])
    if len(devices) > 1 or any(d['type'] != 'part' or d.get('children') for d in devices):
        raise RuntimeError('SD 卡含多个分区或设备映射，无法安全格式化')
    if not devices and topology[0].get('pttype'):
        raise RuntimeError('SD 卡分区表存在，但内核未识别可格式化分区')
    target = devices[0] if devices else topology[0]
    validate_sd(target['path'], 'vfat', disk)
    for device in [topology[0], *devices]:
        identity = os.stat(device['path'], follow_symlinks=False)
        holders = Path('/sys/class/block') / Path(device['path']).name / 'holders'
        if (not stat.S_ISBLK(identity.st_mode) or device_number(identity.st_rdev) != device['maj:min']
                or any(holders.iterdir()) or identity.st_rdev == os.stat('/').st_dev):
            raise RuntimeError('SD 卡正被系统使用或块设备身份已改变')
    return disk, cid, target['path'], target['maj:min'], topology[0]['maj:min']


def format_sd():
    if writers_running() or exported() or STATE.exists():
        raise RuntimeError('请先停止拍摄、显影和 USB 照片导出')
    if not shutil.which('mkfs.vfat'):
        raise RuntimeError('缺少 mkfs.vfat')
    identity = sd_format_target()
    _, _, target, partition_number, disk_number = identity

    def card_mounts():
        records = list(flatten(mounts(strict=True)))
        return [m for m in records if m.get('maj:min') in (disk_number, partition_number)
                or Path(m['target']) == SD or SD in Path(m['target']).parents]

    used = card_mounts()
    if used:
        if (len(used) != 1 or used[0]['target'] != str(SD) or used[0]['source'] != target
                or (used[0].get('maj:min') != partition_number and used[0].get('fstype') != 'fuseblk')):
            raise RuntimeError('SD 卡仍在其他位置挂载')
        run('sync', '-f', SD)
        run('umount', SD)
    try:
        if card_mounts() or sd_format_target() != identity:
            raise RuntimeError('SD 卡在格式化前已拔出、替换或挂载')
        # Pass an open block-device reference so mkfs can't create a replacement
        # file under /dev or follow a changed device node. mkfs opens it exclusively.
        fd = os.open(target, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC)
        try:
            info = os.fstat(fd)
            if (not stat.S_ISBLK(info.st_mode) or device_number(info.st_rdev) != partition_number
                    or sd_format_target() != identity):
                raise RuntimeError('SD 卡在打开设备后已改变')
            run('mkfs.vfat', '-F', '32', '--mbr=no', '-n', 'PHASESD', f'/proc/self/fd/{fd}', timeout=120, pass_fds=(fd,))
        finally:
            os.close(fd)
    except Exception:
        if used:
            with contextlib.suppress(OSError, RuntimeError, subprocess.SubprocessError):
                if sd_format_target() == identity:
                    mount_sd()
        raise
    if sd_format_target() != identity:
        raise RuntimeError('格式化完成，但 SD 卡已拔出或替换')
    mount_sd()


@contextlib.contextmanager
def open_volume(medium, writable=False):
    path = MOUNT if medium == 'internal' else SD
    info = mounted(path)
    if not info or (writable and 'rw' not in info['options'].split(',')):
        raise RuntimeError('目标存储未挂载或仅可读取' if writable else 'SD 卡未挂载')
    if medium == 'internal':
        safe_image()
        if exported() or STATE.exists() or run('losetup', '-n', '-O', 'BACK-FILE', info['source']) != str(IMAGE):
            raise RuntimeError('机内照片卷不可用或正在通过 USB 导出')
    else:
        disk=sd_device()
        if not disk:
            raise RuntimeError('SD 卡已拔出')
        sd_mount_format(info,disk,sd_identity(disk))
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
    try:
        if device_number(os.fstat(fd).st_dev) != info.get('maj:min') or mounted(path) != info:
            raise RuntimeError('存储挂载已改变，请重试')
        yield path, fd
    finally:
        os.close(fd)


def write_journal(output, limit):
    cmd = ('journalctl', '--boot', '--lines=10000', '--no-pager', '--output=short-iso')
    notice = '\n[日志已达到导出大小上限]\n'.encode()
    remaining = limit - len(notice)
    deadline = time.monotonic() + 20
    with subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL) as source:
        try:
            with selectors.DefaultSelector() as events:
                events.register(source.stdout, selectors.EVENT_READ)
                while True:
                    wait = deadline - time.monotonic()
                    if wait <= 0 or not events.select(wait):
                        raise RuntimeError('读取系统日志超时')
                    chunk = os.read(source.stdout.fileno(), min(65536, remaining + 1))
                    if not chunk:
                        break
                    if len(chunk) > remaining:
                        output.write(chunk[:remaining])
                        output.write(notice)
                        source.kill()
                        return
                    output.write(chunk)
                    remaining -= len(chunk)
            if source.wait(timeout=max(0, deadline - time.monotonic())):
                raise RuntimeError('无法读取系统日志')
        finally:
            if source.poll() is None:
                source.kill()


def export_logs(medium):
    with open_volume(medium, writable=True) as (path, volume_fd):
        fs = os.fstatvfs(volume_fd)
        limit = min(LOG_LIMIT, fs.f_bavail * fs.f_frsize - 65536)
        if limit < 65536:
            raise RuntimeError('可用空间不足，无法导出日志')
        date = time.strftime('%Y%m%d-%H%M%SZ', time.gmtime())
        filename = f'DigiBack-log-{date}-{uuid.uuid4().hex}.txt'
        temporary = f'.DigiBack-log-{uuid.uuid4().hex}.tmp'
        flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_CLOEXEC
        temporary_fd = os.open(temporary, flags, 0o600, dir_fd=volume_fd)
        try:
            with os.fdopen(temporary_fd, 'wb') as output:
                write_journal(output, limit)
                output.flush()
                os.fsync(output.fileno())
                size = output.tell()
            os.rename(temporary, filename, src_dir_fd=volume_fd, dst_dir_fd=volume_fd)
            os.fsync(volume_fd)
        finally:
            with contextlib.suppress(FileNotFoundError):
                os.unlink(temporary, dir_fd=volume_fd)
        return {'log_path': str(path / filename), 'log_size_bytes': size}


def scan_packages(fd, prefix, packages, metadata_reader):
    with os.scandir(fd) as entries:
        for visited, entry in enumerate(entries):
            if visited >= PACKAGE_SCAN_LIMIT:
                return True
            if not re.fullmatch(r'[^\x00-\x1f\x7f]+\.bin', entry.name, re.IGNORECASE):
                continue
            try:
                info = entry.stat(follow_symlinks=False)
            except FileNotFoundError:
                continue
            if stat.S_ISREG(info.st_mode) and 0 < info.st_size <= PACKAGE_LIMIT:
                if len(packages) >= PACKAGE_RESULT_LIMIT:
                    return True
                package = {'name': entry.name, 'path': str(prefix / entry.name), 'size_bytes': info.st_size}
                if metadata_reader:
                    try:
                        flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK
                        with os.fdopen(os.open(entry.name, flags, dir_fd=fd), 'rb') as source:
                            if os.fstat(source.fileno()).st_dev != os.fstat(fd).st_dev:
                                continue
                            package.update(metadata_reader(source))
                    except Exception:
                        package['invalid_header'] = True
                packages.append(package)
    return False


def update_packages(metadata_reader=None):
    packages = []
    limited = False
    if sd_device():
        with open_volume('sd') as (path, fd):
            limited = scan_packages(fd, path, packages, metadata_reader)
            try:
                flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC
                updates_fd = os.open('updates', flags, dir_fd=fd)
            except (FileNotFoundError, NotADirectoryError):
                pass
            else:
                try:
                    if os.fstat(updates_fd).st_dev == os.fstat(fd).st_dev:
                        limited |= scan_packages(updates_fd, path / 'updates', packages, metadata_reader)
                finally:
                    os.close(updates_fd)
    packages.sort(key=lambda p: (p['name'].casefold(), p['path']))
    packages.sort(key=lambda p: p.get('built_at', ''), reverse=True)
    if packages and packages[0].get('built_at'):
        packages[0]['latest'] = True
    return {'packages': packages, 'scan_limited': limited}


def writers_running():
    found=[]
    for p in Path('/proc').glob('[0-9]*'):
        try:argv=(p/'cmdline').read_bytes().split(b'\0')
        except OSError:continue
        name=Path(os.fsdecode(argv[0])).name if argv else ''
        if ((name in ('phaseone','phaseone-raw') and any(x in argv for x in (b'listen',b'capture')))
            or (name=='phaseone-viewer' and b'--render' in argv)
            or any(Path(os.fsdecode(arg)).name in ('package_h25_iiq.py','mirror_capture.py') for arg in argv)):
            found.append(p.name)
    return found

def begin_export():
    if exported():return
    safe_image()
    if writers_running():raise RuntimeError('相机/显影仍在写入，尚不能导出')
    if not host_connected():raise RuntimeError('没有检测到电脑USB连接')
    if not GADGET.is_dir():raise RuntimeError('USB设备模式未就绪')
    udc=read(GADGET/'UDC')
    if not udc:raise RuntimeError('USB控制器未绑定')
    links={p.name:os.readlink(p) for p in CONFIG.iterdir() if p.is_symlink()}
    journal={'phase':'preparing','udc':udc,'links':links}
    save_state(journal)
    try:
        if mounted(MOUNT):run('sync','-f',MOUNT);run('umount',MOUNT)
        if mounted(MOUNT):raise RuntimeError('照片卷仍已挂载')
        # A failed prior mount may leave a loop reference briefly alive.
        # Do not expose the same image through both block paths.
        run('udevadm','settle','--timeout=5')
        if run('losetup','-j',IMAGE):raise RuntimeError('机内照片卷仍由本机占用，请稍后重试')
        write(GADGET/'UDC','')
        for name in links:(CONFIG/name).unlink()
        FUNCTION.mkdir(exist_ok=True)
        write(FUNCTION/'lun.0/ro',1);write(FUNCTION/'lun.0/removable',1)
        write(FUNCTION/'lun.0/file',IMAGE)
        LINK.symlink_to(FUNCTION)
        write(GADGET/'UDC',udc)
        if read(FUNCTION/'lun.0/ro')!='1':raise RuntimeError('只读属性校验失败')
        journal['phase']='exported';save_state(journal)
    except Exception:
        end_export();raise

def end_export():
    journal=json.loads(read(STATE,'{}'))
    if journal or exported() or LINK.is_symlink():
        if read(GADGET/'UDC'):write(GADGET/'UDC','')
        if LINK.is_symlink():LINK.unlink()
        if FUNCTION.exists():write(FUNCTION/'lun.0/file','')
        for name,target in journal.get('links',{}).items():
            if '/' in name or name in ('.','..'):raise RuntimeError('USB恢复记录异常')
            p=CONFIG/name
            resolved=(CONFIG/target).resolve()
            if resolved.parent!=GADGET/'functions':raise RuntimeError('USB恢复目标异常')
            # Configfs resolves the new symlink target from the caller's working directory.
            if not p.exists() and not p.is_symlink():p.symlink_to(resolved)
        udc=journal.get('udc','')
        if udc and not (Path('/sys/class/udc')/udc).is_dir():raise RuntimeError('USB恢复控制器异常')
        if udc:write(GADGET/'UDC',udc)
        STATE.unlink(missing_ok=True)
        directory=os.open(STATE.parent,os.O_RDONLY|os.O_DIRECTORY)
        try:os.fsync(directory)
        finally:os.close(directory)
    if IMAGE.exists():mount_internal()
def host_connected():
    # UDC can enumerate the existing non-storage function before user approval.
    states=[read(p/'state') for p in Path('/sys/class/udc').glob('*')]
    return any(x in ('default','addressed','configured','suspended') for x in states)
def volume(path):
    m=mounted(path)
    if not m:return {'ready':False,'photo_path':str(path/'photo')}
    writable='rw' in m.get('options','').split(',')
    if writable:
        try:(path/'photo').mkdir(exist_ok=True)
        except OSError as error:
            return {'ready':False,'photo_path':str(path/'photo'),'error':str(error)}
    try:st=os.statvfs(path)
    except OSError:return {'ready':False,'photo_path':str(path/'photo')}
    return {'ready':writable,'photo_path':str(path/'photo'),'free_bytes':st.f_bavail*st.f_frsize,'total_bytes':st.f_blocks*st.f_frsize,'filesystem':m['fstype']}
def status():
    disk=sd_device()
    sd={'ready':False,'photo_path':str(SD/'photo'),'present':disk is not None}
    if disk:
        identity=sd_identity(disk)
        sd['device_id']=':'.join(identity)
        info=mounted(SD)
        if info:
            try:
                fstype=sd_mount_format(info,disk,identity)
                sd.update(volume(SD),filesystem=fstype)
            except (RuntimeError, subprocess.SubprocessError) as error:
                sd.update(ready=False,error=str(error))
    internal={**volume(MOUNT),'present':IMAGE.is_file()}
    if not internal['ready'] and not internal.get('error'):
        failure=read(INTERNAL_MOUNT_ERROR)
        if failure:internal['error']=failure
    return {'internal':internal,'sd':sd,'exported':export_pending(),'host_connected':host_connected(),'reserve_gib':RESERVE//GIB,'capture_reserve_gib':CAPTURE_RESERVE//GIB,'system_free_bytes':shutil.disk_usage(BASE).free,'single_file_limit_bytes':2**32-1}
def main():
    p = argparse.ArgumentParser()
    p.add_argument('command', choices=['status','initialize','reset-internal','mount','mount-sd','export',
                                       'end-export','recover','format-medium','export-logs','update-packages'])
    p.add_argument('medium', nargs='?', choices=['internal','sd'])
    a = p.parse_args()
    if (a.command in ('format-medium', 'export-logs')) != (a.medium is not None):
        p.error('format-medium and export-logs require exactly one storage medium')
    try:
        with open('/run/phaseone-storage.lock','w') as lock:
            try:
                fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
            except BlockingIOError:
                print(json.dumps({'busy':True,'error':'照片卷正在执行另一项存储操作，请重试'}))
                return 1
            result = {}
            if a.command=='initialize':initialize()
            elif a.command=='reset-internal':reset_internal()
            elif a.command=='mount':retry_internal_mount()
            elif a.command=='mount-sd':mount_sd()
            elif a.command=='export':begin_export()
            elif a.command in ('end-export','recover'):end_export()
            elif a.command == 'format-medium':
                if a.medium == 'internal':
                    reset_internal()
                else:
                    format_sd()
                result['formatted_medium'] = a.medium
            elif a.command == 'export-logs':
                result = export_logs(a.medium)
            elif a.command == 'update-packages':
                from software_update import package_metadata
                result = update_packages(package_metadata)
            print(json.dumps({**status(), **result}))
    except Exception as e:
        print(json.dumps({'error':str(e)}));return 1
    return 0
if __name__=='__main__':sys.exit(main())
