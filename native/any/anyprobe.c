/* anyprobe.c - read-only survey of ANY running PS5 game, for a generic (LSFG, any game) frame generation (2026-12-07).
 *
 * ps5-mvfg hooks GTA VI at fixed addresses. A generic version has to find the same places in a game it has never seen:
 *   - the game's display path: which video-out / Agc imports it uses to register its display buffers and to flip
 *     (sceVideoOutRegisterBuffers2 + sceAgcDcbSetFlip like GTA VI, or sceVideoOutSubmitFlip, ...);
 *   - for each one, the GOT slot in the game's image that holds the resolved address and the PLT stub that jumps
 *     through it (the hook points);
 *   - free code space for a hook blob: the padding after the game's text, and libc's text tail.
 * This payload only READS the game's memory and writes a report. Nothing in the game is changed.
 *
 * Use: start the game, play until you are in the game world (not a menu), send this payload. It waits up to 10 minutes
 * for a game if none runs yet, then 20 s more so the game's imports are resolved. Report:
 * /data/ps5-fg/logs/anyprobe-<TITLE>.txt (and the payload's own output).
 */
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>

#include <ps5/kernel.h>
#include <ps5/klog.h>
#include <ps5/mdbg.h>

#define AUTHID_DEBUGGER UINT64_C(0x4800000000010003)
#define LOG_DIR "/data/ps5-fg/logs"

typedef struct app_info {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char title_id[10];
    char unknown2[0x3c];
} app_info_t;
int sceKernelGetAppInfo(pid_t pid, app_info_t *info);
int64_t sceKernelGetDirectMemorySize(void);

static FILE *g_log;
static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void out(const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    fputs(line, stdout);
    fflush(stdout);
    klog_printf("anyprobe: %s", line);
    if (g_log) {
        fputs(line, g_log);
        fflush(g_log);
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
static int rd(pid_t pid, uintptr_t addr, void *buf, size_t n) { return mdbg_copyout(pid, (intptr_t)addr, buf, n); }

/* the running game: a process named eboot* whose app info carries a title ID (PPSA..... or CUSA.....) */
static pid_t find_game(char title[10]) {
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
    for (uint8_t *p = buf; p + sizeof(int) <= buf + len;) {
        const struct kinfo_proc *ki = (const struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0)
            break;
        app_info_t ai;
        memset(&ai, 0, sizeof(ai));
        if (strstr(ki->ki_comm, "eboot") != NULL && sceKernelGetAppInfo(ki->ki_pid, &ai) == 0) {
            const char *a = (const char *)&ai;
            for (size_t o = 0; o + 9 <= sizeof(ai); o++)
                if ((memcmp(a + o, "PPSA", 4) == 0 || memcmp(a + o, "CUSA", 4) == 0) && a[o + 4] >= '0' &&
                    a[o + 4] <= '9') {
                    memcpy(title, a + o, 9);
                    title[9] = 0;
                    found = ki->ki_pid;
                    break;
                }
        }
        p += ki->ki_structsize;
    }
    free(buf);
    return found;
}

/* ---- the game's memory map ---- */
#define MAX_REG 4096
struct region {
    uintptr_t start, end;
    int prot; /* 1 r, 2 w, 4 x */
    char path[64];
};
static struct region g_reg[MAX_REG];
static int g_nreg;

static int read_vmmap(pid_t pid) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid};
    size_t len = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || len == 0) {
        out("vmmap: sysctl size failed (errno %d)\n", errno);
        return -1;
    }
    len = len * 4 / 3 + 4096;
    uint8_t *buf = malloc(len);
    if (!buf || sysctl(mib, 4, buf, &len, NULL, 0) != 0) {
        out("vmmap: sysctl failed (errno %d)\n", errno);
        free(buf);
        return -1;
    }
    g_nreg = 0;
    for (uint8_t *p = buf; p + 16 <= buf + len && g_nreg < MAX_REG;) {
        const struct kinfo_vmentry *e = (const struct kinfo_vmentry *)p;
        if (e->kve_structsize <= 0)
            break;
        struct region *r = &g_reg[g_nreg++];
        r->start = (uintptr_t)e->kve_start;
        r->end = (uintptr_t)e->kve_end;
        r->prot = ((e->kve_protection & KVME_PROT_READ) ? 1 : 0) | ((e->kve_protection & KVME_PROT_WRITE) ? 2 : 0) |
                  ((e->kve_protection & KVME_PROT_EXEC) ? 4 : 0);
        snprintf(r->path, sizeof(r->path), "%s", e->kve_path);
        p += e->kve_structsize;
    }
    free(buf);
    return g_nreg;
}

