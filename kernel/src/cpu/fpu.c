#include "cpu/fpu.h"
#include "lib/kstring.h"

void fpu_init(void)
{
    uint64_t cr0 = 0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~(1ULL << 2); /* Clear EM (emulation) */
    cr0 &= ~(1ULL << 3); /* Clear TS (task switched) */
    cr0 |= (1ULL << 1);  /* Set MP (monitor coprocessor) */
    cr0 |= (1ULL << 5);  /* Set NE (native FPU exceptions) */
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");

    uint64_t cr4 = 0;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ULL << 9);  /* OSFXSR: enable FXSAVE/FXRSTOR & SSE */
    cr4 |= (1ULL << 10); /* OSXMMEXCPT: enable unmasked SIMD FP exceptions */
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");

    uint32_t mxcsr = 0x1F80u;
    __asm__ volatile("fninit; ldmxcsr %0" : : "m"(mxcsr) : "memory");
}

void fpu_init_state(uint8_t *fx_512)
{
    if (!fx_512)
        return;
    kmemset(fx_512, 0, 512);
    /* FCW = 0x037F (all x87 exceptions masked, 64-bit precision, round to nearest) */
    fx_512[0] = 0x7Fu;
    fx_512[1] = 0x03u;
    /* MXCSR at byte offset 24 = 0x1F80 (all SSE exceptions masked) */
    fx_512[24] = 0x80u;
    fx_512[25] = 0x1Fu;
}

void fpu_save(uint8_t *fx_512)
{
    __asm__ volatile("fxsave64 (%0)" : : "r"(fx_512) : "memory");
}

void fpu_restore(const uint8_t *fx_512)
{
    __asm__ volatile("fxrstor64 (%0)" : : "r"(fx_512) : "memory");
}
