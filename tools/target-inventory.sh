#!/bin/sh
# Read-only diagnostics. No module loading, register writes, or package install.
set -u
uname -a
cat /etc/os-release 2>/dev/null || true
command -v cargo rustc cmake qmake qmake6 lspci vulkaninfo clinfo glxinfo eglinfo || true
lspci -nnk 2>/dev/null || true
lspci -tv 2>/dev/null || true
ls -l /dev/fw* /dev/dri/* 2>/dev/null || true
ls /sys/bus/firewire/devices 2>/dev/null || true
cat /proc/interrupts 2>/dev/null || true
dmesg 2>/dev/null | tail -n 100 || true
printf 'DISPLAY=%s\nWAYLAND_DISPLAY=%s\n' "${DISPLAY-}" "${WAYLAND_DISPLAY-}"
printf '%s\n' 'Inventory is read-only. ROM/CSR success and ISO DMA success require separate tests.'
