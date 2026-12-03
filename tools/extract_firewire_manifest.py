#!/usr/bin/env python3
"""Inventory shipped FireWire INF identities without loading vendor drivers."""
import argparse
import hashlib
import json
from pathlib import Path
import re

p = argparse.ArgumentParser()
p.add_argument('application_root', type=Path)
p.add_argument('output', type=Path)
a = p.parse_args()
phase = a.application_root / 'Drivers/FireWire/Phase One/p1c1394.inf'
leaf = a.application_root / 'Drivers/FireWire/Leaf/leaf.inf'
text = phase.read_text()
ids = {int(k, 16): v for k, v in re.findall(r'^DeviceID\.([0-9A-F]+)\s*=\s*"([^"]+)"', text, re.M)}
names = {int(k, 16): v for k, v in re.findall(r'^DeviceDesc\.([0-9A-F]+)\s*=\s*"([^"]+)"', text, re.M)}
assert set(ids) == set(names), 'Unmatched native driver model name/identity'
leaf_id = r'SBP2\CREO&LEAF_DIGITAL_BACK&CmdSetId104d8'
assert leaf_id in leaf.read_text()
result = {
    'scope': 'Capture One 9.0.1 shipped Windows FireWire driver manifests; hardware ID registration is not capture validation',
    'phase_one_inf': {
        'path': str(phase.resolve()), 'sha256': hashlib.sha256(phase.read_bytes()).hexdigest(),
        'devices': [{'model_id': i, 'pnp_id': value, 'driver_name': names[i], 'factory_reset': i == 1}
                    for i, value in ids.items()]},
    'leaf_inf': {
        'path': str(leaf.resolve()), 'sha256': hashlib.sha256(leaf.read_bytes()).hexdigest(),
        'pnp_id': leaf_id, 'provider': 'leaf-sbp2', 'model_specific_ids': False},
    'limitations': [
        'Phase One INF contains Factory Reset=1; it is not a camera model.',
        'Some native table aliases are not separate INF entries.',
        'Leaf SBP2 driver ID is shared; individual Leaf model identity requires additional SDK/protocol evidence.',
        'No Hasselblad proprietary FireWire provider found in the supplied package driver manifests; names in Leaf firmware denote mounts, not confirmed standalone Hasselblad back support.'],
}
a.output.write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n')
print(json.dumps({'phase_one_driver_ids': len(ids), 'leaf_shared_provider_ids': 1}))
