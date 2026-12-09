/* reghook.c - rides along with the game's own sceVideoOutRegisterBuffers2 (2026-11-26, AI-assisted).
 *
 * Flat, position-independent blob (reghook.ld), entry at offset 0, execute-only safe (no data reads of its own; the
 * shared-struct address is a movabs immediate the payload patches). The game's RegisterBuffers2 GOT slot points here.
 * On each call we forward to the game's original registration unchanged, then - at that same moment, the one time the
 * system accepts new scan-out buffers - register our own extra buffers appended after the game's, reusing the game's own
 * attribute pointer so the pixel format matches exactly.
 */
#include <stdint.h>

#include "reg_shared.h"

static inline __attribute__((always_inline)) struct reg_shared *sp(void) {
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a4d52425a5a5a, %0" : "=r"(p)); /* REG_PLACEHOLDER */
    return (struct reg_shared *)(uintptr_t)p;
}

typedef int32_t (*reg_fn)(int32_t, int32_t, int32_t, void *, int32_t, void *, int32_t, void *);

__attribute__((section(".text.entry"), used)) uint64_t
reg_entry(uint64_t handle, uint64_t set_index, uint64_t start_index, uint64_t buffers, uint64_t count, uint64_t attr,
          uint64_t a7, uint64_t a8) {
    struct reg_shared *s = sp();
    s->seen_calls++;
#ifdef REG_ANY
    /* any game: give back the memory reserved for us at the game's start, right before our buffers are allocated */
    if (s->resv_at && s->fn_release) {
        volatile uint64_t *r = (volatile uint64_t *)(uintptr_t)s->resv_at; /* any_resv: [1] len [2] phys [3] rc [5] released */
        if (r[1] && r[3] == 0 && r[2] && !r[5]) {
            typedef int32_t (*rel_t)(int64_t, uint64_t);
            s->resv_release_rc = ((rel_t)s->fn_release)((int64_t)r[2], r[1]);
            r[5] = 1;
        }
    }
#ifdef REG_ANY
    if (s->any_mode && s->ncalls < 4) {
        struct reg_call *c = &s->calls[s->ncalls++];
        c->set = set_index, c->start = start_index, c->count = count;
        for (int i = 0; i < 8; i++) {
            c->attr[i] = attr ? ((const volatile uint64_t *)(uintptr_t)attr)[i] : 0;
        }
    }
    /* any game: display buffers with a metadata plane (DCC compressed scan-out, Ghost of Yotei). Ours get the same
     * layout (image, then the metadata at the game's offset), the metadata all 0xff = every block uncompressed, so
     * the display reads our plain pictures. Learned at the first call, before our buffers are allocated. */
    if (s->any_mode && !s->alloc_done && buffers && count) {
        const volatile uint64_t *rb = (const volatile uint64_t *)(uintptr_t)buffers;
        if (rb[1] > rb[0]) {
            const uint64_t off = rb[1] - rb[0];
            uint64_t stride = count >= 2 && rb[4] > rb[1] ? rb[4] - rb[0] : off + 0x28000;
            if (off >= s->buf_bytes && off < 0x4000000 && stride > off && stride - off <= 0x100000) {
                s->dcc = 1;
                s->dcc_meta_off = off;
                s->dcc_meta_len = stride - off;
                s->dcc_alloc = (stride + 0x1ffff) & ~UINT64_C(0x1ffff);
            } else {
                s->dcc = 2; /* a layout we do not know: ours are not added */
                s->want_expand = 0;
            }
        }
    }
#endif
    /* any game: 120 Hz output, asked for before the registration (the game's output is open by now) */
    if (s->fn_vo_cfg && s->fn_vo_sup && s->vo_cfg_rc == -111) {
        typedef int32_t (*vo_t)(int32_t, uint32_t, const void *, const void *, const void *);
        const int32_t sup = ((vo_t)s->fn_vo_sup)((int32_t)handle, 15, 0, 0, 0);
        s->vo_sup_rc = sup;
        s->vo_cfg_rc = sup > 0 ? ((vo_t)s->fn_vo_cfg)((int32_t)handle, 15, 0, 0, 0) : -112;
    }
#endif
    /* install the second-allocator hook (13.00): the 6.2 GiB call goes through a different import
     * (0x800299610) than libkernel's AllocateDirectMemory. Patch its GOT slot here, at registration,
     * on the game's main thread - where direct-memory queries/allocations actually work. */
    if (!s->fn_alloc2 && s->got2 && !s->h2_installed) {
        /* not resolved when m2inj armed us: read the slot now, on the game's main thread. Accept it only if it
         * points outside the eboot (a resolved system-library address); otherwise hook2 stays off. */
        const uint64_t eb = s->got2 - REG_VA_GOT2;
        const uint64_t live = *(volatile const uint64_t *)(uintptr_t)s->got2;
        if (live && (live < eb || live >= eb + REG_VA_EBOOT_END))
            s->fn_alloc2 = live;
    }
    if (s->fn_alloc2 && s->got2 && s->hook2_addr && !s->h2_installed) {
        int ok = 0;
        if (s->fn_mprotect) {
            typedef int (*mp_t)(void *, uint64_t, int);
            ok = (((mp_t)s->fn_mprotect)((void *)(uintptr_t)(s->got2 & ~UINT64_C(0xfff)), 0x1000, 3 /* RW */) == 0);
        }
        if (ok) {
            *(volatile uint64_t *)(uintptr_t)s->got2 = s->hook2_addr;
            s->h2_installed = 1;
        }
    }
    s->last[0] = handle;
    s->last[1] = set_index;
    s->last[2] = start_index;
    s->last[3] = count;
    s->last[4] = attr;
    /* Copy the game's attribute struct at CALL time - the pointer is stale by the time anything reads
     * it later (item 62: the bytes 0.5 s after the call were stack garbage). attr0 = the first call (any set, a
     * diagnostic); attr1 = the latest call ours were appended to (below), whose pixel format the module reads. */
    if (attr && !s->first_attr_seen) {
        const volatile uint64_t *ap = (const volatile uint64_t *)(uintptr_t)attr;
        for (int i = 0; i < 8; i++)
            s->attr0[i] = ap[i];
        s->first_attr_seen = 1;
    }

    /* dump the game's raw buffer-record array (first 96 bytes) so we can read 13.00's actual record
     * layout/stride; the array is in the eboot's data, a 96-byte read is in-bounds. */
    if (buffers) {
        const uint64_t *rb = (const uint64_t *)(uintptr_t)buffers;
        for (int i = 0; i < 12; i++)
            s->raw_rec[i] = rb[i];
    }

#ifdef REG_ANY
    if ((s->any_noreg & 3) == 2) /* diagnostic (noreg-<title ID>): nothing of ours at all */
        s->want_expand = 0;
#endif
    if (s->want_expand && !s->alloc_done && s->fn_alloc && s->fn_map) {
        typedef int32_t (*alloc_t)(int64_t, int64_t, uint64_t, uint64_t, int32_t, int64_t *);
        typedef int32_t (*map_t)(void **, uint64_t, int32_t, int32_t, int64_t, uint64_t);
        uint64_t n = s->nbuf > 6 ? 6 : s->nbuf;
#ifdef REG_ANY
        const uint64_t bytes = s->dcc == 1 ? s->dcc_alloc : s->buf_bytes;
        /* DCC games (Ghost of Yotei): ours at the top of direct memory, not in the middle of the free run the game
         * takes its large blocks from later (with ours at the bottom of it the game ended within seconds) */
        int64_t from = 0;
        if ((s->dcc == 1 || (s->any_noreg & 8)) && s->fn_dms) { /* & 8: top-<title ID> (Marvel's Wolverine) */
            const int64_t dms = ((int64_t (*)(void))s->fn_dms)();
            from = (dms - (int64_t)(n * bytes) - 0x400000) & ~INT64_C(0x1fffff);
            if (from < 0)
                from = 0;
        }
        s->top_use = (uint64_t)from;
#else
        const uint64_t bytes = s->buf_bytes;
#endif
        for (uint64_t i = 0; i < n; i++) {
            int64_t phys = 0;
#ifdef REG_ANY
            s->alloc_rc[i] = ((alloc_t)s->fn_alloc)(from, 0x380000000LL, bytes, 0x20000, 12, &phys);
            if (s->alloc_rc[i] != 0 && from) /* the top is taken: anywhere, as before */
                s->alloc_rc[i] = ((alloc_t)s->fn_alloc)(0, 0x380000000LL, bytes, 0x20000, 12, &phys);
#else
            s->alloc_rc[i] = ((alloc_t)s->fn_alloc)(0, 0x380000000LL, bytes, 0x20000, 12, &phys);
#endif
            s->buf_phys[i] = (uint64_t)phys;
            if (s->alloc_rc[i] == 0) {
                void *v = 0;
                s->map_rc[i] = ((map_t)s->fn_map)(&v, bytes, 0x33, 0, phys, 0x20000);
                s->buf_virt[i] = (uint64_t)(uintptr_t)v;
#ifdef REG_ANY
                if (s->dcc == 1 && s->map_rc[i] == 0 && v) { /* every block uncompressed */
                    volatile uint64_t *m = (volatile uint64_t *)((uint8_t *)v + s->dcc_meta_off);
                    for (uint64_t k = 0; k < s->dcc_meta_len / 8; k++)
                        m[k] = ~UINT64_C(0);
                }
#endif
            }
            /* a buffer we could not get (too little free memory on this console / firmware): stop taking memory and
             * append none, so the game's own registration goes through unchanged and frame generation stays off */
#ifdef REG_ANY
            if ((s->any_noreg & 3) == 1)
                s->want_expand = 0;
#endif
            if (s->alloc_rc[i] != 0 || s->map_rc[i] != 0 || !s->buf_virt[i]) {
                s->want_expand = 0;
                break;
            }
        }
        /* ---- 13.00: place our direct memory at the TOP of [0, dms) ----
         * The game later allocates one contiguous 0x185c00000 (6228 MiB) WC_GARLIC block with
         * searchStart 0 / searchEnd dms (eboot 0x894439d). Its own blocks end at 0x190e00000, so any
         * allocation in the middle splits that run and the game aborts (int 0x41 -> SIGBUS). We
         * measure dms here, keep GAME_LOW_END + GAME_BIG_REQ free below us, and take the top. */
        typedef int64_t (*dms_t)(void);
        typedef int32_t (*avail_t)(int64_t, int64_t, uint64_t, uint64_t *, int64_t *);
        int64_t dms = s->fn_dms ? ((dms_t)s->fn_dms)() : 0;
        s->dms = dms;
        if (dms > 0 && s->fn_avail) {
            uint64_t asz = 0;
            int64_t aphys = -1;
            s->avail_rc = ((avail_t)s->fn_avail)(0, dms, 0x200000, &asz, &aphys);
            s->avail_size = asz;
            s->avail_phys = aphys;
        }
        /* The module region + pool are taken LATE by hook2 at the game's 6.2 GiB call (all firmware
         * profiles use want_mod_region = 0), so the old early-placement block that used to sit here is
         * gone - it was dead code and its space is needed by the HDR re-registration fix. */
        s->alloc_done = 1;
    }

    struct vbuf {
        uint64_t data, meta, r0, r1;
    };
#ifdef REG_ANY
    /* DCC games register the same two buffers in several sets (Ghost of Yotei: sets 0, 1, 2 at 0, 2, 4, then set 1
     * again with 10-bit): appended to one, ours would take indices another set uses. Ours go in a set of their own at
     * the top of the index range, registered again (its old registration dropped) with the attribute of each later
     * registration of the game's, so they always carry the format the game registered last. */
    /* any_noreg & 4 (ownset-<title ID>): a game that registers more sets after its first (Marvel's Wolverine closed 4 s
     * after ours were appended to set 0): the same set of our own, without a metadata plane */
    if (s->dcc == 1 || (s->any_noreg & 4)) {
        typedef int32_t (*unreg_t)(int32_t, int32_t);
        const int32_t grc = ((reg_fn)s->orig_register)((int32_t)handle, (int32_t)set_index, (int32_t)start_index,
                                                       (void *)(uintptr_t)buffers, (int32_t)count,
                                                       (void *)(uintptr_t)attr, (int32_t)a7, (void *)(uintptr_t)a8);
        if (grc == 0 && buffers && count >= 2) {
            const volatile uint64_t *rb = (const volatile uint64_t *)(uintptr_t)buffers;
            s->game_bufs[0] = rb[0];
            s->game_bufs[1] = rb[4];
        }
        if (!s->expanded)
            s->game_rc = grc;
        if (grc == 0 && s->want_expand && s->alloc_done && attr && (!s->expanded || s->fn_vo_unreg)) {
            const uint64_t n = s->nbuf > 6 ? 6 : s->nbuf;
            struct vbuf ext[6];
            for (uint64_t i = 0; i < n; i++) {
                ext[i].data = s->buf_virt[i];
                ext[i].meta = s->dcc == 1 ? s->buf_virt[i] + s->dcc_meta_off : 0;
                ext[i].r0 = 0;
                ext[i].r1 = 0;
            }
            if (s->expanded)
                s->vo_unreg_rc = ((unreg_t)s->fn_vo_unreg)((int32_t)handle, REG_ANY_OWN_SET);
            const int32_t rc = ((reg_fn)s->orig_register)((int32_t)handle, REG_ANY_OWN_SET, (int32_t)(16 - n), ext,
                                                          (int32_t)n, (void *)(uintptr_t)attr, (int32_t)a7,
                                                          (void *)(uintptr_t)a8);
            if (s->expand_count++ == 0)
                s->expand_first_rc = rc;
            s->expand_rc = rc;
            if (rc == 0) {
                const volatile uint64_t *ap = (const volatile uint64_t *)(uintptr_t)attr;
                for (int i = 0; i < 8; i++)
                    s->attr1[i] = ap[i];
                s->our_start = 16 - n;
                s->final_count = n;
                s->expanded = 1;
                s->first_handle = handle;
                s->first_set = REG_ANY_OWN_SET;
                s->first_start = 16 - n;
                s->game_rc = 0;
            } else {
                s->expanded = 0;
                s->fallback = 1;
            }
        }
        return (uint64_t)(int64_t)grc;
    }
#endif

    const int same_as_first = s->expanded && (uint64_t)handle == s->first_handle &&
                              (uint64_t)set_index == s->first_set && (uint64_t)start_index == s->first_start;
    if (s->want_expand && s->alloc_done && attr && (!s->expanded || same_as_first)) {
        /* Register the game's buffers AND ours in the game's own single call: copy the game's records, append ours,
         * and call RegisterBuffers2 once with the larger count. This is the normal multi-buffer path (not a second
         * registration), so the system accepts it. Done again on every later registration of the same handle/set/
         * start (11.60; HDR on 13.00): the game would otherwise drop ours and our indices would no longer exist.
         * A different set is left alone. */
        const struct vbuf *gb = (const struct vbuf *)(uintptr_t)buffers;
        uint64_t gc = count > 8 ? 8 : count;
        uint64_t n = s->nbuf > 6 ? 6 : s->nbuf;
        struct vbuf ext[14];
        for (uint64_t i = 0; i < gc; i++) {
            ext[i] = gb[i];
            /* on every registration, not only the first: a re-registration can bring different buffers (13.60 with
             * HDR output: the third one has a NEW buffer 0, its buffer 1 is the old buffer 0), and the module reads
             * these per frame - a stale address means copying a buffer the game no longer shows */
            if (i < 2)
                s->game_bufs[i] = gb[i].data;
        }
        for (uint64_t i = 0; i < n; i++) {
            if (s->mirror_rec && gc > 0) {
                /* copy the game's buffer-0 record (meta/r0/r1) and only swap in our buffer address;
                 * 13.00 blanks video with meta=0, so this tests whether those fields must be valid */
                ext[gc + i] = gb[0];
                ext[gc + i].data = s->buf_virt[i];
            } else {
                ext[gc + i].data = s->buf_virt[i];
#ifdef REG_ANY
                ext[gc + i].meta = s->dcc == 1 ? s->buf_virt[i] + s->dcc_meta_off : 0;
#else
                ext[gc + i].meta = 0;
#endif
                ext[gc + i].r0 = 0;
                ext[gc + i].r1 = 0;
            }
        }
        const int32_t rc = ((reg_fn)s->orig_register)((int32_t)handle, (int32_t)set_index, (int32_t)start_index, ext,
                                                      (int32_t)(gc + n), (void *)(uintptr_t)attr, (int32_t)a7,
                                                      (void *)(uintptr_t)a8);
        if (rc == 0) { /* only the set that carries ours: another set's format says nothing about it */
            const volatile uint64_t *ap = (const volatile uint64_t *)(uintptr_t)attr;
            for (int i = 0; i < 8; i++)
                s->attr1[i] = ap[i];
        }
        if (s->expand_count++ == 0)
            s->expand_first_rc = rc;
        s->expand_rc = rc;
        s->game_rc = rc;
        if (rc == 0) {
            s->our_start = start_index + gc;
            s->final_count = gc + n;
            if (!s->expanded) {
                s->expanded = 1;
                s->first_handle = handle;
                s->first_set = set_index;
                s->first_start = start_index;
            }
            return (uint64_t)(int64_t)rc;
        }
        /* Combined call failed: fall back to the game's own call so the game still has its buffers. Ours are not
         * registered now, so expanded goes back to 0 (the loader and the module refuse to use them). */
        s->expanded = 0;
        s->fallback = 1;
    }

    const int32_t game_rc = ((reg_fn)s->orig_register)((int32_t)handle, (int32_t)set_index, (int32_t)start_index,
                                                       (void *)(uintptr_t)buffers, (int32_t)count,
                                                       (void *)(uintptr_t)attr, (int32_t)a7, (void *)(uintptr_t)a8);
    if (!s->expanded)
        s->game_rc = game_rc;
    return (uint64_t)(int64_t)game_rc;
}

