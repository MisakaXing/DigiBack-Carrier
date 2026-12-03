"""Compare actual original-DLL RGB16 grid output with host LittleCMS.

Run native-cmm-pixels-probe first. This script only loads the host CMM and
original profile data; it neither loads the Windows DLL nor accesses hardware.
Usage: python3 tools/compare-c1-cmm-grid.py native-grid.txt input.icm output.icm result.json
"""
import ctypes as c
import ctypes.util
import hashlib
import json
import sys
from pathlib import Path
import numpy as np

source, input_profile, output_profile, result_path = map(Path, sys.argv[1:])
values = np.loadtxt(source, dtype=np.uint16)
assert values.ndim == 2 and values.shape[1] == 6
library = c.util.find_library('lcms2')
if not library and Path('/opt/homebrew/lib/liblcms2.dylib').exists():
    library = '/opt/homebrew/lib/liblcms2.dylib'
cms = c.CDLL(library)
cms.cmsOpenProfileFromMem.argtypes = [c.c_void_p, c.c_uint32]
cms.cmsOpenProfileFromMem.restype = c.c_void_p
cms.cmsCreateMultiprofileTransform.argtypes = [c.POINTER(c.c_void_p)] + [c.c_uint32] * 5
cms.cmsCreateMultiprofileTransform.restype = c.c_void_p
cms.cmsDoTransform.argtypes = [c.c_void_p, c.c_void_p, c.c_void_p, c.c_uint32]
cms.cmsDeleteTransform.argtypes = [c.c_void_p]
cms.cmsCloseProfile.argtypes = [c.c_void_p]
profile_bytes = [p.read_bytes() for p in (input_profile, output_profile)]
handles = (c.c_void_p * 2)(*[cms.cmsOpenProfileFromMem(b, len(b)) for b in profile_bytes])
assert all(handles)
transform = cms.cmsCreateMultiprofileTransform(handles, 2, 0x4001a, 0x4001a, 0, 0x440)
assert transform
try:
    inputs = np.ascontiguousarray(values[:, :3])
    outputs = np.zeros_like(inputs)
    cms.cmsDoTransform(transform, inputs.ctypes.data, outputs.ctypes.data, len(inputs))
    residual = outputs.astype(int) - values[:, 3:].astype(int)
    result = dict(colors=len(inputs), input_profile=str(input_profile),
                  output_profile=str(output_profile),
                  profile_sha256=[hashlib.sha256(b).hexdigest() for b in profile_bytes],
                  intent=0, flags=0x440, format=0x4001a,
                  host_cmm_version=cms.cmsGetEncodedCMMversion(),
                  u16_absolute_mean=float(np.abs(residual).mean()),
                  u16_absolute_max=int(np.abs(residual).max()),
                  exact_channels=int((residual == 0).sum()), channels=residual.size,
                  note='Actual original-DLL CMM grid vs host CMM; does not establish whole C1 photo output equivalence.')
    result_path.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))
finally:
    cms.cmsDeleteTransform(transform)
    for handle in handles:
        cms.cmsCloseProfile(handle)
