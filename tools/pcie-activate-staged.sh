#!/bin/sh
# Diagnostic version of the existing private-host activation. Hardware settings
# and the persistent failure latch are unchanged; every stage is flushed first.
set -eu
base=/root/pcie-capture/repair
expected=6.18.21-current-rockchip64
[ "$(uname -r)" = "$expected" ] || { echo "Expected kernel $expected; PCIe stays disabled"; exit 1; }
if [ -e "$base/probe-pending" ]; then
    echo 'Previous activation did not finish; PCIe stays disabled.'
    [ ! -f "$base/last-attempt-stage" ] || cat "$base/last-attempt-stage"
    exit 1
fi
ready=0
for attempt in $(seq 1 30); do
    if dmesg | grep -q PCIE_CAPTURE_READY; then ready=1; break; fi
    sleep 1
done
[ "$ready" = 1 ] || { echo 'Capture not ready; PCIe stays disabled'; exit 1; }

boot_id=$(cat /proc/sys/kernel/random/boot_id)
attempt_dir="$base/attempts/$boot_id-$$"
mkdir -p "$attempt_dir"
stage() {
    message="$(date -Is) boot=$boot_id pid=$$ stage=$1"
    printf '%s\n' "$message" > "$base/last-attempt-stage.tmp"
    mv "$base/last-attempt-stage.tmp" "$base/last-attempt-stage"
    printf '%s\n' "$message" >> "$attempt_dir/stages.log"
    # sync -f flushes the filesystem containing the journal, before touching MMIO.
    sync -f "$base/last-attempt-stage"
    printf '%s\n' "$message"
}
on_exit() {
    result=$?
    printf '%s exit_code=%s\n' "$(date -Is)" "$result" >> "$attempt_dir/result.log"
    sync -f "$attempt_dir/result.log"
    if [ "$result" -ne 0 ]; then
        echo "PCIe activation returned $result; persistent protection retained."
        cat "$base/last-attempt-stage"
    fi
}
trap on_exit EXIT
printf '%s\nboot=%s\nattempt=%s\n' "$(date -Is)" "$boot_id" "$attempt_dir" > "$base/probe-pending"
sync -f "$base/probe-pending"

stage load-private-host-module
if [ ! -d /sys/module/rockpi_pcie_host_repair ]; then
    insmod "$base/rockpi_pcie_host_repair.ko" reset_assert_ms=0 scan_delay_ms=1500 defer_secondary=0 trace_config=0
fi
stage apply-private-host-device-tree
status=$(tr -d '\000' < /proc/device-tree/pcie@f8000000/status)
if [ "$status" = disabled ]; then
    mkdir /sys/kernel/config/device-tree/overlays/private-host
    cat "$base/private-host.dtbo" > /sys/kernel/config/device-tree/overlays/private-host/dtbo
fi
stage verify-host-and-firewire-pci-function
readlink /sys/bus/platform/devices/f8000000.pcie/driver | grep -q '/rockpi-pcie-repair$'
[ "$(cat /sys/bus/pci/devices/0000:02:00.0/vendor)" = 0x104c ]
[ "$(cat /sys/bus/pci/devices/0000:02:00.0/device)" = 0x8024 ]
stage load-firewire-core
if [ ! -d /sys/module/firewire_core ]; then insmod "$base/firewire-core.ko"; fi
stage load-firewire-ohci
if [ ! -d /sys/module/firewire_ohci ]; then insmod "$base/firewire-ohci.ko"; fi
readlink /sys/bus/pci/devices/0000:02:00.0/driver | grep -q '/firewire_ohci$'
stage enable-private-host-intx
echo 1 > /sys/module/rockpi_pcie_host_repair/parameters/enable_intx
sleep 2
stage verify-firewire-cdev
test -c /dev/fw0
printf '<6>PCIE_REPAIR_READY: private host, TSB43AB23 bound, /dev/fw0, independent 12V required\n' > /dev/kmsg
rm "$base/probe-pending"
sync -f "$base"
stage ready
echo 'PCIe repair ready: private host, FireWire OHCI, INTx enabled.'