/* without the vm map: the readable 64 KiB blocks from `base` on (a gap of 64 MiB ends the image) */
static int scan_readable(pid_t pid, uintptr_t base) {
    g_nreg = 0;
    uint8_t b;
    uintptr_t a = base, run = 0;
    int in = 0;
    unsigned gap = 0;
    while (g_nreg < MAX_REG && gap < 1024) {
        const int ok = rd(pid, a, &b, 1) == 0;
        if (ok && !in) {
            run = a;
            in = 1;
        } else if (!ok && in) {
            g_reg[g_nreg].start = run;
            g_reg[g_nreg].end = a;
            g_reg[g_nreg].prot = 1;
            snprintf(g_reg[g_nreg].path, sizeof(g_reg[0].path), "(scan)");
            g_nreg++;
            in = 0;
        }
        gap = ok ? 0 : gap + 1;
        a += 0x10000;
    }
    if (in && g_nreg < MAX_REG) {
        g_reg[g_nreg].start = run;
        g_reg[g_nreg].end = a;
        g_reg[g_nreg].prot = 1;
        snprintf(g_reg[g_nreg].path, sizeof(g_reg[0].path), "(scan)");
        g_nreg++;
    }
    return g_nreg;
}

/* ---- the imports ---- */
static const char *const LIBS[] = {"libSceVideoOut.sprx", "libSceAgc.sprx", "libSceAgcDriver.sprx", "libScePad.sprx",
                                   "libSceGnmDriver.sprx", "libkernel.sprx", "libkernel_sys.sprx",
                                   "libSceSysmodule.sprx", "libc.sprx"};
#define NLIBS ((int)(sizeof(LIBS) / sizeof(LIBS[0])))
static const char *const SYMS[] = {
    /* registration and modes */
    "sceVideoOutOpen", "sceVideoOutClose", "sceVideoOutRegisterBuffers", "sceVideoOutRegisterBuffers2",
    "sceVideoOutUnregisterBuffers", "sceVideoOutSetBufferAttribute", "sceVideoOutSetBufferAttribute2",
    "sceVideoOutConfigureOutput", "sceVideoOutGetResolutionStatus", "sceVideoOutIsOutputSupported",
    /* flips */
    "sceVideoOutSubmitFlip", "sceVideoOutSubmitChangeBufferAttribute", "sceVideoOutSubmitChangeBufferAttribute2",
    "sceAgcDcbSetFlip", "sceGnmSubmitAndFlipCommandBuffers", "sceGnmSubmitAndFlipCommandBuffersForWorkload",
    "sceAgcDriverSubmitDcb", "sceAgcDriverSubmitMultiDcbs", "sceAgcDriverSubmitAndFlip",
    /* pacing */
    "sceVideoOutSetFlipRate", "sceVideoOutGetFlipStatus", "sceVideoOutWaitVblank", "sceVideoOutAddFlipEvent",
    "sceVideoOutAddVblankEvent", "sceVideoOutGetVblankStatus",
    /* memory */
    "sceKernelAllocateDirectMemory", "sceKernelAllocateMainDirectMemory", "sceKernelMapDirectMemory",
    "sceKernelMapNamedDirectMemory",
    /* the pad (the in-game menu's L1 + R1 + touchpad) */
    "scePadReadState", "scePadRead", "scePadReadExt", "scePadOpen"};
#define NSYMS ((int)(sizeof(SYMS) / sizeof(SYMS[0])))

static uintptr_t lib_sym(pid_t pid, const char *sym, const char **lib_out) {
    for (int i = 0; i < NLIBS; i++) {
        uint32_t h = 0;
        if (kernel_dynlib_handle(pid, LIBS[i], &h) == 0) {
            const intptr_t a = kernel_dynlib_dlsym(pid, h, sym);
            if (a) {
                *lib_out = LIBS[i];
                return (uintptr_t)a;
            }
        }
    }
    return 0;
}


