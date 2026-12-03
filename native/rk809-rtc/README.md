# RK809 RTC on the TS1F R414

The R414 carrier feeds the core board's `VCC_RTC` through the core board's D1. Linux exposes the RK809 RTC as the `rk808-rtc` child of `0-0020`. The R414 board has no separate HYM8563 RTC.

`rtc-rk808.c` comes from the [Rockchip 6.1 kernel](https://github.com/rockchip-linux/kernel/blob/develop-6.1/drivers/rtc/rtc-rk808.c). The original file's SHA-256 was `e23c52643ce7a345260776c2d58a15784068b670c350bcab01fe1b3afaa1aea0`. The local addition matches `rk808-rtc`, the platform device name emitted by the installed 6.1.141 MFD driver.

The driver is distributed under [GPL-2.0-only](../../LICENSES/GPL-2.0-only.txt).

Build against the headers and symbol versions for the running kernel with `make -C /usr/src/linux-headers-6.1-rockchip M="$PWD" modules`. Install `rtc-rk808.ko` under `/lib/modules/$(uname -r)/extra/`, run `depmod -a`, and install `phaseone-rk809-rtc.conf` in `/etc/modules-load.d/`. Verify that `/sys/class/rtc/rtc0/device` resolves to the RK809 child. With the system time set correctly, save it as UTC with `hwclock --systohc --utc --rtc=/dev/rtc0`.
