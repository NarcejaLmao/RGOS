/* device.h - per-device hardware profile for the launcher. build.sh picks one with
 *   -DRGOS_DEVICE_TSP    TrimUI Smart Pro   (Allwinner A133, TG5040)   - the default
 *   -DRGOS_DEVICE_TSPS   TrimUI Smart Pro S (Allwinner A523, TG5050)
 *   -DRGOS_DEVICE_TSB    TrimUI Brick       (Allwinner A133, TG5040 board, 1024x768, NO analog sticks)
 *   -DRGOS_DEVICE_RG35XXH    Anbernic RG35XX H   (Allwinner H700)
 *   -DRGOS_DEVICE_RG34XXSP   Anbernic RG34XX-SP (Allwinner H700, 720x480 clamshell with lid switch)
 *   -DRGOS_DEVICE_MINILOONG  MiniLoong Pocket 1 (Rockchip RK3566, KNULLI evdev kernel)
 *
 * DEV_HAS_STICKS is 0 on a device without analog sticks (the TrimUI Brick): the launcher then leaves the
 * stick decoder off, drops the stick steps from the button mapper and hides the stick entries in
 * Settings > Controller. It is 1 everywhere else.
 *
 * RGOS_EVDEV_PAD is defined for every profile whose controls arrive through Linux evdev (no UART MCU).
 *
 * DEV_STICK_INV is a bitmask of the stick axes that are mirrored by default (bit 0 left X, 1 left Y, 2 right X,
 * 3 right Y). The Smart Pro MCU reports both stick axes mirrored, so all four are flipped by default (0xF);
 * the evdev profiles do not use it. rgos.stickinv= replaces it (rgos.stickinv=none turns every flip off).
 *
 * Everything here can be overridden at boot from the kernel command line (see launcher.c,
 * config_load): rgos.padl= rgos.padr= rgos.baud= rgos.pwr= rgos.tz= rgos.rot= rgos.fb=
 *
 * Smart Pro S policy:
 *  - keep the KNULLI/vendor 5.15 kernel and DTB as the boot compatibility layer;
 *  - prefer Linux evdev gamepad devices when the kernel exposes them, while retaining the
 *    UART MCU path as a fallback for kernels that do not expose a gamepad device;
 *  - do not drive a guessed GPIO by default;
 *  - trust the framebuffer geometry reported by the running kernel. A board-specific portrait
 *    override is available through rgos.fb=portrait only when on-device diagnostics prove it is needed.
 * These choices deliberately avoid baking unverified pin, UART ordering, and panel-memory guesses
 * into a firmware image. Hardware-specific overrides remain available on the kernel command line.
 */
#ifndef RGOS_DEVICE_H
#define RGOS_DEVICE_H

#include <termios.h>

#if defined(RGOS_DEVICE_RG35XXH) || defined(RGOS_DEVICE_RG34XXSP) || defined(RGOS_DEVICE_TSPS) || defined(RGOS_DEVICE_MINILOONG)
#define RGOS_EVDEV_PAD 1
#endif

#ifndef DEV_HAS_STICKS
#define DEV_HAS_STICKS 1
#endif

#if defined(RGOS_DEVICE_MINILOONG)

/* MiniLoong Pocket 1: KNULLI RK3566 kernel exposes controls through evdev.
 * Avoid guessing GPIOs, UARTs, panel rotation, or partition names; use kernel
 * framebuffer geometry and permit runtime rgos.* overrides after device testing. */
#define DEV_NAME          "MiniLoong Pocket 1"
#define DEV_PADL          "rgosnopadl"
#define DEV_PADR          "rgosnopadr"
#define DEV_PAD_BAUD      B19200
#define DEV_PAD_BAUD_ALT  0
#define DEV_PWR_GPIOS     { }
#define DEV_FB_PORTRAIT   0
#define DEV_FB_ROT        0
#define DEV_STICK_INV     0x0
#define DEV_PAYLOAD_PART  "rgosfs"

#elif defined(RGOS_DEVICE_TSB)

