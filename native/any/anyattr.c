/* anyattr.c - read-only: where a running game's param.json attributes sit in its kernel app info (2026-12-07, AI-assisted).
 *
 * sceVideoOutConfigureOutput(15) answers 0x80290016 for a title that does not declare high frame rates (param.json
 * attribute3 0x80040). This survey prints the game's param.json attributes, the app info the kernel hands out
 * (sysctl kern.proc.35) and where those values sit in its struct proc, so a later build can set the bits for the game.
 * Nothing is written. Run it with the game running. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>

#include <ps5/kernel.h>

typedef struct app_info {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char title_id[10];
    char unknown2[0x3c];
} app_info_t;
int sceKernelGetAppInfo(pid_t pid, app_info_t *info);

static void hexdump(const uint8_t *p, size_t n, size_t base) {
    for (size_t i = 0; i < n; i += 16) {
        printf("  %04zx:", base + i);
        for (size_t j = 0; j < 16 && i + j < n; j += 4) {
            uint32_t v;
            memcpy(&v, p + i + j, 4);
            printf(" %08x", v);
        }
        printf("\n");
    }
}

/* "attribute3": 12345 in param.json; -1 when absent */
static long long json_num(const char *js, const char *key) {
    char k[48];
    snprintf(k, sizeof(k), "\"%s\"", key);
    const char *p = strstr(js, k);
    if (!p)
        return -1;
    p += strlen(k);
    while (*p == ' ' || *p == ':' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    return strtoll(p, NULL, 0);
}

static void find_u32(const char *what, const uint8_t *p, size_t n, uint32_t v) {
    if (!v)
        return;
    int hits = 0;
    for (size_t i = 0; i + 4 <= n; i += 4) {
        uint32_t x;
        memcpy(&x, p + i, 4);
        if (x == v) {
            printf("    %s %#x at +%#zx\n", what, v, i);
            hits++;
        }
    }
    if (!hits)
        printf("    %s %#x: not found\n", what, v);
}

static void survey(pid_t pid, const char *title) {
    printf("\n== %s (pid %d)\n", title, (int)pid);
    static const char *const fmt[] = {"/system_ex/app/%s/sce_sys/param.json", "/user/app/%s/sce_sys/param.json",
                                      "/mnt/sandbox/pfsmnt/%s-app0/sce_sys/param.json"};
    static char js[65536];
    long long a1 = -1, a2 = -1, a3 = -1;
    for (unsigned i = 0; i < sizeof(fmt) / sizeof(fmt[0]); i++) {
        char path[128];
        snprintf(path, sizeof(path), fmt[i], title);
        FILE *f = fopen(path, "rb");
        if (!f)
            continue;
        const size_t n = fread(js, 1, sizeof(js) - 1, f);
        fclose(f);
        js[n] = 0;
        a1 = json_num(js, "attribute");
        a2 = json_num(js, "attribute2");
        a3 = json_num(js, "attribute3");
        printf("param.json %s: attribute %#llx attribute2 %#llx attribute3 %#llx\n", path, a1, a2, a3);
        break;
    }
    if (a1 < 0 && a2 < 0 && a3 < 0)
        printf("param.json: not found\n");

    uint8_t ai[512];
    size_t len = sizeof(ai);
    int mib[4] = {CTL_KERN, KERN_PROC, 35, pid};
    memset(ai, 0, sizeof(ai));
    const int rc = sysctl(mib, 4, ai, &len, NULL, 0);
    printf("app info (sysctl kern.proc.35): rc %d, %zu bytes\n", rc, len);
    if (rc == 0) {
        hexdump(ai, len, 0);
        find_u32("attribute", ai, len, (uint32_t)a1);
        find_u32("attribute2", ai, len, (uint32_t)a2);
        find_u32("attribute3", ai, len, (uint32_t)a3);
    }

    const intptr_t proc = kernel_get_proc(pid);
    printf("struct proc at %#lx\n", (unsigned long)proc);
    if (!proc)
        return;
    static uint8_t pb[0x3000];
    if (kernel_copyout(proc, pb, sizeof(pb)) != 0) {
        printf("struct proc: not readable\n");
        return;
    }
    const size_t tl = strlen(title);
    for (size_t i = 0; i + tl <= sizeof(pb); i++)
        if (memcmp(pb + i, title, tl) == 0) {
            printf("  title id at proc+%#zx\n", i);
            const size_t from = i >= 0x80 ? (i - 0x80) & ~(size_t)15 : 0;
            hexdump(pb + from, 0x100, from);
        }
    /* the app info block as the sysctl gave it, inside struct proc */
    if (rc == 0 && len >= 32)
        for (size_t i = 0; i + 32 <= sizeof(pb); i += 4)
            if (memcmp(pb + i, ai, 32) == 0)
                printf("  app info block (first 32 bytes) at proc+%#zx\n", i);
    find_u32("attribute", pb, sizeof(pb), (uint32_t)a1);
    find_u32("attribute2", pb, sizeof(pb), (uint32_t)a2);
    find_u32("attribute3", pb, sizeof(pb), (uint32_t)a3);
}

int main(void) {
    printf("anyattr: param.json attributes in the kernel's app info (read-only), firmware %#x\n",
           (unsigned)kernel_get_fw_version());
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t sz = 0;
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0)
        return 1;
    sz += 64 * 1024;
    char *buf = malloc(sz);
    if (!buf || sysctl(mib, 4, buf, &sz, NULL, 0) != 0)
        return 1;
    int found = 0;
    for (char *p = buf; p + sizeof(int) <= buf + sz;) {
        struct kinfo_proc *ki = (struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0)
            break;
        p += ki->ki_structsize;
        app_info_t ai;
        memset(&ai, 0, sizeof(ai));
        if (sceKernelGetAppInfo(ki->ki_pid, &ai) != 0)
            continue;
        if (strstr(ki->ki_comm, "eboot") == NULL)
            continue;
        /* the title id's place in the app info differs from the PS4 layout: find it */
        char t[11] = {0};
        const char *a = (const char *)&ai;
        for (size_t o = 0; o + 9 <= sizeof(ai); o++)
            if ((memcmp(a + o, "PPSA", 4) == 0 || memcmp(a + o, "CUSA", 4) == 0) && a[o + 4] >= '0' && a[o + 4] <= '9') {
                memcpy(t, a + o, 9);
                break;
            }
        if (!t[0])
            continue;
        if (strcmp(t, "PPSA38500") == 0) /* the launcher, not a game */
            continue;
        survey(ki->ki_pid, t);
        found++;
    }
    if (!found)
        printf("no game running: launch one first\n");
    printf("\nanyattr: done\n");
    return 0;
}
