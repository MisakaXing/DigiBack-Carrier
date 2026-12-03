"""Run one finite two-host trial; serialized UART, ready-before-TX, retain both results."""
import argparse
import json
from pathlib import Path
import re
import shlex
import subprocess
import time

p = argparse.ArgumentParser()
p.add_argument('name')
p.add_argument('--direction', choices=['ti-via', 'via-ti'], default='ti-via')
p.add_argument('--count', type=int, default=256)
p.add_argument('--size', type=int, default=4096)
p.add_argument('--speed', type=int, default=2)
p.add_argument('--mode', choices=['ppb', 'buffer-fill'], default='ppb')
p.add_argument('--tx-irq-log', action='store_true', help='Temporarily enable existing OHCI IRQ logging on TX; restore on exit')
a = p.parse_args()
assert re.fullmatch(r'[a-z0-9-]+', a.name)
base = Path(__file__).resolve().parent
w = base.parent
dest = base / 'evidence/iso-link-20261116' / a.name
dest.mkdir(parents=True, exist_ok=False)
roots = {'ti': '/root/iso-link-test-20261116', 'via': '/userdata/phaseone/iso-link-test-20261116'}
peers = {'ti': '96ca152ae9cb276e', 'via': '0000000000000083'}
tx, rx = a.direction.split('-')
step = 0

def remote(host, command, timeout=50):
    global step
    step += 1
    if host == 'ti':
        argv = ['ssh', '-S', '/private/tmp/phaseone-rk3399-20261116.sock', '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=8', 'root@192.168.66.192', command]
    else:
        argv = ['python3', str(w/'tools/ts1f-serial.py'), '--timeout', str(min(timeout-3, 45)), command]
    result = subprocess.run(argv, cwd=w, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    text = result.stdout.decode(errors='replace')
    (dest / f'{step:02}-{host}.log').write_text(text)
    if result.returncode:
        print(f'{host} command exit {result.returncode}: {text[-1500:]}', flush=True)
    return result.returncode, text

def command(host, role):
    return f'./iso-link-test {role} /dev/fw1 {peers[host]} {a.name} {a.count} {a.size} {a.speed} {a.mode} 19760315'

code, _ = remote(rx, f'cd {roots[rx]}; test ! -e {a.name} && (nohup {command(rx,"rx")} > {a.name}.log 2>&1 < /dev/null & echo $! > {a.name}.pid)')
assert code == 0, 'RX launch failed'
ready = False
for _ in range(12):
    code, text = remote(rx, f'test -f {roots[rx]}/{a.name}/ready.json && echo ISO_RX_READY')
    if code == 0 and 'ISO_RX_READY' in text:
        ready = True
        break
    time.sleep(.25)
assert ready, 'RX not ready; no TX attempted'
print(f'{a.name}: RX ready on {rx}', flush=True)
tx_cmd = f'cd {roots[tx]}; {command(tx,"tx")}'
if a.tx_irq_log:
    tx_cmd = 'iso_debug_before=$(cat /sys/module/firewire_ohci/parameters/debug); trap \'printf "%s\\n" "$iso_debug_before" > /sys/module/firewire_ohci/parameters/debug\' EXIT; echo 4 > /sys/module/firewire_ohci/parameters/debug; ' + tx_cmd
    tx_cmd = 'sh -c ' + shlex.quote(tx_cmd)
tx_exit, _ = remote(tx, tx_cmd, timeout=45)
reports = {}
for host in [tx, rx]:
    deadline = time.monotonic() + 95
    while time.monotonic() < deadline:
        src = f'{roots[host]}/{a.name}/result.json'
        py = f'import json,os; print("ISO_RESULT "+json.dumps(json.load(open({src!r}))) if os.path.exists({src!r}) else "ISO_PENDING")'
        code, text = remote(host, 'python3 -c ' + shlex.quote(py))
        clean = re.sub(r'\x1b\[[0-?]*[ -/]*[@-~]', '', text).replace('\r', '')
        lines = [x for x in clean.splitlines() if x.startswith('ISO_RESULT ')]
        if code == 0 and lines:
            reports[host] = json.loads(lines[-1][11:])
            break
        time.sleep(2)
    assert host in reports, f'{host} result unavailable; inspect remote evidence'
summary = {'trial': vars(a), 'reports': reports, 'tx_exit': tx_exit,
           'payload_sha_equal': reports[tx].get('payload_sha256') == reports[rx].get('payload_sha256'),
           'pass': tx_exit == 0 and reports[tx].get('completed_packets') == a.count and reports[tx].get('cleanup_ok') and reports[rx].get('verified') and reports[tx].get('payload_sha256') == reports[rx].get('payload_sha256')}
(dest/'summary.json').write_text(json.dumps(summary, indent=2)+'\n')
print(json.dumps(summary, indent=2), flush=True)
raise SystemExit(0 if summary['pass'] else 1)
