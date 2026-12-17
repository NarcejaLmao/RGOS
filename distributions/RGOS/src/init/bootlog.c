/* bootlog.c - collect init, launcher and kernel diagnostics on every RGOS device.
 * Logs are written to SHARE/logs so they can be read directly on a PC. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/klog.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "rgos.h"

#define LOG_MAX (192 * 1024)
static char lg[LOG_MAX];
static size_t ln;
/* Byte offsets already exported from each volatile log. Snapshots only copy new data. */
static struct { const char *name; const char *src; off_t copied; } exports[] = {
    {"share.log", "/tmp/share.log", 0},
    {"launcher-progress.log", "/tmp/launcher.log", 0},
    {"wifi.log", "/tmp/wifi.log", 0},
    {"retroarch.log", "/tmp/retroarch.log", 0},
    {"modload.log", "/tmp/modload.log", 0},
    {"updater.log", "/tmp/rgos-update.log", 0},
    {"rgos.log", "/tmp/rgos.log", 0},
    {NULL, NULL, 0}
};

static void put(const char *s)
{
    size_t n = strlen(s);
    if (n > LOG_MAX - 1 - ln) n = LOG_MAX - 1 - ln;
    memcpy(lg + ln, s, n);
    ln += n;
    lg[ln] = 0;
}

static void title(const char *t) { put("\n=== "); put(t); put(" ===\n"); }

static void file(const char *t, const char *path, size_t max)
{
    char buf[2048];
    title(t);
    int fd = open(path, O_RDONLY);
    if (fd < 0) { put("(cannot open: "); put(strerror(errno)); put(")\n"); return; }
    ssize_t r;
    size_t got = 0;
    while (got < max && (r = read(fd, buf, sizeof buf - 1)) > 0) { buf[r] = 0; put(buf); got += (size_t)r; }
    close(fd);
}

static void list(const char *t, const char *dir)
{
    title(t);
    DIR *d = opendir(dir);
    if (!d) { put("(cannot open: "); put(strerror(errno)); put(")\n"); return; }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        put(e->d_name);
        put("\n");
    }
    closedir(d);
}

static void kmsg(void)
{
    title("dmesg");
    static char kb[96 * 1024];
    int n = klogctl(3, kb, (int)sizeof kb - 1);                 /* SYSLOG_ACTION_READ_ALL */
    if (n > 0) { kb[n] = 0; put(kb); } else { put("(klogctl failed: "); put(strerror(errno)); put(")\n"); }
}

static void procs(void)
{
    title("processes");
    DIR *d = opendir("/proc");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char p[64], c[128] = "";
        snprintf(p, sizeof p, "/proc/%.32s/comm", e->d_name);
        FILE *f = fopen(p, "r");
        if (f) { if (!fgets(c, sizeof c, f)) c[0] = 0; fclose(f); }
        put(e->d_name); put(" "); put(c[0] ? c : "?\n");
    }
    if (d) closedir(d);
}

static int find_share(char *dev, size_t n)
{
    DIR *d = opendir("/sys/class/block");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char p[512], line[160];
        if (strlen(e->d_name) > 240) continue;
        snprintf(p, sizeof p, "/sys/class/block/%s/uevent", e->d_name);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        int hit = 0;
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, "PARTNAME=SHARE", 14) && (line[14] == '\n' || !line[14])) hit = 1;
        fclose(f);
        if (hit) { if (strlen(e->d_name) + 6 > n) continue; snprintf(dev, n, "/dev/%s", e->d_name); if (d) closedir(d); return 0; }
    }
    if (d) closedir(d);
    {   /* SHARE was just created by the first-boot job and added to the running kernel: no PARTNAME in sysfs yet */
        char name[64] = "", path[96];
        FILE *f = fopen(RGOS_SHARE_DEV, "r");
        if (f) { if (fscanf(f, "%63[A-Za-z0-9]", name) != 1) name[0] = 0; fclose(f); }
        if (name[0] && (size_t)snprintf(path, sizeof path, "/dev/%s", name) < sizeof path && !access(path, F_OK) && strlen(path) + 1 <= n) {
            snprintf(dev, n, "%s", path);
            return 0;
        }
    }
    return -1;
}

