/* memhook_shared.h - the game's direct-memory calls at start-up, logged (any game, 2026-12-07) */
#pragma once
#include <stdint.h>
#define MEMHOOK_MAGIC UINT64_C(0x6d656d4146355350)
#define MEMHOOK_DATA_PH UINT64_C(0x5a5a4d44415a5a5a) /* the shared struct */
#define MEMHOOK_ORIG_PH UINT64_C(0x5a5a4f52475a5a5a) /* the original function */
#define MEMHOOK_KIND_PH UINT64_C(0x5a5a4b494e5a5a5a) /* 0 AllocateDirect, 1 AllocateMainDirect, 2 AvailableDirectSize */
#define MEMHOOK_MAX 90 /* 5.8 KiB: fits the smallest data tails seen (6.4 KiB) */
struct memhook_ent {
    uint64_t a, b, c, d, e;
    uint64_t out1, out2; /* what the call wrote back (phys; for Available: phys, size) */
    int32_t kind, rc;
};
struct memhook_shared {
    uint64_t magic, seq, n;
    struct memhook_ent e[MEMHOOK_MAX];
};
