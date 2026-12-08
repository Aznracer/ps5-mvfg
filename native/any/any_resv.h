/* any_resv.h - the reservation taken for frame generation before the game takes all its memory (any game) */
#pragma once
#include <stdint.h>
#define ANY_RESV_MAGIC UINT64_C(0x76736541464b5350)
#define ANY_RESV_DATA_PH UINT64_C(0x5a5a525356415a5a)
#define ANY_RESV_ORIG_PH UINT64_C(0x5a5a52534f525a5a)
/* the field order is read by reghook.c by index: [1] len [2] phys [3] rc [5] released */
struct any_resv {
    uint64_t magic;    /* [0] */
    uint64_t len;      /* [1] bytes to reserve */
    uint64_t phys;     /* [2] where it went */
    int64_t rc;        /* [3] its rc (-111 = not tried) */
    uint64_t done;     /* [4] tried */
    uint64_t released; /* [5] the reghook gave it back */
    uint64_t trigger;  /* the first request at least this big takes the reservation first */
    uint64_t calls;    /* the game's calls seen */
    uint64_t type;
};
