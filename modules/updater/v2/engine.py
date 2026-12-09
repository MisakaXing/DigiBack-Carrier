#!/usr/bin/env python3
"""Offline application releases; no kernel updates, package hooks or network access."""
from __future__ import annotations
import argparse
import contextlib
import fcntl
import gzip
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import platform
import re
import shutil
import stat
import subprocess
import tarfile
import tempfile

SCHEMA = 1
MAX_ARCHIVE = 512 * 1024 * 1024
MAX_EXPANDED = 1024 * 1024 * 1024
MAX_FILES = 10000
MAX_MANIFEST = 4 * 1024 * 1024
SYSTEM_RESERVE = 4 * 1024**3
UPDATE_FS_MARGIN = 64 * 1024**2
MANAGED_APP = Path('/userdata/phaseone/app')
ALLOWED_TOP = {'bin', 'lib', 'share'}
ID = re.compile(r'[A-Za-z0-9][A-Za-z0-9._-]{0,79}\Z')
SHA = re.compile(r'[0-9a-f]{64}\Z')

class UpdateError(Exception):
    pass

def require(condition, message):
    if not condition:
        raise UpdateError(message)

def token(value):
    require(isinstance(value, str) and ID.fullmatch(value) and value not in {'.', '..'}, 'invalid identifier')
    return value

def relative(value):
    require(isinstance(value, str) and '\\' not in value and '\x00' not in value, 'invalid member path')
    p = PurePosixPath(value)
    require(not p.is_absolute() and value == str(p) and all(x not in {'.', '..'} for x in p.parts), 'unsafe member path')
    require(len(p.parts) >= 2 and p.parts[0] in ALLOWED_TOP, 'only bin/, lib/, share/ application payloads allowed')
    return value

def digest(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1024 * 1024), b''):
            h.update(b)
    return h.hexdigest()

def canonical(obj):
    return (json.dumps(obj, sort_keys=True, ensure_ascii=False, separators=(',', ':')) + '\n').encode()

def load_json(data):
    def pairs(items):
        out = {}
        for k, v in items:
            require(k not in out, 'duplicate JSON key')
            out[k] = v
        return out
    try:
        return json.loads(data, object_pairs_hook=pairs)
    except (UnicodeError, ValueError, RecursionError) as e:
        raise UpdateError('invalid JSON') from e

def validate_manifest(m, board, arch):
    require(isinstance(m, dict) and set(m) == {'schema_version', 'release', 'board', 'arch', 'files'}, 'invalid manifest fields')
    require(type(m['schema_version']) is int and m['schema_version'] == SCHEMA, 'unsupported manifest schema')
    for key in ('release', 'board', 'arch'):
        token(m[key])
    require(m['board'] == board and m['arch'] == arch, 'board or architecture mismatch')
    require(isinstance(m['files'], list) and 0 < len(m['files']) <= MAX_FILES, 'invalid file count')
    seen, total = set(), 0
    for f in m['files']:
        require(isinstance(f, dict) and set(f) == {'path', 'size', 'sha256', 'mode'}, 'invalid file record')
        p = relative(f['path'])
        require(p not in seen, 'duplicate file path')
        require(not any(p.startswith(x + '/') or x.startswith(p + '/') for x in seen), 'file/directory collision')
        seen.add(p)
        require(type(f['size']) is int and 0 <= f['size'] <= MAX_EXPANDED, 'invalid file size')
        require(type(f['mode']) is int and f['mode'] in (0o644, 0o755), 'invalid permissions')
        require(isinstance(f['sha256'], str) and SHA.fullmatch(f['sha256']), 'invalid SHA-256')
        total += f['size']
    require(total <= MAX_EXPANDED, 'expanded package too large')
    return m

def read_exact(stream, size):
    # Callers only request a bounded header, manifest, or <=1 MiB payload chunk.
    data = bytearray()
    while len(data) < size:
        block = stream.read(size - len(data))
        require(bool(block), 'truncated archive')
        data.extend(block)
    return bytes(data)

