/* Host tests for the device-profile logic in launcher.c: kernel cmdline overrides, the baud
 * fallback (on a real pty) and the framebuffer geometry probe.
 *   gcc [-DRGOS_DEVICE_TSPS] -Idistributions/RGOS/src/common -o /tmp/t projects/RGOS/tests/test_device.c -lm && /tmp/t
 * launcher.c is included so its static functions can be called; its main() is renamed. */
#define _GNU_SOURCE
#define main launcher_main
#include "../../../work/rgos-frontend/launcher.c"
#undef main

static int bad;
static void check(int ok, const char *what) { printf("%s: %s\n", ok ? "ok  " : "FAIL", what); bad += !ok; }

static struct fb_var_screeninfo var(int xres, int yres, int yvirt)
{
    struct fb_var_screeninfo v; memset(&v, 0, sizeof v);
    v.xres = xres; v.yres = yres; v.yres_virtual = yvirt; v.bits_per_pixel = 32;
    return v;
}

int main(void)
{
    char v[32];

    /* --- cmdline parsing --- */
    check(cmdline_find("a=1 rgos.rot=270 b=2", "rgos.rot", v, sizeof v) && !strcmp(v, "270"), "cmdline: key found");
    check(!cmdline_find("a=1 xrgos.rot=270", "rgos.rot", v, sizeof v), "cmdline: key must match a whole token");
    check(!cmdline_find("rgos.rot270", "rgos.rot", v, sizeof v), "cmdline: token without '=' ignored");
    check(is_dev_name("ttyAS5") && !is_dev_name("../sda") && !is_dev_name("") && !is_dev_name("0123456789abcdef"),
          "dev name validation (no paths, max 15)");

    /* --- overrides --- */
    cmdline_override = "console=tty0 rgos.padl=ttyAS5 rgos.padr=ttyAS7 rgos.baud=19200";
    config_load();
    check(!strcmp(pad_dev[0], "/dev/ttyAS5") && !strcmp(pad_dev[1], "/dev/ttyAS7"), "rgos.padl/padr swap the pad ports");
    check(role_for("/dev/ttyAS5") == R_PADL && role_for("/dev/ttyAS7") == R_PADR, "role_for follows the override");
    check(pad_baud == B19200 && pad_baud_alt == 0, "rgos.baud fixes the rate and disables the fallback");
    cmdline_override = "rgos.padl=../../etc/x rgos.baud=1234";
    config_load();
    check(!strcmp(pad_dev[0], "/dev/ttyAS5") && pad_baud == B19200, "invalid override values are ignored");
    /* --- clock --- */
    {
        char c[8];
        clock_fmt(0, c, sizeof c);
        check(!strcmp(c, "--:--"), "clock: unset time (1970) shows --:--");
        clock_fmt(CLOCK_VALID_T - 1, c, sizeof c);
        check(!strcmp(c, "--:--"), "clock: just before the validity limit shows --:--");
        cmdline_override = "rgos.tz=UTC0";
        config_load();
        clock_fmt(1782909296, c, sizeof c);               /* 2026-07-01 12:34:56 UTC */
        check(!strcmp(c, "12:34"), "clock: 24 h HH:MM");
        cmdline_override = "rgos.tz=AST4ADT,M3.2.0,M11.1.0";
        config_load();
        clock_fmt(1782909296, c, sizeof c);               /* summer: ADT = UTC-3 */
        check(!strcmp(c, "09:34"), "clock: rgos.tz POSIX zone with DST, no tzdata needed");
        clock_fmt(1796128496, c, sizeof c);               /* 2026-12-01 12:34:56 UTC, winter: AST = UTC-4 */
        check(!strcmp(c, "08:34"), "clock: rgos.tz winter time");
        cmdline_override = "rgos.tz=../../etc/x;rm";
        config_load();
        clock_fmt(1782909296, c, sizeof c);
        check(!strcmp(c, "09:34"), "clock: invalid rgos.tz value ignored (previous zone kept)");
        cmdline_override = "";
    }
    /* --- Settings > General > Timezone --- */
    {
        char c[8];
        int bad_zone = 0, dup = 0;
        for (int i = 0; i < NTZ; i++) {
            if (!tz_valid(TZS[i].posix)) bad_zone = 1;
            for (int j = 0; j < i; j++) if (!strcmp(TZS[i].name, TZS[j].name)) dup = 1;   /* rules repeat, names do not */
        }
        check(!bad_zone && !dup, "tz table: every zone has a valid POSIX string and a unique name");
        check(tz_valid("AST4ADT,M3.2.0,M11.1.0") && tz_valid("<-03>3") && !tz_valid("") && !tz_valid("a b") &&
              !tz_valid("../x") && !tz_valid("UTC0;rm"), "tz_valid: accepts POSIX strings, rejects junk");

        /* known offsets for 2026-07-01 12:34:56 UTC (summer) and 2026-12-01 12:34:56 UTC (winter) */
        static const struct { const char *posix, *summer, *winter; } exp[] = {
            {"UTC0", "12:34", "12:34"}, {"HST10", "02:34", "02:34"},
            {"AST4ADT,M3.2.0,M11.1.0", "09:34", "08:34"}, {"NST3:30NDT,M3.2.0,M11.1.0", "10:04", "09:04"},
            {"MST7", "05:34", "05:34"}, {"GMT0BST,M3.5.0/1,M10.5.0", "13:34", "12:34"},
            {"IST-5:30", "18:04", "18:04"}, {"AEST-10AEDT,M10.1.0,M4.1.0/3", "22:34", "23:34"},
        };
        int ok = 1;
        for (int i = 0; i < (int)(sizeof exp / sizeof exp[0]); i++) {
            int found = 0;
            for (int z = 0; z < NTZ; z++) found |= !strcmp(TZS[z].posix, exp[i].posix);
            tz_apply(exp[i].posix);
            clock_fmt(1782909296, c, sizeof c); ok &= found && !strcmp(c, exp[i].summer);
            clock_fmt(1796128496, c, sizeof c); ok &= !strcmp(c, exp[i].winter);
        }
        check(ok, "tz table: sample zones give the right local time in summer and winter");

        tz_cur[0] = 0;
        check(tz_index() == 0, "tz_index: nothing set = UTC (entry 0)");
        tz_apply("AST4ADT,M3.2.0,M11.1.0");
        check(tz_index() >= 0 && !strcmp(TZS[tz_index()].posix, "AST4ADT,M3.2.0,M11.1.0"), "tz_index: finds an entry with that rule");
        snprintf(tz_zone, sizeof tz_zone, "America/Halifax");
        check(tz_index() >= 0 && !strcmp(TZS[tz_index()].name, "America/Halifax"), "tz_index: prefers the picked zone among shared rules");
        tz_zone[0] = 0;
        tz_apply("XYZ5");
        check(tz_index() == -1, "tz_index: custom string = -1");

        /* save / load on a scratch directory standing in for SHARE */
        char dir[] = "/tmp/rgos_cfg_XXXXXX";
        check(mkdtemp(dir) != NULL, "tmp dir for the config test");
        char cd[64]; snprintf(cd, sizeof cd, "%s/config", dir);
        cfg_dir = cd;
        share_mounted = 0;
        check(tz_save("AST4ADT,M3.2.0,M11.1.0") == -1, "tz_save: refuses without a mounted SHARE");
        share_mounted = 1;
        check(tz_save("AST4ADT,M3.2.0,M11.1.0") == 0, "tz_save: writes the config file (creates config/)");
        tz_apply("UTC0"); tz_loaded = 0;
        tz_load();
        check(tz_loaded && !strcmp(tz_cur, "AST4ADT,M3.2.0,M11.1.0"), "tz_load: restores the saved zone");
        clock_fmt(1782909296, c, sizeof c);
        check(!strcmp(c, "09:34"), "tz_load: the restored zone is in effect");
        char f[96]; snprintf(f, sizeof f, "%s/rgos.cfg.tmp", cd);
        check(access(f, F_OK) != 0, "tz_save: no temp file left behind");
        snprintf(f, sizeof f, "%s/rgos.cfg", cd);
        FILE *fp = fopen(f, "w"); fputs("tz=../../evil;x\nother=1\n", fp); fclose(fp);
        tz_apply("UTC0"); tz_loaded = 0; tz_load();
        check(tz_loaded && !strcmp(tz_cur, "UTC0"), "tz_load: invalid saved value ignored");
        unlink(f);
        tz_apply("MST7"); tz_loaded = 0; tz_load();
        check(tz_loaded && !strcmp(tz_cur, "MST7"), "tz_load: no config file leaves the current zone alone");
        tz_choose(NTZ - 1);
        tz_apply("UTC0"); tz_zone[0] = 0; tz_loaded = 0; tz_load();
        check(!strcmp(tz_zone, TZS[NTZ - 1].name) && tz_index() == NTZ - 1, "tz_load: restores the picked zone name too");
        check(!strcmp(status_msg, "Timezone saved") && !strcmp(tz_cur, TZS[NTZ - 1].posix), "tz_choose: applies and saves");
        share_mounted = 0;
        tz_choose(0);
        check(strstr(status_msg, "Not saved") && !strcmp(tz_cur, "UTC0"), "tz_choose: still applies when SHARE is missing");
        /* --- Settings > Controller: flip X / Y --- */
        share_mounted = 1; tz_loaded = 1; tz_user = 0; flip_x = flip_y = 0;
        snprintf(f, sizeof f, "%s/rgos.cfg", cd); unlink(f);
        ctl_toggle(0);
        check(flip_x == 1 && flip_y == 0 && !strcmp(status_msg, "Saved"), "controller: X flip toggles on and saves");
        fp = fopen(f, "r"); char cfgtxt[128] = ""; if (fp) { size_t r = fread(cfgtxt, 1, sizeof cfgtxt - 1, fp); cfgtxt[r] = 0; fclose(fp); }
        check(!strstr(cfgtxt, "tz=") && strstr(cfgtxt, "flipx=1") && strstr(cfgtxt, "flipy=0"), "controller: no zone stored unless one was picked");
        ctl_toggle(1);
        flip_x = flip_y = 0; tz_load();
        check(flip_x == 1 && flip_y == 1, "controller: flips restored from the config file");
        tz_choose(NTZ - 1);
        flip_x = flip_y = 0; tz_load();
        check(flip_x == 1 && flip_y == 1 && tz_index() == NTZ - 1, "controller: zone and flips are saved together");
        ctl_toggle(0);
        check(flip_x == 0 && flip_y == 1, "controller: X flip toggles back off");
        {
            struct port p; memset(&p, 0, sizeof p);
            p.role = R_PADL; flip_x = flip_y = 0; stick_inv = 0; stick_fmt = SF_HI8;
            unsigned char fr[8] = {0xFF, 0, 0, 0, 0, 0, 0, 0xFE};
            for (int i = 0; i < 8; i++) { for (int k = 0; k < 8; k++) pad_feed(&p, fr[k]); }          /* calibrate at 0 */
            p.ax[0].c = p.ax[1].c = 128; p.ax[0].half = p.ax[1].half = 127;
            unsigned char mv[8] = {0xFF, 0, 0, 255, 0, 255, 0, 0xFE};
            for (int k = 0; k < 8; k++) pad_feed(&p, mv[k]);
            int px = p.sx, py = p.sy;
            flip_x = 1; for (int k = 0; k < 8; k++) pad_feed(&p, mv[k]);
            check(px != 0 && p.sx == -px && p.sy == py, "controller: flip X negates only the X axis");
            flip_x = 0; flip_y = 1; for (int k = 0; k < 8; k++) pad_feed(&p, mv[k]);
            check(p.sx == px && p.sy == -py, "controller: flip Y negates only the Y axis");
            flip_y = 0; stick_inv = DEV_STICK_INV; stick_fmt = SF_BE16;
        }
        /* --- Settings > General > Clock --- */
        {
            char c[12];
            clock12 = 0; tz_apply("UTC0");
            clock_fmt(1796128496, c, sizeof c);               /* 2026-12-01 12:34:56 UTC */
            check(!strcmp(c, "12:34"), "clock: 24 hour is the default format");
            clock12 = 1;
            check((clock_fmt(1796128496, c, sizeof c), !strcmp(c, "12:34 PM")), "clock: 12 hour noon hour is 12:34 PM");
            check((clock_fmt(1796128496 - 12 * 3600, c, sizeof c), !strcmp(c, "12:34 AM")), "clock: 12 hour midnight hour is 12:34 AM");
            check((clock_fmt(1796128496 + 8 * 3600 + 26 * 60 + 4, c, sizeof c), !strcmp(c, "9:01 PM")), "clock: 12 hour evening, no leading zero");
            clock_toggle();
            check(clock12 == 0 && !strcmp(status_msg, "Saved"), "clock: toggle switches back to 24 hour and saves");
            clock_toggle(); clock12 = 0; tz_load();
            check(clock12 == 1, "clock: 12 hour choice restored from the config file");
            clock_toggle(); clock12 = 1; tz_load();
            check(clock12 == 0, "clock: 24 hour choice restored from the config file");
            clock12 = 0;
        }
        /* --- Settings > Customizability > Color scheme --- */
        {
            share_mounted = 1; tz_loaded = 1; tz_user = 0;
            snprintf(f, sizeof f, "%s/rgos.cfg", cd); unlink(f);
            check(theme == 0 && C_BG.r == 10 && C_RING.b == 255 && !strcmp(THEMES[0].name, "Midnight"), "theme: default is the original Midnight look");
            theme_change(1);
            check(theme == 1 && C_BG.r == THEMES[1].c[0].r && C_RING.r == THEMES[1].c[5].r && !strcmp(status_msg, "Saved"), "theme: next scheme applies at once and saves");
            theme_apply(0); tz_load();
            check(theme == 1 && C_SEL.r == THEMES[1].c[3].r, "theme: choice restored from the config file");
            theme_change(-1);
            theme_change(-1);
            check(theme == NTHEMES - 1, "theme: previous wraps round to the last scheme");
            theme_change(1);
            check(theme == 0, "theme: next wraps round to the first scheme");
            fp = fopen(f, "r"); char tcfg[160] = ""; if (fp) { size_t r = fread(tcfg, 1, sizeof tcfg - 1, fp); tcfg[r] = 0; fclose(fp); }
            check(!strstr(tcfg, "theme="), "theme: default is not written to the config file");
            { struct row rw; memset(&rw, 0, sizeof rw); cust_row(0, &rw); check(!strcmp(rw.label, "Color scheme") && !strcmp(rw.value, "Midnight"), "theme: settings row shows the scheme name"); }
            { struct row rw; memset(&rw, 0, sizeof rw); set_row(2, &rw); check(!strcmp(rw.label, "Customizability"), "settings: third group is Customizability"); }
            FILE *bad = fopen(f, "w"); if (bad) { fputs("theme=99\n", bad); fclose(bad); }
            theme_apply(2); tz_load();
            check(theme == 0, "theme: out-of-range value falls back to the default");
            unlink(f);
        }
        /* --- Settings > Customizability > Joystick LEDs --- */
        {
            share_mounted = 1; tz_loaded = 1; tz_user = 0; led_color = 0; led_dirty = 0;
            snprintf(f, sizeof f, "%s/rgos.cfg", cd); unlink(f);
#if !defined(RGOS_EVDEV_PAD)
            check(led_color == 0 && !strcmp(LEDS[0].name, "White") && !strcmp(LEDS[0].hex, "FFFFFF"), "led: default is solid white");
            led_change(0, 1);
            check(led_color == 1 && !strcmp(status_msg, "Saved"), "led: next colour applies and saves");
            led_color = 0; tz_load();
            check(led_color == 1 && led_dirty, "led: choice restored from the config file and queued for the main loop");
            led_change(0, -1); led_change(0, -1);
            check(led_color == NLEDS - 1 && !strcmp(LEDS[led_color].name, "Off"), "led: previous wraps round to the last colour");
            led_change(0, 1);
            check(led_color == 0, "led: next wraps round to the first colour");
            fp = fopen(f, "r"); char lcfg[200] = ""; if (fp) { size_t r = fread(lcfg, 1, sizeof lcfg - 1, fp); lcfg[r] = 0; fclose(fp); }
            check(!strstr(lcfg, "ledcolor="), "led: default is not written to the config file");
            { struct row rw; memset(&rw, 0, sizeof rw); cust_row(2, &rw); check(!strcmp(rw.label, "Joystick LEDs") && !strcmp(rw.value, "White"), "led: settings row shows the colour name"); }
            { FILE *bd = fopen(f, "w"); if (bd) { fputs("ledcolor=99\n", bd); fclose(bd); } }
            led_color = 3; tz_load();
            check(led_color == 0, "led: out-of-range value falls back to the default");
            {   /* the colour reaches the led_anim files: solid (effect 4), endless, enabled */
                char ld[200], lf[260], lb[64];
                snprintf(ld, sizeof ld, "%s/leds", cd); mkdir(ld, 0777);
                const char *const nm[] = {"effect_rgb_hex_lr", "effect_cycles_lr", "effect_duration_lr", "effect_lr", "effect_enable"};
                for (int i = 0; i < 5; i++) { snprintf(lf, sizeof lf, "%s/%s", ld, nm[i]); FILE *t = fopen(lf, "w"); if (t) fclose(t); }
                const char *old = led_dir; led_dir = ld;
                led_color = 1; led_dirty = 1;
                int rc = led_apply();
                snprintf(lf, sizeof lf, "%s/effect_rgb_hex_lr", ld); lb[0] = 0;
                FILE *t = fopen(lf, "r"); if (t) { if (!fgets(lb, sizeof lb, t)) lb[0] = 0; fclose(t); }
                check(rc == 0 && !led_dirty && !strncmp(lb, "FF0000", 6), "led: apply writes the colour as RRGGBB and clears the dirty flag");
                snprintf(lf, sizeof lf, "%s/effect_lr", ld); lb[0] = 0;
                t = fopen(lf, "r"); if (t) { if (!fgets(lb, sizeof lb, t)) lb[0] = 0; fclose(t); }
                check(lb[0] == '4', "led: static effect selected");
                const char *const lr[] = {"rgb_hex", "cycles", "duration", ""};
                for (int i = 0; i < 8; i++) { snprintf(lf, sizeof lf, "%s/effect%s%s_%c", ld, i % 4 < 3 ? "_" : "", lr[i % 4], i < 4 ? 'l' : 'r'); FILE *t = fopen(lf, "w"); if (t) fclose(t); }
                led_split = 1; led_color = 1; led_color_r = 6; led_dirty = 1;
                check(led_apply() == 0, "led split: apply succeeds");
                {
                    char pl[320], pr[320], l[8] = "", r[8] = "";
                    snprintf(pl, sizeof pl, "%s/effect_rgb_hex_l", ld); snprintf(pr, sizeof pr, "%s/effect_rgb_hex_r", ld);
                    FILE *a = fopen(pl, "r"), *b = fopen(pr, "r");
                    if (a) { if (!fgets(l, sizeof l, a)) l[0] = 0; fclose(a); }
                    if (b) { if (!fgets(r, sizeof r, b)) r[0] = 0; fclose(b); }
                    check(!strncmp(l, "FF0000", 6) && !strncmp(r, "0000FF", 6), "led split: each ring gets its own colour");
                }
                led_change(1, 1); led_split = 0; led_color_r = 0; tz_load();
                check(led_split == 1 && led_color_r == 7, "led split: setting and right colour are restored");
                {   /* follow mode: a 64x48 XRGB picture */
                    static uint32_t px[48][64];
                    struct fbi sc = {(unsigned char *)px, 64, 48, 32, 64 * 4, 16, 8, 8, 8, 0, 8};
                    int ow = LW, oh = LH, orot = ROT; LW = 64; LH = 48; ROT = 0;
                    for (int y = 0; y < 48; y++) for (int x = 0; x < 64; x++) px[y][x] = y < 36 ? 0x20C020 : 0xC02020;
                    check(screen_color(&sc, 0, 64) == 0x20FF20 || (screen_color(&sc, 0, 64) >> 8 & 255) == 255, "led follow: mostly green screen gives green");
                    memset(px, 0, sizeof px);
                    check(screen_color(&sc, 0, 64) == 0, "led follow: black screen turns the LEDs off");
                    for (int y = 0; y < 48; y++) for (int x = 0; x < 64; x++) px[y][x] = x < 32 ? 0xFF0000 : 0x0000FF;
                    led_split = 1; led_shown[0] = led_shown[1] = -1;
                    led_follow_step(&sc);
                    check(led_shown[0] == 0xFF0000 && led_shown[1] == 0x0000FF, "led follow split: each ring takes its half");
                    LW = ow; LH = oh; ROT = orot;
                }
                led_follow = 1; led_changed(); led_follow = 0; tz_load();
                check(led_follow == 1, "led follow: setting is restored");
                led_follow = 0; led_shown[0] = led_shown[1] = -1;
                led_split = 0; led_color_r = 0;
                led_dir = "/nonexistent/led_anim"; led_dirty = 1;
                check(led_apply() < 0 && !led_dirty, "led: no controller -> reports failure, does not retry forever");
                led_dir = old;
            }
#else
            { struct row rw; memset(&rw, 0, sizeof rw); cust_row(2, &rw); check(!strcmp(rw.value, "Not available"), "led: row says Not available on evdev devices"); }
            led_change(0, 1);
            check(led_color == 0, "led: no change on evdev devices");
#endif
            led_color = 0; led_dirty = 0; unlink(f);
        }
        /* --- Settings > Customizability > Home layout --- */
        {
            share_mounted = 1; tz_loaded = 1; tz_user = 0;
            snprintf(f, sizeof f, "%s/rgos.cfg", cd); unlink(f);
            home_reset();
            check(hv_n == NBTN && home_cols == 3 && hv[0] == HB_GAMES && hv[3] == HB_SETTINGS, "home layout: default is six buttons, three per row, original order");
            hl_toggle(2);                                              /* row 2 = second button in order = Favorites */
            check(hv_n == NBTN - 1 && (home_hidden >> HB_FAV & 1) && hv[1] == HB_HIST && !strcmp(status_msg, "Saved"), "home layout: a button can be hidden, and it saves");
            hl_toggle(1 + 3);                                          /* Settings sits at order position 3 */
            check(hv_n == NBTN - 1 && !(home_hidden >> HB_SETTINGS & 1) && strstr(status_msg, "Settings must stay"), "home layout: Settings cannot be hidden");
            check(home_pos(HB_SETTINGS) == 2, "home layout: position of Settings follows the hidden button");
            int r = hl_move(1, 1);                                     /* move Games down one place */
            check(r == 2 && home_order[0] == HB_FAV && home_order[1] == HB_GAMES, "home layout: R moves a button down and the selection follows it");
            check(hl_move(1, -1) == 1 && hl_move(NBTN, 1) == NBTN, "home layout: moving past either end does nothing");
            hl_move(0, 1);
            check(home_cols == 4, "home layout: L/R change the buttons per row");
            hl_move(0, 1);
            check(home_cols == 2, "home layout: buttons per row wraps 4 -> 2");
            hl_toggle(0);
            check(home_cols == 3, "home layout: A cycles the buttons per row");
            home_cols = 4; { static const int o2[NBTN] = {HB_POWER, HB_FAV, HB_HIST, HB_SETTINGS, HB_RESTART, HB_GAMES}; memcpy(home_order, o2, sizeof home_order); } home_hidden = 1u << HB_HIST; home_changed();
            home_reset(); home_cols = 3; tz_load();
            check(home_cols == 4 && home_order[0] == HB_POWER && home_order[5] == HB_GAMES && home_hidden == (1u << HB_HIST) && hv_n == NBTN - 1, "home layout: order, hidden buttons and columns restored from the config file");
            { int seen = 0; for (int i = 0; i < NBTN; i++) seen |= 1 << home_order[i]; check(seen == (1 << NBTN) - 1, "home layout: order stays a permutation"); }
            FILE *bad = fopen(f, "w"); if (bad) { fputs("homecols=9\nhomehide=63\nhomeorder=001234\n", bad); fclose(bad); }
            home_reset(); tz_load();
            check(home_cols == 3 && home_order[0] == HB_GAMES && !(home_hidden >> HB_SETTINGS & 1) && hv_n == 1, "home layout: bad values ignored, Settings never hidden even with every bit set");
            hl_toggle(NBTN + 1);
            check(home_cols == 3 && home_hidden == 0 && hv_n == NBTN && home_order[0] == HB_GAMES, "home layout: reset restores the default");
            { struct row rw; memset(&rw, 0, sizeof rw); hl_row(0, &rw); check(!strcmp(rw.label, "Buttons per row") && !strcmp(rw.value, "3"), "home layout: first row shows the buttons per row"); }
            { struct row rw; memset(&rw, 0, sizeof rw); cust_row(1, &rw); check(!strcmp(rw.label, "Home layout"), "settings: Customizability has a Home layout entry"); }
            unlink(f);
        }
        /* --- Settings > Controller > Recalibrate sticks --- */
        {
            int saved_n = nports;
            struct port saved0 = ports[0], saved1 = ports[1];
            memset(&ports[0], 0, sizeof ports[0]); memset(&ports[1], 0, sizeof ports[1]);
            ports[0].fd = ports[1].fd = -1;
            ports[0].role = R_PADL; ports[1].role = R_CON; nports = 2;
            ports[0].ax[0].n = 99; ports[0].ax[0].c = 40; ports[0].ax[0].half = 100; ports[0].sx = 500; ports[0].nav[1] = 1;
            ports[1].ax[0].n = 99; ports[1].sx = 7;
            int fx = flip_x, fy = flip_y; share_mounted = 0; status_msg[0] = 0;
            ctl_toggle(2);
            check(ports[0].ax[0].n == 0 && ports[0].ax[0].c == 0 && ports[0].ax[0].half == 0 && ports[0].sx == 0 && ports[0].nav[1] == 0,
                  "recalibrate: pad calibration and stick state reset");
            check(ports[1].ax[0].n == 99 && ports[1].sx == 7, "recalibrate: non-pad ports untouched");
            check(flip_x == fx && flip_y == fy && strstr(status_msg, "Recalibrating"), "recalibrate: flips unchanged, message shown");
            /* the next STICK_CAL frames measure the new centre */
            int v = 0;
            for (int i = 0; i < STICK_CAL; i++) v |= axis_norm(&ports[0].ax[0], 77);
            check(v == 0 && ports[0].ax[0].c == 77, "recalibrate: new centre learned from the next frames");
            ports[0] = saved0; ports[1] = saved1; nports = saved_n;
        }
        flip_x = flip_y = 0; tz_user = 0;
        snprintf(f, sizeof f, "%s/rgos.cfg", cd); unlink(f); rmdir(cd); rmdir(dir);
        cfg_dir = "/share/config";
        tz_apply("UTC0");
    }
    /* --- smooth text, animation and every screen --- */
    {
        static unsigned char pix[1280 * 720 * 4];
        struct fbi f = {pix, 1280, 720, 32, 1280 * 4, 16, 8, 8, 8, 0, 8};
        begin_frame(&f, 0);
        check(ftext_w(FT_BODY, "") == 0 && ftext_w(FT_BODY, "Games") > ftext_w(FT_BODY, "Ga") && ftext_w(FT_BODY, "a\x01\xff" "b") == ftext_w(FT_BODY, "ab"),
              "text: width grows with the string, unprintable bytes are skipped");
        check(ftext_w(FT_TITLE, "Settings") > ftext_w(FT_BODY, "Settings") && ftext_w(FT_BODY, "Settings") > ftext_w(FT_SMALL, "Settings"),
              "text: sizes are ordered small < body < title");
        char t[96] = "A very long game title that cannot possibly fit into this little space";
        fit_text(t, sizeof t, FT_BODY, 300);
        check(ftext_w(FT_BODY, t) <= 300 && strlen(t) > 4 && !strcmp(t + strlen(t) - 3, "..."), "text: fit_text shortens with an ellipsis");
        snprintf(t, sizeof t, "Short");
        fit_text(t, sizeof t, FT_BODY, 300);
        check(!strcmp(t, "Short"), "text: fit_text leaves a short string alone");
        char big[96]; memset(big, 'W', 95); big[95] = 0;
        fit_text(big, sizeof big, FT_BODY, 1);
        check(strlen(big) < sizeof big, "text: fit_text never overruns its buffer");

        /* a glyph blends over the background: pixels inside the text box change, outside stay */
        ui_snap = 1; GX = 0; CL0 = 0; CL1 = 1 << 20;
        draw_bg();
        unsigned char before[1280 * 4 * 8]; memcpy(before, pix + 300 * 1280 * 4, sizeof before);
        ftext(FT_BODY, 100, 340, "Hello", C_TITLE, bg_at(340));
        int changed = 0;
        for (int y = 316; y < 345; y++) for (int x = 100; x < 100 + ftext_w(FT_BODY, "Hello"); x++)
            changed |= memcmp(pix + ((size_t)y * 1280 + x) * 4, "\0\0\0\0", 4) != 0 && 1;
        check(changed && memcmp(before, pix + 300 * 1280 * 4, sizeof before) == 0, "text: draws in its box and nowhere else");

        /* followers */
        ui_snap = 0; ui_dt = 1.0f / 60; ui_busy = 0;
        float v = follow(0.0f, 1.0f, 20.0f);
        check(v > 0.0f && v < 1.0f && ui_busy, "follow: moves towards the target and reports it is busy");
        ui_busy = 0;
        for (int i = 0; i < 600; i++) v = follow(v, 1.0f, 20.0f);
        ui_busy = 0; v = follow(v, 1.0f, 20.0f);
        check(v == 1.0f && !ui_busy, "follow: arrives exactly and stops asking for frames");
        ui_snap = 1;
        check(follow(0.0f, 5.0f, 1.0f) == 5.0f, "follow: snap jumps straight to the target");

        /* every screen draws on both panel orientations without leaving the framebuffer */
        static unsigned char pix2[720 * 1280 * 4 + 64];
        int ok = 1, nonbg = 1;
        for (int rot = 0; rot < 360; rot += 90) {
            struct fbi g = {pix2, rot % 180 ? 720 : 1280, rot % 180 ? 1280 : 720, 32, (rot % 180 ? 720 : 1280) * 4, 16, 8, 8, 8, 0, 8};
            begin_frame(&g, rot);
            share_mounted = 1; vis_n = NSYS; for (int i = 0; i < NSYS; i++) vis_sys[i] = i;
            rom_n = 3; strcpy(rom_name[0], "A.nes"); strcpy(rom_name[1], "B.nes"); strcpy(rom_name[2], "C.nes");
            for (int sc = SC_HOME; sc <= SC_CONTROLLER; sc++) {
                memset(pix2, 0, sizeof pix2);
                memset(pix2 + (size_t)g.stride * g.h, 0xA5, 64);
                ui_snap = 1;
                for (int i = 0; i < 16; i++) lanim[i].init = 0;
                hp_init = 0;
                draw_ui(sc, 2);
                ok &= pix2[(size_t)g.stride * g.h] == 0xA5 && pix2[(size_t)g.stride * g.h + 63] == 0xA5;   /* guard bytes intact */
                int lit = 0;
                for (size_t i = 0; i < (size_t)g.stride * g.h; i += 4 * 97) lit += pix2[i + 2] > 120 || pix2[i + 1] > 120;
                nonbg &= lit > 0 || sc == SC_SPLASH;
            }
        }
        check(ok, "screens: every screen draws inside the framebuffer on all four rotations");
        check(nonbg, "screens: every screen has visible content");

        /* an animated move ends exactly where the snapped screen is */
        begin_frame(&f, 0);
        ui_snap = 1; hp_init = 0; draw_ui(SC_HOME, 0);
        ui_snap = 0; ui_dt = 1.0f / 60; ui_busy = 0;
        draw_ui(SC_HOME, 0);                                       /* selection stays on 0: nothing moves */
        check(!ui_busy, "animation: nothing moves while the selection stays put");
        draw_ui(SC_HOME, 4);                                       /* selection jumps to 4 */
        check(ui_busy, "animation: a new selection starts a transition");
        static unsigned char mid[1280 * 720 * 4];
        memcpy(mid, pix, sizeof mid);
        int frames = 0;
        do { ui_busy = 0; draw_ui(SC_HOME, 4); frames++; } while (ui_busy && frames < 300);
        static unsigned char end[1280 * 720 * 4];
        memcpy(end, pix, sizeof end);
        ui_snap = 1; hp_init = 0; draw_ui(SC_HOME, 4);
        check(frames > 3 && frames < 120 && memcmp(end, pix, sizeof end) == 0, "animation: settles in a handful of frames on the exact snapped picture");
        check(memcmp(mid, end, sizeof mid) != 0, "animation: the first frame is not yet the final picture");

        /* screen slide: enters offset, ends at rest */
        ui_snap = 0; ui_dt = 1.0f / 60;
        ui_enter(SC_HOME, SC_SETTINGS);
        check(tr_dir == 1 && tr_x == 1.0f, "slide: going deeper comes in from the right");
        int sf = 0; do { ui_busy = 0; draw_ui(SC_SETTINGS, 0); sf++; } while (ui_busy && sf < 300);
        check(tr_x == 0.0f && sf < 60, "slide: comes to rest quickly");
        ui_enter(SC_SETTINGS, SC_HOME);
        check(tr_dir == -1, "slide: going back comes in from the left");
        ui_snap = 1; tr_x = 0; ui_dt = 0;
        {                                                          /* every home layout draws, with the selection on every position */
            int ok = 1;
            for (int cols = HOME_COLS_MIN; cols <= HOME_COLS_MAX; cols++)
                for (unsigned hid = 0; hid < 4; hid++) {
                    home_cols = cols; home_hidden = hid << 1; home_rebuild(); ui_snap = 1; hp_init = 0;   /* hide Favorites and/or History */
                    for (int sl = 0; sl < hv_n + 2; sl++) { draw_ui(SC_HOME, sl); ok &= hv_n > 0; }       /* two stale positions past the end are clamped */
                }
            home_reset(); hp_init = 0; ui_snap = 1;
            check(ok, "home layout: every column count and hidden-button mix draws");
        }
    }
    /* --- pad power GPIOs --- */
    cmdline_override = "";
    config_load();
#if defined(RGOS_DEVICE_TSB)
    check(!strcmp(DEV_NAME, "TSB") && DEV_FB_ROT == 0 && !DEV_FB_PORTRAIT && !DEV_HAS_STICKS, "Brick: native landscape framebuffer, no sticks");
    check(!strcmp(DEV_PADL, "ttyS4") && !strcmp(DEV_PADR, "ttyS3"), "Brick: same pad MCU ports as the Smart Pro");
#endif
#if defined(RGOS_DEVICE_RG34XXSP)
    check(!strcmp(DEV_NAME, "RG34XXSP") && DEV_FB_ROT == 0 && !DEV_FB_PORTRAIT, "RG34XX-SP: native landscape framebuffer profile");
    check(!strcmp(DEV_PAYLOAD_PART, "boot-resource"), "RG34XX-SP: payload partition profile");
#endif
#if defined(RGOS_DEVICE_RG35XXH)
    check(!strcmp(DEV_NAME, "RG35XXH") && DEV_FB_ROT == 0 && !DEV_FB_PORTRAIT, "RG35XX H: native landscape framebuffer profile");
    check(!strcmp(DEV_PAYLOAD_PART, "boot-resource"), "RG35XX H: payload partition profile");
#endif
#if defined(RGOS_DEVICE_RG34XXSP)
    check(npwr == 0, "RG34XX-SP default: no TrimUI controller power GPIOs");
#elif defined(RGOS_DEVICE_RG35XXH)
    check(npwr == 0, "RG35XX H default: no TrimUI controller power GPIOs");
#elif defined(RGOS_DEVICE_TSPS)
    check(npwr == 0, "TSPS default: no unverified controller power GPIO is driven");
#else
    check(npwr == 4 && pwr_num[0] == 110 && pwr_num[2] == 243 && pwr_val[2] == -1, "TSP default: GPIOs 110/114/243(in)/107 as before");
#endif
    cmdline_override = "rgos.pwr=335,12:0,13:in,14:1";
    config_load();
    check(npwr == 4 && pwr_num[0] == 335 && pwr_val[0] == 1 && pwr_num[1] == 12 && pwr_val[1] == 0 &&
          pwr_num[2] == 13 && pwr_val[2] == -1 && pwr_num[3] == 14 && pwr_val[3] == 1, "rgos.pwr=N, N:0, N:in, N:1");
    cmdline_override = "rgos.pwr=";
    config_load();
    check(npwr == 0, "rgos.pwr= (empty) touches no GPIO");
    cmdline_override = "rgos.pwr=abc,12x,-5,99999,7:maybe,8";
    config_load();
    check(npwr == 1 && pwr_num[0] == 8 && pwr_val[0] == 1, "rgos.pwr ignores junk entries, keeps valid ones");
    cmdline_override = "rgos.pwr=1,2,3,4,5,6,7,8,9,10,11";
    config_load();
    check(npwr == MAX_PWR, "rgos.pwr is capped at MAX_PWR entries");
    cmdline_override = "";
    config_load();

    cmdline_override = "";
    snprintf(pad_dev[0], sizeof pad_dev[0], "/dev/%s", DEV_PADL);
    snprintf(pad_dev[1], sizeof pad_dev[1], "/dev/%s", DEV_PADR);
    pad_baud = DEV_PAD_BAUD; pad_baud_alt = DEV_PAD_BAUD_ALT;
    check(role_for("/dev/" DEV_PADL) == R_PADL && role_for("/dev/" DEV_PADR) == R_PADR, "profile default ports map to roles");

    /* --- framebuffer geometry --- */
    struct fb_fix_screeninfo x; memset(&x, 0, sizeof x);
    struct fb_var_screeninfo l = var(1280, 720, 1440);     /* synthetic landscape fbdev for override tests */
    x.line_length = 5120;
    cmdline_override = "";
    struct disp d = disp_probe(&l, &x);
#if defined(RGOS_DEVICE_TSPS)
    check(!d.forced && d.w == 1280 && d.h == 720 && d.stride == 5120 && d.rot == 0,
          "TSPS: use the kernel-reported native framebuffer by default");
    check(!strcmp(fb_env, "1280x720:5120:0"), "TSPS: native RGOS_FB handed to RetroArch");
    cmdline_override = "rgos.fb=portrait";
    d = disp_probe(&l, &x);
    check(d.forced && d.w == 720 && d.h == 1280 && d.stride == 2880 && d.rot == 90,
          "TSPS: portrait interpretation is an explicit 90-degree override only");
    cmdline_override = "rgos.fb=native rgos.rot=270";
    d = disp_probe(&l, &x);
    check(!d.forced && d.rot == 270, "TSPS: native framebuffer rotation can be overridden");
    cmdline_override = "rgos.rot=45";
    d = disp_probe(&l, &x);
    check(d.rot == 0, "TSPS: invalid rotation override is ignored");
    cmdline_override = "";
    struct fb_var_screeninfo pp = var(720, 1280, 2560);
    struct fb_fix_screeninfo xp; memset(&xp, 0, sizeof xp); xp.line_length = 2880;
    d = disp_probe(&pp, &xp);
    check(!d.forced && d.w == 720 && d.h == 1280 && d.rot == 90,
          "TSPS: already-portrait framebuffer geometry is preserved");
#else
    check(!d.forced && d.w == 1280 && d.h == 720 && d.stride == 5120 && d.rot == 0, "TSP: reported geometry is used as is");
    struct fb_var_screeninfo pp = var(720, 1280, 2560);
    struct fb_fix_screeninfo xp; memset(&xp, 0, sizeof xp); xp.line_length = 2880;
    d = disp_probe(&pp, &xp);
    check(!d.forced && d.w == 720 && d.h == 1280 && d.stride == 2880 && d.rot == 90, "TSP: portrait fbdev -> rotate 90 (unchanged behaviour)");
    cmdline_override = "rgos.fb=portrait";
    d = disp_probe(&l, &x);
    check(d.forced && d.w == 720, "TSP: rgos.fb=portrait still available as an override");
    cmdline_override = "";
#endif

#if DEV_HAS_STICKS
    /* --- analog sticks --- */
    {
        struct port L = {.role = R_PADL}, R = {.role = R_PADR};
        unsigned char f[PAD_LEN] = {PAD_START, 0, 0, 0, 0, 0, 0, PAD_END};
#define SFRAME(P, x, y) do { f[3] = (x) >> 8; f[4] = (x) & 255; f[5] = (y) >> 8; f[6] = (y) & 255; \
                             for (int i_ = 0; i_ < PAD_LEN; i_++) pad_feed(P, f[i_]); } while (0)
        cmdline_override = "rgos.stickinv=none";                 /* raw decoding first, no axis flips */
        config_load();
        for (int i = 0; i < STICK_CAL; i++) { SFRAME(&L, 2048, 2048); SFRAME(&R, 2048, 2048); }
        check(L.sx == 0 && L.sy == 0 && L.ax[0].c == 2048 && L.ax[0].half == 2048, "stick: rest position learned as the centre");
        SFRAME(&L, 2048 + 100, 2048 - 100);
        check(L.sx == 0 && L.sy == 0, "stick: small deflection stays inside the dead zone");
        SFRAME(&L, 4095, 2048);
        check(L.sx > 32000 && L.sy == 0, "stick: full right = about +32767");
        SFRAME(&L, 0, 4095);
        check(L.sx < -30000 && L.sy > 30000, "stick: full left / full down");
        SFRAME(&R, 2048, 1024);
        check(R.sx == 0 && R.sy < 0 && R.sy > -20000, "stick: half deflection up is about half scale, on its own port");
        /* menu navigation: edges only */
        kq_r = kq_w = 0;
        struct port N = {.role = R_PADL};
        for (int i = 0; i < STICK_CAL; i++) SFRAME(&N, 2048, 2048);
        SFRAME(&N, 4095, 2048); SFRAME(&N, 4095, 2048); SFRAME(&N, 2048, 2048); SFRAME(&N, 2048, 0);
        check(kpop() == K_RIGHT && kpop() == K_UP && kpop() == K_NONE, "stick: one key per push past 50 %, none while held");
        /* other layouts and inversion */
        cmdline_override = "rgos.stick=hi8 rgos.stickinv=lx,ry";
        config_load();
        check(stick_fmt == SF_HI8 && stick_inv == 9, "stick: rgos.stick / rgos.stickinv parsed");
        struct port H = {.role = R_PADL}, G = {.role = R_PADR};
        for (int i = 0; i < STICK_CAL; i++) { SFRAME(&H, 0x8000, 0x8000); SFRAME(&G, 0x8000, 0x8000); }
        SFRAME(&H, 0xFF00, 0x8000);
        SFRAME(&G, 0x8000, 0xFF00);
        check(H.sx < -30000 && G.sy < -30000, "stick: hi8 layout, lx and ry inverted");
        cmdline_override = "rgos.stick=bogus";
        config_load();
        check(stick_fmt == SF_BE16 && stick_inv == DEV_STICK_INV, "stick: unknown format ignored, defaults restored");
        /* the device default: the MCU reports left/right mirrored, up/down is right. Only X is flipped, so a raw
         * low x (left as reported) must come out as right (+) and a raw low y must stay up (-) */
        cmdline_override = "";
        config_load();
        check(stick_inv == DEV_STICK_INV, "stick: device default flips applied");
        struct port D = {.role = R_PADL};
        kq_r = kq_w = 0;
        for (int i = 0; i < STICK_CAL; i++) SFRAME(&D, 2048, 2048);
        SFRAME(&D, 0, 2048); SFRAME(&D, 2048, 2048); SFRAME(&D, 2048, 0);
        int ydown = (DEV_STICK_INV & 2) != 0;          /* Smart Pro: Y is mirrored too */
        check((ydown ? D.sy > 30000 : D.sy < -30000) && kpop() == K_RIGHT && kpop() == (ydown ? K_DOWN : K_UP),
              "stick: raw low x comes out as right after the default flip, raw low y follows the device default");
        cmdline_override = "rgos.stickinv=none";
        config_load();
        check(stick_inv == 0, "stick: rgos.stickinv=none turns the flips off");
        cmdline_override = "rgos.stick=off";
        config_load();
        struct port O = {.role = R_PADL};
        for (int i = 0; i < STICK_CAL + 2; i++) SFRAME(&O, 4000, 100);
        check(O.sx == 0 && O.sy == 0, "stick: off disables decoding");
        cmdline_override = "";
        config_load();
    }
