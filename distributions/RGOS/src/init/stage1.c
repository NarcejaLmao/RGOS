/* stage1.c - RG OS boot stage 1: the only thing that lives in boot.img's ramdisk.
 *
 * Everything else (the real /init, rgos-launcher, BusyBox, RetroArch, the C runtime, kernel modules, firmware,
 * the preinstalled cores) is stored in a read-only squashfs - or, with ROOTFS_FS=ext4, a read-only ext4 - image
 * in its own partition of the SD card (DEV_PAYLOAD_PART: "boot-resource", "userdata" on the Smart Pro S). That
 * keeps boot.img down to the kernel plus this ~1 MB program, so it fits Knulli's small boot partition and
 * nothing RG OS-specific has to be squeezed into the kernel image.
 *
 * What this does, as PID 1:
 *   1. mounts /dev, /proc and /sys and feeds the SoC watchdog (the vendor bootloader arms it);
 *   2. waits for the SD card partition named DEV_PAYLOAD_PART;
 *   3. mounts it read-only on /rgos (squashfs first, then ext4);
 *   4. keeps the RAM root file system writable and makes /bin, /sbin, /lib ... symlinks into /rgos
 *      (/etc becomes a writable directory of symlinks into /rgos/etc);
 *   5. executes /rgos/init, the real RG OS init (init.c), still as PID 1.
 *
 * If anything fails it says why on the console and reboots after two minutes; it never exits.
 * rgos.rootpart=<name> on the kernel command line overrides the partition name. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/watchdog.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "device.h"

#define ROOT_MNT      "/rgos"
#define ROOT_MARK     ROOT_MNT "/.rgosfs"      /* build.sh puts this file into every image */
#define ROOT_INIT     ROOT_MNT "/init"
#define WAIT_SECONDS  60

static int wdt_fd = -1;

static void say(const char *fmt, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n > sizeof b - 2) n = (int)sizeof b - 2;
    b[n++] = '\n';
    ssize_t r = write(STDERR_FILENO, b, (size_t)n);
    (void)r;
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


/* Boot-critical kernel modules. On the Allwinner A523 vendor kernel the SD host controller, file system and display
 * drivers can be modules that Knulli's own ramdisk loads before it mounts anything. They used to be loaded only by
 * the real init, which lives on the very partition this stage has to find first: with modular drivers the SD card
 * never appeared and the handheld sat on a black screen. build.sh now copies Knulli's ramdisk modules into /kmods
 * (not /lib: link_tree() maps /lib onto the RG OS image). Load them all, retrying until a pass makes no progress. */
#define KMOD_DIR "/kmods"
#define KMOD_MAX 1024
static void kmods_load(void)
{
    static char names[KMOD_MAX][64];
    static int done[KMOD_MAX];
    int n = 0;
    char line[128];
    FILE *lf = fopen(KMOD_DIR "/modules.load", "r");
    while (lf && n < KMOD_MAX && fgets(line, sizeof line, lf)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] && strlen(line) < sizeof names[0]) strcpy(names[n++], line);
    }
    if (lf) fclose(lf);
    DIR *d = opendir(KMOD_DIR);
    struct dirent *e;
    while (d && (e = readdir(d)) && n < KMOD_MAX) {
        size_t l = strlen(e->d_name);
        if (l < 4 || l >= sizeof names[0] || strcmp(e->d_name + l - 3, ".ko")) continue;
        int have = 0;
        for (int i = 0; i < n; i++) have |= !strcmp(names[i], e->d_name);
        if (!have) strcpy(names[n++], e->d_name);
    }
    if (d) closedir(d);
    if (!n) { say("RGOS stage1: no modules in " KMOD_DIR " (drivers must be built in)"); return; }
    int left = n;
    for (int pass = 0; pass < 12 && left; pass++) {
        int progress = 0;
        for (int i = 0; i < n; i++) {
            if (done[i]) continue;
            char path[160];
            snprintf(path, sizeof path, KMOD_DIR "/%s", names[i]);
            int fd = open(path, O_RDONLY | O_CLOEXEC);
            if (fd < 0) { done[i] = 1; left--; continue; }
            long r = syscall(SYS_finit_module, fd, "", 0);
            int err = errno;
            close(fd);
            if (r == 0 || err == EEXIST) { done[i] = 1; left--; progress = 1; }
            wdt_feed();
        }
        if (!progress) break;
    }
    say("RGOS stage1: %d of %d boot modules loaded", n - left, n);
}