def inspect_package(package, board, arch, destination=None, free_floor=0, progress=None):
    """Read plain USTAR directly: reject extensions BEFORE reading their bodies."""
    stream = hasattr(package, "fileno")
    package_stat = os.fstat(package.fileno()) if stream else Path(package).stat()
    if stream:
        package.seek(0)
    require(stat.S_ISREG(package_stat.st_mode), 'archive must be a regular file')
    require(package_stat.st_size <= MAX_ARCHIVE, 'archive too large')
    seen, m, expected, total = set(), None, {}, 0
    try:
        with gzip.GzipFile(fileobj=package, mode='rb') if stream else gzip.open(package, 'rb') as archive:
            while True:
                header = read_exact(archive, 512)
                if header == bytes(512):
                    require(read_exact(archive, 512) == bytes(512), 'invalid tar ending')
                    # USTAR writers pad to a 10 KiB record. Reject appended tar,
                    # huge gzip padding and nonzero trailers; read also checks CRC.
                    tail = archive.read(10241)
                    require(len(tail) <= 10240 and not any(tail), 'unexpected archive trailer')
                    break
                member = tarfile.TarInfo.frombuf(header, 'utf-8', 'strict')
                require(len(seen) <= MAX_FILES, 'too many archive members')
                require(member.name not in seen, 'duplicate archive member')
                seen.add(member.name)
                require(member.type in (tarfile.REGTYPE, tarfile.AREGTYPE), 'only ordinary regular files allowed; archive extensions rejected')
                require(member.mode in (0o644, 0o755), 'unsafe archive permissions')
                require(not member.linkname and member.size >= 0, 'invalid regular member')
                if m is None:
                    require(member.name == 'manifest.json' and 0 < member.size <= MAX_MANIFEST, 'manifest must be first')
                    m = validate_manifest(load_json(read_exact(archive, member.size)), board, arch)
                    if free_floor:
                        required = sum(item['size'] for item in m['files']) + UPDATE_FS_MARGIN
                        require(shutil.disk_usage(destination).free >= required + free_floor,
                                '系统空间不足，安装后需要保留至少 4 GiB')
                    expected = {f['path']: f for f in m['files']}
                    payload_size = sum(f['size'] for f in m['files'])
                else:
                    name = relative(member.name)
                    require(name in expected, 'unlisted archive member')
                    f = expected[name]
                    require(member.size == f['size'] and member.mode == f['mode'], 'member metadata mismatch')
                    total += member.size
                    require(total <= MAX_EXPANDED, 'expanded package too large')
                    target = None
                    if destination is not None:
                        path = Path(destination) / name
                        path.parent.mkdir(parents=True, exist_ok=True, mode=0o755)
                        target = open(path, 'xb')
                    h = hashlib.sha256()
                    remaining = member.size
                    try:
                        while remaining:
                            block = read_exact(archive, min(remaining, 1024 * 1024))
                            remaining -= len(block)
                            if progress:
                                progress(total - remaining, payload_size)
                            h.update(block)
                            if target:
                                target.write(block)
                        require(h.hexdigest() == f['sha256'], 'payload hash mismatch')
                        if target:
                            target.flush()
                            os.fchmod(target.fileno(), f['mode'])
                            os.fsync(target.fileno())
                    finally:
                        if target:
                            target.close()
                padding = (-member.size) % 512
                if padding:
                    require(not any(read_exact(archive, padding)), 'nonzero member padding')
        require(m is not None and seen == {'manifest.json', *expected}, 'missing archive members')
        return m
    except (tarfile.TarError, EOFError, OSError, UnicodeError) as e:
        raise UpdateError('archive read or write failed: ' + str(e)) from e

