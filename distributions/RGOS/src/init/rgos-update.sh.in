#!/bin/sh
# Apply the first matching RGOS update archive from SHARE/update.
set -eu
# This script, BusyBox and its applets live in the squashfs/ext4 partition that an update overwrites. So the first
# pass copies them to RAM and runs from there (RGOS_UPDATE_RAM=1, PATH = the RAM copies only).
if [ "${RGOS_UPDATE_RAM:-0}" != 1 ]; then
    PATH=/bin:/sbin
    export PATH
    rt=/tmp/rgos-update-rt
    if mkdir -p "$rt" && cp /bin/busybox "$rt/busybox" && cp "$0" "$rt/update.sh"; then
        cp /sbin/rgos-update-screen "$rt/update-screen" 2>/dev/null || :    # optional: update without it
        for a in sh sed head mount tar sha256sum find sort dd sync umount reboot mkdir rm mv basename cp sleep date ln wc cat; do
            ln -sf busybox "$rt/$a"
        done
        RGOS_UPDATE_RAM=1 PATH="$rt" exec "$rt/busybox" sh "$rt/update.sh"
    fi
fi
LOG=/tmp/rgos-update.log
exec >>"$LOG" 2>&1
echo "RGOS updater: starting ($(date 2>/dev/null || echo boot-time))"
mkdir -p /mnt/share /mnt/boot
# /init starts this right after mounting /sys: the SD card may not be probed yet, so wait (up to ~20 s)
# for its partitions to show up. When they are there but none is SHARE (first boot), do not wait any more.
i=0
while [ "$i" -lt 20 ]; do
    set -- /sys/class/block/mmcblk*p*
    [ -e "$1/uevent" ] && break
    sleep 1
    i=$((i + 1))
done
echo "RGOS updater: partitions after ${i}s: $*"
share_part=""
for sys in /sys/class/block/mmcblk*p*; do
    [ -e "$sys/uevent" ] || continue
    part="$(sed -n 's/^PARTNAME=//p' "$sys/uevent" | head -n1)"
    case "$part" in SHARE|share) share_part="/dev/${sys##*/}"; break;; esac
done
[ -n "$share_part" ] || { echo "SHARE partition not found; skipping"; exit 0; }
if ! mount -t exfat "$share_part" /mnt/share 2>/dev/null; then
    mount "$share_part" /mnt/share || { echo "Could not mount SHARE"; exit 1; }
fi
# Always provision the user-facing update drop folder on SHARE, including fresh installs.
mkdir -p /mnt/share/update || { echo "Could not create SHARE/update"; umount /mnt/share; exit 1; }
archive="$(find /mnt/share/update -maxdepth 1 -type f -name '*.tar' ! -name '._*' 2>/dev/null | sort | head -n1)"
[ -n "$archive" ] || { echo "No update archive found"; umount /mnt/share; exit 0; }
echo "Found update archive: $archive"
# Update screen (best effort: a display problem must never stop an update).
show() { "${0%/*}/update-screen" "$@" || :; }
progress() { show "UPDATING" "DO NOT TURN OFF" "$1"; }
progress 0
trap 'rc=$?; if [ "$rc" != 0 ]; then show "UPDATE FAILED" "STARTING SYSTEM"; sleep 5; fi' EXIT
# Unpack on SHARE, not in /tmp: /tmp is RAM, and the payload image is far bigger than what a 1 GB handheld can spare.
tmp=/mnt/share/update/.work
# An archive that cannot be applied is moved to update/failed, otherwise it would be tried again (and fail
# again) on every single boot. Nothing has been written to the boot/payload partitions when this is called.
bad() {
    echo "Update rejected: $1"
    rm -rf "$tmp"
    if mkdir -p /mnt/share/update/failed && mv "$archive" "/mnt/share/update/failed/$(basename "$archive")"; then
        echo "Moved $(basename "$archive") to SHARE/update/failed"
    fi
    sync
    umount /mnt/share
    exit 1
}
rm -rf "$tmp"; mkdir -p "$tmp" || bad "cannot create the work folder on SHARE"
tar -xf "$archive" -C "$tmp" || bad "cannot unpack the archive (damaged, or SHARE is full)"
[ -f "$tmp/update.conf" ] && [ -f "$tmp/boot.img" ] && [ -f "$tmp/payload.bin" ] && [ -f "$tmp/SHA256SUMS" ] || bad "Update archive is incomplete"
DEVICE="$(sed -nE 's/^DEVICE="([^"]*)"$/\1/p' "$tmp/update.conf")"
BOOT_FS="$(sed -nE 's/^BOOT_FS="([^"]*)"$/\1/p' "$tmp/update.conf")"
PAYLOAD_PART="$(sed -nE 's/^PAYLOAD_PART="([^"]*)"$/\1/p' "$tmp/update.conf")"
[ "$DEVICE" = "@DEVICE@" ] || bad "Wrong device update: $DEVICE"
case "$BOOT_FS" in raw|fat) ;; *) bad "Invalid boot filesystem";; esac
case "$PAYLOAD_PART" in boot-resource|userdata) ;; *) bad "Invalid payload partition";; esac
progress 30
(cd "$tmp" && sha256sum -c SHA256SUMS) || bad "checksum mismatch, the archive is damaged"
boot_part=""; payload_part=""
for sys in /sys/class/block/mmcblk*p*; do
    [ -e "$sys/uevent" ] || continue
    part="$(sed -n 's/^PARTNAME=//p' "$sys/uevent" | head -n1)"
    dev="/dev/${sys##*/}"
    case "$part" in
        boot|BOOT) boot_part="$dev" ;;
        boot-resource|userdata) if [ "$part" = "$PAYLOAD_PART" ]; then payload_part="$dev"; fi ;;
    esac
