/* anyauto.c - the any-game auto-launcher (2026-12-08, AI-assisted; the loop's shape from native/auto/ps5fg_auto.c).
 * Send it once (or put it in the payload manager's autoload): it stays running and arms frame generation for every
 * game launch but GTA VI's (which has its own auto-launcher, native/auto). Each cycle, with no game running, it sends
 * the embedded loader (anyfg.c built with ANY_AUTO) to the local ELF loader on 127.0.0.1:9021. The loader waits for
 * the next launch and then:
 *   - a game it has not seen: learns it while it runs (read-only) and says so - frame generation from its next start;
 *   - a learned game: hooks it and loads frame generation, its game profile and crash recovery applied;
 *   - a game known not to work: says why and leaves it alone.
 * When the game closes the loader exits, and this arms the next one. One launcher at a time (ANYAUTO_LOCK); one armed
 * loader at a time (its own lock, ANY_ARMED_LOCK). */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <time.h>
#include <unistd.h>

#include <ps5/kernel.h>

#ifndef PAYLOAD_ELF
#error "build with -DPAYLOAD_ELF=\"<path to the ANY_AUTO loader>\" (native/any/build_anyauto.sh)"
#endif
__asm__(".section .rodata\n.balign 16\n.global g_payload\ng_payload:\n.incbin \"" PAYLOAD_ELF "\"\n"
        ".global g_payload_end\ng_payload_end:\n.previous\n");
extern const unsigned char g_payload[], g_payload_end[];

#define AUTHID_DEBUGGER UINT64_C(0x4800000000010003)
#define LOG_PATH "/data/ps5-fg/logs/ps5-fg-anyauto.txt"
#define ANYAUTO_LOCK "/data/ps5-fg/state/anyauto.pid"
#define ANYAUTO_STOP "/data/ps5-fg/switches/anyauto-stop" /* a newer launcher asks this one to exit */
#define ANY_ARMED_LOCK "/data/ps5-fg/state/any-armed.pid"  /* the armed loader (anyfg.c, ANY_AUTO) */
#define ANYAUTO_PROC_NAME "anyauto-mvfg.elf"
#define ANY_PROC_NAME "any-ps5-mvfg.elf" /* the loader (anyfg.c) */
#define GTA_TITLE "PPSA38500"

#include "../one/locks.inc"

typedef struct {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char title_id[10];
    char unknown2[0x3c];
} app_info_t;
int sceKernelGetAppInfo(pid_t pid, app_info_t *info);

typedef struct notify_request {
    char useless1[45];
    char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);
static void notify(const char *msg) {
    notify_request_t req;
    memset(&req, 0, sizeof(req));
    snprintf(req.message, sizeof(req.message), "%s", msg);
    (void)sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...) {
    char line[512];
    const time_t t = time(NULL);
    const struct tm *tm = localtime(&t);
    int n = tm ? (int)strftime(line, sizeof(line), "%H:%M:%S ", tm) : 0;
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof(line) - (size_t)n, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(line) - 1)
        n = (int)sizeof(line) - 1;
    const int fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0777);
    if (fd >= 0) {
        (void)!write(fd, line, (size_t)n);
        close(fd);
    }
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

/* a game running (an eboot with a PPSA / CUSA title ID) but GTA VI, or 0 */
static char g_title[10];
static pid_t find_any(void) {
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
                    if (memcmp(a + o, GTA_TITLE, 9) != 0)
                        found = ki->ki_pid, memcpy(g_title, a + o, 9), g_title[9] = 0;
                    break;
                }
        }
        p += ki->ki_structsize;
    }
    free(buf);
    return found;
}

static int exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}
static void touch(const char *path) {
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (fd >= 0)
        close(fd);
}
static int alive(pid_t p) {
    return p > 0 && p != getpid() && (kill(p, 0) == 0 || errno == EPERM);
}

/* the embedded loader to the local ELF loader */
static int send_payload(void) {
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
        return -errno;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(9021);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        const int e = errno;
        close(s);
        return -e;
    }
    int rc = 0;
    for (const unsigned char *p = g_payload; p < g_payload_end;) {
        const size_t n = (size_t)(g_payload_end - p) > 65536 ? 65536 : (size_t)(g_payload_end - p);
        const ssize_t w = write(s, p, n);
        if (w <= 0) {
            rc = -EIO;
            break;
        }
        p += w;
    }
    close(s);
    return rc;
}

