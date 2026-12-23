#include "fs/diskguard.h"

static uint64_t g_first, g_end; /* open: g_first .. g_end - 1 */
static volatile int g_refused;

void diskguard_open(uint64_t lba, uint64_t count) { g_first = lba; g_end = lba + count; }
void diskguard_close(void)                        { g_first = g_end = 0; }
int  diskguard_is_open(void)                      { return g_end > g_first; }
void diskguard_note_refused(void)                 { g_refused = 1; }

int diskguard_allows(uint64_t lba, uint32_t count)
{
    if (diskguard_is_open() && lba >= g_first && lba < g_end && count <= g_end - lba) return 1;
    g_refused = 1;
    return 0;
}

int diskguard_take_refused(void)
{
    int r = g_refused;
    g_refused = 0;
    return r;
}
