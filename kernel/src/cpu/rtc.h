#ifndef AIOS_RTC_H
#define AIOS_RTC_H

#include <stdint.h>

/* CMOS real-time clock as Unix seconds, or -1 if unreadable. The value is taken
 * as UTC; PCs that keep local time in the RTC are off by the zone offset. */
int64_t rtc_read_unix(void);

/* Days since 1970-01-01 for a proleptic Gregorian date */
int64_t days_from_civil(int64_t y, uint32_t m, uint32_t d);

#endif
