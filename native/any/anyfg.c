/* anyfg.c - frame generation for any game (2026-12-07): LSFG on the finished picture.
 *
 * For a game anyprobe has learned (/data/ps5-fg/games/<TITLE>.txt):
 *   1. at launch, hook its display registration and add our 4 display buffers (native/m2r/m2inj.c with the learned
 *      places in place of GTA VI's);
 *   2. ANY_WAIT_S later, load the frame generation module at the game's flip (native/m3b3/m3b3c.c, the same), in its
 *      any-game mode: LSFG only (Lossless Scaling, the player's own /data/ps5-lsfg/Lossless.dll), one generated frame
 *      per real one, 120 Hz output where the screen offers it; GTA VI's own parts (upscaler hook, UI masks, frame
 *      step, patches) stay off.
 *
 * Use: close the game, send this payload, launch the game within 2 minutes.
 * Report: /data/ps5-fg/logs/anyfg.txt (and this payload's output).
 */
#include <dirent.h>
#include <stddef.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/user.h>

#include <ps5/kernel.h>
#include <ps5/klog.h>
#include <ps5/mdbg.h>

#include "any_game.h"
#include "reg_shared.h"
#include "any_resv.h"
#include "resvhook_blob.h"
#include "any_cfg.h"
#include "cfghook_blob.h"
#include "alloc_shared.h"
/* the packed data layout: up to alloc_shared's end, 256-aligned */
#define ANY_DATA_PACKED ((0x2000 + sizeof(struct alloc_shared) + 0xff) & ~(size_t)0xff)
#include <signal.h>
#include <pthread.h>

/* the lock files and process names (native/one/locks.inc, shared with the GTA VI payload and its auto-launcher) */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "../one/locks.inc"
#pragma clang diagnostic pop
/* the stats overlay's readings (the game process may not read the sensors): this payload reads them while the game runs */
#include "../one/sensors.inc"

#define ANY_PROC_NAME "any-ps5-mvfg.elf"         /* this payload, as a payload manager lists it (anyauto finds it so) */
#define ANY_ARMED_LOCK "/data/ps5-fg/state/any-armed.pid" /* ANY_AUTO: armed, waiting for a launch (native/any/anyauto.c) */
#define GTA_TITLE "PPSA38500" /* GTA VI: its own payload and auto-launcher (native/one, native/auto) */
#define RUN_LOG "/data/ps5-fg/logs/ps5-lsfg-run.txt" /* the module's counters: "flips=N gen=N ..." first */
#define HEALTHY_GEN 300 /* generated frames that count as "running properly" (5-10 s) */

/* on-screen notification (ps5-payload-sdk samples/hello_world, as native/auto/ps5fg_auto.c) */
typedef struct notify_request {
    char useless1[45];
    char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);
static void notify(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void notify(const char *fmt, ...) {
    notify_request_t req;
    memset(&req, 0, sizeof(req));
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(req.message, sizeof(req.message), fmt, ap);
    va_end(ap);
    (void)sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}


struct any_game g_any;
int m2inj_main(void);
extern int m2inj_wait_launch_s;
int m3b3c_main(void);
extern const unsigned int g_reghook_any_len, g_threadblob_len; /* part_m2inj.c, part_m3b3c.c */
#ifndef ANY_WAIT_S
#define ANY_WAIT_S 25 /* after the registration: the game past its start-up, drawing */
#define ANY_WAIT_SAFE_S 60 /* a safe start (crash recovery): later, the game well into its own start-up */
#endif

#define LOG_PATH "/data/ps5-fg/logs/anyfg.txt"
#define AUTHID_DEBUGGER UINT64_C(0x4800000000010003)
_Static_assert(sizeof(struct reg_shared) <= 0x2000, "reg_shared fits its two pages");

static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void out(const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    fputs(line, stdout);
    fflush(stdout);
    klog_printf("anyfg: %s", line);
    const int fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0777);
    if (fd >= 0) {
        (void)!write(fd, line, strlen(line));
        close(fd);
    }
}
/* the module loader's lines (M3B3C_LOG), marked */
void any_log_module(const char *line);
void any_log_module(const char *line) {
    const int fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0777);
    if (fd >= 0) {
        (void)!write(fd, "module: ", 8);
        (void)!write(fd, line, strlen(line));
        close(fd);
    }
}
/* m2inj's lines (M2INJ_LOG) into the same report */
void any_log_line(const char *line);
void any_log_line(const char *line) {
    const int fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0777);
    if (fd >= 0) {
        (void)!write(fd, line, strlen(line));
        close(fd);
    }
}
static void sleep_ms(long ms) {
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}
static void raise_rights(void) {
    static const uint8_t caps[16] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                     0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    const pid_t self = getpid();
    if (kernel_get_ucred_authid(self) != AUTHID_DEBUGGER) {
        (void)kernel_set_ucred_authid(self, AUTHID_DEBUGGER);
        (void)kernel_set_ucred_caps(self, caps);
    }
}

typedef struct app_info {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char title_id[10];
    char unknown2[0x3c];
} app_info_t;
int sceKernelGetAppInfo(pid_t pid, app_info_t *info);

