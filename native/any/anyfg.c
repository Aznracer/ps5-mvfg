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

struct any_game g_any;
int m2inj_main(void);
extern int m2inj_wait_launch_s;
int m3b3c_main(void);
#ifndef ANY_WAIT_S
#define ANY_WAIT_S 25 /* after the registration: the game past its start-up, drawing */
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
    g->data_reg = (g->data_end - 0x3000) & ~(uintptr_t)0xfff; /* reg_shared: 2 pages, alloc_shared: 1 */
    g->data_alloc = g->data_reg + 0x2000;
    return 0;
}
static const char *check_game(const struct any_game *g) {
    if (!g->reg2_plt || !g->reg2_got)
        return "its display registration (sceVideoOutRegisterBuffers2) was not learned";
    if (!g->text_end || !g->image_end)
        return "its memory layout was not learned";
    if (g->cave_thread + 0x1000 > g->text_end)
        return "not enough free code space at the end of its code (8 KiB needed)";
    if (g->data_reg < g->data_end - g->data_zeros + 0x100)
        return "not enough free data space at the end of its memory (12 KiB needed)";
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

int main(void) {
    raise_rights();
    mkdir("/data/ps5-fg", 0777);
    mkdir("/data/ps5-fg/logs", 0777);
    const int fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (fd >= 0)
        close(fd);
    out("anyfg: frame generation for any learned game (LSFG), firmware %#x\n", kernel_get_fw_version());
    {
        struct stat st;
        if (stat("/data/ps5-lsfg/Lossless.dll", &st) != 0)
            out("WARNING: /data/ps5-lsfg/Lossless.dll is missing - LSFG needs your own copy there\n");
    }
    list_games();
    if (!g_ngames) {
        out("no learned game: run anyprobe in the game first (/data/ps5-fg/games/<TITLE>.txt)\n");
        return 1;
    }
    for (int i = 0; i < g_ngames; i++) {
        struct any_game g;
        const char *why = load_game(g_titles[i], &g) == 0 ? check_game(&g) : "its file cannot be read";
        out("  learned: %s%s%s\n", g_titles[i], why ? " - cannot be used: " : "", why ? why : "");
    }
    char title[10];
    if (find_learned(title) > 0) {
        out("%s is running already: close it, send this again, then launch it (the hook must be in before the game "
            "registers its display)\n",
            title);
        return 1;
    }
    out("now launch the game (waiting up to 2 minutes)\n");
    pid_t pid = 0;
    for (int i = 0; i < 120000 / 20 && (pid = find_learned(title)) <= 0; i++)
        sleep_ms(20);
    if (pid <= 0) {
        out("no learned game was launched\n");
        return 1;
    }
    if (load_game(title, &g_any) != 0 || check_game(&g_any)) {
        out("%s cannot be used: %s\n", title, check_game(&g_any) ? check_game(&g_any) : "its file cannot be read");
        return 1;
    }
    out("%s launched (pid %d): registration PLT +%#lx GOT +%#lx; our code at +%#lx, data at +%#lx\n", title, (int)pid,
        (unsigned long)g_any.reg2_plt, (unsigned long)g_any.reg2_got, (unsigned long)g_any.cave_reg,
        (unsigned long)g_any.data_reg);
    /* the code and data space must still be zero (nothing else of anyone's there) */
    {
        const uintptr_t base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, 0);
        static uint8_t b[0x1000];
        int busy = 0;
        for (int tries = 0; tries < 200 && !base; tries++)
            sleep_ms(5);
        if (base) {
            if (mdbg_copyout(pid, (intptr_t)(base + g_any.cave_reg), b, 0x1000) == 0)
                for (int k = 0; k < 0x1000; k++)
                    busy |= b[k];
            for (int pg = 0; pg < 3; pg++)
                if (mdbg_copyout(pid, (intptr_t)(base + g_any.data_reg + pg * 0x1000), b, 0x1000) == 0)
                    for (int k = 0; k < 0x1000; k++)
                        busy |= b[k];
        }
        if (busy) {
            out("our code or data space in %s is not empty (another mod?): nothing done\n", title);
            return 1;
        }
    }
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
        if (!base || mdbg_copyout(pid, (intptr_t)(base + g_any.data_reg), &rs, sizeof(rs)) != 0 || !rs.expanded) {
            out("anyfg: the game did not take our display buffers: no frame generation. Report: %s\n", LOG_PATH);
            return 1;
        }
    }
    out("waiting %d s, then loading frame generation into %s\n", ANY_WAIT_S, title);
    sleep_ms(ANY_WAIT_S * 1000L);
    const int m = m3b3c_main();
    out("anyfg: done (module %d: %s). Report: %s; the module's own logs: /data/ps5-fg/logs/ps5-worker.txt\n", m,
        m == 0 ? "loaded" : "NOT loaded", LOG_PATH);
    return m;
}