/* Progress colour on the panel. There is no text renderer and no log yet at this point, so a failure used to look
 * like a plain black screen. Fill the whole framebuffer with one colour per stage:
 *   blue    stage 1 is running (kernel + ramdisk are fine)
 *   yellow  still waiting for the SD card partition after ~5 s
 *   red     partition never appeared      orange  partition found, but it will not mount
 *   magenta mounted, but no RG OS image   white   cannot execute /rgos/init
 *   green   handing over to /rgos/init (the launcher splash replaces it)
 * Best effort: silently does nothing if /dev/fb0 is missing. */
static void paint(unsigned r, unsigned g, unsigned b)
{
    static int fd = -1;
    if (fd < 0) fd = open("/dev/fb0", O_RDWR);
    if (fd < 0) return;
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo x;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &v) || ioctl(fd, FBIOGET_FSCREENINFO, &x)) return;
    if (v.bits_per_pixel != 16 && v.bits_per_pixel != 32) return;
    size_t len = (size_t)x.line_length * (v.yres_virtual ? v.yres_virtual : v.yres);
    unsigned char *m = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) return;
    unsigned rl = v.red.length ? v.red.length : (v.bits_per_pixel == 16 ? 5 : 8);
    unsigned gl = v.green.length ? v.green.length : (v.bits_per_pixel == 16 ? 6 : 8);
    unsigned bl = v.blue.length ? v.blue.length : (v.bits_per_pixel == 16 ? 5 : 8);
    unsigned ro = v.red.length ? v.red.offset : (v.bits_per_pixel == 16 ? 11 : 16);
    unsigned go = v.green.length ? v.green.offset : (v.bits_per_pixel == 16 ? 5 : 8);
    unsigned bo = v.blue.length ? v.blue.offset : 0;
    unsigned px = ((r >> (8 - rl)) << ro) | ((g >> (8 - gl)) << go) | ((b >> (8 - bl)) << bo);
    if (v.bits_per_pixel == 32) { for (size_t i = 0; i + 4 <= len; i += 4) *(unsigned *)(m + i) = px; }
    else                        { for (size_t i = 0; i + 2 <= len; i += 2) *(unsigned short *)(m + i) = (unsigned short)px; }
    munmap(m, len);
    ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK);
    ioctl(fd, FBIOPAN_DISPLAY, &v);
}

static unsigned fail_rgb[3] = {255, 0, 0};

static void fail(const char *why) __attribute__((noreturn));
static void fail(const char *why)
{
    paint(fail_rgb[0], fail_rgb[1], fail_rgb[2]);
    say("RGOS stage1: %s", why);
    say("RGOS stage1: rebooting in 120 s (re-flash the card or apply a matching update)");
    for (int i = 0; i < 1200; i++) nap(100);
    sync();
    reboot(RB_AUTOBOOT);
    for (;;) nap(1000);
}

/* name of the partition holding the image: DEV_PAYLOAD_PART unless rgos.rootpart= says otherwise */
static const char *root_part_name(void)
{
    static char name[40];
    snprintf(name, sizeof name, "%s", DEV_PAYLOAD_PART);
    FILE *f = fopen("/proc/cmdline", "r");
    char line[2048];
    if (f && fgets(line, sizeof line, f)) {
        char *p = strstr(line, "rgos.rootpart=");
        if (p) {
            p += strlen("rgos.rootpart=");
            size_t n = strcspn(p, " \t\r\n");
            if (n && n < sizeof name) { memcpy(name, p, n); name[n] = 0; }
        }
    }
    if (f) fclose(f);
    return name;
}

/* /dev/mmcblkNpK of the partition called `want` on an SD card (not eMMC); 0 on success */
static int locate(const char *want, char *dev, size_t dn)
{
    size_t wl = strlen(want);
    for (int n = 0; n < 4; n++) {
        char p[96], ty[16] = "";
        snprintf(p, sizeof p, "/sys/block/mmcblk%d/device/type", n);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        if (!fgets(ty, sizeof ty, f)) ty[0] = 0;
        fclose(f);
        if (ty[0] != 'S' || ty[1] != 'D' || (ty[2] != '\n' && ty[2] != 0)) continue;   /* SD only */
        for (int k = 1; k <= 16; k++) {
            char line[160];
            int hit = 0;
            snprintf(p, sizeof p, "/sys/class/block/mmcblk%dp%d/uevent", n, k);
            f = fopen(p, "r");
            if (!f) continue;
            while (fgets(line, sizeof line, f)) {
                if (strncasecmp(line, "PARTNAME=", 9)) continue;
                /* The kernel's sysfs uevent representation quotes GPT labels on some versions:
                 * PARTNAME="boot-resource". Older kernels emit PARTNAME=boot-resource.
                 * Accept both forms; comparing the raw value made stage 1 miss the payload
                 * partition and sit on a black screen until its watchdog/reboot path fired. */
                char *value = line + 9;
                size_t len = strcspn(value, "\r\n");
                if (len >= 2 && value[0] == '"' && value[len - 1] == '"') {
                    value++;
                    len -= 2;
                }
                if (len == wl && !strncasecmp(value, want, wl)) hit = 1;
            }
            fclose(f);
            if (hit) { snprintf(dev, dn, "/dev/mmcblk%dp%d", n, k); return 0; }
        }
    }
    return -1;
}