static int rdp(pid_t pid, uintptr_t a, void *d, size_t n) { return mdbg_copyout(pid, (intptr_t)a, d, n); }
static int wrp(pid_t pid, uintptr_t addr, const void *src, size_t n) {
    uint8_t back[512];
    if (n > sizeof(back))
        return -1;
    for (int k = 0; k < 2; k++) {
        const uint8_t *s = src;
        uintptr_t a = addr;
        size_t left = n;
        int bad = 0;
        while (left && !bad) {
            size_t c = 0x1000u - (a & 0xfffu);
            if (c > left)
                c = left;
            bad = (k == 0 ? kernel_proc_copyin(pid, s, (intptr_t)a, c) : mdbg_copyin(pid, s, (intptr_t)a, c)) != 0;
            s += c, a += c, left -= c;
        }
        if (!bad && rdp(pid, addr, back, n) == 0 && memcmp(back, src, n) == 0)
            return 0;
    }
    return -1;
}
static int stopped_state(pid_t pid) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)pid};
    static unsigned char buf[8192];
    size_t len = sizeof(buf);
    if (sysctl(mib, 4, buf, &len, NULL, 0) != 0 || len == 0 || ((struct kinfo_proc *)buf)->ki_pid != pid)
        return -1;
    return ((struct kinfo_proc *)buf)->ki_stat == 4;
}
static int set_ptr(pid_t pid, uintptr_t at, uint64_t v) {
    const int stopped = kill(pid, SIGSTOP) == 0;
    if (stopped)
        for (int i = 0; i < 50 && stopped_state(pid) != 1; i++)
            sleep_ms(2);
    const int r = wrp(pid, at, &v, 8);
    if (stopped)
        for (int i = 0; i < 10; i++) {
            kill(pid, SIGCONT);
            sleep_ms(3);
            if (stopped_state(pid) == 0)
                break;
        }
    return r;
}
#ifndef ANY_RESV_BYTES
#define ANY_RESV_BYTES UINT64_C(0x50000000) /* 1.25 GiB: our 4 buffers, the module and LSFG */
#endif
/* the reservation: hook the game's AllocateMainDirectMemory the moment the game is linked, before its first big
 * request. 0 = in (or nothing to do), -1 = could not. */
/* 120 Hz needs the title to declare high frame rates (param.json attribute3 0x80040; sceVideoOutConfigureOutput answers
 * 0x80290016 without it). The kernel keeps the attributes with the process (anyattr, 13.60: attribute3 0x3c past the
 * title id in struct proc); set the two bits there right at launch, before the game opens its video output. The value
 * found there must equal the game's own param.json attribute3, or nothing is written. */
static void set_hfr(pid_t pid, const char *title) {
    if (!any_want120())
        return;
    static const char *const fmt[] = {"/system_ex/app/%s/sce_sys/param.json", "/user/app/%s/sce_sys/param.json"};
    static char js[65536];
    long long a3 = -1;
    for (unsigned i = 0; i < sizeof(fmt) / sizeof(fmt[0]) && a3 < 0; i++) {
        char path[128];
        snprintf(path, sizeof(path), fmt[i], title);
        FILE *f = fopen(path, "rb");
        if (!f)
            continue;
        const size_t n = fread(js, 1, sizeof(js) - 1, f);
        fclose(f);
        js[n] = 0;
        const char *q = strstr(js, "\"attribute3\"");
        if (!q) {
            a3 = 0;
            break;
        }
        q += 12;
        while (*q == ' ' || *q == ':' || *q == '\t' || *q == '\n' || *q == '\r')
            q++;
        a3 = strtoll(q, NULL, 0);
    }
    if (a3 < 0) {
        out("120 Hz: %s's param.json not found: its attributes left alone\n", title);
        return;
    }
    if (((uint32_t)a3 & 0x80040u) == 0x80040u)
        return; /* declared already */
    const intptr_t proc = kernel_get_proc(pid);
    static uint8_t pb[0x1000];
    if (!proc || kernel_copyout(proc, pb, sizeof(pb)) != 0) {
        out("120 Hz: the game's process record cannot be read: its attributes left alone\n");
        return;
    }
    const size_t tl = strlen(title);
    for (size_t i = 0x100; i + 0x40 <= sizeof(pb); i++)
        if (memcmp(pb + i, title, tl) == 0) {
            uint32_t v;
            memcpy(&v, pb + i + 0x3c, 4);
            if (v != (uint32_t)a3) {
                out("120 Hz: attribute3 not where expected (%#x, param.json %#x): left alone\n", (unsigned)v, (unsigned)a3);
                return;
            }
            const uint32_t nv = v | 0x80040u;
            kernel_setint(proc + (intptr_t)(i + 0x3c), nv);
            out("120 Hz: %s declared high frame rate for this run (attribute3 %#x -> %#x, read back %#x)\n", title,
                (unsigned)v, (unsigned)nv, (unsigned)kernel_getint(proc + (intptr_t)(i + 0x3c)));
            return;
        }
    out("120 Hz: the title id is not in the game's process record: its attributes left alone\n");
}

/* Games that plan their memory to the last MiB (Ghost of Yotei: 13792 of 13794 MiB, anymem3) leave nothing for frame
 * generation (~1.45 GiB: our display buffers, the module, LSFG's pool). Their largest pool is made smaller before the
 * game allocates it: its size, an immediate in the game's code, is rewritten at each place it is used (the allocation
 * and the getters the pool's owner reads it back from; anyscan). Every place must hold the expected value first, or
 * nothing is written (another version of the game). The pool takes the cut, the game streams a little less at once. */
struct any_shrink {
    const char *title;
    uint64_t from, by;
    uint32_t at[8];
};
static const struct any_shrink SHRINK[] = {
    /* (Ghost of Yotei's 4696 MiB pool at +0x94048b +0x9404fc +0x94052b +0x94059c +0x15af9a3 made smaller ended the game
     * before its first display registration, 2026-12-07: it is refused below instead) */
    {"", 0, 0, {0}},
};
static void shrink_pool(pid_t pid, const char *title) {
    for (size_t k = 0; k < sizeof(SHRINK) / sizeof(SHRINK[0]); k++) {
        const struct any_shrink *z = &SHRINK[k];
        if (strcmp(z->title, title) != 0)
            continue;
        uintptr_t base = 0;
        for (int tries = 0; tries < 2000 && !(base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, 0)); tries++)
            sleep_ms(1);
        int n = 0, bad = 0;
        for (int i = 0; i < 8 && z->at[i]; i++, n++) {
            uint64_t v = 0;
            if (!base || rdp(pid, base + z->at[i], &v, 8) != 0 || v != z->from)
                bad++;
        }
        if (bad) {
            out("memory: %s's pool size not where expected (%d of %d places): left alone, frame generation may not fit\n",
                title, bad, n);
            return;
        }
        const uint64_t to = z->from - z->by;
        int ok = 0;
        for (int i = 0; i < n; i++)
            ok += wrp(pid, base + z->at[i], &to, 8) == 0;
        out("memory: %s's largest pool %lu -> %lu MiB for frame generation (%d of %d places)\n", title,
            (unsigned long)(z->from >> 20), (unsigned long)(to >> 20), ok, n);
        return;
    }
}