/* Brick: same A133 / TG5040 mainboard as the Smart Pro (same pad MCUs on ttyS4/ttyS3, same power GPIOs), but a
 * landscape 1024x768 panel (no rotation) and no sticks: only the D-pad, A/B/X/Y, L1/R1, L2/R2, Select/Start/Menu. */
#undef DEV_HAS_STICKS
#define DEV_HAS_STICKS    0
#define DEV_NAME          "TSB"
#define DEV_PADL          "ttyS4"
#define DEV_PADR          "ttyS3"
#define DEV_PAD_BAUD      B19200
#define DEV_PAD_BAUD_ALT  0                 /* 0 = no fallback */
#define DEV_PWR_GPIOS     { {110, 1}, {114, 1}, {243, -1}, {107, 1} }   /* val < 0: input */
#define DEV_FB_PORTRAIT   0                 /* 1024x768 panel, native landscape */
#define DEV_FB_ROT        0
#define DEV_STICK_INV     0x0               /* no sticks */
#define DEV_PAYLOAD_PART  "boot-resource"

#elif defined(RGOS_DEVICE_RG34XXSP)

#define DEV_NAME          "RG34XXSP"
#define DEV_PADL          "rgosnopadl"  /* H700 controls arrive through Linux evdev, not UART MCUs */
#define DEV_PADR          "rgosnopadr"
#define DEV_PAD_BAUD      B19200
#define DEV_PAD_BAUD_ALT  0
#define DEV_PWR_GPIOS     { }
#define DEV_FB_PORTRAIT   0                 /* 720x480 panel, native landscape */
#define DEV_FB_ROT        0
#define DEV_STICK_INV     0x5               /* unused for evdev axes; keeps UART override defaults consistent */
#define DEV_PAYLOAD_PART  "boot-resource"

#elif defined(RGOS_DEVICE_RG35XXH)

#define DEV_NAME          "RG35XXH"
#define DEV_PADL          "rgosnopadl"  /* H700 controls arrive through Linux evdev, not UART MCUs */
#define DEV_PADR          "rgosnopadr"
#define DEV_PAD_BAUD      B19200
#define DEV_PAD_BAUD_ALT  0
#define DEV_PWR_GPIOS     { }
#define DEV_FB_PORTRAIT   0
#define DEV_FB_ROT        0
#define DEV_STICK_INV     0x5               /* unused for evdev axes; keeps UART override defaults consistent */
#define DEV_PAYLOAD_PART  "boot-resource"

#elif defined(RGOS_DEVICE_TSPS)

#define DEV_NAME          "TSPS"
#define DEV_PADL          "rgosnopadl"      /* evdev-first; enable UART fallback with rgos.padl/padr */
#define DEV_PADR          "rgosnopadr"
#define DEV_PAD_BAUD      B9600
#define DEV_PAD_BAUD_ALT  B19200
#define DEV_PWR_GPIOS     { }                /* never drive an unverified GPIO automatically */
#define DEV_FB_PORTRAIT   0                 /* use kernel-reported geometry unless explicitly overridden */
#define DEV_FB_ROT        90                /* only used with explicit rgos.fb=portrait */
#define DEV_STICK_INV     0x5               /* LX and RX: reported mirrored left/right */
#define DEV_PAYLOAD_PART  "userdata"        /* boot-resource is Knulli's own boot data on this board: leave it alone */

#else  /* RGOS_DEVICE_TSP */

#define DEV_NAME          "TSP"
#define DEV_PADL          "ttyS4"
#define DEV_PADR          "ttyS3"
#define DEV_PAD_BAUD      B19200
#define DEV_PAD_BAUD_ALT  0                 /* 0 = no fallback */
#define DEV_PWR_GPIOS     { {110, 1}, {114, 1}, {243, -1}, {107, 1} }   /* val < 0: input */
#define DEV_FB_PORTRAIT   0                 /* fbdev already reports the portrait panel */
#define DEV_FB_ROT        90
#define DEV_STICK_INV     0xF               /* all four axes: the Smart Pro MCU reports X and Y both mirrored */
#define DEV_PAYLOAD_PART  "boot-resource"

#endif

#endif
