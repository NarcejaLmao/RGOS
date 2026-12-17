#!/usr/bin/env bash
#
# build.sh - build a minimal bootable SD card image for Allwinner handhelds
# (default: TrimUI Smart Pro, A133) that boots straight into a tiny launcher:
# four rounded square buttons (Games, Settings, Restart, Power off) navigated
# with the serial gamepad (and the debug UART console).
#
# What is taken from Knulli (official release image, binary blobs):
#   * boot0 + boot_package (U-Boot + device tree)   -> everything before partition 1
#   * the boot0 + boot_package boot chain and required U-Boot environment data; RGOS writes
#     its own compact GPT for the TrimUI Smart Pro instead of retaining Knulli's stock table
#   * boot.img  (Android boot image: BSP kernel + device-specific DTB)
#   * env.img   (U-Boot environment)
#
# What is ours:
#   * a small static /init (PID 1: mounts, SoC watchdog, first-boot job) plus the static
#     rgos-launcher frontend (draws the launcher on /dev/fb0, reads the serial pad, starts games),
#     packed as a gzip cpio and used as the boot.img ramdisk
#   * a rewritten kernel command line (panic=0, rdinit=/init)
#   * first-boot setup in /init (share.c): on Knulli's stock GPT (or the optional TSP_LAYOUT=1 RGOS GPT) it creates an
#     empty exFAT partition "SHARE" after boot-resource (legacy Knulli cards are also supported)
#   * a FAT32 boot partition (partition 1) holding the repacked boot.img as BOOT.IMG, and
#     Knulli's U-Boot environment patched so boot_normal loads it with fatload instead of
#     reading the raw partition (BOOT_FS=raw keeps the old raw layout)
#
#   * RetroArch (rgos fb driver) built from source and packed into a payload together with the few glibc/libstdc++ libraries
#     that prebuilt cores need (/bin/retroarch, /lib, /etc/retroarch.cfg). The libretro buildbot aarch64 cores are downloaded at
#     build time and ride in the payload as their original .zip packages (cores-pre/); the first launcher start installs
#     them to SHARE/cores/ (PREINSTALL_CORES=0 skips this).
#     pad is mirrored into a uinput gamepad while a game runs. Games menu: pick a system, then a
#     game from /share/roms/<system>/ on the SHARE partition (NES: roms/nes). Select+Start quits.
#     The payload is far too big for Knulli's 15 MiB boot partition (the kernel alone is
#     ~11.9 MB), so it is NOT in boot.img. It is stored raw at the start of Knulli's old
#     boot-resource area (the 128 MiB that first-boot setup keeps as the shrunk boot-resource +
#     userdata partitions) and /init unpacks it into RAM the first time a game is started.
#
# RG OS partition (squashfs / ext4): since this version NOTHING of RG OS except a ~1 MB stage-1 loader is stored in
# boot.img. The real /init, rgos-launcher, BusyBox, RetroArch, the glibc runtime, kernel modules, firmware and the
# preinstalled cores are packed into one read-only file system image (squashfs by default, ext4 with ROOTFS_FS=ext4)
# that is written to the payload partition of the SD card ("boot-resource"; "userdata" on the Smart Pro S).
# The ramdisk's /init (distributions/RGOS/src/init/stage1.c) finds that partition by name, mounts it on /rgos and
# hands over to /rgos/init; /bin, /sbin, /lib and /etc are symlinks into it, so nothing is unpacked into RAM.
#
# Knulli's own ramdisk and rootfs are never used or written to the image.
#
# RG OS userland = Buildroot. All target software (the /init launcher, RetroArch with the rgos
# fb driver, the glibc runtime) is cross-built by Buildroot (BR2_EXTERNAL tree
# "RGOS", generated below) with a pinned Bootlin aarch64 glibc toolchain. The kernel is still
# Knulli's vendor BSP kernel (Allwinner A133 needs the vendor tree, it is not in mainline/Buildroot).
#
# Devices: trimui-smart-pro (A133), trimui-brick (A133, 1024x768, no sticks), trimui-smart-pro-s (A523/TG5050, dedicated Cortex-A55 profile), anbernic-rg35xx-h (H700), anbernic-rg34xx-sp (H700, 720x480 clamshell); Knulli lists it
#          as an early release, see distributions/RGOS/docs/TRIMUI_SMART_PRO_S.md), plus the other A133/H700 names below.
#          DEVICE=trimui-smart-pro-s ./build.sh
#         DEVICE=anbernic-rg35xx-h ./build.sh
#         DEVICE=anbernic-rg34xx-sp ./build.sh
#
# Usage:   ./build.sh
# Needs:   curl git make python3 gzip + Buildroot's host requirements (needs internet, not root;
#          Debian/Ubuntu: apt install build-essential patch perl rsync wget cpio unzip bc file xz-utils)
# Env:     DEVICE=trimui-smart-pro  Knulli device name (see Knulli release assets); the launcher's
#                                   hardware profile (distributions/RGOS/src/common/device.h) follows from it
#          KNULLI_SOC=a133          SoC name in the asset name (auto from DEVICE)
#          KNULLI_TAG=20260511      Knulli release tag
#          KNULLI_CODENAME=scarab   Knulli release codename used in the asset name
#          KNULLI_IMG_URL=...       full URL of a Knulli .img.gz (overrides the above)
#          KNULLI_ENV=1             copy Knulli's U-Boot env partition (0 = skip; needs BOOT_FS=raw)
#          BOOT_FS=raw              boot partition format: raw = bare Android boot image (default),
#                                   fat = FAT32 with BOOT.IMG (U-Boot env is patched to fatload it)
#          BOOT_MMC=0               U-Boot mmc device the SD card is (fatload mmc <dev>:<part>)
#          ROOTFS_FS=squashfs       file system of the RG OS partition: squashfs (read-only, compressed; needs
#                                   mksquashfs) or ext4 (needs mkfs.ext4 from e2fsprogs >= 1.43). The kernel needs
#                                   the matching driver; stage 1 tries both when mounting.
#          ROOTFS_COMP=gzip         squashfs compressor: gzip (always in the kernel), xz, zstd, lzo
#          ROOTFS_MAX=134217728     largest allowed image in bytes (the 128 MiB boot-resource partition that first-boot
#                                   setup creates); the build fails instead of dropping cores when it is exceeded
#          RA_REF=<sha>             RetroArch git commit/tag to build (default: pinned commit)
#          BUILDROOT_VERSION=2025.02  Buildroot release to build the userland with
#          BUILDROOT_SHA256=...     optional sha256 of the Buildroot tarball (checked when set)
#          BR2_DL_DIR=...           Buildroot download cache (default $WORK/dl)
#          CMDLINE="..."            kernel command line (merged with Knulli's unless CMDLINE_MERGE=0).
#                                   Device guesses can be fixed here without code changes, e.g. append
#                                   rgos.padl=ttyAS5 rgos.padr=ttyAS7 rgos.baud=9600 rgos.pwr=335 rgos.rot=270 rgos.fb=native
#          GPU_DIR=...              GPU libraries + modules from tools/grab_gpu.sh (Smart Pro / Brick): hardware-rendered cores (Flycast)
#          KMODS_DIR=...            directory with kernel modules (*.ko, *.ko.gz, *.ko.xz, modules.dep) to put into the
#                                   ramdisk in addition to what Knulli's ramdisks contain; get one with tools/grab_kmods.sh.
#                                   Needed on the Smart Pro S when its display driver is a module in Knulli's root fs, and
#                                   on the Smart Pro for Wi-Fi (the XR829 driver xradio_*_tsp.ko is a module in Knulli's root fs):
#                                   sudo DEVICE=trimui-smart-pro tools/grab_kmods.sh <knulli a133 .img> kmods
#          FRONTEND_URL=...         rgos-frontend repo to clone (default https://github.com/RGOS-CFW/rgos-frontend.git)
#          FRONTEND_REF=main        rgos-frontend branch/tag/commit to build
#          FRONTEND_DIR=...         use a local rgos-frontend checkout instead of cloning
#          FULL_REBUILD=1           ignore any cached Buildroot output and rebuild everything from scratch.
#                                   By default $WORK/br-out, $WORK/retroarch-src and $WORK/rgos-frontend are kept
#                                   between runs (CI caches them) and only what changed is rebuilt; the cached
#                                   output is discarded automatically when the Buildroot version, defconfig,
#                                   device profile or checkout path differ from the run that produced it.
#          COMPACT_LAYOUT=0         1 = re-lay Knulli's partitions back to back (experimental; was the Smart Pro S default). Default 0:
#                                   keep Knulli's stock partition table, like every other device
#          TSP_LAYOUT=0             1 = rewrite the TrimUI Smart Pro GPT to boot/env/boot-resource only (experimental). Default 0:
#                                   keep Knulli's stock partition table, like every other device (it boots)
#          WORK=./work OUT=./out
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

