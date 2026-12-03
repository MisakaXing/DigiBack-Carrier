"""Exercise real restore file effects without touching the host or any hardware."""
import ast
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace

script = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).with_name('ts1f-single-fill-trial.py')
restored_name = 'payload-snapshot-trial.restored.json' if 'payload-snapshot' in script.name else 'single-fill-trial.restored.json'
tree = ast.parse(script.read_text())
functions = [n for n in tree.body if isinstance(n, ast.FunctionDef)
             and n.name in ('sha', 'atomic', 'restore')]
assert len(functions) == 3
with tempfile.TemporaryDirectory(prefix='single-fill-restore-') as temp:
    root = Path(temp)
    base = root/'userdata'
    base.mkdir()
    module, backup = root/'module.ko', root/'backup.ko'
    config, pause, state = root/'trial.conf', root/'persistent-pause.conf', base/'pending.json'
    original, candidate = b'GUID module', b'diagnostic module'
    backup.write_bytes(original)
    module.write_bytes(candidate)
    config.write_text('rx_snapshot=1\n')
    pause.write_text('--paused\n')
    state.write_text('{"armed_boot_id":"before"}\n')
    runtime = root/'run/90-diagnostic-paused.conf'

    def mapped_path(value):
        if str(value) == '/run/systemd/system/phaseone-ts1f.service.d/90-diagnostic-paused.conf':
            return runtime
        return Path(value)

    calls = []
    namespace = dict(Path=mapped_path, hashlib=hashlib, tempfile=tempfile,
                     os=SimpleNamespace(fdopen=os.fdopen, fsync=os.fsync, chmod=os.chmod,
                                        replace=os.replace, sync=lambda: None),
                     subprocess=SimpleNamespace(run=lambda args, **kw: calls.append(args)),
                     module=module, backup=backup, config=config, pause=pause,
                     state=state, base=base,
                     expected_original=hashlib.sha256(original).hexdigest(),
                     expected_candidate=hashlib.sha256(candidate).hexdigest())
    exec(compile(ast.Module(body=functions, type_ignores=[]), str(script), 'exec'), namespace)
    # The GUI has not started yet. Restore must leave any future start paused.
    assert not runtime.exists()
    namespace['restore']()
    assert module.read_bytes() == original
    assert not config.exists() and not pause.exists() and not state.exists()
    assert (base/restored_name).exists()
    assert '--fullscreen --paused' in runtime.read_text()
    assert calls == [['depmod', '-a', '6.1.141'], ['systemctl', 'daemon-reload']]
    # A partial arming failure without a pending file remains recoverable.
    namespace['restore']()
    assert module.read_bytes() == original and '--paused' in runtime.read_text()
print('PASS: delayed/restarted GUI stays paused after disk rollback; missing-state recovery; no hot driver operation')
