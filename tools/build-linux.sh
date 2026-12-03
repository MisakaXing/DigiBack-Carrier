#!/bin/sh
set -eu
project_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$project_dir"
cargo build --release --locked
cmake -S . -B build/qt -DCMAKE_BUILD_TYPE=Release
cmake --build build/qt --parallel 2
cc -std=c11 -Wall -Wextra native/abi_probe.c -o build/abi-probe
build/abi-probe
printf '%s\n' 'Built target/release/phaseone and build/qt/phaseone-viewer.'
printf '%s\n' 'Run PHASEONE_CLI="$PWD/target/release/phaseone" build/qt/phaseone-viewer in the board display session.'