DEVICE="${DEVICE:-trimui-smart-pro}"
# Knulli asset names are knulli-<soc>-<device>-<codename>-<tag>.img.gz
if [[ -z "${KNULLI_SOC:-}" ]]; then
    case "$DEVICE" in
        trimui-smart-pro-s) KNULLI_SOC=t527 ;;     # Allwinner A523/T527 (sun55iw3), kernel 5.15
        anbernic-rg35xx-h|anbernic-rg34xx-sp) KNULLI_SOC=h700 ;;
        trimui-smart-pro|trimui-brick|powkiddy-v90s|powkiddy-v20) KNULLI_SOC=a133 ;;
        *) KNULLI_SOC=h700 ;;
    esac
fi
KNULLI_TAG="${KNULLI_TAG:-20260511}"
KNULLI_CODENAME="${KNULLI_CODENAME:-scarab}"
# Knulli's Anbernic assets omit the vendor prefix used by our RGOS DEVICE id.
case "$DEVICE" in
    anbernic-rg35xx-h) KNULLI_DEVICE=rg35xx-h ;;
    anbernic-rg34xx-sp) KNULLI_DEVICE=rg34xx-sp ;;
    *) KNULLI_DEVICE="$DEVICE" ;;
esac
KNULLI_DEVICE="${KNULLI_DEVICE:-$DEVICE}"
KNULLI_IMG_URL="${KNULLI_IMG_URL:-https://github.com/knulli-cfw/knulli-linux/releases/download/${KNULLI_TAG}/knulli-${KNULLI_SOC}-${KNULLI_DEVICE}-${KNULLI_CODENAME}-${KNULLI_TAG}.img.gz}"
KNULLI_ENV="${KNULLI_ENV:-1}"
BOOT_FS="${BOOT_FS:-raw}"
BOOT_MMC="${BOOT_MMC:-0}"
ROOTFS_FS="${ROOTFS_FS:-squashfs}"
ROOTFS_COMP="${ROOTFS_COMP:-gzip}"
# The Smart Pro S stores the payload in userdata, which is 512 MiB in Knulli's stock table (assemble refuses a
# payload that does not fit it), so it is not limited by the 128 MiB boot-resource partition of the other devices.
if [[ -z "${ROOTFS_MAX:-}" ]]; then
    if [[ "$DEVICE" == trimui-smart-pro-s ]]; then
        ROOTFS_MAX=$((512 * 1024 * 1024))
    else
        ROOTFS_MAX=$((128 * 1024 * 1024))
    fi
