#ifndef AIOS_FPU_H
#define AIOS_FPU_H

#include <stdint.h>

void fpu_init(void);
void fpu_init_state(uint8_t *fx_512);
void fpu_save(uint8_t *fx_512);
void fpu_restore(const uint8_t *fx_512);

#endif
