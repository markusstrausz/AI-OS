#include "cpu/rtc.h"
#include "drivers/io.h"
#include "lib/kstring.h"

int64_t days_from_civil(int64_t y, uint32_t m, uint32_t d)
{
    y -= (m <= 2);
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * ((int64_t)m + (m > 2 ? -3 : 9)) + 2) / 5 + (int64_t)d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static uint8_t cmos_read(uint8_t reg)
{
    outb(0x70, reg);
    return inb(0x71);
}

static void cmos_read_clock(uint8_t v[6])
{
    static const uint8_t regs[6] = { 0x00, 0x02, 0x04, 0x07, 0x08, 0x09 };
    for (uint32_t i = 0; i < 1000000u && (cmos_read(0x0A) & 0x80u); ++i)
        __asm__ volatile("pause");
    for (int i = 0; i < 6; ++i) v[i] = cmos_read(regs[i]);
}

int64_t rtc_read_unix(void)
{
    /* Two identical reads in a row rule out a torn update */
    uint8_t a[6], b[6];
    int stable = 0;
    cmos_read_clock(a);
    for (int tries = 0; tries < 5 && !stable; ++tries) {
        cmos_read_clock(b);
        stable = (kmemcmp(a, b, 6) == 0);
        kmemcpy(a, b, 6);
    }
    if (!stable) return -1;

    uint8_t mode = cmos_read(0x0B);
    int pm = (a[2] & 0x80u) != 0;
    a[2] &= 0x7Fu;
    if (!(mode & 0x04u)) { /* BCD */
        for (int i = 0; i < 6; ++i) a[i] = (uint8_t)((a[i] & 0x0Fu) + (a[i] >> 4) * 10u);
    }
    if (!(mode & 0x02u)) { /* 12-hour clock */
        a[2] = (uint8_t)(a[2] % 12u + (pm ? 12u : 0u));
    }
    if (a[0] > 59 || a[1] > 59 || a[2] > 23 || a[3] < 1 || a[3] > 31 || a[4] < 1 || a[4] > 12 || a[5] > 99)
        return -1;
    return days_from_civil(2000 + a[5], a[4], a[3]) * 86400
         + (int64_t)a[2] * 3600 + (int64_t)a[1] * 60 + a[0];
}
