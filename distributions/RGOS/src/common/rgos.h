/* rgos.h - constants shared by /init (rgos-init) and the launcher (rgos-launcher). */
#ifndef RGOS_H
#define RGOS_H

#define RGOS_LAUNCHER   "/bin/rgos-launcher"   /* started and restarted by /init */
#define RGOS_QUITFX     "/tmp/rgos-quitfx"     /* created by the launcher while it plays the quit effect: the RetroArch video
                                                * driver (rgos_gfx.c, which hardcodes this path) stops drawing once it exists */
#define RGOS_SHARE_BUSY "/tmp/share-busy"      /* exists while the first-boot SHARE job runs */
#define RGOS_SHARE_DEV  "/tmp/share-dev"       /* device name of SHARE (e.g. mmcblk0p6) when the first-boot job created it in the
                                                * running kernel; sysfs has no PARTNAME=SHARE for it until the next boot */

/* The launcher exits with one of these to ask /init for a reboot / power off. Any other
 * exit makes /init start the launcher again. */
#define RGOS_EXIT_REBOOT   10
#define RGOS_EXIT_POWEROFF 11

#endif
