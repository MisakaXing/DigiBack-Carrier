/* R414 GPIO3_D0 / BZ901. Standalone payload for the existing U-Boot "go". */
#include <stdint.h>

#define GRF_GPIO3D_IOMUX_L UINT32_C(0xfdc60058)
#define CRU_GATE_CON31     UINT32_C(0xfdd2037c)
#define GPIO3_DATA_HIGH    UINT32_C(0xfe760004)
#define GPIO3_DIR_HIGH     UINT32_C(0xfe76000c)
#define GPIO3_PAD          UINT32_C(0xfe760070)
#define GPIO3_VERSION      UINT32_C(0xfe760078)
#define PCLK_GPIO3         (UINT32_C(1) << 6)
#define D0_HIGH_WORD       (UINT32_C(1) << 8)
#define D0_PAD_BIT         (UINT32_C(1) << 24)

static inline uint32_t read32(uintptr_t address)
{
    return *(volatile uint32_t *)address;
}

static inline void write_masked(uintptr_t address, uint32_t mask, uint32_t bits)
{
    *(volatile uint32_t *)address = (mask << 16) | (bits & mask);
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline uint64_t counter(void)
{
    uint64_t ticks;
    __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(ticks) :: "memory");
    return ticks;
}

__attribute__((section(".text.entry")))
unsigned long r414_boot_beep(int argc, char *const argv[])
{
    if (argc != 2 || (argv[1][0] != 's' && argv[1][0] != 'f') || argv[1][1])
        return 1;
    const uint32_t milliseconds = argv[1][0] == 's' ? 120 : 1500;
    uint64_t frequency;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    if (frequency < 1000000 || frequency > 100000000 || (read32(GRF_GPIO3D_IOMUX_L) & 15))
        return 2;
    if (counter() == counter()) {
        const uint64_t before = counter();
        unsigned i;
        for (i = 0; i < 10000 && counter() == before; ++i)
            continue;
        if (i == 10000)
            return 3;
    }

    const uint32_t old_gate = read32(CRU_GATE_CON31);
    write_masked(CRU_GATE_CON31, PCLK_GPIO3, 0);
    unsigned long result = 4;
    if ((read32(GPIO3_VERSION) >> 24) != 1)
        goto restore_clock;
    const uint32_t old_direction = read32(GPIO3_DIR_HIGH);
    const uint32_t old_data = read32(GPIO3_DATA_HIGH);
    if ((old_direction & old_data & D0_HIGH_WORD) != 0)
        goto restore_clock;

    write_masked(GPIO3_DATA_HIGH, D0_HIGH_WORD, 0);
    write_masked(GPIO3_DIR_HIGH, D0_HIGH_WORD, D0_HIGH_WORD);
    const uint64_t duration = frequency * milliseconds / 1000;
    write_masked(GPIO3_DATA_HIGH, D0_HIGH_WORD, D0_HIGH_WORD);
    const uint64_t start = counter();
    const int high = (read32(GPIO3_PAD) & D0_PAD_BIT) != 0;
    uint32_t attempts = 0;
    while (counter() - start < duration && attempts < 200000000)
        ++attempts;
    write_masked(GPIO3_DATA_HIGH, D0_HIGH_WORD, 0);
    const int low = (read32(GPIO3_PAD) & D0_PAD_BIT) == 0;
    write_masked(GPIO3_DIR_HIGH, D0_HIGH_WORD, old_direction);
    write_masked(GPIO3_DATA_HIGH, D0_HIGH_WORD, old_data);
    if (high && low && attempts < 200000000)
        result = 0;
    else
        result = 5;

restore_clock:
    write_masked(CRU_GATE_CON31, PCLK_GPIO3, old_gate);
    return result;
}