done
if ! { [ -b "$boot_part" ] && [ -b "$payload_part" ]; }; then
    echo "Required boot/payload partitions not found"
    rm -rf "$tmp"; umount /mnt/share
    exit 1
fi
# The RG OS image is mounted straight from this partition, so it has to fit it (cards set up by an older RG OS
# have 64 MiB here): refuse instead of overwriting the next partition. The same goes for a raw boot image.
psz="$(wc -c < "$tmp/payload.bin")"
read -r psec < "/sys/class/block/${payload_part##*/}/size"
if [ "$psz" -gt $((psec * 512)) ]; then
    bad "Update image ($psz B) does not fit the $PAYLOAD_PART partition ($((psec * 512)) B): re-flash the card with the full RG OS image"
fi
if [ "$BOOT_FS" = raw ]; then
    bsz="$(wc -c < "$tmp/boot.img")"
    read -r bsec < "/sys/class/block/${boot_part##*/}/size"
    if [ "$bsz" -gt $((bsec * 512)) ]; then
        bad "Boot image ($bsz B) does not fit the boot partition ($((bsec * 512)) B)"
    fi
fi
sync
progress 45
echo "Writing boot image to $boot_part ($BOOT_FS)"
if [ "$BOOT_FS" = fat ]; then
    mkdir -p /mnt/boot
    mount -t vfat "$boot_part" /mnt/boot
    cp "$tmp/boot.img" /mnt/boot/BOOT.IMG
    sync
    umount /mnt/boot
else
    dd if="$tmp/boot.img" of="$boot_part" bs=4M conv=fsync
fi
echo "Writing payload image to $payload_part"
progress 50
# 16 MiB at a time, so the bar can move from 50 to 100 %. A failed chunk ends the script (set -e).
chunks=$(( (psz + 16777215) / 16777216 ))
n=0
while [ "$n" -lt "$chunks" ]; do
    dd if="$tmp/payload.bin" of="$payload_part" bs=4M count=4 skip=$((n * 4)) seek=$((n * 4)) conv=fsync
    n=$((n + 1))
    progress $((50 + 50 * n / chunks))
done
sync
rm -rf "$tmp"
mkdir -p /mnt/share/update/applied
mv "$archive" "/mnt/share/update/applied/$(basename "$archive")"
sync
umount /mnt/share
echo "Update applied successfully; rebooting"
trap - EXIT
show "UPDATE COMPLETE" "RESTARTING"
sleep 2
reboot -f
exit 10
