/* init.c - RG OS PID 1. System plumbing only: mounts, the SoC watchdog, the first-boot SD card
 * job (share.c) and keeping the frontend (rgos-launcher) alive. Everything the user sees or
 * touches lives in the launcher package. Never exits: if PID 1 dies the kernel panics. */
#include <fcntl.h>
#include <linux/watchdog.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "rgos.h"

int share_first_boot(void);                              /* share.c */
void bootlog_run(void);                                  /* bootlog.c: SHARE/logs diagnostics on all devices */

static int wdt_fd = -1;
static pid_t share_pid = -1, launcher_pid = -1, mod_pid = -1;
#ifdef RGOS_DEVICE_TSPS
/* The display driver is one of the modules loaded at boot. An early /dev/fb0 (the bootloader's simplefb) can
 * exist before it and is thrown away when the real driver registers, so the launcher must not map the
 * framebuffer before that happened: wait for the module loader (max MOD_WAIT_MS), then let the driver settle. */
#define MOD_WAIT_MS   45000
#define MOD_SETTLE_MS 2000
static long mod_done_ms = -1;
#endif

/* The vendor bootloader arms the watchdog; if nobody feeds it the board resets ~16 s later. */
static void redirect_log(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    (void)dup2(fd, STDOUT_FILENO);
    (void)dup2(fd, STDERR_FILENO);
    if (fd > STDERR_FILENO) close(fd);
}

static void wdt_feed(void)
{
    static const char *const nodes[] = {"/dev/watchdog", "/dev/watchdog0", "/dev/watchdog1", 0};
    if (wdt_fd < 0) {
        for (int i = 0; nodes[i] && wdt_fd < 0; i++) wdt_fd = open(nodes[i], O_WRONLY);
        if (wdt_fd >= 0) { int t = 16; ioctl(wdt_fd, WDIOC_SETTIMEOUT, &t); }
    }
    if (wdt_fd >= 0 && ioctl(wdt_fd, WDIOC_KEEPALIVE, 0) < 0) {
        ssize_t r = write(wdt_fd, "w", 1);
        (void)r;
    }
}

static void nap(int ms)
{
    wdt_feed();
    usleep((useconds_t)ms * 1000);
}

static long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

/* first-boot SHARE partition job runs in a child so the watchdog keeps being fed */
static void share_start(void)
{
    int fd = open(RGOS_SHARE_BUSY, O_WRONLY | O_CREAT, 0600);   /* the launcher waits for this to go away */
    if (fd >= 0) close(fd);
    share_pid = fork();
    if (share_pid == 0) {
        if (nice(10)) { }
        redirect_log("/tmp/share.log");                 /* bootlog.c exports stdout and stderr */
        setvbuf(stdout, NULL, _IOLBF, 0);
        int rc = share_first_boot();
        unlink(RGOS_SHARE_BUSY);
        _exit(rc < 0 ? 1 : 0);
    }
    if (share_pid < 0) unlink(RGOS_SHARE_BUSY);
}

static pid_t launcher_start(void)
{
    pid_t p = fork();
    if (p == 0) {
        redirect_log("/tmp/launcher.log");              /* capture launcher diagnostics and crashes */
        execl(RGOS_LAUNCHER, "rgos-launcher", (char *)NULL);
        fprintf(stderr, "RG OS: cannot start %s\n", RGOS_LAUNCHER);
        _exit(127);
    }
    return p;
}

static void power(int off)
{
    for (int i = 0; i < 1200 && share_pid > 0; i++) {     /* let the first-boot job finish, up to ~2 min */
        if (waitpid(share_pid, NULL, WNOHANG) == share_pid) share_pid = -1;
        nap(100);
    }
    sync();
    if (off && wdt_fd >= 0) {                             /* otherwise the armed watchdog reboots us */
        int opt = WDIOS_DISABLECARD;
        ioctl(wdt_fd, WDIOC_SETOPTIONS, &opt);
        ssize_t r = write(wdt_fd, "V", 1);
        (void)r;
    } else {
        wdt_feed();
    }
    reboot(off ? RB_POWER_OFF : RB_AUTOBOOT);
    for (;;) nap(2000);
}

/* Kernel modules shipped with the ramdisk (Knulli's own, see tools/knulli_tool.py kmods): load them all, in
 * modules.load order first. Dependencies are handled by simply retrying until a pass loads nothing new.
 * Runs in a child so the watchdog keeps being fed; the outcome goes to /tmp/modload.log (bootlog.c shows it). */