#define CHUNK (1u << 20)
static uint8_t g_chunk[CHUNK + 16];

/* every 8-byte slot in [lo, hi) that holds `value` (the resolved GOT entries) */
static int find_slots(pid_t pid, uintptr_t lo, uintptr_t hi, uint64_t value, uintptr_t *slots, int max) {
    int n = 0;
    for (uintptr_t a = lo; a < hi && n < max; a += CHUNK) {
        const size_t len = (hi - a) < CHUNK ? (size_t)(hi - a) : CHUNK;
        if (rd(pid, a, g_chunk, len) != 0)
            continue;
        for (size_t o = 0; o + 8 <= len && n < max; o += 8) {
            uint64_t v;
            memcpy(&v, g_chunk + o, 8);
            if (v == value)
                slots[n++] = a + o;
        }
    }
    return n;
}
/* every `jmp qword [rip+disp]` (ff 25) in [lo, hi) that goes through `got` (the PLT stubs) */
static int find_stubs(pid_t pid, uintptr_t lo, uintptr_t hi, uintptr_t got, uintptr_t *stubs, int max) {
    int n = 0;
    for (uintptr_t a = lo; a < hi && n < max; a += CHUNK) {
        const size_t len = (hi - a) < CHUNK + 6 ? (size_t)(hi - a) : CHUNK + 6;
        if (rd(pid, a, g_chunk, len) != 0)
            continue;
        for (size_t o = 0; o + 6 <= len && o < CHUNK && n < max; o++)
            if (g_chunk[o] == 0xff && g_chunk[o + 1] == 0x25) {
                int32_t d;
                memcpy(&d, g_chunk + o + 2, 4);
                if (a + o + 6 + (intptr_t)d == got)
                    stubs[n++] = a + o;
            }
    }
    return n;
}
/* zero bytes at the end of [lo, hi) */
static size_t tail_zeros(pid_t pid, uintptr_t lo, uintptr_t hi) {
    size_t z = 0;
    uint8_t b[4096];
    for (uintptr_t a = hi; a > lo;) {
        const size_t len = (a - lo) < sizeof(b) ? (size_t)(a - lo) : sizeof(b);
        a -= len;
        if (rd(pid, a, b, len) != 0)
            return z;
        for (size_t i = len; i > 0; i--) {
            if (b[i - 1] != 0)
                return z;
            z++;
        }
    }
    return z;
}

/* what a generic loader needs, kept per game: /data/ps5-fg/games/<TITLE>.txt (key = offset from the image base) */
static FILE *g_learn;
static void learn(const char *key, uintptr_t off) {
    if (g_learn)
        fprintf(g_learn, "%s=%#lx\n", key, (unsigned long)off);
}
static const char *learn_key(const char *sym) {
    static const struct { const char *sym, *key; } K[] = {
        {"sceVideoOutRegisterBuffers2", "reg2"}, {"sceVideoOutRegisterBuffers", "reg1"},
        {"sceAgcDcbSetFlip", "dcbflip"}, {"sceVideoOutSubmitFlip", "submitflip"},
        {"sceAgcDriverSubmitDcb", "submitdcb"}, {"sceAgcDriverSubmitMultiDcbs", "submitmulti"},
        {"sceVideoOutSetFlipRate", "fliprate"}, {"sceVideoOutConfigureOutput", "configout"},
        {"sceKernelAllocateDirectMemory", "alloc"}, {"sceKernelAllocateMainDirectMemory", "allocmain"},
        {"scePadReadState", "padstate"}, {"scePadRead", "padread"}, {"scePadReadExt", "padext"}};
    for (unsigned i = 0; i < sizeof(K) / sizeof(K[0]); i++)
        if (strcmp(K[i].sym, sym) == 0)
            return K[i].key;
    return NULL;
}