static int mount_image(const char *dev)
{
    static const char *const fs[] = {"squashfs", "ext4", 0};
    int err = 0;
    for (int i = 0; fs[i]; i++) {
        if (!mount(dev, ROOT_MNT, fs[i], MS_RDONLY | MS_NOATIME, "")) {
            say("RGOS stage1: %s mounted as %s", dev, fs[i]);
            return 0;
        }
        err = errno;
        say("RGOS stage1: mount %s as %s: %s", dev, fs[i], strerror(err));
    }
    errno = err;
    return -1;
}

/* /<name> -> /rgos/<name> for every top-level entry of the image, /etc/<x> -> /rgos/etc/<x> */
static void link_tree(void)
{
    DIR *d = opendir(ROOT_MNT);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "init")) continue;
        char from[300], to[300];
        snprintf(from, sizeof from, ROOT_MNT "/%s", e->d_name);
        snprintf(to, sizeof to, "/%s", e->d_name);
        if (!strcmp(e->d_name, "etc")) {
            mkdir("/etc", 0755);
            DIR *ed = opendir(from);
            struct dirent *x;
            while (ed && (x = readdir(ed))) {
                if (!strcmp(x->d_name, ".") || !strcmp(x->d_name, "..")) continue;
                char xf[600], xt[300];
                snprintf(xf, sizeof xf, "%s/%s", from, x->d_name);
                snprintf(xt, sizeof xt, "/etc/%s", x->d_name);
                if (symlink(xf, xt) && errno != EEXIST) say("RGOS stage1: link %s: %s", xt, strerror(errno));
            }
            if (ed) closedir(ed);
        } else if (symlink(from, to) && errno != EEXIST) {
            say("RGOS stage1: link %s: %s", to, strerror(errno));
        }
    }
    if (d) closedir(d);
}

int main(void)
{
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    int c = open("/dev/console", O_RDWR);
    if (c >= 0) { dup2(c, 0); dup2(c, 1); dup2(c, 2); if (c > 2) close(c); }
    say("RGOS stage1: start");
    paint(0, 0, 255);
    wdt_feed();
    mkdir(ROOT_MNT, 0755);
    kmods_load();                                              /* SD/fs/display drivers that are modules */
    paint(0, 0, 255);                                          /* /dev/fb0 may only exist now */

    const char *want = root_part_name();
    char dev[64] = "";
    for (int i = 0; i < WAIT_SECONDS * 4; i++) {              /* the SD card may not be probed yet */
        if (!locate(want, dev, sizeof dev) && !access(dev, F_OK)) break;
        dev[0] = 0;
        if (i == 20) paint(255, 255, 0);
        nap(250);
    }
    if (!dev[0]) {
        fail_rgb[0] = 255; fail_rgb[1] = 0; fail_rgb[2] = 0;
        char m[120];
        snprintf(m, sizeof m, "no SD card partition named '%s' after %d s", want, WAIT_SECONDS);
        fail(m);
    }
    fail_rgb[0] = 255; fail_rgb[1] = 128; fail_rgb[2] = 0;
    if (mount_image(dev)) fail("cannot mount the RG OS partition (kernel without squashfs/ext4, or image larger than the partition)");
    fail_rgb[0] = 255; fail_rgb[1] = 0; fail_rgb[2] = 255;
    if (access(ROOT_MARK, F_OK) || access(ROOT_INIT, X_OK)) fail("partition mounted, but it holds no RG OS image (missing /.rgosfs or /init)");

    link_tree();
    if (wdt_fd >= 0) { close(wdt_fd); wdt_fd = -1; }           /* no magic close: the real init re-opens it at once */
    paint(0, 255, 0);
    fail_rgb[0] = 255; fail_rgb[1] = 255; fail_rgb[2] = 255;
    say("RGOS stage1: handing over to " ROOT_INIT);
    char *const argv[] = {"init", NULL};
    execv(ROOT_INIT, argv);
    fail("cannot execute " ROOT_INIT);
}
