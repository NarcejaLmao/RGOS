/* update_screen.c - full-screen message shown by rgos-update: rgos-update-screen "TITLE" "line under it" [percent].
 * With a percent (0..100) a progress bar is drawn under the text.
 * Draws once to /dev/fb0 and exits; the picture stays up until something else draws. Static, so it can
 * run from RAM while the updater overwrites the system partition. */
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "device.h"

/* 5x7 capitals, one byte per row, bit 4 = left column. Only A-Z and space are drawn. */
static const uint8_t FONT[26][7] = {
    {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30}, {14,17,16,16,16,17,14}, {30,17,17,17,17,17,30},
    {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16}, {14,17,16,23,17,17,15}, {17,17,17,31,17,17,17},
    {14,4,4,4,4,4,14},      {7,2,2,2,2,18,12},      {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
    {17,27,21,21,17,17,17}, {17,25,21,19,17,17,17}, {14,17,17,17,17,17,14}, {30,17,17,30,16,16,16},
    {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17}, {15,16,16,14,1,1,30},   {31,4,4,4,4,4,4},
    {17,17,17,17,17,17,14}, {17,17,17,17,17,10,4},  {17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
    {17,17,10,4,4,4,4},     {31,1,2,4,8,16,31},
};

struct screen { uint8_t *p; int w, h, stride, rot, bytes; uint32_t fg, bg; };

static void put(const struct screen *s, int x, int y, uint32_t c)   /* logical (upright) coordinates */
{
    int px = x, py = y;
    if (s->rot == 90)       { px = s->w - 1 - y; py = x; }
    else if (s->rot == 180) { px = s->w - 1 - x; py = s->h - 1 - y; }
    else if (s->rot == 270) { px = y; py = s->h - 1 - x; }
    if (px < 0 || py < 0 || px >= s->w || py >= s->h) return;
    memcpy(s->p + (size_t)py * s->stride + (size_t)px * s->bytes, &c, (size_t)s->bytes);
}

static void text(const struct screen *s, int lw, int cy, int scale, const char *t)
{
    int n = (int)strlen(t);
    if (n && scale * (6 * n - 1) > lw) scale = lw / (6 * n - 1);
    if (scale < 1) scale = 1;
    int x0 = (lw - scale * (6 * n - 1)) / 2, y0 = cy - scale * 7 / 2;
    for (int i = 0; i < n; i++) {
        if (t[i] < 'A' || t[i] > 'Z') continue;
        for (int y = 0; y < 7 * scale; y++)
            for (int x = 0; x < 5 * scale; x++)
                if (FONT[t[i] - 'A'][y / scale] >> (4 - x / scale) & 1) put(s, x0 + i * 6 * scale + x, y0 + y, s->fg);
    }
}

static void draw(const struct screen *s, const char *title, const char *sub, int pct)   /* pct < 0: no bar */
{
    int turned = s->rot == 90 || s->rot == 270, lw = turned ? s->h : s->w, lh = turned ? s->w : s->h;
    for (int y = 0; y < lh; y++)
        for (int x = 0; x < lw; x++) put(s, x, y, s->bg);
    text(s, lw, lh * 2 / 5, lh / 80, title);
    text(s, lw, lh * 3 / 5, lh / 160, sub);
    if (pct < 0) return;
    if (pct > 100) pct = 100;
    int bw = lw * 3 / 5, bh = lh / 24, bx = (lw - bw) / 2, by = lh * 3 / 4, edge = lh / 240 > 1 ? lh / 240 : 1;
    int fill = (bw - 4 * edge) * pct / 100;
    for (int y = 0; y < bh; y++)
        for (int x = 0; x < bw; x++) {
            int outline = x < edge || x >= bw - edge || y < edge || y >= bh - edge;
            int filled = x >= 2 * edge && x < 2 * edge + fill && y >= 2 * edge && y < bh - 2 * edge;
            if (outline || filled) put(s, bx + x, by + y, s->fg);
        }
}

static int cmdline_value(const char *key, char *out, size_t n)
{
    char buf[2048], *save = NULL;
    FILE *f = fopen("/proc/cmdline", "r");
    if (!f) return 0;
    char *ok = fgets(buf, sizeof buf, f);
    fclose(f);
    size_t k = strlen(key);
    for (char *w = ok ? strtok_r(buf, " \n", &save) : NULL; w; w = strtok_r(NULL, " \n", &save))
        if (!strncmp(w, key, k) && w[k] == '=') { snprintf(out, n, "%s", w + k + 1); return 1; }
    return 0;
}

int main(int argc, char **argv)
{
    int fd = -1;
    for (int i = 0; i < 15 && (fd = open("/dev/fb0", O_RDWR)) < 0; i++) usleep(200000);
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo x;
    if (argc < 3 || fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &v) || ioctl(fd, FBIOGET_FSCREENINFO, &x)) return 1;
    if (v.bits_per_pixel != 16 && v.bits_per_pixel != 32) return 1;
    size_t len = (size_t)x.line_length * v.yres_virtual, used = (size_t)x.line_length * v.yoffset;
    uint8_t *m = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) return 1;

    /* same panel orientation rules as the launcher */
    struct screen s = {m + used, (int)v.xres, (int)v.yres, (int)x.line_length, 0, (int)v.bits_per_pixel / 8, 0, 0};
    char val[16];
    int portrait = DEV_FB_PORTRAIT, forced = 0;
    if (cmdline_value("rgos.fb", val, sizeof val)) portrait = !strcmp(val, "portrait");
    if (portrait && s.w > s.h && used + (size_t)v.yres * s.bytes * v.xres <= len) {
        s.w = (int)v.yres; s.h = (int)v.xres; s.stride = (int)v.yres * s.bytes; forced = 1;
    }
    s.rot = forced ? DEV_FB_ROT : (s.h > s.w ? 90 : 0);
    if (cmdline_value("rgos.rot", val, sizeof val)) s.rot = atoi(val);
    if (used + (size_t)s.stride * s.h > len) return 1;

    uint32_t rgb = ((1u << v.red.length) - 1) << v.red.offset | ((1u << v.green.length) - 1) << v.green.offset |
                   ((1u << v.blue.length) - 1) << v.blue.offset;
    s.bg = s.bytes == 4 ? ~rgb : 0;                       /* black; spare/alpha bits on so it is opaque */
    s.fg = s.bg | rgb;                                    /* white */

    int tty = open("/dev/tty0", O_RDWR);                  /* stop the text console drawing over it */
    if (tty >= 0) ioctl(tty, KDSETMODE, KD_GRAPHICS);
    size_t page = (size_t)s.stride * s.h;                 /* draw off screen, then copy: the bar must not flicker */
    uint8_t *front = s.p, *back = malloc(page);
    if (back) s.p = back;
    draw(&s, argv[1], argv[2], argc > 3 ? atoi(argv[3]) : -1);
    if (back) { memcpy(front, back, page); free(back); }
    ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK);
    ioctl(fd, FBIOPAN_DISPLAY, &v);
    return 0;
}
