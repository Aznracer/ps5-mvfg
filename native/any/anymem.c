/* anymem.c - how a learned game takes its direct memory at start-up (any game, 2026-12-07).
 *
 * LSFG needs about 1 GiB of graphics memory; Tokyo Xtreme Racer left ~200 MiB. To know whether we can take ours
 * before the game takes everything, this logs the game's sceKernelAllocateDirectMemory /
 * sceKernelAllocateMainDirectMemory / sceKernelAvailableDirectMemorySize calls from its launch on: a logging
 * pass-through on each of their GOT slots (found by their resolved addresses once the game is linked). Nothing else is
 * changed; after WATCH_S the slots are put back.
 *
 * Use: close the game, send this, launch the game within 2 minutes, play into a race. Report: its output and
 * /data/ps5-fg/logs/anymem-<TITLE>.txt
 */
#include <dirent.h>
#include <errno.h>
#include <signal.h>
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

#include "memhook_shared.h"
#include "memhook_blob.h"

#define AUTHID_DEBUGGER UINT64_C(0x4800000000010003)
#define WATCH_S 180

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
    klog_printf("anymem: %s", line);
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
typedef struct app_info {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char title_id[10];
    char unknown2[0x3c];
} app_info_t;
int sceKernelGetAppInfo(pid_t pid, app_info_t *info);

static int rd(pid_t pid, uintptr_t addr, void *dst, size_t n) { return mdbg_copyout(pid, (intptr_t)addr, dst, n); }
static int wr(pid_t pid, uintptr_t addr, const void *src, size_t n) {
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
        if (!bad && rd(pid, addr, back, n) == 0 && memcmp(back, src, n) == 0)
            return 0;
    }
    return -1;
}
static int proc_stopped(pid_t pid) {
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
        for (int i = 0; i < 50 && proc_stopped(pid) != 1; i++)
            sleep_ms(2);
    const int r = wr(pid, at, &v, 8);
    if (stopped)
        for (int i = 0; i < 10; i++) {
            kill(pid, SIGCONT);
            sleep_ms(3);
            if (proc_stopped(pid) == 0)
                break;
        }
    return r;
}

/* the learned games and their places */
static char g_titles[32][10];
static int g_ng;
static unsigned long g_text_end, g_cave_zeros, g_data_end, g_data_zeros, g_reg2_got, g_image_end, g_allocmain_got, g_alloc_got;
static void list_games(void) {
    DIR *d = opendir("/data/ps5-fg/games");
    struct dirent *e;
    while (d && (e = readdir(d)) && g_ng < 32)
        if (strlen(e->d_name) == 13 && strcmp(e->d_name + 9, ".txt") == 0 && strncmp(e->d_name, "PPSA38500", 9)) {
            memcpy(g_titles[g_ng], e->d_name, 9);
            g_titles[g_ng++][9] = 0;
        }
    if (d)
        closedir(d);
}
static int load(const char *t) {
    char p[96], line[160], k[48];
    unsigned long v;
    snprintf(p, sizeof(p), "/data/ps5-fg/games/%s.txt", t);
    FILE *f = fopen(p, "r");
    if (!f)
        return -1;
    while (fgets(line, sizeof(line), f))
        if (line[0] != '#' && sscanf(line, "%47[^=]=%lx", k, &v) == 2) {
            if (!strcmp(k, "text_end")) g_text_end = v;
            if (!strcmp(k, "cave_zeros")) g_cave_zeros = v;
            if (!strcmp(k, "data_end")) g_data_end = v;
            if (!strcmp(k, "data_zeros")) g_data_zeros = v;
            if (!strcmp(k, "reg2_got")) g_reg2_got = v;
            if (!strcmp(k, "image_end")) g_image_end = v;
            if (!strcmp(k, "allocmain_got")) g_allocmain_got = v;
            if (!strcmp(k, "alloc_got")) g_alloc_got = v;
        }
    fclose(f);
    return 0;
}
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
        if (strstr(ki->ki_comm, "eboot") && sceKernelGetAppInfo(ki->ki_pid, &ai) == 0)
            for (int g = 0; g < g_ng && !found; g++)
                for (size_t o = 0; o + 9 <= sizeof(ai); o++)
                    if (!memcmp((const char *)&ai + o, g_titles[g], 9)) {
                        memcpy(title, g_titles[g], 10);
                        found = ki->ki_pid;
                        break;
                    }
        p += ki->ki_structsize;
    }
    free(buf);
    return found;
}
static uintptr_t sym(pid_t pid, const char *name) {
    static const char *const L[] = {"libkernel.sprx", "libkernel_sys.sprx", "libkernel_web.sprx"};
    for (int i = 0; i < 3; i++) {
        uint32_t h = 0;
        if (kernel_dynlib_handle(pid, L[i], &h) == 0) {
            const intptr_t a = kernel_dynlib_dlsym(pid, h, name);
            if (a)
                return (uintptr_t)a;
        }
    }
    return 0;
}
static uint8_t g_chunk[1 << 20];
static int find_slots(pid_t pid, uintptr_t lo, uintptr_t hi, uint64_t value, uintptr_t *slots, int max) {
    int n = 0;
    for (uintptr_t a = lo; a < hi && n < max; a += sizeof(g_chunk)) {
        const size_t len = hi - a < sizeof(g_chunk) ? hi - a : sizeof(g_chunk);
        if (rd(pid, a, g_chunk, len) != 0)
            continue;
        for (size_t o = 0; o + 8 <= len && n < max; o += 8)
            if (!memcmp(g_chunk + o, &value, 8))
                slots[n++] = a + o;
    }
    return n;
}