static int install_resv(pid_t pid) {
    if (!g_any.allocmain_got) {
        out("no reservation: this game's AllocateMainDirectMemory was not learned (LSFG may lack memory)\n");
        return 0;
    }
    uintptr_t base = 0;
    uint64_t cur = 0;
    for (long i = 0; i < 3000000; i++) {
        if (!base)
            base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, 0);
        if (base && rdp(pid, base + g_any.allocmain_got, &cur, 8) == 0 && cur &&
            !(cur >= base && cur < base + g_any.image_end))
            break;
        cur = 0;
    }
    if (!cur) {
        out("no reservation: the game was not linked in time\n");
        return -1;
    }
    struct any_resv r;
    memset(&r, 0, sizeof(r));
    r.magic = ANY_RESV_MAGIC;
    r.len = ANY_RESV_BYTES;
    r.rc = -111;
    r.trigger = UINT64_C(0x100000000); /* the game's first request of 4 GiB or more: its "take everything" */
    const uintptr_t at = base + g_any.data_reg + g_any.resv_off, code = base + g_any.cave_thread + g_any.resv_code;
    uint8_t blob[512];
    memcpy(blob, resvhook_blob, resvhook_blob_len);
    const uint64_t pv[2] = {at, cur}, ph[2] = {ANY_RESV_DATA_PH, ANY_RESV_ORIG_PH};
    for (unsigned i = 0; i + 8 <= resvhook_blob_len; i++)
        for (int q = 0; q < 2; q++)
            if (!memcmp(blob + i, &ph[q], 8))
                memcpy(blob + i, &pv[q], 8);
    if (wrp(pid, at, &r, sizeof(r)) != 0 || wrp(pid, code, blob, resvhook_blob_len) != 0 ||
        set_ptr(pid, base + g_any.allocmain_got, code) != 0) {
        out("no reservation: writing its hook failed\n");
        return -1;
    }
    g_any.resv_at = at;
    out("reservation hook in (%lu MiB, at the game's first request of 4 GiB or more)\n",
        (unsigned long)(ANY_RESV_BYTES >> 20));
    return 0;
}

/* the game's own ConfigureOutput: logged, and 120 Hz asked right after its first call (unless /data/ps5-fg/switches/
 * any-60hz). Installed with the reservation, at link time. */
static void install_cfg(pid_t pid) {
    if (!g_any.configout_got) {
        out("120 Hz: this game's ConfigureOutput was not learned - only the module's own request\n");
        return;
    }
    const uintptr_t base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, 0);
    uint64_t cur = 0;
    if (!base || rdp(pid, base + g_any.configout_got, &cur, 8) != 0 || !cur) {
        out("120 Hz: the game's ConfigureOutput slot cannot be read: not hooked\n");
        return;
    }
    if (cur >= base && cur < base + g_any.image_end) {
        /* still lazy (bound at its first call): our hook calls the library function itself, the slot stays ours */
        uint32_t h = 0;
        cur = kernel_dynlib_handle(pid, "libSceVideoOut.sprx", &h) == 0
                  ? (uint64_t)kernel_dynlib_dlsym(pid, h, "sceVideoOutConfigureOutput") : 0;
        if (!cur) {
            out("120 Hz: the video library is not loaded yet: asked at registration instead\n");
            return;
        }
    }
    struct any_cfg c;
    memset(&c, 0, sizeof(c));
    c.magic = 1;
    c.want120 = any_want120();
    const uintptr_t at = base + g_any.data_reg + g_any.cfg_off, code = base + g_any.cave_thread + g_any.cfg_code;
    uint8_t blob[512];
    memcpy(blob, cfghook_blob, cfghook_blob_len);
    const uint64_t pv[2] = {at, cur}, ph[2] = {ANY_CFG_DATA_PH, ANY_CFG_ORIG_PH};
    for (unsigned i = 0; i + 8 <= cfghook_blob_len; i++)
        for (int q = 0; q < 2; q++)
            if (!memcmp(blob + i, &ph[q], 8))
                memcpy(blob + i, &pv[q], 8);
    if (wrp(pid, at, &c, sizeof(c)) != 0 || wrp(pid, code, blob, cfghook_blob_len) != 0 ||
        set_ptr(pid, base + g_any.configout_got, code) != 0) {
        out("120 Hz: writing the ConfigureOutput hook failed\n");
        return;
    }
    g_any.cfg_at = at;
    out("120 Hz: the game's ConfigureOutput hooked (%s)\n", c.want120 ? "120 Hz asked after its first call" : "log only");
}
static void report_cfg(pid_t pid) {
    if (!g_any.cfg_at)
        return;
    struct any_cfg c;
    memset(&c, 0, sizeof(c));
    (void)rdp(pid, g_any.cfg_at, &c, sizeof(c));
    out("120 Hz: the game called ConfigureOutput %lu time(s); first (handle %#lx, request %lu, %#lx, %#lx, %#lx) rc %#lx, "
        "last request %lu rc %#lx; our request 15 after it: %s rc %#lx\n",
        (unsigned long)c.calls, (unsigned long)c.a, (unsigned long)c.b, (unsigned long)c.c, (unsigned long)c.d,
        (unsigned long)c.e, (unsigned long)(uint64_t)c.rc, (unsigned long)c.last_b, (unsigned long)(uint64_t)c.last_rc,
        c.done15 ? "made" : "not made", (unsigned long)(uint64_t)c.rc15);
}

/* ---- the learned games ---- */
#define MAX_GAMES 32
static char g_titles[MAX_GAMES][10];
static int g_ngames;