int main(void) {
    raise_rights();
    mkdir("/data/ps5-fg", 0777);
    mkdir(LOG_DIR, 0777);
    out("anyprobe: read-only survey of the running game (firmware %#x, direct memory %lld MiB)\n",
        kernel_get_fw_version(), (long long)(sceKernelGetDirectMemorySize() >> 20));

    char title[10] = {0};
    pid_t pid = 0;
    for (int i = 0; i < 600 * 2 && (pid = find_game(title)) <= 0; i++) {
        if (i == 0)
            out("no game running yet: start one (waiting up to 10 minutes)\n");
        sleep_ms(500);
    }
    if (pid <= 0) {
        out("ABORT: no game found\n");
        return 1;
    }
    out("game %s, pid %d: waiting 20 s so its imports are resolved (be in the game world)\n", title, pid);
    sleep_ms(20000);

    char path[128];
    snprintf(path, sizeof(path), LOG_DIR "/anyprobe-%s.txt", title);
    g_log = fopen(path, "w");
    out("anyprobe report: %s, pid %d, firmware %#x\n", title, pid, kernel_get_fw_version());

    const uintptr_t base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, 0);
    out("image base %#lx\n", (unsigned long)base);
    if (!base) {
        out("ABORT: no image base\n");
        return 1;
    }

    /* the image's regions: the vm map's entries from the base on, up to the first library */
    uintptr_t img_lo = base, img_hi = base, text_hi = 0, text_lo = 0;
    if (read_vmmap(pid) > 0) {
        out("vm map: %d entries; the image's:\n", g_nreg);
        int shown = 0;
        for (int i = 0; i < g_nreg; i++) {
            const struct region *r = &g_reg[i];
            if (r->end <= base || r->start >= base + 0x40000000u)
                continue;
            if (shown++ < 48)
                out("  %#014lx-%#014lx %c%c%c %8lu KiB %s\n", (unsigned long)r->start, (unsigned long)r->end,
                    (r->prot & 1) ? 'r' : '-', (r->prot & 2) ? 'w' : '-', (r->prot & 4) ? 'x' : '-',
                    (unsigned long)((r->end - r->start) >> 10), r->path);
            if (r->start < base + 0x40000000u && r->end > img_hi && (r->start == img_hi || r->start - img_hi < 0x4000000u))
                img_hi = r->end;
            if ((r->prot & 4) && r->start >= base && (!text_lo || r->start == text_hi)) {
                if (!text_lo)
                    text_lo = r->start;
                text_hi = r->end;
            }
        }
    } else {
        out("vm map unavailable: scanning for readable memory from the base\n");
        scan_readable(pid, base);
        for (int i = 0; i < g_nreg; i++) {
            out("  readable %#lx-%#lx (%lu KiB)\n", (unsigned long)g_reg[i].start, (unsigned long)g_reg[i].end,
                (unsigned long)((g_reg[i].end - g_reg[i].start) >> 10));
            img_hi = g_reg[i].end;
        }
        text_lo = base;
        text_hi = g_nreg ? g_reg[0].end : base;
    }
    out("image %#lx-%#lx (%lu MiB), text %#lx-%#lx\n", (unsigned long)img_lo, (unsigned long)img_hi,
        (unsigned long)((img_hi - img_lo) >> 20), (unsigned long)text_lo, (unsigned long)text_hi);
    mkdir("/data/ps5-fg/games", 0777);
    {
        char lp[128];
        snprintf(lp, sizeof(lp), "/data/ps5-fg/games/%s.txt", title);
        g_learn = fopen(lp, "w");
        if (g_learn)
            fprintf(g_learn, "# learned by anyprobe on firmware %#x (offsets from the image base)\ntitle=%s\n",
                    kernel_get_fw_version(), title);
    }
    learn("image_end", img_hi - base);
    learn("text_end", text_hi - base);
    if (text_hi > text_lo) {
        const size_t z = tail_zeros(pid, text_lo, text_hi);
        out("code space: %lu zero bytes at the end of the game's text (padding a hook blob can use)\n", (unsigned long)z);
        learn("cave_zeros", z);
    }
    /* data space: zero bytes at the end of the image's last writable region (the .bss tail) */
    {
        uintptr_t wlo = 0, whi = 0;
        for (int i = 0; i < g_nreg; i++)
            if ((g_reg[i].prot & 2) && g_reg[i].start >= base && g_reg[i].end <= img_hi && g_reg[i].end > whi) {
                wlo = g_reg[i].start;
                whi = g_reg[i].end;
            }
        if (whi) {
            const size_t z = tail_zeros(pid, wlo, whi);
            out("data space: %lu zero bytes at the end of the last writable region %#lx-%#lx\n", (unsigned long)z,
                (unsigned long)wlo, (unsigned long)whi);
            learn("data_end", whi - base);
            learn("data_zeros", z);
        }
    }

    /* libc's text tail (frame generation's code place in hadobedo's #148) */
    {
        uint32_t h = 0;
        if (kernel_dynlib_handle(pid, "libc.sprx", &h) == 0) {
            const uintptr_t lb = (uintptr_t)kernel_dynlib_mapbase_addr(pid, h);
            uintptr_t lte = 0;
            for (int i = 0; i < g_nreg; i++)
                if ((g_reg[i].prot & 4) && g_reg[i].start == lb)
                    lte = g_reg[i].end;
            out("libc.sprx base %#lx, text end %#lx, %lu zero bytes at its text's end\n", (unsigned long)lb,
                (unsigned long)lte, lte ? (unsigned long)tail_zeros(pid, lb, lte) : 0ul);
        }
    }

    /* the imports: resolved address, the image's GOT slots holding it, the PLT stubs through them */
    out("imports (library address -> GOT slots in the image -> PLT stubs), offsets from the image base:\n");
    int used_flip = 0, used_reg = 0;
    for (int s = 0; s < NSYMS; s++) {
        const char *lib = "";
        const uintptr_t a = lib_sym(pid, SYMS[s], &lib);
        if (!a) {
            out("  %-42s not exported here\n", SYMS[s]);
            continue;
        }
        uintptr_t slots[8];
        const int ns = find_slots(pid, img_lo, img_hi, a, slots, 8);
        char line[512];
        int k = snprintf(line, sizeof(line), "  %-42s %s %#lx: ", SYMS[s], lib, (unsigned long)a);
        if (ns == 0)
            k += snprintf(line + k, sizeof(line) - (size_t)k, "no resolved slot (unused, or not called yet)");
        for (int i = 0; i < ns && k < (int)sizeof(line) - 64; i++) {
            uintptr_t st[4];
            const int nst = find_stubs(pid, text_lo, text_hi, slots[i], st, 4);
            k += snprintf(line + k, sizeof(line) - (size_t)k, "GOT +%#lx", (unsigned long)(slots[i] - base));
            for (int j = 0; j < nst; j++)
                k += snprintf(line + k, sizeof(line) - (size_t)k, " <- PLT +%#lx", (unsigned long)(st[j] - base));
            k += snprintf(line + k, sizeof(line) - (size_t)k, "%s", i + 1 < ns ? "; " : "");
        }
        out("%s\n", line);
        if (ns == 1 && learn_key(SYMS[s])) {
            char kk[64];
            uintptr_t st[2];
            snprintf(kk, sizeof(kk), "%s_got", learn_key(SYMS[s]));
            learn(kk, slots[0] - base);
            if (find_stubs(pid, text_lo, text_hi, slots[0], st, 2) == 1) {
                snprintf(kk, sizeof(kk), "%s_plt", learn_key(SYMS[s]));
                learn(kk, st[0] - base);
            }
        }
        if (ns && (strstr(SYMS[s], "Flip") && !strstr(SYMS[s], "Rate") && !strstr(SYMS[s], "Status") &&
                   !strstr(SYMS[s], "Event")))
            used_flip = 1;
        if (ns && strstr(SYMS[s], "RegisterBuffers"))
            used_reg = 1;
    }
    out("summary: %s; flip path %s; display registration %s\n", title, used_flip ? "found" : "NOT found",
        used_reg ? "found" : "NOT found (called once at start: its slot may still be lazy - see the list)");
    out("anyprobe: done. Report: %s\n", path);
    if (g_learn) {
        fclose(g_learn);
        out("learned: /data/ps5-fg/games/%s.txt\n", title);
    }
    if (g_log)
        fclose(g_log);
    return 0;
}
