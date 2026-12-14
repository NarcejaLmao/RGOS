#!/usr/bin/env python3
"""Static regression checks for persistent boot diagnostics."""
from pathlib import Path
root = Path(__file__).resolve().parents[3]
bootlog = (root / "distributions/RGOS/src/init/bootlog.c").read_text()
init = (root / "distributions/RGOS/src/init/init.c").read_text()
checks = {
    "finds the SHARE partition": 'PARTNAME=SHARE' in bootlog,
    "mounts SHARE for diagnostics": '"/mnt/rgos-share"' in bootlog and '"exfat"' in bootlog,
    "creates /mnt before /mnt/rgos-share (mkdir is not recursive)": bootlog.index('mkdir_ok("/mnt", 0755)') < bootlog.index('mkdir_ok("/mnt/rgos-share", 0755)'),
    "waits for SHARE to appear on first boot": "share_logs(); t++) sleep(3)" in bootlog,
    "ramdisk skeleton ships /mnt": '("mnt", 0o040755' in (root / "tools/knulli_tool.py").read_text(),
    "checks the actual mountpoint before writing logs": 'mounted_at("/mnt/rgos-share")' in bootlog,
    "creates all documented log files on first mount": all(x in bootlog for x in ('"boot.log"', '"dmesg.log"', '"rgos.log"', '"retroarch.log"', '"wifi.log"')) and 'provision_logs();' in bootlog,
    "writes boot snapshots to SHARE/logs": '"/mnt/rgos-share/logs/boot.log"' in bootlog,
    "writes kernel dmesg snapshots": '"/mnt/rgos-share/logs/dmesg.log"' in bootlog and 'klogctl(3' in bootlog,
    "exports init and subsystem logs": all(x in bootlog for x in ('share.log', 'launcher-progress.log', 'wifi.log', 'retroarch.log', 'modload.log', 'updater.log', 'rgos.log')),
    "appends only newly produced log bytes without truncating SHARE logs": 'O_WRONLY | O_CREAT | O_APPEND' in bootlog and 'O_TRUNC' not in bootlog,
    "records Wi-Fi interface diagnostics during boot": 'wifi_snapshot(round);' in bootlog and '"/proc/net/wireless"' in bootlog and '"/sys/class/net"' in bootlog,
    "captures PID 1 output": 'redirect_log("/tmp/rgos.log")' in init,
    "captures launcher stdout and stderr": 'redirect_log("/tmp/launcher.log")' in init,
    "captures SHARE job stdout and stderr": 'redirect_log("/tmp/share.log")' in init,
    "starts diagnostics on all device profiles": 'bootlog_run();' in init and '#ifdef RGOS_DEVICE_TSPS\n    if (fork() == 0)' not in init,
}
for label, ok in checks.items():
    print(('ok' if ok else 'FAIL') + ': ' + label)
if not all(checks.values()):
    raise SystemExit(1)