static int load_game(const char *title, struct any_game *g) {
    char path[96];
    snprintf(path, sizeof(path), "/data/ps5-fg/games/%s.txt", title);
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    memset(g, 0, sizeof(*g));
    snprintf(g->title, sizeof(g->title), "%s", title);
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        char key[48];
        unsigned long v = 0;
        if (line[0] == '#' || sscanf(line, "%47[^=]=%lx", key, &v) != 2)
            continue;
        static const struct { const char *k; size_t off; } K[] = {
            {"image_end", offsetof(struct any_game, image_end)},
            {"text_end", offsetof(struct any_game, text_end)},
            {"reg2_plt", offsetof(struct any_game, reg2_plt)},
            {"reg2_got", offsetof(struct any_game, reg2_got)},
            {"dcbflip_plt", offsetof(struct any_game, dcbflip_plt)},
            {"dcbflip_got", offsetof(struct any_game, dcbflip_got)},
            {"submitdcb_got", offsetof(struct any_game, submitdcb_got)},
            {"padstate_got", offsetof(struct any_game, pad_got)},
            {"allocmain_got", offsetof(struct any_game, allocmain_got)},
            {"configout_got", offsetof(struct any_game, configout_got)},
            {"cave_zeros", offsetof(struct any_game, cave_zeros)},
            {"data_end", offsetof(struct any_game, data_end)},
            {"data_zeros", offsetof(struct any_game, data_zeros)}};
        for (size_t i = 0; i < sizeof(K) / sizeof(K[0]); i++)
            if (strcmp(key, K[i].k) == 0)
                *(uintptr_t *)((char *)g + K[i].off) = (uintptr_t)v;
    }
    fclose(f);
    /* where our pieces go: the code space at the end of the game's text, the data space at the end of its .bss */
    const uintptr_t zs = g->text_end - g->cave_zeros;
    g->cave_reg = (zs + 0x40 + 0xfff) & ~(uintptr_t)0xfff;
    if (g->cave_reg + 0x1000 > g->text_end) /* no whole page free: start 64 bytes after the code, 16-aligned */
        g->cave_reg = (zs + 0x40 + 0xf) & ~(uintptr_t)0xf;
    g->cave_thread = g->cave_reg + 0x1000;
    g->resv_code = 0xc00, g->cfg_code = 0xd00;
    g->cave_end = g->cave_thread + g->cfg_code + cfghook_blob_len;
    if (g->cave_end > g->text_end) {
        /* less room (about 7.5 KiB): packed, each piece 16-aligned right after the one before (about 6.3 KiB) */
        g->cave_reg = (zs + 0x40 + 0xf) & ~(uintptr_t)0xf;
        g->cave_thread = g->cave_reg + ((g_reghook_any_len + 0xf) & ~0xfu);
        g->resv_code = (g_threadblob_len + 0xf) & ~0xfu;
        g->cfg_code = g->resv_code + ((resvhook_blob_len + 0xf) & ~0xfu);
        g->cave_end = g->cave_thread + g->cfg_code + cfghook_blob_len;
    }
    g->data_reg = (g->data_end - 0x3000) & ~(uintptr_t)0xfff; /* reg_shared: 2 pages, alloc_shared: 1 */
    g->resv_off = 0x1800, g->cfg_off = 0x1900;
    uintptr_t alloc_off = 0x2000;
    g->reg_bytes = sizeof(struct reg_shared);
    if (g->data_reg < g->data_end - g->data_zeros + 0x100)
        /* less than 3 whole pages free: packed, 256-aligned (reg_shared, the reservation and 120 Hz records at +0x1800
         * and +0x1900, alloc_shared at +0x2000) */
        g->data_reg = (g->data_end - ANY_DATA_PACKED) & ~(uintptr_t)0xff;
    if (g->data_reg < g->data_end - g->data_zeros + 0x100) {
        /* less still (PPSA01603: 6.4 KiB): reg_shared without its GTA VI-only tail (h2: the 13.00 second allocator's
         * log, never written in any game), the records and alloc_shared right after it */
        const uintptr_t core = (offsetof(struct reg_shared, h2) + 0x7f) & ~(uintptr_t)0x7f;
        g->resv_off = core, g->cfg_off = core + 0x80, alloc_off = core + 0x100;
        g->reg_bytes = offsetof(struct reg_shared, h2);
        g->data_reg = (g->data_end - ((alloc_off + sizeof(struct alloc_shared) + 0xff) & ~(uintptr_t)0xff)) & ~(uintptr_t)0xff;
    }
    g->data_alloc = g->data_reg + alloc_off;
    return 0;
}
_Static_assert(sizeof(struct reg_shared) <= 0x1800, "reg_shared must end before the reservation record");
_Static_assert(sizeof(struct any_resv) <= 0x80 && sizeof(struct any_cfg) <= 0x80, "the records (0x80 apart in the small layout)");
/* ---- game profiles: what is known about a game, applied by itself (2026-12-08). A refused game is left alone with
 * its reason; a default Mode is set once, only while the player has picked none for that game (the menu's choice
 * wins from then on: /data/ps5-fg/games/<title>.profile marks it applied); a longer wait loads frame generation
 * later. New findings go here. ---- */
