#ifndef AIOS_CFG_H
#define AIOS_CFG_H

#include <stdint.h>

typedef struct {
    int      theme_id;
    int      keymap_id;
    uint32_t disp_w;
    uint32_t disp_h;
} OsConfig;

void cfg_load(OsConfig *out);
int  cfg_save(const OsConfig *cfg);

#endif
