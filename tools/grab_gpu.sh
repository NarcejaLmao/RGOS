#!/usr/bin/env bash
# grab_gpu.sh - stage the GPU EGL/GLES libraries, kernel modules and firmware from a Knulli image for RG OS.
#   sudo tools/grab_gpu.sh <knulli.img | /dev/sdX | squashfs | rootfs dir> <output dir>
#   GPU_DIR=<output dir> DEVICE=trimui-smart-pro ./build.sh
# Same lookup as grab_kmods.sh: Knulli's root file system is a squashfs (boot/knulli) on the first partition.
set -euo pipefail
src="${1:?usage: $0 <knulli.img|/dev/sdX|squashfs|dir> <output dir>}"; out="${2:?usage: $0 <knulli.img|/dev/sdX|squashfs|dir> <output dir>}"
here="$(cd "$(dirname "$0")" && pwd)"
if [[ -d "$src" || ( -f "$src" && "$(head -c4 "$src")" == hsqs ) ]]; then exec python3 "$here/grab_gpu.py" "$src" "$out"; fi
[[ $EUID -eq 0 ]] || { echo "run as root (needs losetup/mount)" >&2; exit 1; }
t="$(mktemp -d)"; dev="$src"; loop=""
cleanup() { mountpoint -q "$t/p" 2>/dev/null && umount "$t/p"; [[ -n "$loop" ]] && losetup -d "$loop" || true; rm -rf "$t"; }
trap cleanup EXIT
[[ -f "$src" ]] && { loop="$(losetup -fP --show "$src")"; dev="$loop"; }
mkdir -p "$t/p"
for part in "${dev}"p[0-9]* "${dev}"[0-9]*; do
    [[ -b "$part" ]] || continue
    mount -o ro "$part" "$t/p" 2>/dev/null || continue
    while IFS= read -r sq; do
        if [[ "$(head -c4 "$sq" 2>/dev/null)" == hsqs ]] && unsquashfs -l "$sq" 2>/dev/null | grep -qE '(libEGL|libGLESv2)\.so'; then
            echo "Knulli root file system: $sq"; python3 "$here/grab_gpu.py" "$sq" "$out"; exit $?
        fi
    done < <(find "$t/p" -maxdepth 3 -type f -size +1M 2>/dev/null)
    umount "$t/p"
done
[[ -n "${DEBUG:-}" ]] && echo "(DEBUG) searched the partitions of $dev for a squashfs (hsqs magic) containing libEGL/libGLESv2" >&2
echo "no squashfs with libEGL/libGLESv2 found in $src (try DEBUG=1 python3 tools/grab_gpu.py <squashfs> <out>)" >&2; exit 1