struct any_profile {
    const char *title, *name;
    const char *refuse;   /* why frame generation cannot run in it, or NULL */
    const char *mode;     /* its default Mode's switch (any-60hz: 30 -> 60, any-40, any-gens1), or NULL: AUTO */
    int wait_s;           /* seconds from the display registration to loading frame generation; 0: ANY_WAIT_S */
    int nopool;           /* 1: LSFG's memory mapped as it is needed, not 1.25 GiB at once (a game that runs short) */
};
static const struct any_profile PROFILES[] = {
    {"PPSA32236", "Tokyo Xtreme Racer", NULL, NULL, 0, 0},
    {"PPSA01603", "Hogwarts Legacy", NULL, "any-60hz", 60, 1}, /* swings between 30 and 60: a steady 30 -> 60; at 25 s it
                                                             * closed in module_start (mprotect -1), at 60 s it ran */
    {"PPSA26344", "Ghost of Yotei",
     "it plans all of its memory (13792 of 13794 MiB): any memory taken for frame generation, or its largest pool "
     "made smaller, ends the game",
     NULL, 0, 0},
    {"PPSA03671", "Marvel's Wolverine",
     "it plans its memory: 128 MiB taken at its display setup (our 4 buffers, wherever placed, even unregistered) "
     "ends it within seconds, and frame generation needs far more",
     NULL, 0, 0},
    {"PPSA25286", "Crimson Desert",
     "its flip command buffer has room for about 4000 words and frame generation's GPU block needs about 6800 "
     "(it would run held at 30 with no generated frames); it also sets up the graphics library its own way "
     "(our sceAgcInit: 0x8a6c0004)",
     NULL, 0, 0},
};
static const struct any_profile *profile_of(const char *title) {
    for (size_t i = 0; i < sizeof(PROFILES) / sizeof(PROFILES[0]); i++)
        if (!strcmp(PROFILES[i].title, title))
            return &PROFILES[i];
    return NULL;
}
static const char *game_name(const char *title) {
    const struct any_profile *p = profile_of(title);
    return p ? p->name : title;
}
static int sw_exists(const char *name, const char *title) {
    char p[96];
    struct stat st;
    snprintf(p, sizeof(p), "/data/ps5-fg/switches/%s-%s", name, title);
    return stat(p, &st) == 0;
}
static void profile_apply(const char *title) {
    const struct any_profile *p = profile_of(title);
    if (!p || !p->mode)
        return;
    char mark[96];
    struct stat st;
    snprintf(mark, sizeof(mark), "/data/ps5-fg/games/%s.profile", title);
    if (stat(mark, &st) == 0)
        return; /* applied once already: the player's Mode stands */
    if (!sw_exists("any-off", title) && !sw_exists("any-40", title) && !sw_exists("any-gens1", title) &&
        !sw_exists("any-60hz", title)) {
        char sw[96];
        snprintf(sw, sizeof(sw), "/data/ps5-fg/switches/%s-%s", p->mode, title);
        (void)mkdir("/data/ps5-fg/switches", 0777);
        (void)mkdir(sw, 0777); /* a folder, as the menu writes */
        out("profile: %s - Mode %s by default (the menu changes it)\n", p->name,
            !strcmp(p->mode, "any-60hz") ? "30-60" : !strcmp(p->mode, "any-40") ? "40-120" : "60-120");
    }
    const int fd = open(mark, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (fd >= 0)
        close(fd);
}

/* ---- crash recovery: /data/ps5-fg/games/<title>.state "fails=N" - starts in a row that never got frame generation
 * running (HEALTHY_GEN generated frames). 1-2: the next start is a safe one (anti-lag, sharpening and the ghost fix off for it, frame
 * generation loaded later); 3: the game is left alone until the file is deleted (or the game learned again). ---- */
#define ANY_MAX_FAILS 3
static int fails_read(const char *title) {
    char p[96], b[64] = {0};
    snprintf(p, sizeof(p), "/data/ps5-fg/games/%s.state", title);
    const int fd = open(p, O_RDONLY);
    if (fd < 0)
        return 0;
    const ssize_t n = read(fd, b, sizeof(b) - 1);
    close(fd);
    const char *f = n > 0 ? strstr(b, "fails=") : NULL;
    return f ? atoi(f + 6) : 0;
}
static void fails_write(const char *title, int fails) {
    char p[96], b[32];
    snprintf(p, sizeof(p), "/data/ps5-fg/games/%s.state", title);
    const int n = snprintf(b, sizeof(b), "fails=%d\n", fails);
    const int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (fd >= 0) {
        (void)!write(fd, b, (size_t)n);
        close(fd);
    }
}
/* generated frames so far, from the module's run log (" gen=N" on its first line); -1: not there yet */
static long run_generated(void) {
    char b[1024] = {0};
    const int fd = open(RUN_LOG, O_RDONLY);
    if (fd < 0)
        return -1;
    const ssize_t n = read(fd, b, sizeof(b) - 1);
    close(fd);
    if (n <= 0)
        return -1;
    const char *g = strstr(b, " gen=");
    return g ? strtol(g + 5, NULL, 10) : -1;
}
/* games frame generation cannot fit in, and why (tested: PROFILES) */
static const char *refused(const char *title) {
    const struct any_profile *p = profile_of(title);
    return p ? p->refuse : NULL;
}
static const char *check_game(const struct any_game *g) {
    if (refused(g->title))
        return refused(g->title);
    if (!g->reg2_plt || !g->reg2_got)
        return "its display registration (sceVideoOutRegisterBuffers2) was not learned";
    if (!g->text_end || !g->image_end)
        return "its memory layout was not learned";
    if (g->cave_end > g->text_end)
        return "not enough free code space at the end of its code (about 6.3 KiB needed, packed)";
    if (g->data_reg < g->data_end - g->data_zeros + 0x100)
        return "not enough free data space at the end of its memory (3 KiB needed)";
    return NULL;
}
static void list_games(void) {
    g_ngames = 0;
    DIR *d = opendir("/data/ps5-fg/games");
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d)) && g_ngames < MAX_GAMES) {
        const size_t n = strlen(e->d_name);
        if (n == 13 && strcmp(e->d_name + 9, ".txt") == 0 && strncmp(e->d_name, "PPSA38500", 9) != 0) {
            memcpy(g_titles[g_ngames], e->d_name, 9);
            g_titles[g_ngames][9] = 0;
            g_ngames++;
        }
    }
    closedir(d);
}
/* a running game process with a learned title: its title in *title, its pid returned */
static pid_t find_learned(char title[10]) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t len = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || len == 0)
        return -1;
    len += len / 4;
    uint8_t *buf = malloc(len);
    if (!buf || sysctl(mib, 4, buf, &len, NULL, 0) != 0) {
        free(buf);
        return -1;
    }
    pid_t found = 0;
    for (uint8_t *p = buf; p + sizeof(int) <= buf + len && !found;) {
        const struct kinfo_proc *ki = (const struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0)
            break;
        app_info_t ai;
        memset(&ai, 0, sizeof(ai));
        if (strstr(ki->ki_comm, "eboot") != NULL && sceKernelGetAppInfo(ki->ki_pid, &ai) == 0)
            for (int g = 0; g < g_ngames && !found; g++)
                for (size_t o = 0; o + 9 <= sizeof(ai); o++)
                    if (memcmp((const char *)&ai + o, g_titles[g], 9) == 0) {
                        memcpy(title, g_titles[g], 10);
                        found = ki->ki_pid;
                        break;
                    }
        p += ki->ki_structsize;
    }
    free(buf);
    return found;
}

