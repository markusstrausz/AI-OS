#ifndef AIOS_SYNC_H
#define AIOS_SYNC_H

#include <stdint.h>

static inline uint64_t irq_save(void)
{
    uint64_t flags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static inline void irq_restore(uint64_t flags)
{
    if (flags & (1ULL << 9)) {
        __asm__ volatile("sti" : : : "memory");
    }
}

typedef struct {
    volatile uint32_t locked;
} Spinlock;

static inline void spinlock_init(Spinlock *lock)
{
    lock->locked = 0;
}

static inline uint64_t spinlock_acquire(Spinlock *lock)
{
    uint64_t flags = irq_save();
    while (__sync_lock_test_and_set(&lock->locked, 1) != 0) {
        __asm__ volatile("pause");
    }
    return flags;
}

static inline void spinlock_release(Spinlock *lock, uint64_t flags)
{
    __sync_lock_release(&lock->locked);
    irq_restore(flags);
}

#endif
