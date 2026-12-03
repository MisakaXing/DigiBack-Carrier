#pragma once
#include <stdint.h>
#include <time.h>

enum {
    BOOT_SPLASH_WIDTH = 1920,
    BOOT_SPLASH_HEIGHT = 1080,
    BOOT_SPINNER_X = 845,
    BOOT_SPINNER_Y = 731,
    BOOT_SPINNER_RADIUS = 44,
    BOOT_SPINNER_SIZE = BOOT_SPINNER_RADIUS * 2,
    BOOT_SPINNER_MS = 1200,
    BOOT_SPINNER_FRAME_MS = 33
};

/* Keep the same clockwise phase across KMS, X11, and the Qt fade. */
static inline double boot_spinner_turn(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now))
        return 0;
    const uint64_t ms = (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
    return (ms % BOOT_SPINNER_MS) / (double)BOOT_SPINNER_MS;
}