fi
BUILDROOT_VERSION="${BUILDROOT_VERSION:-2025.02}"
BUILDROOT_URL="${BUILDROOT_URL:-https://buildroot.org/downloads/buildroot-${BUILDROOT_VERSION}.tar.xz}"
BUILDROOT_SHA256="${BUILDROOT_SHA256:-}"
RA_REF="${RA_REF:-22338939d3c1ba5db24d30a2a9c531f21130c1a9}"
RA_URL="${RA_URL:-https://github.com/libretro/RetroArch.git}"
# Launcher hardware profile (distributions/RGOS/src/common/device.h) and the name the kernel gives the debug UART:
# the A523 BSP calls its UARTs ttyAS<n>, the A133 BSP ttyS<n>.
case "$DEVICE" in
    trimui-smart-pro-s)
        RGOS_DEVICE=tsps; CON_TTY=ttyAS0; PROFILE_MARK=rgosnopadl; PAYLOAD_PART=userdata
        BUILDROOT_DEFCONFIG=rgos_tsps_defconfig
        ;;
    anbernic-rg35xx-h)
        RGOS_DEVICE=rg35xxh; CON_TTY=ttyS0; PROFILE_MARK=rgosnopadl; PAYLOAD_PART=boot-resource
        BUILDROOT_DEFCONFIG=rgos_defconfig
        ;;
    trimui-brick)
        # Same A133/TG5040 board and pad MCUs as the Smart Pro; landscape 1024x768 panel, no analog sticks.
        RGOS_DEVICE=tsb; CON_TTY=ttyS0; PROFILE_MARK=ttyS4; PAYLOAD_PART=boot-resource
        BUILDROOT_DEFCONFIG=rgos_defconfig
        ;;
    anbernic-rg34xx-sp)
        RGOS_DEVICE=rg34xxsp; CON_TTY=ttyS0; PROFILE_MARK=rgosnopadl; PAYLOAD_PART=boot-resource
        BUILDROOT_DEFCONFIG=rgos_defconfig
        ;;
    *)
        RGOS_DEVICE=tsp; CON_TTY=ttyS0; PROFILE_MARK=ttyS4; PAYLOAD_PART=boot-resource
        BUILDROOT_DEFCONFIG=rgos_defconfig
        ;;
esac
RGOS_DEFS="-DRGOS_DEVICE_$(printf '%s' "$RGOS_DEVICE" | tr 'a-z' 'A-Z')"
# console=tty0 last => /dev/console is the handheld's screen; the UART is the other console.
CMDLINE="${CMDLINE:-console=${CON_TTY},115200 console=tty0 loglevel=4 panic=0 rdinit=/init}"
# 1 = keep Knulli's hardware-specific kernel args (minus root/init/console/panic)
CMDLINE_MERGE="${CMDLINE_MERGE:-1}"
WORK="${WORK:-$ROOT/work}"
OUT="${OUT:-$ROOT/out}"

TOOLS="$ROOT/tools"          # our build scripts (in the repo)
GEN="$WORK/gen"              # generated sources (upcase.h)
KNULLI_DIR="$WORK/knulli"    # downloaded, untrusted data
RD_FILE="$WORK/ramdisk.cpio.gz"
PAYLOAD_FILE="$WORK/payload.bin"   # the RG OS partition image (squashfs/ext4), stored raw at the start of the payload partition
ROOTFS="$WORK/rootfs"        # content of the RG OS partition (init, launcher, BusyBox, RetroArch, libs, modules, cores)
BR_SRC="$WORK/buildroot"     # Buildroot source tree
BR_OUT="$WORK/br-out"        # Buildroot output (target/, build/, host/)
EXT="$WORK/br2-external"     # generated BR2_EXTERNAL tree (defconfig + rgos-* packages)
RA_SRC="$WORK/retroarch-src"
FRONTEND_SRC="$WORK/rgos-frontend"   # launcher, cloned from the rgos-frontend repo

log() { printf '\n==> %s\n' "$*"; }
die() { printf 'error: %s\n' "$*" >&2; exit 1; }