int main(void) {
    raise_rights();
    mkdir("/data/ps5-fg", 0777);
    mkdir("/data/ps5-fg/logs", 0777);
    out("anymem: the game's direct-memory calls from its launch on (read-only for the game: a logging pass-through)\n");
    list_games();
    if (!g_ng) {
        out("no learned game: run anyprobe in it first\n");
        return 1;
    }
    char title[10];
    if (find_learned(title) > 0) {
        out("%s is running: close it, send this again, then launch it\n", title);
        return 1;
    }
    out("now launch the game (waiting up to 2 minutes)\n");
    pid_t pid = 0;
    for (int i = 0; i < 6000 && (pid = find_learned(title)) <= 0; i++)
        sleep_ms(20);
    if (pid <= 0 || load(title) != 0) {
        out("no learned game was launched\n");
        return 1;
    }
    char lp[96];
    snprintf(lp, sizeof(lp), "/data/ps5-fg/logs/anymem-%s.txt", title);
    g_log = fopen(lp, "w");
    out("%s launched (pid %d): waiting for it to be linked\n", title, (int)pid);
    uintptr_t base = 0;
    /* the learned slot of the main allocator (else the registration's) as the sign the game is linked: polled
     * without a pause, so the hook is in before the game's first allocations */
    const unsigned long watch = g_allocmain_got ? g_allocmain_got : g_alloc_got ? g_alloc_got : g_reg2_got;
    for (long i = 0; i < 3000000; i++) {
        if (!base)
            base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, 0);
        uint64_t v = 0;
        if (base && rd(pid, base + watch, &v, 8) == 0 && v && !(v >= base && v < base + g_image_end))
            break;
        if (i > 2000000) {
            base = 0;
            break;
        }
    }
    if (!base) {
        out("the game was not linked in time\n");
        return 1;
    }
    const char *const names[3] = {"sceKernelAllocateDirectMemory", "sceKernelAllocateMainDirectMemory",
                                  "sceKernelAvailableDirectMemorySize"};
    /* the log right at the end of the game's zero tail (256-aligned: a small tail, Ghost of Yotei's 10.5 KiB, fits) */
    const uintptr_t data = base + ((g_data_end - sizeof(struct memhook_shared)) & ~0xfful);
    const uintptr_t cave = base + (((g_text_end - g_cave_zeros) + 0x40 + 0xfff) & ~0xffful);
    if (cave + 0x1000 > base + g_text_end || data < base + g_data_end - g_data_zeros + 0x40) {
        out("no room for the logging hooks in %s\n", title);
        return 1;
    }
    static struct memhook_shared sh;
    memset(&sh, 0, sizeof(sh));
    sh.magic = MEMHOOK_MAGIC;
    _Static_assert(sizeof(struct memhook_shared) <= 0x3000, "fits the data space");
    {
        static uint8_t z[sizeof(struct memhook_shared)];
        if (rd(pid, data, z, sizeof(z)) == 0)
            for (size_t i = 0; i < sizeof(z); i++)
                if (z[i]) {
                    out("our data space is not empty: nothing done\n");
                    return 1;
                }
    }
    /* write the struct in pieces (wr's 512-byte limit) */
    for (size_t o = 0; o < sizeof(sh); o += 512) {
        const size_t n = sizeof(sh) - o < 512 ? sizeof(sh) - o : 512;
        if (wr(pid, data + o, (const uint8_t *)&sh + o, n) != 0) {
            out("writing the log space failed\n");
            return 1;
        }
    }
    uintptr_t slot_at[12];
    uint64_t slot_orig[12];
    int nslots = 0;
    for (int kk = 0; kk < 3; kk++) {
        const int k = kk == 0 ? 1 : kk == 1 ? 0 : 2; /* the learned main allocator first: no scan before it */
        const uintptr_t a = sym(pid, names[k]);
        uintptr_t s[4];
        const unsigned long learned = k == 0 ? g_alloc_got : k == 1 ? g_allocmain_got : 0;
        uint64_t lv = 0;
        int n = 0;
        if (a && learned && rd(pid, base + learned, &lv, 8) == 0 && lv == a)
            s[n++] = base + learned;
        else if (a)
            n = find_slots(pid, base, base + g_image_end, a, s, 4);
        out("%s at %#lx: %d slot(s) in the game\n", names[k], (unsigned long)a, n);
        for (int j = 0; j < n && nslots < 12; j++) {
            uint8_t blob[512];
            memcpy(blob, memhook_blob, memhook_blob_len);
            const uint64_t pv[3] = {data, a, (uint64_t)k}, ph[3] = {MEMHOOK_DATA_PH, MEMHOOK_ORIG_PH, MEMHOOK_KIND_PH};
            for (unsigned i = 0; i + 8 <= memhook_blob_len; i++)
                for (int q = 0; q < 3; q++)
                    if (!memcmp(blob + i, &ph[q], 8))
                        memcpy(blob + i, &pv[q], 8);
            const uintptr_t at = cave + (uintptr_t)nslots * 0x140;
            if (wr(pid, at, blob, memhook_blob_len) != 0 || set_ptr(pid, s[j], at) != 0) {
                out("  hooking slot +%#lx failed\n", (unsigned long)(s[j] - base));
                continue;
            }
            slot_at[nslots] = s[j];
            slot_orig[nslots++] = a;
            out("  slot +%#lx hooked\n", (unsigned long)(s[j] - base));
        }
    }
    if (!nslots) {
        out("nothing hooked\n");
        return 1;
    }
    out("watching for %d s - play into a race now\n", WATCH_S);
    for (int t = 0; t < WATCH_S && proc_stopped(pid) >= 0; t++)
        sleep_ms(1000);
    for (int i = 0; i < nslots; i++)
        (void)set_ptr(pid, slot_at[i], slot_orig[i]);
    for (size_t o = 0; o < sizeof(sh); o += 512) {
        const size_t n = sizeof(sh) - o < 512 ? sizeof(sh) - o : 512;
        (void)rd(pid, data + o, (uint8_t *)&sh + o, n);
    }
    out("%lu call(s), %lu logged:\n", (unsigned long)sh.seq, (unsigned long)sh.n);
    uint64_t total = 0;
    for (uint64_t i = 0; i < sh.n && i < MEMHOOK_MAX; i++) {
        const struct memhook_ent *x = &sh.e[i];
        if (x->kind == 0) {
            out("  #%lu Allocate(start %#lx end %#lx len %#lx = %lu MiB align %#lx type %d) rc %#x phys %#lx\n",
                (unsigned long)i, (unsigned long)x->a, (unsigned long)x->b, (unsigned long)x->c,
                (unsigned long)(x->c >> 20), (unsigned long)x->d, (int)(int32_t)x->e, (unsigned)x->rc,
                (unsigned long)x->out1);
            if (!x->rc)
                total += x->c;
        } else if (x->kind == 1) {
            out("  #%lu AllocateMain(len %#lx = %lu MiB align %#lx type %d) rc %#x phys %#lx\n", (unsigned long)i,
                (unsigned long)x->a, (unsigned long)(x->a >> 20), (unsigned long)x->b, (int)(int32_t)x->c,
                (unsigned)x->rc, (unsigned long)x->out1);
            if (!x->rc)
                total += x->a;
        } else {
            out("  #%lu Available(start %#lx end %#lx align %#lx) rc %#x -> at %#lx, %lu MiB\n", (unsigned long)i,
                (unsigned long)x->a, (unsigned long)x->b, (unsigned long)x->c, (unsigned)x->rc,
                (unsigned long)x->out1, (unsigned long)(x->out2 >> 20));
        }
    }
    out("total allocated by these calls: %lu MiB\nanymem: done (the slots are put back)\n", (unsigned long)(total >> 20));
    if (g_log)
        fclose(g_log);
    return 0;
}