static int mounted_at(const char *target)
{
    FILE *f = fopen("/proc/mounts", "r");
    char dev[256], mountpoint[256], fs[64];
    int found = 0;
    if (!f) return 0;
    while (fscanf(f, "%255s %255s %63s%*[^\n]", dev, mountpoint, fs) == 3) {
        if (!strcmp(mountpoint, target)) { found = 1; break; }
    }
    fclose(f);
    return found;
}

static int mkdir_ok(const char *path, mode_t mode)
{
    return mkdir(path, mode) == 0 || errno == EEXIST ? 0 : -1;
}

static int share_logs(void)
{
    char dev[128];
    /* The ramdisk is a bare skeleton: create every level ourselves (older images have no /mnt at all,
     * and a plain mkdir("/mnt/rgos-share") then fails with ENOENT, so SHARE was never mounted). */
    if (mkdir_ok("/mnt", 0755) || mkdir_ok("/mnt/rgos-share", 0755)) return -1;
    /* Do not mistake an unmounted directory left on the root filesystem for SHARE. */
    if (!mounted_at("/mnt/rgos-share")) {
        if (find_share(dev, sizeof dev)) return -1;
        if (mount(dev, "/mnt/rgos-share", "exfat", MS_NOATIME, NULL) &&
            mount(dev, "/mnt/rgos-share", "auto", MS_NOATIME, NULL)) return -1;
    }
    /* the update drop folder: first boot has no SHARE when the updater runs, so create it here too */
    (void)mkdir_ok("/mnt/rgos-share/update", 0777);
    (void)mkdir_ok("/mnt/rgos-share/update/applied", 0777);
    if (mkdir_ok("/mnt/rgos-share/logs", 0777)) return -1;
    return access("/mnt/rgos-share/logs", W_OK) ? -1 : 0;
}

static void provision_logs(void)
{
    static const char *const names[] = {
        "boot.log", "dmesg.log", "share.log", "modload.log", "updater.log",
        "launcher-progress.log", "rgos.log", "retroarch.log", "wifi.log", NULL
    };
    char path[256];
    for (int i = 0; names[i]; i++) {
        snprintf(path, sizeof path, "/mnt/rgos-share/logs/%s", names[i]);
        int fd = open(path, O_WRONLY | O_CREAT, 0666);
        if (fd >= 0) close(fd);
    }
}