#else
    /* --- no analog sticks (TrimUI Brick) --- */
    {
        cmdline_override = "";
        config_load();
        check(stick_fmt == SF_OFF && stick_inv == 0, "no sticks: decoder off by default");
        check(NCTL == 1 && CTL_ID(0) == 3, "no sticks: Settings > Controller only offers the button mapper");
        check(MAPPER_STEPS == 14, "no sticks: button mapper skips the four stick steps");
        struct row r0; memset(&r0, 0, sizeof r0); ctl_row(CTL_ID(0), &r0);
        check(!strcmp(r0.label, "Map controller buttons"), "no sticks: the only controller row is the mapper");
        cmdline_override = "rgos.stick=be16";
        config_load();
        check(stick_fmt == SF_BE16, "no sticks: rgos.stick= can still enable the decoder for diagnostics");
        cmdline_override = "";
        config_load();
    }
#endif

    /* --- baud fallback, on a real pty --- */
#if DEV_PAD_BAUD_ALT
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    check(m >= 0 && grantpt(m) == 0 && unlockpt(m) == 0, "pty available");
    if (m >= 0) {
        int sl = open(ptsname(m), O_RDWR | O_NOCTTY | O_NONBLOCK);
        struct port p; memset(&p, 0, sizeof p);
        p.fd = open_serial(ptsname(m), pad_baud); p.role = R_PADL; close(sl);
        struct termios t; tcgetattr(p.fd, &t);
        check(cfgetispeed(&t) == DEV_PAD_BAUD, "port opens at the primary baud rate");

        unsigned char noise[150]; memset(noise, 0xE0, sizeof noise);
        if (write(m, noise, sizeof noise) < 0) perror("write");
        usleep(50000); port_pump(&p);
        tcgetattr(p.fd, &t);
        check(p.rx == 150 && cfgetispeed(&t) == DEV_PAD_BAUD, "150 noise bytes: still primary (threshold is 200)");
        if (write(m, noise, 100) < 0) perror("write");
        usleep(50000); port_pump(&p);
        tcgetattr(p.fd, &t);
        check(p.baud_alt == 1 && cfgetispeed(&t) == DEV_PAD_BAUD_ALT, "250 noise bytes and no frame: swapped to the fallback rate");

        unsigned char fr[PAD_LEN] = {PAD_START, 0, 0, 0, 0, 0, 0, PAD_END};
        if (write(m, fr, sizeof fr) < 0) perror("write");
        usleep(50000); port_pump(&p);
        check(p.frames == 1, "valid frame decoded at the fallback rate");
        for (int i = 0; i < 4; i++) { if (write(m, noise, sizeof noise) < 0) perror("write"); usleep(20000); port_pump(&p); }
        tcgetattr(p.fd, &t);
        check(p.baud_alt == 1 && cfgetispeed(&t) == DEV_PAD_BAUD_ALT, "after a valid frame the rate is locked");

        struct port mon; memset(&mon, 0, sizeof mon); mon.fd = p.fd; mon.role = R_MON; mon.rx = 500;
        baud_probe(&mon);
        check(mon.baud_alt == 0, "monitor-only ports are never re-baud'ed");
        close(p.fd); close(m);
    }
#else
    struct port p; memset(&p, 0, sizeof p); p.role = R_PADL; p.rx = 1000; p.fd = -1;
    baud_probe(&p);
    check(p.baud_alt == 0, "TSP: no fallback rate, baud probe does nothing");
#endif
    printf("%s\n", bad ? "FAILED" : "all passed");
    return bad != 0;
}