/* real frames the module handled so far ("flips=N" starts the run log); -1: not there yet */
static long run_flips(void) {
    char b[256] = {0};
    const int fd = open(RUN_LOG, O_RDONLY);
    if (fd < 0)
        return -1;
    const ssize_t n = read(fd, b, sizeof(b) - 1);
    close(fd);
    return n > 6 && !strncmp(b, "flips=", 6) ? strtol(b + 6, NULL, 10) : -1;
}

/* any game running (an eboot with a PPSA / CUSA title ID), but GTA VI (its own payload), or 0 */
static pid_t find_any(char title[10]) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t len = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || len == 0)
        return 0;
    len += len / 4;
    uint8_t *buf = malloc(len);
    if (!buf || sysctl(mib, 4, buf, &len, NULL, 0) != 0) {
        free(buf);
        return 0;
    }
    pid_t found = 0;
    for (uint8_t *p = buf; p + sizeof(int) <= buf + len && !found;) {
        const struct kinfo_proc *ki = (const struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0)
            break;
        app_info_t ai;
        memset(&ai, 0, sizeof(ai));
        if (strstr(ki->ki_comm, "eboot") != NULL && sceKernelGetAppInfo(ki->ki_pid, &ai) == 0) {
            const char *a = (const char *)&ai;
            for (size_t o = 0; o + 9 <= sizeof(ai); o++)
                if ((!memcmp(a + o, "PPSA", 4) || !memcmp(a + o, "CUSA", 4)) && a[o + 4] >= '0' && a[o + 4] <= '9') {
                    if (memcmp(a + o, GTA_TITLE, 9) != 0) {
                        memcpy(title, a + o, 9);
                        title[9] = 0;
                        found = ki->ki_pid;
                    }
                    break;
                }
        }
        p += ki->ki_structsize;
    }
    free(buf);
    return found;
}
static void wait_exit(pid_t pid) {
    while (kill(pid, 0) == 0 && stopped_state(pid) >= 0)
        sleep_ms(1000);
}
/* the sender may be gone (the auto-launcher's socket, or nc stopped): no more output there */
static void quiet_stdio(void) {
    fflush(stdout);
    const int nul = open("/dev/null", O_RDWR);
    if (nul >= 0) {
        dup2(nul, 0), dup2(nul, 1), dup2(nul, 2);
        if (nul > 2)
            close(nul);
    }
}

/* learning a new game while it runs (ANY_AUTO): anyprobe.c, in this payload (part_anyprobe.c) */
int anyprobe_main(void);
static int learn_game(pid_t pid, const char *title) {
    for (int t = 0; t < 6 && kill(pid, 0) == 0; t++) {
        out("%s: learning it (read-only, try %d)\n", title, t + 1);
        (void)anyprobe_main(); /* waits 20 s itself, then writes /data/ps5-fg/games/<title>.txt */
        struct any_game g;
        if (load_game(title, &g) == 0 && !check_game(&g))
            return 0;
        sleep_ms(10000); /* a slot not linked yet (the game still starting): again */
    }
    return -1;
}

