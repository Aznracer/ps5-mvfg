/* cfghook.c - a pass-through on the game's sceVideoOutConfigureOutput (any game, 2026-12-07). The module's own
 * 120 Hz request (menu.inc, request 15) was refused in Tokyo Xtreme Racer (0x80290016); this logs the game's own call
 * and asks for 120 Hz right after it, on the game's thread, where the game configures its output. Flat: two movabs. */
#include <stdint.h>
#include "any_cfg.h"
static inline __attribute__((always_inline)) uint64_t ph_data(void) {
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a434647445a5a, %0" : "=r"(p));
    return p;
}
static inline __attribute__((always_inline)) uint64_t ph_orig(void) {
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a4346474f5a5a, %0" : "=r"(p));
    return p;
}
typedef uint64_t (*fn6)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
__attribute__((section(".text.entry"), used)) uint64_t
c_hook(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    struct any_cfg *x = (struct any_cfg *)(uintptr_t)ph_data();
    const fn6 orig = (fn6)(uintptr_t)ph_orig();
    const uint64_t r = orig(a, b, c, d, e, f);
    if (x->calls++ == 0) {
        x->a = a, x->b = b, x->c = c, x->d = d, x->e = e;
        x->rc = (int64_t)(int32_t)r;
    }
    x->last_b = b;
    x->last_rc = (int64_t)(int32_t)r;
    if (x->want120 && !x->done15 && b != 15) {
        x->done15 = 1;
        x->rc15 = (int64_t)(int32_t)orig(a, 15, 0, 0, 0, 0);
    }
    return r;
}