#define MOD_DIR "/lib/modules"
#define MOD_MAX 2048
static void modules_load(void)
{
    static char names[MOD_MAX][64];                          /* static: a full Knulli module tree is big */
    static int done[MOD_MAX], last_err[MOD_MAX];
    int n = 0;
    FILE *lf = fopen(MOD_DIR "/modules.load", "r");
    char line[128];
    while (lf && n < MOD_MAX && fgets(line, sizeof line, lf)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] && strlen(line) < sizeof names[0]) strcpy(names[n++], line);
    }
    if (lf) fclose(lf);
    DIR *d = opendir(MOD_DIR);
    struct dirent *e;
    while (d && (e = readdir(d)) && n < MOD_MAX) {               /* anything not listed in modules.load */
        size_t l = strlen(e->d_name);
        if (l < 4 || l >= sizeof names[0] || strcmp(e->d_name + l - 3, ".ko")) continue;
        int have = 0;
        for (int i = 0; i < n; i++) have |= !strcmp(names[i], e->d_name);
        if (!have) strcpy(names[n++], e->d_name);
    }
    if (d) closedir(d);
    FILE *lg = fopen("/tmp/modload.log", "w");
    if (!n) { if (lg) { fputs("no modules in " MOD_DIR "\n", lg); fclose(lg); } return; }
    int left = n;
    for (int pass = 0; pass < 12 && left; pass++) {
        int progress = 0;
        for (int i = 0; i < n; i++) {
            if (done[i]) continue;
            char path[160];
            snprintf(path, sizeof path, MOD_DIR "/%s", names[i]);
            int fd = open(path, O_RDONLY | O_CLOEXEC);
            if (fd < 0) { done[i] = 1; left--; continue; }
            long r = syscall(SYS_finit_module, fd, "", 0);
            int err = errno;
            close(fd);
            if (r == 0 || err == EEXIST) {
                done[i] = 1; left--; progress = 1;
                if (lg) fprintf(lg, "pass %d: loaded %s%s\n", pass, names[i], r ? " (already there)" : "");
            } else {
                last_err[i] = err;
            }
        }
        if (!progress) break;
        wdt_feed();
    }
    if (lg) {
        fprintf(lg, "%d of %d modules loaded\n", n - left, n);
        for (int i = 0; i < n; i++) if (!done[i]) fprintf(lg, "FAILED %s: %s\n", names[i], strerror(last_err[i]));
        fclose(lg);
    }
}

int main(void)
{
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    mount("tmpfs", "/tmp", "tmpfs", 0, NULL);
    redirect_log("/tmp/rgos.log");
    setvbuf(stdout, NULL, _IOLBF, 0);
    fprintf(stderr, "RGOS init: logging started\n");
    wdt_feed();
    /* Apply a queued update archive before starting the launcher. */
    pid_t update_pid = fork();
    if (update_pid == 0) {
        execl("/sbin/rgos-update", "rgos-update", (char *)NULL);
        fprintf(stderr, "RGOS init: cannot run /sbin/rgos-update: %s\n", strerror(errno));
        _exit(127);
    }
    if (update_pid > 0) {
        int update_status = 0;
        while (waitpid(update_pid, &update_status, WNOHANG) == 0) nap(250);
        fprintf(stderr, "RGOS init: updater exit status %d\n", WIFEXITED(update_status) ? WEXITSTATUS(update_status) : -1);
        if (WIFEXITED(update_status) && WEXITSTATUS(update_status) == 10) power(0);
    }
    fprintf(stderr, "RGOS init: updater finished; starting SHARE setup\n");
    share_start();
    if (access(MOD_DIR, F_OK) == 0) {
        mod_pid = fork();
        if (mod_pid == 0) { modules_load(); _exit(0); }
    }
    fprintf(stderr, "RGOS init: starting launcher supervisor\n");
    long boot_ms = now_ms();
    if (fork() == 0) { if (nice(15)) { } bootlog_run(); _exit(0); }

    long started = 0;
    for (;;) {
#ifdef RGOS_DEVICE_TSPS
        int hold_launcher = 0;
        if (launcher_pid < 0) {
            long t = now_ms();
            if (mod_pid > 0 && t - boot_ms < MOD_WAIT_MS) hold_launcher = 1;                       /* modules still loading */
            else if (mod_done_ms >= 0 && t - mod_done_ms < MOD_SETTLE_MS) hold_launcher = 1;       /* driver settling */
        }
        if (launcher_pid < 0 && !hold_launcher) {
#else
        if (launcher_pid < 0) {
#endif
            started = now_ms();
            launcher_pid = launcher_start();
            if (launcher_pid < 0) { nap(2000); continue; }
        }
        wdt_feed();
        int st;
        pid_t p = waitpid(-1, &st, WNOHANG);              /* also reaps orphaned grandchildren */
        if (p <= 0) { usleep(200 * 1000); continue; }
        if (p == share_pid) {
            share_pid = -1;
        } else if (p == mod_pid) {
            mod_pid = -1;
#ifdef RGOS_DEVICE_TSPS
            mod_done_ms = now_ms();
#endif
        } else if (p == launcher_pid) {
            launcher_pid = -1;
            if (WIFEXITED(st) && WEXITSTATUS(st) == RGOS_EXIT_REBOOT) power(0);
            if (WIFEXITED(st) && WEXITSTATUS(st) == RGOS_EXIT_POWEROFF) power(1);
            fprintf(stderr, "RG OS: launcher exited (status 0x%x), restarting\n", st);
            if (now_ms() - started < 3000)                /* crash loop: do not spin */
                for (int i = 0; i < 20; i++) nap(100);
        }
    }
}
