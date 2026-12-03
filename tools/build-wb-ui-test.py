#!/usr/bin/env python3
"""Build the live-WB GUI test from an existing Unix Makefiles CMake Qt build.
Run cmake --build BUILD before this script so renderer objects are current.
"""
import argparse, shlex, subprocess
from pathlib import Path
p=argparse.ArgumentParser();p.add_argument('--build-dir',required=True);p.add_argument('--output',required=True);p.add_argument('--source',default='tests/wb_ui.cpp');a=p.parse_args()
build=Path(a.build_dir).resolve();output=Path(a.output).resolve();source=Path(__file__).resolve().parent.parent/a.source
make=(build/'CMakeFiles/phaseone-viewer.dir/flags.make').read_text();flags={line.split(' = ',1)[0]:shlex.split(line.split(' = ',1)[1]) for line in make.splitlines() if ' = ' in line}
link=shlex.split((build/'CMakeFiles/phaseone-viewer.dir/link.txt').read_text());obj=output.with_suffix('.o');output.parent.mkdir(parents=True,exist_ok=True)
subprocess.run([link[0]]+flags.get('CXX_DEFINES',[])+flags.get('CXX_INCLUDES',[])+flags.get('CXX_FLAGS',[])+['-c',str(source),'-o',str(obj)],check=True)
main_object=next(i for i,s in enumerate(link) if s.endswith('/qt/main.cpp.o'));link[main_object]=str(obj);link[link.index('-o')+1]=str(output);subprocess.run(link,cwd=build,check=True);print(output)