static int g_auto = 0;
/* one game, from its launch: refused, learned now, or frame generation */
static int run_game(pid_t pid, const char *title) {
    const struct any_profile *prof = profile_of(title);
    const char *name = game_name(title);
    if (prof && prof->refuse) {
        out("%s (%s) is not supported: %s\n", name, title, prof->refuse);
        if (g_auto)
            notify("Frame generation: %s is not supported.\n%s.", name, prof->refuse);
        return 1;
    }
    if (load_game(title, &g_any) != 0) {
        if (!g_auto) {
            out("%s is not learned: run ps5-fg-anylearn.elf in it first\n", title);
            return 1;
        }
        notify("Frame generation: %s is new.\nLearning it while you play (read-only)...", name);
        if (learn_game(pid, title) == 0) {
            out("%s learned: frame generation from its next start\n", title);
            notify("Frame generation: %s learned.\nClose it and start it again to play with frame generation.", name);
            return 0;
        }
        out("%s could not be learned (see /data/ps5-fg/logs/anyprobe-%s.txt)\n", title, title);
        if (kill(pid, 0) == 0)
            notify("Frame generation: %s could not be learned.\nSee /data/ps5-fg/logs/anyprobe-%s.txt", name, title);
        return 1;
    }
    const char *why = check_game(&g_any);
    if (why) {
        out("%s cannot be used: %s\n", title, why);
        if (g_auto)
            notify("Frame generation: %s cannot be used.\n%s.", name, why);
        return 1;
    }
    {
        /* the switches this game has, as the loader sees them at its launch (a switch set too late shows up missing) */
        char seen[512];
        size_t n = 0;
        seen[0] = 0;
        DIR *d = opendir("/data/ps5-fg/switches");
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)) != NULL)
                if (strstr(e->d_name, title) && n + strlen(e->d_name) + 2 < sizeof(seen))
                    n += (size_t)snprintf(seen + n, sizeof(seen) - n, "%s%s", n ? " " : "", e->d_name);
            closedir(d);
        }
        out("%s: its switches now: %s\n", title, n ? seen : "none");
    }
    {
        /* reset-<title ID>: the failed-start count back to 0 (the switch is removed) */
        char rs[96];
        snprintf(rs, sizeof(rs), "/data/ps5-fg/switches/reset-%s", title);
        if (access(rs, F_OK) == 0) {
            fails_write(title, 0);
            (void)rmdir(rs);
            (void)unlink(rs);
            out("%s: failed starts reset (reset-%s)\n", title, title);
        }
    }
    const int fails = fails_read(title);
    if (fails >= ANY_MAX_FAILS) {
        out("%s: frame generation did not start %d times in a row - left alone (delete /data/ps5-fg/games/%s.state "
            "to try again)\n", title, fails, title);
        notify("Frame generation: %s skipped.\nIt did not start %d times in a row. Delete\n/data/ps5-fg/games/%s.state to "
               "try again.", name, fails, title);
        return 1;
    }
    g_any.safe = fails > 0;
    {
        const struct any_profile *pp = profile_of(title);
        g_any.nopool = pp && pp->nopool;
        if (g_any.nopool)
            out("profile: no 1.25 GiB pool - LSFG's memory mapped as it is needed (its own menu needs the room)\n");
    }
    if (g_any.safe) {
        out("%s: the last start failed (%d in a row) - a safe start: anti-lag, sharpening, ghost fix off, loaded later\n", title,
            fails);
        notify("Frame generation: a safe start for %s.\nThe last one failed: anti-lag, sharpening, ghost fix off, loaded later.",
               name);
    }
    profile_apply(title);
    out("%s launched (pid %d): registration PLT +%#lx GOT +%#lx; our code at +%#lx..+%#lx (%s), data at +%#lx\n", title,
        (int)pid, (unsigned long)g_any.reg2_plt, (unsigned long)g_any.reg2_got, (unsigned long)g_any.cave_reg,
        (unsigned long)g_any.cave_end, g_any.resv_code == 0xc00 ? "roomy" : "packed", (unsigned long)g_any.data_reg);
    /* the code and data space must still be zero (nothing else of anyone's there) - checked before anything is changed */
    {
        uintptr_t base = 0;
        static uint8_t b[0x1000];
        int busy = 0;
        for (int tries = 0; tries < 2000 && !(base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, 0)); tries++)
            sleep_ms(1);
        if (base) {
            /* only the bytes our pieces take (cave_reg .. cave_end): 8 KiB from a 16-aligned start reads past the
             * game's code into what follows it (2026-12-08, PPSA03671: "not empty" with the space free) */
            for (uintptr_t at = g_any.cave_reg; at < g_any.cave_end; at += 0x1000) {
                const size_t n = g_any.cave_end - at < 0x1000 ? (size_t)(g_any.cave_end - at) : 0x1000;
                if (mdbg_copyout(pid, (intptr_t)(base + at), b, n) == 0)
                    for (size_t k = 0; k < n; k++)
                        busy |= b[k] ? 1 : 0;
            }
            for (uintptr_t at = g_any.data_reg; at < g_any.data_end; at += 0x1000) {
                const size_t n = g_any.data_end - at < 0x1000 ? (size_t)(g_any.data_end - at) : 0x1000;
                if (mdbg_copyout(pid, (intptr_t)(base + at), b, n) == 0)
                    for (size_t k = 0; k < n; k++)
                        busy |= b[k] ? 2 : 0;
            }
        }
        if (busy) {
            out("our %s space in %s is not empty (another mod?): nothing done\n",
                busy == 3 ? "code and data" : busy == 1 ? "code" : "data", title);
            return 1;
        }
    }
    set_hfr(pid, title);
    shrink_pool(pid, title);
    fails_write(title, fails + 1); /* counted as a failed start until frame generation runs (HEALTHY_GEN) */
    (void)install_resv(pid);
    install_cfg(pid);
    m2inj_wait_launch_s = 30;
    const int r = m2inj_main();
    if (r != 0) {
        out("anyfg: the launch hook did not work (%d): no frame generation. Report: %s\n", r, LOG_PATH);
        return r;
    }
    {
        struct reg_shared rs;
        const uintptr_t base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, 0);
        memset(&rs, 0, sizeof(rs));
        if (!base || mdbg_copyout(pid, (intptr_t)(base + g_any.data_reg), &rs, g_any.reg_bytes) != 0 || !rs.expanded) {
            out("anyfg: the game did not take our display buffers: no frame generation. Report: %s\n", LOG_PATH);
            return 1;
        }
    }
    if (g_any.resv_at) {
        struct any_resv rv;
        memset(&rv, 0, sizeof(rv));
        (void)rdp(pid, g_any.resv_at, &rv, sizeof(rv));
        out("reservation: %s (rc %#lx, %lu MiB at phys %#lx, type %lu; the game's allocator calls seen %lu), %s\n",
            rv.done ? "taken" : "NOT taken (no request of 4 GiB or more came)", (unsigned long)(uint64_t)rv.rc,
            (unsigned long)(rv.len >> 20), (unsigned long)rv.phys, (unsigned long)rv.type, (unsigned long)rv.calls,
            rv.released ? "given back at registration" : "not given back");
    }
    report_cfg(pid);
    const int wait_s = g_any.safe ? ANY_WAIT_SAFE_S : prof && prof->wait_s ? prof->wait_s : ANY_WAIT_S;
    out("waiting %d s, then loading frame generation into %s%s\n", wait_s, title, g_any.safe ? " (a safe start)" : "");
    for (int i = 0; i < wait_s; i++) { /* the game may close meanwhile: then no module, and the launcher arms again */
        if (kill(pid, 0) != 0 || stopped_state(pid) < 0) {
            out("%s closed %d s after its display registration, before frame generation was loaded\n", title, i);
            return 1;
        }
        sleep_ms(1000);
    }
    const int m = m3b3c_main();
    report_cfg(pid);
    out("anyfg: done (module %d: %s). Report: %s; the module's own logs: /data/ps5-fg/logs/ps5-worker.txt\n", m,
        m == 0 ? "loaded" : "NOT loaded", LOG_PATH);
    if (m != 0) {
        notify("Frame generation could not start in %s (step %d) - the game runs without it", game_name(title), m);
        return m;
    }
    /* stay while the game runs: CPU / GPU temperature, CPU use, GPU clock, fan and power for the stats overlay */
    out("stats overlay: this payload stays and reads the sensors until the game closes (this connection ends now)\n");
    quiet_stdio();
    sensors_resolve();
    int logged = 0, healthy = 0, told = 0;
    char offp[96];
    snprintf(offp, sizeof(offp), "/data/ps5-fg/switches/any-off-%s", title);
    while (kill(pid, 0) == 0 && stopped_state(pid) >= 0) {
        sleep_ms(1000);
        /* frame generation running properly: the start counts as good (crash recovery). Flips alone count only with
         * Mode OFF: 2026-12-08, Crimson Desert flipped 4200 real frames and made none (its command buffers took no
         * block), and counted as good */
        const long gen = run_generated(), flips = run_flips();
        const int off = access(offp, F_OK) == 0;
        if (!healthy && (gen >= HEALTHY_GEN || (off && flips >= 3 * HEALTHY_GEN))) {
            healthy = 1;
            fails_write(title, 0);
            out("frame generation running in %s: its start counts as good\n", title);
        }
        if (!healthy && !told && !off && flips >= 3 * HEALTHY_GEN && gen == 0) {
            told = 1;
            out("%s: %ld real frames and no generated one - frame generation is not working in this game\n", title,
                flips);
            notify("Frame generation is not working in %s: no generated frames.\nClose the game; after 3 such starts "
                   "it is left alone.", game_name(title));
        }
        if (!sensors_wanted()) {
            sensors_reset();
            continue;
        }
        char diag[384];
        sensors_sample(diag, sizeof(diag));
        if (logged++ == 2)
            out("sensors: %s", diag);
    }
    out("stats overlay: the game closed, the sensor readings stop%s\n",
        healthy ? "" : " (frame generation never ran properly: the next start of this game is a safe one)");
    return 0;
}