def pack(source, output, release, board, arch):
    source = Path(source).resolve()
    files = []
    for p in sorted(source.rglob('*')):
        require(not p.is_symlink(), 'source symlinks are not permitted')
        if p.is_dir():
            continue
        require(p.is_file(), 'source contains non-regular file')
        name = relative(p.relative_to(source).as_posix())
        files.append({'path': name, 'size': p.stat().st_size, 'sha256': digest(p),
                      'mode': 0o755 if p.stat().st_mode & 0o111 else 0o644})
    m = validate_manifest(dict(schema_version=SCHEMA, release=release, board=board, arch=arch, files=files), board, arch)
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(prefix='.package-', dir=output.parent)
    os.close(fd)
    try:
        import io
        with tarfile.open(temporary, 'w:gz', format=tarfile.USTAR_FORMAT) as t:
            data = canonical(m)
            entry = tarfile.TarInfo('manifest.json'); entry.size = len(data); entry.mode = 0o644
            t.addfile(entry, io.BytesIO(data))
            for f in files:
                entry = tarfile.TarInfo(f['path']); entry.size = f['size']; entry.mode = f['mode']
                with open(source / f['path'], 'rb') as payload:
                    t.addfile(entry, payload)
        inspect_package(temporary, board, arch)
        with open(temporary, 'rb') as f:
            os.fsync(f.fileno())
        os.replace(temporary, output)
        fsync_dir(output.parent)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)
    return m

def fsync_dir(path):
    fd = os.open(path, os.O_RDONLY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)

def plain_dir(path):
    path = Path(path).absolute()
    for parent in reversed([path, *path.parents]):
        require(not parent.is_symlink(), 'installation path traverses symlink')
    path.mkdir(parents=True, exist_ok=True, mode=0o755)
    require(path.is_dir(), 'not a directory')
    info = path.stat()
    require(info.st_uid == os.geteuid() and not info.st_mode & 0o022, 'installation directory must be owned by updater and not group/world writable')
    return path

def atomic_json(path, value):
    fd, name = tempfile.mkstemp(prefix='.' + path.name + '-', dir=path.parent)
    tmp = Path(name)
    try:
        with os.fdopen(fd, 'wb') as f:
            f.write(canonical(value)); f.flush(); os.fsync(f.fileno())
        os.replace(tmp, path); fsync_dir(path.parent)
    finally:
        tmp.unlink(missing_ok=True)