check_deps() {
    [[ "$BOOT_FS" == fat || "$BOOT_FS" == raw ]] || die "BOOT_FS must be fat or raw (got '$BOOT_FS')"
    [[ "$BOOT_MMC" =~ ^[0-9]+$ ]] || die "BOOT_MMC must be a number (got '$BOOT_MMC')"
    [[ "$ROOTFS_FS" == squashfs || "$ROOTFS_FS" == ext4 ]] || die "ROOTFS_FS must be squashfs or ext4 (got '$ROOTFS_FS')"
    [[ "$ROOTFS_COMP" =~ ^(gzip|xz|zstd|lzo|lz4)$ ]] || die "ROOTFS_COMP must be gzip, xz, zstd, lzo or lz4 (got '$ROOTFS_COMP')"
    [[ "$ROOTFS_MAX" =~ ^[0-9]+$ ]] || die "ROOTFS_MAX must be a number of bytes (got '$ROOTFS_MAX')"
    local missing=() c
    for c in curl git make python3 gzip sha256sum tar xz gcc g++ patch perl rsync wget cpio unzip bc file readelf od \
             "$([[ "$ROOTFS_FS" == squashfs ]] && echo mksquashfs || echo mkfs.ext4)"; do
        command -v "$c" >/dev/null 2>&1 || missing+=("$c")
    done
    if [[ "$DEVICE" == miniloong-pocket-1 ]]; then
        for c in sfdisk losetup mkfs.vfat mkfs.exfat sudo; do command -v "$c" >/dev/null 2>&1 || missing+=("$c"); done
    fi
    ((${#missing[@]} == 0)) || die "missing tools: ${missing[*]} (Debian/Ubuntu: apt install squashfs-tools e2fsprogs dosfstools exfatprogs fdisk util-linux)"
}

# ---------------------------------------------------------------------------
# sources, generated from here-docs so build.sh stays self-contained
# ---------------------------------------------------------------------------
# ---------------------------------------------------------------------------
# sync_tree <from> <to>: make <to> match <from> by content. Files that did not change are left alone, so
# they keep their old mtime and make/Buildroot's rsync do not see them as modified; changed files get a
# fresh mtime. A plain re-clone would stamp every file "now" and force a full recompile every run.
sync_tree() {
    mkdir -p "$2"
    rsync -rlpc --delete --exclude .git "$1/" "$2/"
}

fetch_sources() {
    log "Fetching the RG OS frontend"
    bash "$ROOT/scripts/fetch-frontend.sh" "$FRONTEND_SRC"
    log "Fetching RetroArch ($RA_REF)"
    local stage="$WORK/retroarch-stage"
    rm -rf "$stage"
    mkdir -p "$stage"
    git -C "$stage" init -q
    git -C "$stage" fetch -q --depth 1 "$RA_URL" "$RA_REF"
    git -C "$stage" checkout -q FETCH_HEAD
    cp "$ROOT/distributions/RGOS/src/retroarch/rgos_gfx.c" "$stage/gfx/drivers/rgos_gfx.c"
    python3 -I "$ROOT/distributions/RGOS/src/retroarch/patch_retroarch.py" "$stage"
    [[ "${FULL_REBUILD:-0}" == 1 ]] && rm -rf "$RA_SRC"
    sync_tree "$stage" "$RA_SRC"
    rm -rf "$stage"
    mkdir -p "$GEN"
    python3 -I "$TOOLS/gen_upcase.py" "$GEN/upcase.h"
}

# Buildroot external tree: defconfig + three small packages. Sources are handed in from build.sh
# (RGOS_SRC, RGOS_GEN, RGOS_RA_SRC) so the pinned, patched RetroArch tree above is what gets built.
write_buildroot_external() {
    log "Copying the Buildroot external tree"
    rm -rf "$EXT"
    cp -r "$ROOT/projects/RGOS/buildroot" "$EXT"
    mkdir -p "$EXT/configs"
    cp "$ROOT/config/buildroot/$BUILDROOT_DEFCONFIG" "$EXT/configs/rgos_defconfig"
    mkdir -p "$EXT/package"
    cp -r "$ROOT/packages/rgos" "$EXT/package/rgos-pkg"
    # Buildroot may not propagate command-line make variables into package recipes.
    # Generate a profile header in the external tree and force-include it at compile time.
    # RGOS_DEFS is a compiler flag (-DNAME), while this file needs a bare macro name.
    # Use a real newline so the generated header is valid C preprocessing input.
    printf '#define %s 1\n' "${RGOS_DEFS#-D}" > "$EXT/device_profile.h"
}

# Everything that makes cached Buildroot output unusable. Buildroot does not track config changes, and
# host/ holds absolute paths, so any difference here means "start from scratch".
buildroot_fingerprint() {
    {
        echo "schema=1 arch=$(uname -m) root=$ROOT"
        echo "buildroot=$BUILDROOT_VERSION defconfig=$BUILDROOT_DEFCONFIG defs=$RGOS_DEFS"
        sha256sum "$ROOT/config/buildroot/$BUILDROOT_DEFCONFIG"
        (cd "$ROOT/projects/RGOS/buildroot" && find . -type f | sort | xargs sha256sum)
    } | sha256sum | cut -d' ' -f1
}

# RetroArch is configured once and then built incrementally; a different pin, patch or configure line
# needs a clean RetroArch build tree.
retroarch_fingerprint() {
    {
        echo "ref=$RA_REF url=$RA_URL"
        sha256sum "$ROOT/distributions/RGOS/src/retroarch/patch_retroarch.py" \
                  "$ROOT/packages/rgos/rgos-retroarch/rgos-retroarch.mk"
    } | sha256sum | cut -d' ' -f1
}

build_buildroot() {
    log "Building the RG OS userland with Buildroot $BUILDROOT_VERSION ($BUILDROOT_DEFCONFIG)"
    local tb="$WORK/dl/buildroot-${BUILDROOT_VERSION}.tar.xz"
    mkdir -p "$WORK/dl"
    [[ -s "$tb" ]] || curl -fL --retry 3 -o "$tb" "$BUILDROOT_URL"
    if [[ -n "$BUILDROOT_SHA256" ]]; then
        echo "$BUILDROOT_SHA256  $tb" | sha256sum -c - || die "Buildroot tarball checksum mismatch"
    fi

    local fp ra_fp incremental=0 stale_ra=0
    fp="$(buildroot_fingerprint)"
    ra_fp="$(retroarch_fingerprint)"
    if [[ "${FULL_REBUILD:-0}" == 1 ]]; then
        log "FULL_REBUILD=1: discarding cached Buildroot output"
    elif [[ -f "$BR_OUT/.rgos-fingerprint" && -f "$BR_OUT/.config" && "$(cat "$BR_OUT/.rgos-fingerprint")" == "$fp" ]]; then
        incremental=1
        [[ "$(cat "$BR_OUT/.rgos-ra-fingerprint" 2>/dev/null || true)" == "$ra_fp" ]] || stale_ra=1
        log "Reusing cached Buildroot output: incremental build"
    elif [[ -d "$BR_OUT" ]]; then
        log "Cached Buildroot output does not match this configuration: full build"
    fi
    ((incremental)) || rm -rf "$BR_OUT"
    mkdir -p "$BR_OUT"
    echo "$fp" > "$BR_OUT/.rgos-fingerprint"
    echo "$ra_fp" > "$BR_OUT/.rgos-ra-fingerprint"

    # The Buildroot source tree is cheap to unpack; the build state lives in $BR_OUT.
    rm -rf "$BR_SRC"
    mkdir -p "$BR_SRC"
    tar -xf "$tb" -C "$BR_SRC" --strip-components=1
    export BR2_DL_DIR="${BR2_DL_DIR:-$WORK/dl}"
    local args=(-C "$BR_SRC" "O=$BR_OUT" "BR2_EXTERNAL=$EXT"
                "RGOS_SRC=$ROOT/distributions/RGOS/src" "RGOS_FRONTEND_SRC=$FRONTEND_SRC" "RGOS_GEN=$GEN" "RGOS_RA_SRC=$RA_SRC"
                "RGOS_DEFS=$RGOS_DEFS")
    make "${args[@]}" rgos_defconfig
    if ((incremental)); then
        # Buildroot rsyncs a local-source package once and never looks at it again, so edits to our own
        # packages would be ignored. "-rebuild" re-runs that rsync (only changed files are copied, so make
        # only recompiles those) and the build + install steps. The four RG OS packages are cheap to
        # re-link; every third-party package (toolchain, openssl, curl, wpa_supplicant, ...) is reused.
        ((stale_ra)) && make "${args[@]}" rgos-retroarch-dirclean
        local pkg
        for pkg in rgos-init rgos-stage1 rgos-launcher rgos-retroarch; do
            make "${args[@]}" "${pkg}-rebuild"
        done
    fi
    make "${args[@]}"
    local f
    for f in opt/rgos/init opt/rgos/update-screen opt/rgos/stage1 opt/rgos/bin/rgos-launcher opt/rgos/bin/retroarch opt/rgos/etc/retroarch.cfg; do
        [[ -f "$BR_OUT/target/$f" ]] || die "Buildroot did not produce target/$f"
    done
    file_is_aarch64 "$BR_OUT/target/opt/rgos/bin/retroarch" || die "RetroArch was not built for aarch64"
}

file_is_aarch64() {   # ELF e_machine at offset 18 = 0xB7 (183) for AArch64
    [[ "$(od -An -tx1 -j18 -N1 "$1" | tr -d ' \n')" == b7 ]]
}

# Copy the given shared libraries (and, recursively, the libraries they need) from Buildroot's target tree
# into the payload's /lib. Libraries that are already staged are skipped. libgcc_s is optional because the
# toolchain may not ship it separately; everything else missing is a build failure, because a core that
# cannot resolve a library fails at launch with "cannot open shared object file".
stage_libs() {
    local T="$1"; shift
    local -a queue=("$@")
    local lib path sub
    while ((${#queue[@]} > 0)); do
        lib="${queue[0]}"; queue=("${queue[@]:1}")
        [[ -n "$lib" && ! -e "$ROOTFS/lib/$lib" ]] || continue
        path="$(find -L "$T/lib" "$T/usr/lib" "$T/lib64" -maxdepth 1 -name "$lib" 2>/dev/null | head -n1 || true)"
        if [[ -n "$path" ]]; then
            cp -L "$path" "$ROOTFS/lib/$lib"
            sub="$(readelf -d "$path" 2>/dev/null | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p' || true)"
            # shellcheck disable=SC2206
            [[ -z "$sub" ]] || queue+=($sub)
        elif [[ "$lib" != libgcc_s.so.1 ]]; then
            die "runtime library $lib not found in Buildroot's target tree"
        fi
    done
}

stage_rootfs() {
    log "Staging the payload from Buildroot's target tree"
    local T="$BR_OUT/target"
    rm -rf "$ROOTFS"
    mkdir -p "$ROOTFS/bin" "$ROOTFS/lib" "$ROOTFS/etc"
    cp "$T/opt/rgos/bin/retroarch" "$ROOTFS/bin/retroarch"
    # Wi-Fi + core download tools used by the launcher (Settings > Connectivity): they run from the payload
    local tool tp
    for tool in wpa_supplicant wpa_cli dhcpcd curl unzip; do
        tp="$(find "$T/usr/sbin" "$T/usr/bin" "$T/sbin" "$T/bin" -maxdepth 1 -name "$tool" 2>/dev/null | head -n1 || true)"
        [[ -n "$tp" ]] || die "Buildroot did not build $tool (needed for Wi-Fi / core download)"
        cp -L "$tp" "$ROOTFS/bin/$tool"
    done
    mkdir -p "$ROOTFS/etc/ssl/certs"
    [[ -f "$T/etc/ssl/certs/ca-certificates.crt" ]] || die "no CA bundle in Buildroot's target tree (BR2_PACKAGE_CA_CERTIFICATES)"
    cp -L "$T/etc/ssl/certs/ca-certificates.crt" "$ROOTFS/etc/ssl/certs/"
    cp "$T/opt/rgos/etc/retroarch.cfg" "$ROOTFS/etc/retroarch.cfg"
    if [[ "$RGOS_DEVICE" == rg35xxh || "$RGOS_DEVICE" == rg34xxsp ]]; then
        # The Anbernic H700 devices use Nintendo-labelled face buttons: A right, B bottom,
        # X top, Y left. Do not apply this override to either TrimUI target.
        cp "$ROOT/distributions/RGOS/src/retroarch/retroarch-rg35xxh.cfg" "$ROOTFS/etc/retroarch.cfg"
    fi
    # shared libraries: everything the binaries need (glibc only), plus the dynamic loader
    local need lib path
    need="$(readelf -d "$ROOTFS"/bin/* |
            sed -n 's/.*Shared library: \[\(.*\)\]/\1/p' | sort -u)"
    # prebuilt cores need the C/C++ runtime, whether RetroArch links it or not
    need="$need"$'\n'"libstdc++.so.6"$'\n'"libm.so.6"$'\n'"libdl.so.2"$'\n'"libpthread.so.0"$'\n'"librt.so.1"
    need="$need"$'\n'"ld-linux-aarch64.so.1"$'\n'"libgcc_s.so.1"
    # libgomp (OpenMP) is needed by Flycast and other multithreaded cores; RetroArch itself does not link it
    need="$need"$'\n'"libgomp.so.1"
    # shellcheck disable=SC2086
    stage_libs "$T" $need
    stage_system "$T"
    ls -l "$ROOTFS/bin" "$ROOTFS/lib"
}

# The parts that used to be in the boot ramdisk: the real /init, the launcher, BusyBox (+ applet links), the updater
# and Knulli's kernel modules. They now live in the RG OS partition image, next to RetroArch.
stage_system() {
    local T="$1"
    mkdir -p "$ROOTFS/sbin"
    cp "$T/opt/rgos/init" "$ROOTFS/init"
    chmod 0755 "$ROOTFS/init"
    : > "$ROOTFS/.rgosfs"        # stage 1 refuses a partition without this marker
    cp "$T/opt/rgos/bin/rgos-launcher" "$ROOTFS/bin/rgos-launcher"
    sed -e "s|@DEVICE@|$DEVICE|g" -e "s|@PAYLOAD_PART@|$PAYLOAD_PART|g" \
        -e "s|@BOOT_FS@|$BOOT_FS|g" "$ROOT/distributions/RGOS/src/init/rgos-update.sh.in" > "$ROOTFS/sbin/rgos-update"
    chmod 0755 "$ROOTFS/sbin/rgos-update"
    cp "$T/opt/rgos/update-screen" "$ROOTFS/sbin/rgos-update-screen"
    chmod 0755 "$ROOTFS/sbin/rgos-update-screen"
    [[ -x "$T/bin/busybox" ]] || die "Buildroot BusyBox is missing; required for boot-time updates"
    # Keep BusyBox static: the updater runs a RAM copy of it while it overwrites the partition it came from.
    if readelf -l "$T/bin/busybox" 2>/dev/null | grep -q 'Requesting program interpreter'; then
        die "Buildroot BusyBox is dynamically linked; the updater needs a static one (see projects/RGOS/buildroot/busybox.fragment)"
    fi
    cp -L "$T/bin/busybox" "$ROOTFS/bin/busybox"
    local applet
    for applet in sh sed head mount tar sha256sum find sort dd sync umount reboot \
                  mkdir rm mv basename cp sleep date ln wc cat od df ls zcat; do
        ln -sf busybox "$ROOTFS/bin/$applet"
    done
    ln -sf ../bin/busybox "$ROOTFS/sbin/reboot"
    # Knulli's own kernel modules (display, input, ...): /init loads whatever is in /lib/modules
    local kargs=()
    if [[ -n "${KMODS_DIR:-}" ]]; then
        local d
        for d in $KMODS_DIR; do kargs+=(--extra-dir "$d"); done    # space separated list allowed
    fi
    # GPU stack (tools/grab_gpu.sh): its kernel modules ride along with Knulli's, /init loads them in dependency order
    local gpu_on=0
    if [[ -n "${GPU_DIR:-}" ]]; then
        if [[ "$RGOS_DEVICE" == tsp || "$RGOS_DEVICE" == tsb ]]; then
            [[ -f "$GPU_DIR/lib/libEGL.so.1" || -e "$GPU_DIR/lib/libEGL.so" ]] || die "GPU_DIR=$GPU_DIR has no lib/libEGL.so (run tools/grab_gpu.sh)"
            gpu_on=1; kargs+=(--extra-dir "$GPU_DIR/modules")
        else
            echo "warning: GPU_DIR is only used on the Smart Pro / Brick (PowerVR); ignored for $DEVICE" >&2
        fi
    fi
    if [[ "$DEVICE" == miniloong-pocket-1 ]]; then
        echo "MiniLoong: no standalone KNULLI rootfs/kernel-module bundle was supplied; using kernel built-ins only." >&2
    else
        python3 -I "$TOOLS/knulli_tool.py" kmods --knulli-dir "$KNULLI_DIR" --output "$ROOTFS" "${kargs[@]}"
    fi
    if ((gpu_on)); then
        mkdir -p "$ROOTFS/lib" "$ROOTFS/etc"
        cp -a "$GPU_DIR/lib/." "$ROOTFS/lib/"
        [[ -f "$GPU_DIR/etc/powervr.ini" ]] && cp "$GPU_DIR/etc/powervr.ini" "$ROOTFS/etc/powervr.ini"
        echo "GPU stack staged: $(ls "$GPU_DIR/lib" | wc -l) libraries, $(ls "$GPU_DIR/modules"/*.ko* 2>/dev/null | wc -l) modules ($(du -sk "$GPU_DIR" | cut -f1) KiB)"
    else
        echo "note: no GPU stack in this image (GPU_DIR unset): Flycast and other GLES cores will not start. See docs/building/BUILDING.md" >&2
    fi
    if [[ ( "$RGOS_DEVICE" == tsp || "$RGOS_DEVICE" == tsb ) && ! -f "$ROOTFS/lib/modules/xradio_wlan_tsp.ko" ]]; then
        echo "warning: no xradio_wlan_tsp.ko in the image: Wi-Fi will say 'No Wi-Fi driver loaded' on this build." >&2
        echo "         Knulli keeps the Smart Pro's XR829 Wi-Fi driver in its root file system, not in its ramdisk. Get it with" >&2
        echo "           sudo DEVICE=trimui-smart-pro tools/grab_kmods.sh <knulli-a133-trimui-smart-pro .img> kmods" >&2
        echo "         and rebuild with KMODS_DIR=\$PWD/kmods (the CI workflow does this by default)." >&2
    fi
    chmod -R a+rX "$ROOTFS"
}

stage_cores() {
    if [[ "${PREINSTALL_CORES:-1}" != 1 ]]; then
        echo "PREINSTALL_CORES=0: no cores in the image" >&2
        return 0
    fi
    log "Downloading the libretro buildbot cores (preinstalled on the first launch)"
    local base="${CORES_URL:-https://buildbot.libretro.com/nightly/linux/aarch64/latest/}"
    [[ "$base" == */ ]] || base="$base/"
    local cache="$WORK/cores-dl" out="$ROOTFS/cores-pre"   # not under dl/: nightly cores are always re-downloaded
    rm -rf "$cache" "$out"
    mkdir -p "$cache" "$out"

    # Keep this list derived from the launcher's CORES[] table so package names cannot
    # drift from the launcher's installer. Missing packages are build failures,
    # never warnings that silently produce a partially working release.
    local -a cores=()
    mapfile -t cores < <(tr -d '\r' < "$FRONTEND_SRC/launcher.c" |
                         sed -n 's/^[[:space:]]*{"\([a-z0-9_]*_libretro\.so\)", ".*/\1/p' | sort -u)
    ((${#cores[@]} > 0)) || die "no cores found in the launcher's CORES[] table"

    local c hdr
    for c in "${cores[@]}"; do
        if ! curl -fLsS --retry 3 --retry-all-errors --connect-timeout 30 \
                -o "$cache/$c.zip" "$base$c.zip"; then
            die "required core $c is unavailable at $base$c.zip; fix the core name/source before releasing"
        fi
        if ! unzip -tqq "$cache/$c.zip" >/dev/null 2>&1; then
            die "required core package $c.zip is not a valid ZIP archive"
        fi
        hdr="$(unzip -p "$cache/$c.zip" "$c" 2>/dev/null | head -c 20 | od -An -tx1 | tr -d ' \n' || true)"
        if [[ "${hdr:0:8}" != 7f454c46 || "${hdr:8:2}" != 02 || "${hdr:36:2}" != b7 ]]; then
            die "required core $c is not a 64-bit AArch64 ELF shared object"
        fi
        # Make sure every shared library the core links against is in the payload's /lib
        # (e.g. flycast needs libgomp.so.1). Cores are only checked here, not at runtime.
        unzip -p "$cache/$c.zip" "$c" > "$cache/$c"
        local -a core_needs=()
        mapfile -t core_needs < <(readelf -d "$cache/$c" | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p')
        stage_libs "$BR_OUT/target" "${core_needs[@]}"
        local n
        for n in "${core_needs[@]}"; do
            [[ -e "$ROOTFS/lib/$n" ]] || die "core $c needs $n, which is not in the payload"
        done
    done

    # Never drop a core to make the image appear successful: build_payload fails with the exact sizes
    # when the RG OS partition image does not fit ROOTFS_MAX.
    local used=0 sz
    while read -r sz c; do
        c="${c##*/}"
        cp "$cache/$c" "$out/$c"
        used=$((used + sz))
    done < <(stat -c '%s %n' "$cache"/*.zip | sort -n)
    local installed
    installed="$(find "$out" -maxdepth 1 -type f -name '*.zip' | wc -l)"
    [[ "$installed" -eq "${#cores[@]}" ]] || die "core staging incomplete: staged $installed of ${#cores[@]} required packages"
    echo "preinstalled cores: $installed/${#cores[@]} packages, $used B"
    # Flycast: the buildbot core is a desktop-GL/Vulkan build that cannot use the GPU stack; swap in Knulli's GLES build when grab_gpu.sh found it
    if [[ -n "${GPU_DIR:-}" && -f "$GPU_DIR/cores/flycast_libretro.so" && -f "$out/flycast_libretro.so.zip" ]]; then
        python3 - "$GPU_DIR/cores/flycast_libretro.so" "$out/flycast_libretro.so.zip" <<'PYZIP'
import sys, zipfile
with zipfile.ZipFile(sys.argv[2], "w", zipfile.ZIP_DEFLATED) as z: z.write(sys.argv[1], "flycast_libretro.so")
PYZIP
        echo "flycast_libretro.so: using Knulli's GLES build from GPU_DIR"
    fi
}

build_ramdisk() {
    log "Packing the stage-1 ramdisk (rgos-stage1 only; the rest is in the RG OS partition image)"
    local st1="$BR_OUT/target/opt/rgos/stage1"
    [[ -x "$st1" ]] || die "Buildroot did not build rgos-stage1"
    # The ramdisk carries no libc, so stage 1 has to be statically linked (rgos-stage1.mk).
    if readelf -l "$st1" 2>/dev/null | grep -q 'Requesting program interpreter'; then
        die "rgos-stage1 is dynamically linked; the ramdisk has no C library"
    fi
    cp "$st1" "$WORK/init"
    local rdx="$WORK/ramdisk-extra"
    rm -rf "$rdx"
    mkdir -p "$rdx/rgos"         # mount point of the RG OS partition
    # Boot-critical modules (SD host, file systems, display) that Knulli's own ramdisk loads: stage 1 needs them
    # before it can see the payload partition. Only Knulli's ramdisk copies, no firmware, under /kmods (not /lib).
    if [[ "${KMODS_STAGE1:-1}" == 1 && "$DEVICE" == trimui-smart-pro-s ]]; then
        local ktmp="$WORK/kmods-stage1"
        rm -rf "$ktmp"; mkdir -p "$ktmp"
        python3 -I "$TOOLS/knulli_tool.py" kmods --knulli-dir "$KNULLI_DIR" --output "$ktmp" || true
        if [[ -d "$ktmp/lib/modules" ]]; then
            mv "$ktmp/lib/modules" "$rdx/kmods"
        fi
    fi
    python3 -I "$TOOLS/knulli_tool.py" cpio --init "$WORK/init" --extra "$rdx" --output "$RD_FILE"
    log "Size report (boot.img only carries the kernel + this ramdisk)"
    ls -l "$RD_FILE" | awk '{printf "%10d  %s\n", $5, $NF}'
    if (( $(stat -c %s "$RD_FILE") > 2000000 )); then
        echo "warning: the stage-1 ramdisk is unexpectedly large ($(stat -c %s "$RD_FILE") B)" >&2
    fi
}

# The RG OS partition image: the whole ROOTFS tree as a read-only squashfs (default) or ext4 file system.
build_payload() {
    log "Building the RG OS partition image ($ROOTFS_FS) from $ROOTFS"
    rm -f "$PAYLOAD_FILE"
    case "$ROOTFS_FS" in
        squashfs)
            mksquashfs "$ROOTFS" "$PAYLOAD_FILE" -noappend -all-root -no-xattrs -no-progress \
                -comp "$ROOTFS_COMP" -b 131072 >/dev/null
            [[ "$(head -c4 "$PAYLOAD_FILE")" == hsqs ]] || die "mksquashfs did not produce a squashfs image"
            ;;
        ext4)
            # no journal: the partition is mounted read-only and must mount cleanly after any power loss
            local need kib
            need="$(du -sb "$ROOTFS" | cut -f1)"
            kib=$(( (need + need / 8 + 16 * 1024 * 1024 + 1048575) / 1048576 * 1024 ))
            truncate -s "${kib}K" "$PAYLOAD_FILE"
            mkfs.ext4 -q -F -L rgosfs -m 0 -O ^has_journal -E root_owner=0:0 -d "$ROOTFS" "$PAYLOAD_FILE" \
                || die "mkfs.ext4 failed (needs e2fsprogs >= 1.43 for -d)"
            [[ "$(od -An -tx1 -j1080 -N2 "$PAYLOAD_FILE" | tr -d ' \n')" == 53ef ]] || die "mkfs.ext4 did not produce an ext4 image"
            ;;
    esac
    local sz
    sz="$(stat -c %s "$PAYLOAD_FILE")"
    if (( sz > ROOTFS_MAX )); then
        die "the RG OS partition image is $sz B but only $ROOTFS_MAX B fit the partition (ROOTFS_FS=$ROOTFS_FS, tree $(du -sb "$ROOTFS" | cut -f1) B). Use ROOTFS_FS=squashfs, ROOTFS_COMP=xz, a smaller KMODS_DIR firmware set, or PREINSTALL_CORES=0"
    fi
    echo "RG OS partition image: $sz B of $ROOTFS_MAX B ($((sz * 100 / ROOTFS_MAX)) %)"
}

fetch_knulli() {
    log "Fetching boot files from Knulli image: $KNULLI_IMG_URL"
    rm -rf "$KNULLI_DIR"
    local try rc
    for try in 1 2 3; do
        rc=0
        python3 -I "$TOOLS/knulli_tool.py" fetch --url "$KNULLI_IMG_URL" \
            --outdir "$KNULLI_DIR" --env "$KNULLI_ENV" || rc=$?
        ((rc == 0)) && return 0
        # Exit code 2 = image layout not understood: deterministic, don't retry.
        if ((rc == 2)); then
            die "Knulli image layout not understood (see diagnostics above)"
        fi
        echo "fetch attempt $try failed (rc=$rc)" >&2
        sleep $((try * 5))
    done
    die "could not extract boot files from the Knulli image (is DEVICE/KNULLI_TAG right?)"
}

assemble_image() {
    if [[ "$DEVICE" == miniloong-pocket-1 ]]; then
        log "Assembling experimental RK3566 GPT SD image from supplied KNULLI boot assets"
        mkdir -p "$OUT"
        bash "$TOOLS/assemble_miniloong_image.sh" "$PAYLOAD_FILE" "$OUT"
        return
    fi
    log "Repacking boot.img and assembling SD card image"
    mkdir -p "$OUT"
    python3 -I "$TOOLS/knulli_tool.py" repack \
        --input "$KNULLI_DIR/boot.img" \
        --ramdisk "$RD_FILE" \
        --cmdline "$CMDLINE" --merge-cmdline "$CMDLINE_MERGE" \
        --output "$OUT/boot.img"
    local img="$OUT/RG OS-${DEVICE}.img"
    python3 -I "$TOOLS/knulli_tool.py" assemble \
        --knulli-dir "$KNULLI_DIR" --boot "$OUT/boot.img" --output "$img" \
        --boot-fs "$BOOT_FS" --mmc-dev "$BOOT_MMC" --payload "$PAYLOAD_FILE" \
        --payload-part "$PAYLOAD_PART" --ramdisk "$RD_FILE" \
        --compact "${COMPACT_LAYOUT:-0}" \
        --tsp-layout "${TSP_LAYOUT:-0}"
    gzip -f -6 "$img"
    # A device-specific in-place update archive. Place it in SHARE/update/ and reboot.
    local update_dir="$OUT/update-package"
    rm -rf "$update_dir"; mkdir -p "$update_dir"
    cp "$OUT/boot.img" "$update_dir/boot.img"
    cp "$PAYLOAD_FILE" "$update_dir/payload.bin"
    cat > "$update_dir/update.conf" <<EOF
DEVICE="$DEVICE"
BOOT_FS="$BOOT_FS"
PAYLOAD_PART="$PAYLOAD_PART"
EOF
    (cd "$update_dir" && sha256sum boot.img payload.bin update.conf > SHA256SUMS)
    tar -C "$update_dir" -cf "$OUT/RGOS-${DEVICE}.tar" boot.img payload.bin update.conf SHA256SUMS
    rm -rf "$update_dir"
    (cd "$OUT" && sha256sum -- *.img.gz *.tar boot.img > SHA256SUMS)
    log "Done. Artifacts in $OUT:"
    ls -lh "$OUT"
    echo
    echo "Flash with: gzip -dc $OUT/RG OS-${DEVICE}.img.gz | sudo dd of=/dev/sdX bs=4M conv=fsync status=progress"
}

device_notice() {
    log "Device $DEVICE: launcher profile '$RGOS_DEVICE', Knulli SoC '$KNULLI_SOC', console $CON_TTY"
    if [[ "$RGOS_DEVICE" == rg35xxh ]]; then
        cat >&2 <<'EOT'
note: RG35XX H support uses the KNULLI H700 kernel/boot chain and Linux evdev input. It is an
      initial integration and must be validated on the target hardware (including the panel revision).
EOT
    elif [[ "$RGOS_DEVICE" == rg34xxsp ]]; then
        cat >&2 <<'EOT'
note: RG34XX-SP support uses the KNULLI H700 kernel/boot chain (knulli-h700-rg34xx-sp asset) and Linux
      evdev input; closing the lid (SW_LID) suspends like the power key. It is an initial integration
      and must be validated on the target hardware; see distributions/RGOS/docs/devices/ANBERNIC_RG34XX_SP.md.
EOT
    elif [[ "$RGOS_DEVICE" == tsb ]]; then
        cat >&2 <<'EOT'
note: the TrimUI Brick is built from the Smart Pro's A133 boot chain (knulli-a133-trimui-brick asset) with the
      'tsb' launcher profile: 1024x768 landscape panel, no analog sticks (stick decoder off, stick settings
      hidden, button mapper without stick steps). This is an initial integration and must be validated on the
      device; see distributions/RGOS/docs/devices/TRIMUI_BRICK.md.
EOT
    elif [[ "$RGOS_DEVICE" == miniloong ]]; then
        cat >&2 <<'EOT'
note: MiniLoong Pocket 1 uses the supplied RK3566 KNULLI kernel, DTB, U-Boot FIT and resource image.
      The generated SD layout is experimental: this bundle does not include idbloader.img or a verified
      factory GPT. A successful build is not proof of bootability; validate on recoverable SD hardware.
EOT
    elif [[ "$RGOS_DEVICE" == tsps ]]; then
        cat >&2 <<'EOT'
note: the Smart Pro S is built as a separate A523/Cortex-A55 target. The launcher prefers kernel evdev input,
      trusts the reported framebuffer geometry, and does not drive an unverified GPIO. The KNULLI vendor kernel
      and device tree are retained for the boot path. This build still requires validation on a real device;
      see distributions/RGOS/docs/TRIMUI_SMART_PRO_S.md for diagnostics and optional UART overrides.
EOT
    fi
}

main() {
    check_deps
    device_notice
    fetch_sources
    # Validate and stage the vendor boot image before the expensive Buildroot compile.
    # A missing release asset should fail early instead of wasting the full build.
    if [[ "$DEVICE" != miniloong-pocket-1 ]]; then fetch_knulli; fi
    write_buildroot_external
    build_buildroot
    stage_rootfs
    stage_cores
    build_ramdisk
    build_payload
    assemble_image
}

main "$@"
