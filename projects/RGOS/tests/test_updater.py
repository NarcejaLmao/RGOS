#!/usr/bin/env python3
"""Regression checks for SHARE update-folder provisioning."""
import os, sys, tempfile
from pathlib import Path
root = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(root / "tools"))
import knulli_tool as kt
with tempfile.TemporaryDirectory() as d:          # the ramdisk packer must mark /sbin/rgos-update executable
    os.makedirs(f"{d}/sbin")
    Path(f"{d}/sbin/rgos-update").write_text("#!/bin/sh\n")
    modes = {e[0]: e[1] for e in kt.collect_extra(d, set())}
build = (root / "scripts/build.sh").read_text()
updater = (root / "distributions/RGOS/src/init/rgos-update.sh.in").read_text()
checks = {
    "ramdisk packs /sbin/rgos-update as executable (0755)": modes.get("sbin/rgos-update") == 0o100755,
    "waits for the SD card partitions before looking for SHARE": "sleep 1" in updater and "partitions after" in updater,
    "ramdisk ships the sleep applet the updater uses": " sleep " in build.replace("\n", " ") or "sleep date" in build,
    "init logs why the updater did not run": "updater exit status" in (root / "distributions/RGOS/src/init/init.c").read_text() and "cannot run /sbin/rgos-update" in (root / "distributions/RGOS/src/init/init.c").read_text(),
    "SHARE/update is also created by the boot logger on first boot": 'mkdir_ok("/mnt/rgos-share/update"' in (root / "distributions/RGOS/src/init/bootlog.c").read_text(),
    "creates SHARE/update after mounting SHARE": 'mkdir -p /mnt/share/update' in updater and updater.index('mkdir -p /mnt/share/update') > updater.index('mount "$share_part" /mnt/share'),
    "searches for tar archives in the created folder": "find /mnt/share/update -maxdepth 1 -type f -name '*.tar'" in updater,
    "ignores macOS ._ metadata files": "! -name '._*'" in updater,
    "shows the update screen before unpacking": 'show "UPDATING"' in updater and updater.index('show "UPDATING"') < updater.index('tar -x${taropt}f'),
    "build ships the update screen program": "rgos-update-screen" in build,
    "reports and exits cleanly if folder creation fails": 'Could not create SHARE/update' in updater,
    "moves successfully applied archives into update/applied": 'mkdir -p /mnt/share/update/applied' in updater and 'mv "$archive"' in updater,
    "unpacks on SHARE, not in RAM (/tmp)": "tmp=/mnt/share/update/.work" in updater and "tmp=/tmp/rgos-update" not in updater,
    "rejected archives are moved to update/failed instead of retried every boot": "/mnt/share/update/failed" in updater and "bad() {" in updater,
    "a damaged archive is reported, not a silent set -e exit": 'tar -x${taropt}f "$archive" -C "$tmp" || {' in updater and 'bad "cannot unpack the archive' in updater,
    "waits for the partition list to settle before looking for SHARE": 'prev="$*"' in updater,
    "diagnoses the archive (size, magic, free space) before unpacking": 'Archive size' in updater and updater.index('Archive size') < updater.index('tar -x${taropt}f'),
    "rejects ZIP and xz files with an explanation": 'this is a ZIP file' in updater and 'xz-compressed' in updater,
    "retries the unpack once before rejecting": 'Second unpack attempt succeeded' in updater,
    "ramdisk ships the applets the diagnostics use": "od df ls zcat" in build and "od df ls zcat" in updater,
    "a raw boot image must fit the boot partition": 'does not fit the boot partition' in updater,
}
for label, ok in checks.items():
    print(('ok' if ok else 'FAIL') + ': ' + label)
if not all(checks.values()):
    raise SystemExit(1)
