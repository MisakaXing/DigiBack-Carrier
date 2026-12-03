"""Regression for XFWM reparenting that killed a live camera GUI at boot."""
import ast
from pathlib import Path
import re

source = Path(__file__).with_name('ts1f-display-ready.py')
tree = ast.parse(source.read_text())
functions = [n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name=='window_stack_position']
namespace = {'re': re}
exec(compile(ast.Module(body=functions, type_ignores=[]), str(source), 'exec'), namespace)
position = namespace['window_stack_position']
def above(tree,window):
    found=position(tree,window)
    return found[1] if found else None
recorded = Path(__file__).resolve().parents[1]/'evidence/ts1f-20261107/rx-snapshot-x11-tree.log'
actual = re.sub(r'\x1b\[[0-?]*[ -/]*[@-~]', '', recorded.read_text()).replace('\r', '')
window = int(re.search(r'^\s*(0x[0-9a-fA-F]+) "Phase / Field":', actual, re.M)[1],16)
assert above(actual, window) is not None, 'Live nested camera is not a vanished window'
assert position(actual,window)[0] != window, 'Raise the WM frame as well as its client'
assert above(actual, 0xdeadbeef) is None
direct = '''     0x11 "lightdm-gtk-greeter": ("greeter" "Greeter")
     0x20 "Phase / Field": ("phaseone-viewer" "phaseone-viewer")
'''
assert len(above(direct, 0x20))==1 and 'lightdm-gtk-greeter' in above(direct,0x20)[0]
assert position(direct,0x20)[0]==0x20
framed = '''     0x10 (has no name): ()
        0x11 "lightdm-gtk-greeter": ("greeter" "Greeter")
     0x30 (has no name): ()
        0x31 "Settings": ("phaseone-viewer" "phaseone-viewer")
     0x40 (has no name): ()
        0x20 "Phase / Field": ("phaseone-viewer" "phaseone-viewer")
'''
assert len(above(framed,0x20))==2
assert 'lightdm-gtk-greeter' in above(framed,0x20)[0]
assert '("phaseone-viewer" "phaseone-viewer")' in above(framed,0x20)[1]
assert above('',0x20) is None
print('PASS: actual XFWM frame; direct and nested greeter; preserve camera dialog; genuine missing window')
