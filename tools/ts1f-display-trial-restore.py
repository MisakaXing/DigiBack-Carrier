#!/usr/bin/env python3
"""Restore only the temporary display overlay token for the next boot."""
import json
import os
from pathlib import Path


def restored_environment(text, trial, original):
    rows = text.splitlines(keepends=True)
    found = 0
    for i, row in enumerate(rows):
        if row.startswith('overlays='):
            ending = '\n' if row.endswith('\n') else ''
            names = row.strip().split('=', 1)[1].split()
            if names.count(trial) == 1 and original not in names:
                names[names.index(trial)] = original
                rows[i] = 'overlays='+' '.join(names)+ending
                found += 1
    if found != 1:
        raise RuntimeError('Expected exactly one trial overlay; leave boot configuration unchanged')
    return ''.join(rows)


def main():
    pending = Path('/userdata/phaseone/diagnostics/display-hs-trial.json')
    record = json.loads(pending.read_text())
    boot = Path('/boot/ubootEnv.txt')
    updated = restored_environment(boot.read_text(), record['trial_overlay'], record['original_overlay'])
    temporary = boot.with_name(boot.name+'.display-restore')
    with temporary.open('w') as stream:
        stream.write(updated)
        stream.flush()
        os.fsync(stream.fileno())
    temporary.chmod(boot.stat().st_mode & 0o777)
    os.replace(temporary, boot)
    record['restored_boot_id'] = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
    record['next_boot_configuration_restored'] = True
    pending.with_suffix('.restored.json').write_text(json.dumps(record, indent=2)+'\n')
    pending.unlink()
    print(json.dumps(record))


if __name__ == '__main__':
    main()
