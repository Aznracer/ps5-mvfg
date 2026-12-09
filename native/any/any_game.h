/* any_game.h - the places of one game, learned by anyprobe (/data/ps5-fg/games/<TITLE>.txt), as offsets from the
 * game's image base (2026-12-07, native/any). Filled by the any-game loader before m2inj / m3b3c run. */
#pragma once
#include <stdint.h>
struct any_game {
    char title[10];
    uintptr_t image_end, text_end;
    uintptr_t reg2_plt, reg2_got;         /* sceVideoOutRegisterBuffers2 */
    uintptr_t dcbflip_plt, dcbflip_got;   /* sceAgcDcbSetFlip */
    uintptr_t submitdcb_got;              /* sceAgcDriverSubmitDcb */
    uintptr_t pad_got;                    /* scePadReadState (or scePadRead) */
    uintptr_t allocmain_got;              /* sceKernelAllocateMainDirectMemory (the reservation's hook) */
    uintptr_t configout_got;              /* sceVideoOutConfigureOutput (the 120 Hz request's hook) */
    uintptr_t cfg_at;                     /* absolute: struct any_cfg in the game, 0 = none */
    uintptr_t resv_at;                    /* absolute: struct any_resv in the game, 0 = no reservation */
    uintptr_t cave_zeros, data_end, data_zeros;
    /* chosen by the loader */
    uintptr_t cave_reg, cave_thread;      /* the reghook blob, the module loader's thread blob (0x1000 each) */
    uintptr_t resv_code, cfg_code, cave_end; /* the two small hooks (from cave_thread), the end of what is used */
    uintptr_t data_reg, data_alloc; uintptr_t resv_off, cfg_off, reg_bytes; int safe; /* crash recovery: a safe start */ int nopool; /* the profile: no flip-hook pool (m3b3c.c) */ int ownset; /* the profile: ours in a set of their own (m2inj.c) */ uintptr_t dcc_data, dcc_meta;       /* reg_shared, alloc_shared (0x1000 each, the .bss tail) */
};
extern struct any_game g_any;

#include <unistd.h>
#include <stdio.h>
/* 120 Hz output for this run: not in the ANY_NO120 build, nor with this game's 30-60 Mode
 * (/data/ps5-fg/switches/any-60hz-<title ID>, the in-game menu's) */
static inline int any_want120(void)
{
#ifdef ANY_NO120
    return 0;
#else
    char p[80];
    snprintf(p, sizeof(p), "/data/ps5-fg/switches/any-60hz-%s", g_any.title[0] ? g_any.title : "any");
    return access(p, F_OK) != 0;
#endif
}
