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


/* ---- anyscan: where the game's memory-block sizes are written in its code ---- */
struct pat {
    const char *what;
    uint64_t v;
    int len; /* bytes compared (little endian) */
};
static const struct pat PATS[] = {
    {"4696 MiB block (imm64)", UINT64_C(0x125800000), 8},
    {"4696 MiB block (low 5 bytes)", UINT64_C(0x125800000), 5},
    {"direct memory size (imm64)", UINT64_C(0x35e200000), 8},
    {"direct memory size (low 5 bytes)", UINT64_C(0x35e200000), 5},
    {"3940 MiB block", UINT64_C(0xf6400000), 4},
    {"3328 MiB block", UINT64_C(0xd0000000), 4},
    {"646 MiB block", UINT64_C(0x28600000), 4},
    {"620 MiB block", UINT64_C(0x26c00000), 4},
    {"340 MiB block", UINT64_C(0x15400000), 4},
    {"78 MiB block", UINT64_C(0x4e00000), 4},
    {"4696 in MiB", UINT64_C(0x1258), 4},
};
#define NPATS ((int)(sizeof(PATS) / sizeof(PATS[0])))
#define SCAN_CHUNK (1u << 20)
static uint8_t g_buf[SCAN_CHUNK + 64];

int main(void) {
    raise_rights();
    char title[10] = {0};
    const pid_t pid = find_game(title);
    printf("anyscan: the game's code searched for its memory-block sizes (read-only)\n");
    if (pid <= 0) {
        printf("no game running: launch it first\n");
        return 1;
    }
    const uintptr_t base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, 0);
    char path[96];
    snprintf(path, sizeof(path), "/data/ps5-fg/games/%s.txt", title);
    unsigned long text_end = 0;
    FILE *f = fopen(path, "r");
    if (f) {
        char line[160], k[64];
        unsigned long v;
        while (fgets(line, sizeof(line), f))
            if (sscanf(line, "%63[^=]=%lx", k, &v) == 2 && !strcmp(k, "text_end"))
                text_end = v;
        fclose(f);
    }
    if (!base || !text_end) {
        printf("%s: no base (%#lx) or not learned (text_end %#lx)\n", title, (unsigned long)base, text_end);
        return 1;
    }
    printf("%s pid %d, code +0..%#lx\n", title, (int)pid, text_end);
    int hits[NPATS] = {0};
    for (uintptr_t off = 0; off < text_end; off += SCAN_CHUNK) {
        const size_t n = text_end - off < SCAN_CHUNK + 64 ? text_end - off : SCAN_CHUNK + 64;
        if (rd(pid, base + off, g_buf, n) != 0) {
            printf("  read failed at +%#lx\n", (unsigned long)off);
            continue;
        }
        const size_t lim = n > SCAN_CHUNK ? SCAN_CHUNK : n;
        for (size_t i = 0; i < lim; i++)
            for (int p = 0; p < NPATS; p++) {
                if (i + (size_t)PATS[p].len > n || memcmp(g_buf + i, &PATS[p].v, (size_t)PATS[p].len) != 0)
                    continue;
                if (PATS[p].len == 5 && i + 8 <= n && memcmp(g_buf + i, &PATS[p].v, 8) == 0)
                    continue; /* the imm64 line has it */
                if (hits[p]++ >= 6)
                    continue;
                const size_t from = i >= 40 ? i - 40 : 0, to = i + 40 < n ? i + 40 : n;
                printf("  %s at +%#lx:", PATS[p].what, (unsigned long)(off + i));
                for (size_t j = from; j < to; j++)
                    printf("%s%02x", j == i ? " [" : " ", g_buf[j]);
                printf("\n");
            }
    }
    for (int p = 0; p < NPATS; p++)
        printf("%-34s %d hit(s)\n", PATS[p].what, hits[p]);
    printf("anyscan: done\n");
    return 0;
}
