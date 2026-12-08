/* resvhook.c - the any-game loader's reservation (2026-12-07). Tokyo Xtreme Racer takes ALL direct memory at start
 * (sceKernelAllocateMainDirectMemory with the whole size, then halving until nothing is left), so LSFG's ~1 GiB was not
 * there later. This pass-through on the game's AllocateMainDirectMemory slot takes our reservation first, at the
 * game's first big request; the game then takes what is left. The reghook gives it back at registration (reghook.c,
 * reg_shared.resv_at), right before our buffers are allocated. Flat and position-independent: two movabs immediates. */
#include <stdint.h>
#include "any_resv.h"
static inline __attribute__((always_inline)) uint64_t ph_data(void) {
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a525356415a5a, %0" : "=r"(p));
    return p;
}
static inline __attribute__((always_inline)) uint64_t ph_orig(void) {
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a52534f525a5a, %0" : "=r"(p));
    return p;
}
typedef uint64_t (*fn6)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
/* sceKernelAllocateMainDirectMemory(len, align, type, *phys) */
__attribute__((section(".text.entry"), used)) uint64_t
r_hook(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    struct any_resv *r = (struct any_resv *)(uintptr_t)ph_data();
    const fn6 orig = (fn6)(uintptr_t)ph_orig();
    r->calls++;
    if (!r->done && a >= r->trigger) {
        r->done = 1;
        int64_t phys = 0;
        r->rc = (int64_t)(int32_t)orig(r->len, 0x10000, c, (uint64_t)(uintptr_t)&phys, 0, 0);
        r->phys = (uint64_t)phys;
        r->type = c;
    }
    return orig(a, b, c, d, e, f);
}
