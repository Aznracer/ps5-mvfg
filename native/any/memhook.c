/* memhook.c - a logging pass-through for the game's direct-memory calls (any game, 2026-12-07). Flat and
 * position-independent: the three addresses are movabs immediates the payload patches per copy. */
#include <stdint.h>
#include "memhook_shared.h"
static inline __attribute__((always_inline)) uint64_t ph_data(void) {
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a4d44415a5a5a, %0" : "=r"(p));
    return p;
}
static inline __attribute__((always_inline)) uint64_t ph_orig(void) {
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a4f52475a5a5a, %0" : "=r"(p));
    return p;
}
static inline __attribute__((always_inline)) uint64_t ph_kind(void) {
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a4b494e5a5a5a, %0" : "=r"(p));
    return p;
}
typedef uint64_t (*fn6)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
__attribute__((section(".text.entry"), used)) uint64_t
m_hook(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    struct memhook_shared *s = (struct memhook_shared *)(uintptr_t)ph_data();
    const uint64_t kind = ph_kind();
    const uint64_t r = ((fn6)(uintptr_t)ph_orig())(a, b, c, d, e, f);
    const uint64_t n = s->n;
    if (n < MEMHOOK_MAX) {
        struct memhook_ent *x = &s->e[n];
        x->a = a, x->b = b, x->c = c, x->d = d, x->e = e;
        x->kind = (int32_t)kind;
        x->rc = (int32_t)r;
        x->out1 = x->out2 = 0;
        /* sceKernelAllocateDirectMemory(start, end, len, align, type, *phys) */
        if (kind == 0 && f)
            x->out1 = *(volatile const uint64_t *)(uintptr_t)f;
        /* sceKernelAllocateMainDirectMemory(len, align, type, *phys) */
        if (kind == 1 && d)
            x->out1 = *(volatile const uint64_t *)(uintptr_t)d;
        /* sceKernelAvailableDirectMemorySize(start, end, align, *phys, *size) */
        if (kind == 2) {
            if (d)
                x->out1 = *(volatile const uint64_t *)(uintptr_t)d;
            if (e)
                x->out2 = *(volatile const uint64_t *)(uintptr_t)e;
        }
        s->n = n + 1;
    }
    s->seq++;
    return r;
}