static void append_file(const char *name, const char *src, size_t max)
{
    char dst[256], buf[2048];
    off_t *offset = NULL;
    for (int i = 0; exports[i].name; i++)
        if (!strcmp(exports[i].name, name) && !strcmp(exports[i].src, src)) { offset = &exports[i].copied; break; }
    snprintf(dst, sizeof dst, "/mnt/rgos-share/logs/%s", name);
    int in = open(src, O_RDONLY);
    if (in < 0) return; /* This subsystem has not emitted anything yet. */
    struct stat st;
    if (fstat(in, &st) == 0 && offset && st.st_size < *offset) *offset = 0; /* source was restarted */
    off_t from = offset ? *offset : 0;
    if (lseek(in, from, SEEK_SET) < 0) { close(in); return; }
    int out = open(dst, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (out < 0) { close(in); return; }
    size_t total = 0; ssize_t r;
    while (total < max && (r = read(in, buf, sizeof buf)) > 0) {
        size_t take = (size_t)r;
        if (take > max - total) take = max - total;
        ssize_t w = write(out, buf, take);
        if (w <= 0) break;
        total += (size_t)w;
        if (offset) *offset += w;
        if ((size_t)w != take) break;
    }
    fsync(out); close(out); close(in);
}

static void wifi_snapshot(int round)
{
    int fd = open("/mnt/rgos-share/logs/wifi.log", O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0) return;
    dprintf(fd, "\n===== Wi-Fi boot snapshot %d =====\n", round);
    const char *paths[] = {"/proc/net/wireless", "/proc/net/dev", "/sys/class/net", NULL};
    for (int i = 0; paths[i]; i++) {
        dprintf(fd, "--- %s ---\n", paths[i]);
        if (i == 2) {
            DIR *d = opendir(paths[i]); struct dirent *e;
            if (d) { while ((e = readdir(d))) if (e->d_name[0] != '.') dprintf(fd, "%s\n", e->d_name); closedir(d); }
            else dprintf(fd, "unavailable: %s\n", strerror(errno));
        } else {
            int f = open(paths[i], O_RDONLY);
            if (f >= 0) { char b[2048]; ssize_t n; while ((n = read(f, b, sizeof b)) > 0) (void)write(fd, b, (size_t)n); close(f); }
            else dprintf(fd, "unavailable: %s\n", strerror(errno));
        }
    }
    fsync(fd); close(fd);
}

static void collect(int round)
{
    ln = 0;
    lg[0] = 0;
    char b[64];
    snprintf(b, sizeof b, "RG OS boot log, snapshot %d\n", round);
    put(b);
    file("version", "/proc/version", 1024);
    file("cmdline", "/proc/cmdline", 1024);
    list("/dev", "/dev");
    list("/dev/dri", "/dev/dri");
    list("/sys/class/display", "/sys/class/display");
    list("/sys/bus/platform/drivers", "/sys/bus/platform/drivers");
    list("/sys/class/graphics", "/sys/class/graphics");
    list("/sys/class/drm", "/sys/class/drm");
    list("/sys/class/backlight", "/sys/class/backlight");
    file("fb0 name", "/sys/class/graphics/fb0/name", 256);
    file("fb0 virtual_size", "/sys/class/graphics/fb0/virtual_size", 256);
    file("fb0 stride", "/sys/class/graphics/fb0/stride", 256);
    file("devices", "/proc/devices", 4096);
    file("first-boot SHARE job (init)", "/tmp/share.log", 4096);
    file("launcher progress", "/tmp/launcher.log", 8192);
    file("module loading (init)", "/tmp/modload.log", 8192);
    file("updater", "/tmp/rgos-update.log", 4096);
    file("modules", "/proc/modules", 8192);
    file("filesystems", "/proc/filesystems", 1024);
    file("mounts", "/proc/mounts", 2048);
    procs();
    kmsg();
}

static void store(int round)
{
    if (share_logs()) return; /* bootlog_run() already waited for SHARE; the next snapshot retries. */
    provision_logs();
    char path[128];
    snprintf(path, sizeof path, "/mnt/rgos-share/logs/boot.log");
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) { dprintf(fd, "\n\n===== boot snapshot %d =====\n", round); (void)write(fd, lg, ln); fsync(fd); close(fd); }
    append_file("share.log", "/tmp/share.log", 4096);
    append_file("launcher-progress.log", "/tmp/launcher.log", 8192);
    append_file("wifi.log", "/tmp/wifi.log", 8192);
    append_file("retroarch.log", "/tmp/retroarch.log", 96 * 1024);
    append_file("modload.log", "/tmp/modload.log", 8192);
    append_file("updater.log", "/tmp/rgos-update.log", 4096);
    append_file("rgos.log", "/tmp/rgos.log", 16384);
    wifi_snapshot(round);
    { char db[96 * 1024]; int n = klogctl(3, db, (int)sizeof db - 1);
      if (n > 0) { int kfd = open("/mnt/rgos-share/logs/dmesg.log", O_WRONLY | O_CREAT | O_APPEND, 0666);
        if (kfd >= 0) { dprintf(kfd, "\n===== dmesg snapshot %d =====\n", round); (void)write(kfd, db, (size_t)n); fsync(kfd); close(kfd); } } }
    sync();
}

static long uptime_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec;
}

/* /init forks this once; it takes snapshots after 12 s, 25 s and 90 s (since boot). On the very first boot
 * SHARE is only created by share.c and may appear (or the exfat module load) later than that, so before
 * each snapshot wait up to 3 minutes for SHARE to become mountable instead of dropping the snapshot. */
void bootlog_run(void)
{
    static const long at[] = {12, 25, 90};
    for (int i = 0; i < 3; i++) {
        long now = uptime_s();
        if (now < at[i]) sleep((unsigned)(at[i] - now));
        for (int t = 0; t < 60 && share_logs(); t++) sleep(3);
        collect(i + 1);
        /* Keep a dedicated, easy-to-find kernel log in addition to the full boot snapshot. */
        store(i + 1);
    }
}
