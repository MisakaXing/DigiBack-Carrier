"""Run on a test host after finite trials; retain payloads and archive metadata."""
from pathlib import Path
import hashlib
import json
import subprocess
import sys
import tarfile

root = Path(sys.argv[1]).resolve()
out = root / 'metadata-final'
out.mkdir(exist_ok=False)
def digest(p):
    h = hashlib.sha256()
    with p.open('rb') as f:
        for b in iter(lambda: f.read(1024*1024), b''):
            h.update(b)
    return h.hexdigest()
inventory = {}
for d in sorted(root.iterdir()):
    if d.is_dir() and (d/'result.json').exists():
        for p in sorted(d.iterdir()):
            if p.is_file():
                inventory[str(p.relative_to(root))] = {'bytes':p.stat().st_size, 'sha256':digest(p)}
for name in ['iso-link-test', 'audit_link_evidence.py']:
    p = root/name
    if p.exists():
        inventory[name] = {'bytes':p.stat().st_size, 'sha256':digest(p)}
(out/'file-inventory.json').write_text(json.dumps(inventory, indent=2)+'\n')
commands = {
    'uname.txt':['uname','-a'],
    'dmesg.txt':['dmesg'],
    'processes.txt':['ps','-eo','pid,ppid,args'],
    'pci.txt':['lspci','-nnvv'],
    'services.txt':['systemctl','is-active','phaseone-ts1f.service','phaseone-viewer.service','phaseone-firewire-recorder.service'],
}
for name, cmd in commands.items():
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out/name).write_bytes(p.stdout)
for src in ['/proc/sys/kernel/random/boot_id','/proc/meminfo','/proc/swaps','/proc/interrupts','/sys/module/firewire_ohci/parameters/debug','/sys/module/firewire_ohci/parameters/quirks']:
    p = Path(src)
    if p.exists():
        (out/src.strip('/').replace('/','_')).write_bytes(p.read_bytes())
archive = root/'metadata-final.tar.gz'
with tarfile.open(archive, 'w:gz') as tar:
    tar.add(out, arcname='metadata-final')
    for d in sorted(root.iterdir()):
        if d.is_dir() and (d/'result.json').exists():
            for p in sorted(d.iterdir()):
                if p.is_file() and p.suffix != '.bin':
                    tar.add(p, arcname=str(p.relative_to(root)))
    for p in sorted(root.glob('*.log')):
        tar.add(p, arcname=p.name)
print(json.dumps({'archive':str(archive),'bytes':archive.stat().st_size,'sha256':digest(archive),'full_payloads_retained_on_host':True}))