#ifndef REG_ANY
/* ---- second direct-memory allocator (13.00's 6.2 GiB call), hooked at registration ----
 * Runs on whatever thread calls it - the game's startup/main thread - where the availability probe
 * is valid. Forwards to the resolved implementation (stored by m2inj) and logs the request, the rc,
 * the physical result, and the largest free run immediately after the call. */
typedef int32_t (*h2_alloc_t)(int64_t, int64_t, uint64_t, uint64_t, int32_t, int64_t *);
typedef int32_t (*h2_avail_t)(int64_t, int64_t, uint64_t, uint64_t *, int64_t *);

__attribute__((section(".hook2text"), used, noinline)) uint64_t
hook2(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    struct reg_shared *s = sp();
    const int32_t rc = ((h2_alloc_t)s->fn_alloc2)((int64_t)a, (int64_t)b, c, d, (int32_t)e, (int64_t *)(uintptr_t)f);
    /* only the entries inside reg_shared's own page: past it is m3b3c's alloc_shared */
    if (s->h2_n < 64 && __builtin_offsetof(struct reg_shared, h2) + (s->h2_n + 1) * sizeof(struct h2_ent) <=
                            REG_SHARED_PAGE) {
        struct h2_ent *x = &s->h2[s->h2_n];
        x->size = c;
        x->start = a;
        x->end = b;
        x->type = (int32_t)e;
        x->rc = rc;
        x->phys = f ? *(const volatile uint64_t *)(uintptr_t)f : 0;
        x->avail_rc = -1;
        x->avail_size = 0;
        x->avail_phys = 0;
        if (s->fn_avail && s->dms > 0) {
            uint64_t asz = 0;
            int64_t aph = 0;
            const int32_t arc = ((h2_avail_t)s->fn_avail)(0, (int64_t)s->dms, 0x200000, &asz, &aph);
            x->avail_rc = arc;
            x->avail_size = asz;
            x->avail_phys = aph;
        }
        s->h2_n++;
    }
    s->h2_seq++;
    /* The 6.2 GiB block has just been placed on the game's main thread - the one context where
     * direct-memory allocation works (the flip thread gets ENOMEM even with GiB free). Take the
     * module region + a conservative pool now, below the big block's run, and let the game's later
     * type-11 blocks use the rest. */
    if (rc == 0 && c == UINT64_C(0x185c00000) && !s->late_done) {
        s->late_done = 1;
        typedef int32_t (*alloc_t)(int64_t, int64_t, uint64_t, uint64_t, int32_t, int64_t *);
        typedef int32_t (*map_t)(void **, uint64_t, int32_t, int32_t, int64_t, uint64_t);
        const int64_t search_end = s->dms ? (int64_t)s->dms : (int64_t)0x380000000LL;
        if (s->fn_alloc && s->fn_map) {
            /* Backport shim active (11.40 environment): direct allocations no longer kill scan-out.
             * Take the module region + a conservative pool right after the game's big block. */
            int64_t rphys = 0;
            s->mod_alloc_rc = ((alloc_t)s->fn_alloc)(0, search_end, MOD_REGION_BYTES, 0x20000,
                                                     (int32_t)s->mod_mem_type, &rphys);
            if (s->mod_alloc_rc == 0) {
                void *v = (void *)(uintptr_t)UINT64_C(0x8000000000);
                s->mod_map_rc = ((map_t)s->fn_map)(&v, MOD_REGION_BYTES, 0x33, 0, rphys, 0x20000);
                if (s->mod_map_rc == 0) {
                    s->mod_region = (uint64_t)(uintptr_t)v;
                    s->mod_region_bytes = MOD_REGION_BYTES;
                }
            }
            int64_t pphys = 0;
            s->pool_alloc_rc = ((alloc_t)s->fn_alloc)(0, search_end, (uint64_t)0x40000000 /* 1 GiB */, 0x200000,
                                                      MOD_POOL_TYPE, &pphys);
            if (s->pool_alloc_rc == 0) {
                void *v = (void *)(uintptr_t)UINT64_C(0x8002000000);
                s->pool_map_rc = ((map_t)s->fn_map)(&v, 0x40000000, 0x33, 0, pphys, 0x200000);
                if (s->pool_map_rc == 0) {
                    s->pool_base = (uint64_t)(uintptr_t)v;
                    s->pool_bytes = 0x40000000;
                    s->pool_phys = (uint64_t)pphys;
                }
            }
        }
    }
    return (uint64_t)(int64_t)rc;
}

#endif /* !REG_ANY */