class Store:
    def __init__(self, root, board, arch):
        require('..' not in Path(root).parts, 'root cannot contain parent components')
        self.root = plain_dir(root)
        if MANAGED_APP.is_dir() and os.path.samefile(self.root, MANAGED_APP):
            self.root=MANAGED_APP  # also protects mount aliases to the same directory
        self.board, self.arch = token(board), token(arch)
        self.releases = plain_dir(self.root / 'releases')
        self.transaction = self.root / 'transaction.json'

    @contextlib.contextmanager
    def lock(self):
        fd = os.open(self.root / '.update.lock', os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
        try:
            info = os.fstat(fd)
            require(stat.S_ISREG(info.st_mode) and info.st_uid == os.geteuid() and not info.st_mode & 0o022, 'unsafe lock file')
            try:
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError as e:
                raise UpdateError('another update is active') from e
            yield
        finally:
            os.close(fd)

    def link(self, name):
        p = self.root / name
        if not p.exists() and not p.is_symlink():
            return None
        require(p.is_symlink(), name + ' must be a symlink')
        target = os.readlink(p)
        parts = PurePosixPath(target).parts
        require(len(parts) == 2 and parts[0] == 'releases' and target == 'releases/' + parts[1], 'unsafe release link')
        token(parts[1])
        require(not (self.releases / parts[1]).is_symlink(), 'release directory must not be a symlink')
        return parts[1]

    def switch(self, name, release):
        p = self.root / name
        require(not p.exists() or p.is_symlink(), 'refusing to replace non-symlink')
        if release is None:
            p.unlink(missing_ok=True)
        else:
            token(release)
            tmp = self.root / ('.' + name + '.new')
            tmp.unlink(missing_ok=True)
            tmp.symlink_to('releases/' + release)
            os.replace(tmp, p)
        fsync_dir(self.root)

    def verify_release(self, release):
        p = self.releases / token(release)
        require(p.is_dir() and not p.is_symlink(), 'release missing or symlink')
        manifest = p / 'manifest.json'
        require(not manifest.is_symlink() and manifest.is_file() and manifest.stat().st_size <= MAX_MANIFEST, 'unsafe manifest')
        m = validate_manifest(load_json(manifest.read_bytes()), self.board, self.arch)
        require(m['release'] == release, 'release identity mismatch')
        actual = set()
        for f in p.rglob('*'):
            require(not f.is_symlink(), 'release symlink')
            if f.is_file():
                actual.add(f.relative_to(p).as_posix())
            else:
                require(f.is_dir(), 'release special file')
        require(actual == {'manifest.json', *(f['path'] for f in m['files'])}, 'release contains unexpected files')
        for f in m['files']:
            q = p / f['path']
            require(q.stat().st_size == f['size'] and q.stat().st_mode & 0o7777 == f['mode'] and digest(q) == f['sha256'], 'installed payload changed')
        return m

    def recover(self, manage_service=True):
        if not self.transaction.exists() and not self.transaction.is_symlink():
            return False
        require(not self.transaction.is_symlink() and self.transaction.is_file() and self.transaction.stat().st_size < 8192, 'unsafe transaction')
        state = load_json(self.transaction.read_bytes())
        require(isinstance(state, dict) and set(state) == {'old', 'previous', 'new', 'service'}, 'invalid recovery state')
        for k in ('old', 'previous', 'new'):
            if state[k] is not None:
                token(state[k])
                # A corrupt/incomplete candidate must not prevent old-release recovery.
                if k != 'new':
                    if self.root == MANAGED_APP:
                        host('pin',state[k])
                    self.verify_release(state[k])
        service = service_name(state['service'])
        if manage_service and self.root == MANAGED_APP and service and state['old']:
            service_action(service, 'stop')
        self.switch('current', state['old'])
        self.switch('previous', state['previous'])
        if manage_service and self.root == MANAGED_APP and state['old']:
            host('sync')
        if service and manage_service:
            service_action(service, 'restart' if state['old'] else 'stop')
        self.transaction.unlink(); fsync_dir(self.root)
        return True

    def install(self, package, progress=None):
        require(not self.transaction.exists() and not self.transaction.is_symlink(), 'pending transaction: run recover first')
        staging = Path(tempfile.mkdtemp(prefix='.staging-', dir=self.releases))
        try:
            floor = SYSTEM_RESERVE if self.root == MANAGED_APP else 0
            m = inspect_package(package, self.board, self.arch, staging, free_floor=floor, progress=progress)
            if self.root == MANAGED_APP:
                import controller
                require(controller.pins().get(m['release'])==hashlib.sha256(canonical(m)).hexdigest(),'unknown package manifest')
            final = self.releases / m['release']
            require(not final.exists() and not final.is_symlink(), 'release already exists; immutable releases cannot be overwritten')
            atomic_json(staging / 'manifest.json', m)
            for d in sorted((x for x in staging.rglob('*') if x.is_dir()), key=lambda x: len(x.parts), reverse=True):
                fsync_dir(d)
            fsync_dir(staging)
            os.rename(staging, final); fsync_dir(self.releases)
            return m
        finally:
            if staging.exists():
                shutil.rmtree(staging)

    def prune_history(self):
        """Retain current plus previous. Caller must hold the updater lock."""
        require(not self.transaction.exists() and not self.transaction.is_symlink(),
                'pending transaction: cannot prune releases')
        current, previous = self.link('current'), self.link('previous')
        require(current is not None and (previous is None or previous != current),
                'invalid active/rollback pointers')
        for name in filter(None, (current, previous)):
            self.verify_release(name)
        keep = {current, previous}
        removed, errors = [], []
        own = self.releases.stat()

        def safe_tree(path):
            info = path.lstat()
            require(stat.S_ISDIR(info.st_mode) and info.st_uid == os.geteuid()
                    and not info.st_mode & 0o022 and info.st_dev == own.st_dev
                    and not path.is_mount(), 'unsafe release directory')
            for directory, dirs, files in os.walk(path, followlinks=False):
                for entry in dirs + files:
                    child = Path(directory, entry)
                    entry_stat = child.lstat()
                    require(entry_stat.st_dev == own.st_dev and entry_stat.st_uid == os.geteuid()
                            and not entry_stat.st_mode & 0o022
                            and (stat.S_ISREG(entry_stat.st_mode) or
                                 (stat.S_ISDIR(entry_stat.st_mode) and not child.is_mount())),
                            'unsafe release member')

        entries = sorted(self.releases.iterdir(),
                         key=lambda x: (not x.name.startswith('.retired-'), x.name))
        for path in entries:
            retired = path.name.startswith('.retired-')
            name = path.name[len('.retired-'):] if retired else path.name
            if name in keep or not name or name.startswith('.'):
                continue
            try:
                token(name)
                if path.is_symlink() or not path.is_dir():
                    continue
                if not retired:
                    manifest = path / 'manifest.json'
                    if manifest.is_symlink() or not manifest.is_file() or manifest.stat().st_size > MAX_MANIFEST:
                        continue
                    m = validate_manifest(load_json(manifest.read_bytes()), self.board, self.arch)
                    require(m['release'] == name, 'release identity mismatch')
                if not retired:
                    if self.root == MANAGED_APP:
                        host('pin',name)
                    self.verify_release(name)  # Never prune files not covered by the release manifest.
                else:
                    continue  # Unknown retired trees require manual inspection.
                safe_tree(path)
                require(self.link('current') == current and self.link('previous') == previous,
                        'active/rollback pointers changed during pruning')
                if not retired:
                    dest = self.releases / ('.retired-' + name)
                    require(not dest.exists() and not dest.is_symlink(), 'retired release already exists')
                    os.rename(path, dest)
                    fsync_dir(self.releases)
                    path = dest
                shutil.rmtree(path)
                fsync_dir(self.releases)
                removed.append(name)
            except (OSError, UpdateError, ValueError) as e:
                errors.append({'release': name, 'error': str(e)})
        return {'pruned': removed, 'cleanup_errors': errors}

    def activate(self, release, check, health, service=None, progress=None, *, consume_previous=False):
        validate_argv(check)
        validate_argv(health)
        require(not self.transaction.exists() and not self.transaction.is_symlink(), 'pending transaction: run recover first')
        service = service_name(service)
        if self.root == MANAGED_APP:
            require(service=='phaseone-ts1f.service', 'managed target requires dedicated service')
            host('pin',release)  # before invoking any release check
            fixed = ['/usr/bin/python3','-B','/opt/phaseone/update-v2/check_runtime.py','{release}']
            require(check==fixed+['--offline'] and health==fixed,'managed check/health must use the trusted host implementation')
        self.verify_release(release)
        run_check(check, self.root, self.releases / release)
        self.verify_release(release)
        old, previous = self.link('current'), self.link('previous')
        if old:
            self.verify_release(old)
        if previous:
            self.verify_release(previous)
        require(old != release, 'release already active')
        if consume_previous:
            require(previous == release and old is not None, 'rollback target changed')
        if self.root == MANAGED_APP:
            require(service == 'phaseone-ts1f.service', 'managed update requires the viewer service')
            host('guard', release)
            host('arm', release)
        atomic_json(self.transaction, {'old': old, 'previous': previous, 'new': release, 'service': service})
        try:
            if service:
                service_action(service, 'stop')
            self.switch('previous', old)
            self.switch('current', release)
            if self.root == MANAGED_APP:
                host('sync')
            if progress:
                progress('health')
            if service:
                service_action(service, 'start')
            run_check(health, self.root, self.releases / release)
            self.verify_release(release)
            if service:
                service_action(service, 'is-active')
            if self.root == MANAGED_APP:
                host('health', release)
        except BaseException:
            # Leave the journal when rollback itself fails; recover is explicit.
            if progress:
                progress("rollback")
            self.recover()
            if self.root == MANAGED_APP:
                host('disarm')
            raise
        # Clear only eligibility; journal still contains both original pointers until commit.
        if consume_previous:
            self.switch('previous', None)
        self.transaction.unlink(); fsync_dir(self.root)
        if self.root == MANAGED_APP:
            host('disarm')
        result = {'active': release, 'previous': None if consume_previous else old}
        if old is not None and not consume_previous:
            # The new current is healthy and the durable transaction is closed.
            # Cleanup is best effort and must not turn success into a rollback.
            try:
                result.update(self.prune_history())
            except (OSError, UpdateError, ValueError) as e:
                result.update(pruned=[], cleanup_errors=[{'release': None, 'error': str(e)}])
        return result

    def rollback(self, check, health, service=None):
        previous = self.link('previous')
        require(previous is not None, 'no previous release')
        return self.activate(previous, check, health, service, consume_previous=True)


def host(action, *args):
    runner = Path('/opt/phaseone/update-v2/controller.py')
    try:
        subprocess.run(['/usr/bin/python3','-I','-B',str(runner),action,*args], check=True, timeout=70, stdin=subprocess.DEVNULL)
    except (OSError,subprocess.SubprocessError) as e:
        raise UpdateError('release host '+action+' failed') from e

def service_name(value):
    if value is not None:
        require(isinstance(value, str) and re.fullmatch(r'phaseone-[A-Za-z0-9_-]+\.service', value), 'only named phaseone application services are allowed')
    return value

def service_action(service, action):
    try:
        subprocess.run(['systemctl', action, service], check=True, timeout=35, stdin=subprocess.DEVNULL)
    except (OSError, subprocess.SubprocessError) as e:
        raise UpdateError('service action failed: ' + action) from e

def validate_argv(argv):
    require(isinstance(argv, list) and 0 < len(argv) <= 64 and all(isinstance(x, str) and 0 < len(x) <= 8192 and '\x00' not in x for x in argv), 'invalid check argv')

def run_check(argv, root, release):
    validate_argv(argv)
    args = [x.replace('{root}', str(root)).replace('{release}', str(release)) for x in argv]
    try:
        subprocess.run(args, check=True, timeout=30, stdin=subprocess.DEVNULL)
    except (OSError, subprocess.SubprocessError) as e:
        raise UpdateError('application check failed') from e

def main():
    p = argparse.ArgumentParser(description=__doc__,allow_abbrev=False)
    p.add_argument('--root', default='/userdata/phaseone/app')
    p.add_argument('--board', default='ts1f-r414')
    p.add_argument('--arch', default=platform.machine())
    s = p.add_subparsers(dest='command', required=True)
    make = s.add_parser('pack'); make.add_argument('source'); make.add_argument('output'); make.add_argument('--release', required=True)
    for mode in ('verify', 'install'):
        s.add_parser(mode).add_argument('package')
    for mode in ('activate', 'rollback'):
        sub = s.add_parser(mode)
        if mode == 'activate': sub.add_argument('release')
        check_group = sub.add_mutually_exclusive_group(required=True)
        check_group.add_argument('--check', nargs='+')
        check_group.add_argument('--check-json', help='JSON argument array, including options beginning with --')
        health_group = sub.add_mutually_exclusive_group(required=True)
        health_group.add_argument('--health', nargs='+')
        health_group.add_argument('--health-json', help='JSON argument array, including options beginning with --')
        sub.add_argument('--service')
    s.add_parser('status')
    recovery = s.add_parser('recover')
    recovery.add_argument('--before-app-start', action='store_true', help='restore links only; use in boot unit ordered before application start')
    a = p.parse_args()
    try:
        if a.command in ('activate', 'rollback'):
            a.check = load_json(a.check_json) if a.check_json is not None else a.check
            a.health = load_json(a.health_json) if a.health_json is not None else a.health
        if a.command == 'pack':
            result = pack(a.source, a.output, a.release, a.board, a.arch)
        elif a.command == 'verify':
            result = inspect_package(a.package, a.board, a.arch)
        else:
            store = Store(a.root, a.board, a.arch)
            with store.lock():
                if a.command == 'install': result = store.install(a.package)
                elif a.command == 'activate': result = store.activate(a.release, a.check, a.health, a.service)
                elif a.command == 'rollback': result = store.rollback(a.check, a.health, a.service)
                elif a.command == 'recover': result = {'recovered': store.recover(manage_service=not a.before_app_start)}
                else: result = {'active': store.link('current'), 'previous': store.link('previous'), 'pending_transaction': store.transaction.exists()}
        print(json.dumps({'ok': True, 'result': result}, ensure_ascii=False))
        return 0
    except (UpdateError, OSError) as e:
        print(json.dumps({'ok': False, 'error': str(e)}, ensure_ascii=False))
        return 1

if __name__ == '__main__':
    raise SystemExit(main())
