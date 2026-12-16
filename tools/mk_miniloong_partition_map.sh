#!/usr/bin/env bash
# Create the experimental MiniLoong Pocket 1 GPT on a regular image file.
# This creates partitions only; it does not flash hardware or write raw boot assets.
set -euo pipefail
[[ $# -eq 2 ]] || { echo "Usage: $0 <image-file> <size-GiB>" >&2; exit 2; }
IMG=$1 SIZE_GIB=$2
[[ $SIZE_GIB =~ ^[0-9]+$ ]] && (( SIZE_GIB >= 4 )) || { echo "Image must be at least 4 GiB" >&2; exit 2; }
for c in truncate sgdisk; do command -v "$c" >/dev/null || { echo "Missing dependency: $c" >&2; exit 1; }; done
truncate -s "$((SIZE_GIB * 1024))M" "$IMG"
# Sector 32768 = 16 MiB: first GPT partition begins after reserved raw bootloader area.
sgdisk --clear \
  --new=1:32768:+768M --typecode=1:0700 --change-name=1:BOOT \
  --new=2:0:+16M --typecode=2:8300 --change-name=2:RESOURCE \
  --new=3:0:+1024M --typecode=3:8300 --change-name=3:RGOS \
  --new=4:0:0 --typecode=4:0700 --change-name=4:SHARE "$IMG"
sgdisk --verify "$IMG"
echo "Created experimental MiniLoong GPT at $IMG"
echo "Raw FIT U-Boot placement (8 MiB) and resource.img writing are separate, explicit steps."
echo "Do not flash until the RK3566 idbloader and resource offsets are confirmed on-device."
