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
#include <stddef.h>
#include "reg_shared.h"
#include "alloc_shared.h"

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


static uintptr_t vo_sym(pid_t pid, const char *sym) {
    uint32_t h = 0;
    return kernel_dynlib_handle(pid, "libSceVideoOut.sprx", &h) == 0 ? (uintptr_t)kernel_dynlib_dlsym(pid, h, sym) : 0;
}
#define CHUNK (1u << 20)
static uint8_t g_chunk[CHUNK];

int main(void) {
    raise_rights();
    printf("anygot: where the running game's display registration goes (read-only)\n");
    char title[10] = {0};
    const pid_t pid = find_game(title);
    if (pid <= 0) {
        printf("no game running\n");
        return 1;
    }
    const uintptr_t base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, 0);
    char path[96], line[160], k[64];
    unsigned long v, reg2_got = 0, reg2_plt = 0, text_end = 0, cave_zeros = 0, data_end = 0, data_zeros = 0, image_end = 0;
    snprintf(path, sizeof(path), "/data/ps5-fg/games/%s.txt", title);
    FILE *f = fopen(path, "r");
    while (f && fgets(line, sizeof(line), f))
        if (sscanf(line, "%63[^=]=%lx", k, &v) == 2) {
            if (!strcmp(k, "reg2_got")) reg2_got = v;
            if (!strcmp(k, "reg2_plt")) reg2_plt = v;
            if (!strcmp(k, "text_end")) text_end = v;
            if (!strcmp(k, "cave_zeros")) cave_zeros = v;
            if (!strcmp(k, "data_end")) data_end = v;
            if (!strcmp(k, "data_zeros")) data_zeros = v;
            if (!strcmp(k, "image_end")) image_end = v;
        }
    if (f)
        fclose(f);
    const uintptr_t lib = vo_sym(pid, "sceVideoOutRegisterBuffers2");
    uintptr_t cave = ((text_end - cave_zeros) + 0x40 + 0xfff) & ~0xffful;
    if (cave + 0x1000 > text_end)
        cave = ((text_end - cave_zeros) + 0x40 + 0xf) & ~0xful;
    uint64_t slot = 0;
    (void)rd(pid, base + reg2_got, &slot, 8);
    printf("%s pid %d base %#lx: RegisterBuffers2 in the library %#lx; the learned slot +%#lx holds %#lx = %s\n", title,
           (int)pid, (unsigned long)base, (unsigned long)lib, reg2_got, (unsigned long)slot,
           slot == lib ? "the library (our hook is NOT in it)"
           : slot == base + cave ? "OUR HOOK (the game has not called through it)"
           : slot >= base && slot < base + image_end ? "inside the game (not linked yet)" : "something else");
    /* our reg_shared, in whichever layout the loader used */
    uintptr_t dr = (data_end - 0x3000) & ~0xffful;
    if (dr < data_end - data_zeros + 0x100)
        dr = (data_end - ((0x2000 + sizeof(struct alloc_shared) + 0xff) & ~(size_t)0xff)) & ~0xfful;
    if (dr < data_end - data_zeros + 0x100) {
        const uintptr_t core = (offsetof(struct reg_shared, h2) + 0x7f) & ~(uintptr_t)0x7f;
        dr = (data_end - ((core + 0x100 + sizeof(struct alloc_shared) + 0xff) & ~(uintptr_t)0xff)) & ~(uintptr_t)0xff;
    }
    uint64_t magic = 0, seen = 0;
    (void)rd(pid, base + dr + offsetof(struct reg_shared, magic), &magic, 8);
    (void)rd(pid, base + dr + offsetof(struct reg_shared, seen_calls), &seen, 8);
    printf("our hook's record at +%#lx: magic %#lx, calls seen %lu\n", (unsigned long)dr, (unsigned long)magic,
           (unsigned long)seen);
    /* the PLT stub: jmp [rip + d] - which slot does it really read? */
    uint8_t st[16] = {0};
    if (rd(pid, base + reg2_plt, st, sizeof(st)) == 0) {
        int32_t d;
        memcpy(&d, st + 2, 4);
        printf("PLT +%#lx: %02x %02x %02x %02x %02x %02x -> slot +%#lx\n", reg2_plt, st[0], st[1], st[2], st[3], st[4],
               st[5], (unsigned long)(reg2_plt + 6 + (int64_t)d));
    }
    /* every other place in the process holding the library address: another module's import of it */
    if (read_vmmap(pid) <= 0)
        return 0;
    int found = 0;
    for (int r = 0; r < g_nreg && found < 16; r++) {
        if (!(g_reg[r].prot & 1) || (g_reg[r].prot & 4) || g_reg[r].end - g_reg[r].start > (256u << 20))
            continue;
        for (uintptr_t a = g_reg[r].start; a < g_reg[r].end && found < 16; a += CHUNK) {
            const size_t len = g_reg[r].end - a < CHUNK ? g_reg[r].end - a : CHUNK;
            if (rd(pid, a, g_chunk, len) != 0)
                continue;
            for (size_t o = 0; o + 8 <= len; o += 8) {
                uint64_t x;
                memcpy(&x, g_chunk + o, 8);
                if (x == lib && found < 16) {
                    printf("  the library address at %#lx (%s, region %#lx-%#lx%s)\n", (unsigned long)(a + o),
                           g_reg[r].path[0] ? g_reg[r].path : "-", (unsigned long)g_reg[r].start,
                           (unsigned long)g_reg[r].end, a + o >= base && a + o < base + image_end ? ", the game image" : "");
                    found++;
                }
            }
        }
    }
    printf("%d place(s) hold it\nanygot: done\n", found);
    return 0;
}
