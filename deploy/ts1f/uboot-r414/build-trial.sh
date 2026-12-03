#!/bin/sh
set -eu
src=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
output=$(CDPATH= cd -- "$(dirname -- "$1")" && pwd)/$(basename -- "$1")
cd "$src"
compiler=${CLANG:-clang}
linker=${LD_LLD:-ld.lld}
stage=$(mktemp -d)
trap 'rm -f "$stage/boot-beep.s" "$stage/boot-beep.o"; rmdir "$stage"' EXIT

# AArch64 U-Boot keeps its global data pointer in x18 across a "go" call.
"$compiler" --target=aarch64-none-elf -march=armv8-a -ffixed-x18 \
    -ffreestanding -fno-stack-protector -fno-unwind-tables \
    -fno-asynchronous-unwind-tables -Os -Wall -Wextra -Werror \
    -S boot-beep.c -o "$stage/boot-beep.s"
if grep -Eq '(^|[^[:alnum:]_])[xw]18([^[:alnum:]_]|$)' "$stage/boot-beep.s"; then
    echo 'The standalone program must preserve U-Boot register x18' >&2
    exit 1
fi
"$compiler" --target=aarch64-none-elf -c "$stage/boot-beep.s" -o "$stage/boot-beep.o"
"$linker" -m aarch64elf --oformat=binary -T boot-beep.lds "$stage/boot-beep.o" -o "$output"