/* one launcher at a time: a newer one replaces the running one (and the loader it armed, with no game running) */
static void take_lock(void) {
    int verified = 0;
    pid_t p = lock_owner(ANYAUTO_LOCK, &verified);
    if (p == getpid())
        p = 0;
    lock_write(ANYAUTO_LOCK);
    if (p > 0) {
        touch(ANYAUTO_STOP);
        for (int i = 0; i < 12 && alive(p); i++)
            usleep(500000);
        if (alive(p) && verified) {
            (void)kill(p, SIGKILL);
            usleep(300000);
        }
        logf_("replaced the running launcher (pid %d)\n", (int)p);
    }
    if (kill_named(ANYAUTO_PROC_NAME) > 0)
        usleep(300000);
    if (find_any() <= 0) {
        /* a loader armed by an older launcher carries the old build: with no game running it is only waiting */
        int av = 0;
        const pid_t armed = lock_owner(ANY_ARMED_LOCK, &av);
        if (armed > 0 && av)
            (void)kill(armed, SIGKILL);
        if (kill_named(ANY_PROC_NAME) > 0 || armed > 0) {
            usleep(300000);
            logf_("stopped a loader an older launcher had armed\n");
        }
        (void)unlink(ANY_ARMED_LOCK);
    }
    (void)unlink(ANYAUTO_STOP);
}
static void check_stop(void) {
    char b[16] = {0};
    const int fd = open(ANYAUTO_LOCK, O_RDONLY);
    if (fd >= 0) {
        (void)!read(fd, b, sizeof(b) - 1);
        close(fd);
    }
    if (exists(ANYAUTO_STOP) && atoi(b) != getpid()) {
        logf_("a newer launcher took over - exiting\n");
        exit(0);
    }
}
static void nap(unsigned s) {
    sleep(s);
    check_stop();
}

int main(void) {
    (void)mkdir("/data/ps5-fg", 0777);
    (void)mkdir("/data/ps5-fg/logs", 0777);
    (void)mkdir("/data/ps5-fg/state", 0777);
    (void)mkdir("/data/ps5-fg/switches", 0777);
    (void)mkdir("/data/ps5-fg/games", 0777);
    proc_set_name(ANYAUTO_PROC_NAME);
    signal(SIGPIPE, SIG_IGN);
    raise_rights();
    (void)unlink(LOG_PATH);
    take_lock();
    logf_("resident (built " __DATE__ " " __TIME__ ", loader %zu bytes embedded)\n", (size_t)(g_payload_end - g_payload));
    printf("ps5-fg-anyauto: resident. Start any game (GTA VI has its own launcher): a new one is learned while you play,\n"
           "a learned one gets frame generation. Log: %s\n", LOG_PATH);
    fflush(stdout);
    {
        /* let go of the sender's connection: nc returns, and the commands after it in the same paste run (2026-12-08:
         * nc stayed open, the user pressed ^C, and the switch commands pasted after it were never run) */
        const int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, 0), dup2(dn, 1), dup2(dn, 2);
            if (dn > 2)
                close(dn);
        }
    }
    fflush(stdout);
    notify("Frame generation for any game: on.\nA new game is learned the first time you play it,\nthen frame generation "
           "comes on from its next start.");
    unsigned quick = 0; /* loaders in a row that stopped with no game: something is wrong, slow down */
    for (unsigned cycle = 1;; cycle++) {
        if (find_any() > 0) {
            logf_("cycle %u: %s is running - waiting for it to close (frame generation arms with no game running)\n",
                  cycle, g_title);
            while (find_any() > 0)
                nap(2);
            nap(2);
        }
        pid_t armed = lock_owner(ANY_ARMED_LOCK, NULL);
        if (armed <= 0 || armed == getpid()) {
            const int rc = send_payload();
            if (rc != 0) {
                logf_("cycle %u: could not reach the ELF loader on 127.0.0.1:9021 (%d) - retrying in 10 s\n", cycle, rc);
                nap(10);
                continue;
            }
            /* the loader takes its lock once it has started */
            for (int i = 0; i < 30 && (armed = lock_owner(ANY_ARMED_LOCK, NULL)) <= 0; i++)
                nap(1);
            if (armed <= 0) {
                logf_("cycle %u: the loader did not start (see /data/ps5-fg/logs/anyfg.txt)\n", cycle);
                if (++quick == 3)
                    notify("Frame generation for any game: the loader does not start.\nSee /data/ps5-fg/logs/anyfg.txt");
                nap(quick >= 3 ? 60 : 10);
                continue;
            }
            logf_("cycle %u: armed (loader pid %d) - waiting for a game launch\n", cycle, (int)armed);
        } else
            logf_("cycle %u: a loader is armed already (pid %d) - waiting for a game launch\n", cycle, (int)armed);
        pid_t game = 0;
        while ((game = find_any()) <= 0) {
            if (!alive(armed)) /* stopped by itself with no game (it writes why in its log) */
                break;
            nap(1);
        }
        if (game <= 0) {
            check_stop(); /* a newer launcher stopped it: this one exits without counting it */
            logf_("cycle %u: the loader stopped before a game started (see /data/ps5-fg/logs/anyfg.txt)\n", cycle);
            if (++quick == 3)
                notify("Frame generation for any game: the loader keeps stopping.\nSee /data/ps5-fg/logs/anyfg.txt");
            nap(quick >= 3 ? 60 : 5);
            continue;
        }
        quick = 0;
        logf_("cycle %u: %s started (pid %d)\n", cycle, g_title, (int)game);
        while (find_any() == game)
            nap(2);
        logf_("cycle %u: %s closed\n", cycle, g_title);
        for (int i = 0; i < 15 && alive(armed); i++) /* the loader exits after the game */
            nap(1);
    }
    return 0;
}
