/* any_cfg.h - the game's own sceVideoOutConfigureOutput calls, and 120 Hz asked right after its first one (any game) */
#pragma once
#include <stdint.h>
#define ANY_CFG_DATA_PH UINT64_C(0x5a5a434647445a5a)
#define ANY_CFG_ORIG_PH UINT64_C(0x5a5a4346474f5a5a)
struct any_cfg {
    uint64_t magic, want120; /* want120: ask for request 15 (120 Hz) after the game's call */
    uint64_t calls;
    uint64_t a, b, c, d, e;  /* the first call's arguments */
    int64_t rc;              /* its rc */
    uint64_t last_b;
    int64_t last_rc;
    uint64_t done15;
    int64_t rc15;            /* ConfigureOutput(handle, 15, 0, 0, 0) right after */
};