int main(void) {
    raise_rights();
    mkdir("/data/ps5-fg", 0777);
    mkdir("/data/ps5-fg/logs", 0777);
    mkdir("/data/ps5-fg/state", 0777);
    mkdir("/data/ps5-fg/games", 0777);
    proc_set_name(ANY_PROC_NAME);
    signal(SIGPIPE, SIG_IGN); /* the sender may go at any time */
    (void)rename(LOG_PATH, "/data/ps5-fg/logs/anyfg-prev.txt"); /* the run before this one, kept */
    const int fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (fd >= 0)
        close(fd);
#ifdef ANY_AUTO
    g_auto = 1;
#endif
    out("anyfg: frame generation for any game (LSFG)%s, firmware %#x\n", g_auto ? ", armed by the auto-launcher" : "",
        kernel_get_fw_version());
    {
        struct stat st;
        if (stat("/data/ps5-lsfg/Lossless.dll", &st) != 0) {
            out("WARNING: /data/ps5-lsfg/Lossless.dll is missing - LSFG needs your own copy there\n");
            if (g_auto)
                notify("Frame generation: /data/ps5-lsfg/Lossless.dll is missing.\nLSFG needs your own copy there.");
        }
    }
    list_games();
    for (int i = 0; i < g_ngames; i++) {
        struct any_game g;
        const char *why = load_game(g_titles[i], &g) == 0 ? check_game(&g) : "its file cannot be read";
        out("  learned: %s%s%s\n", g_titles[i], why ? " - cannot be used: " : "", why ? why : "");
    }
    char title[10] = {0};
    pid_t pid = 0;
    if (g_auto) {
        lock_write(ANY_ARMED_LOCK);
        out("waiting for a game launch (no time limit); a new game is learned while it runs, a learned one gets frame "
            "generation\n");
        quiet_stdio();
        /* a game already running when this was armed: its display is set up already - wait for the next launch */
        pid_t was = find_any(title);
        while (was > 0 && kill(was, 0) == 0)
            sleep_ms(500);
        while ((pid = find_any(title)) <= 0)
            sleep_ms(20);
    } else {
        if (!g_ngames) {
            out("no learned game: run ps5-fg-anylearn.elf in the game first (/data/ps5-fg/games/<TITLE>.txt), or use the "
                "auto-launcher (ps5-fg-anyauto.elf), which learns games by itself\n");
            return 1;
        }
        if (find_learned(title) > 0) {
            out("%s is running already: close it, send this again, then launch it (the hook must be in before the "
                "game registers its display)\n", title);
            return 1;
        }
        out("now launch the game (waiting up to 2 minutes)\n");
        for (int i = 0; i < 120000 / 20 && (pid = find_learned(title)) <= 0; i++)
            sleep_ms(20);
        if (pid <= 0) {
            out("no learned game was launched\n");
            return 1;
        }
    }
    /* a crash record, error, chain log or step marker of an earlier run must not be read as this run's */
    {
        static const char *const stale[] = {"ps5-lsfg-crash.txt", "ps5-lsfg-crash-raw.txt", "ps5-lsfg-err.txt",
                                            "ps5-chain.txt", "ps5-lsfg-step.txt", "ps5-hang.txt", "ps5-lsfg-run.txt"};
        for (size_t i = 0; i < sizeof(stale) / sizeof(stale[0]); i++) {
            char p[96];
            snprintf(p, sizeof(p), "/data/ps5-fg/logs/%s", stale[i]);
            (void)unlink(p);
        }
    }
    const int r = run_game(pid, title);
    if (g_auto) {
        wait_exit(pid); /* the auto-launcher arms again once the game has closed */
        (void)unlink(ANY_ARMED_LOCK);
    }
    return r;
}
