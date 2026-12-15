#!/usr/bin/env bash
# grab_kmods.sh - copy the kernel modules out of a Knulli card/image so that RG OS can load the display driver.
#
#   sudo tools/grab_kmods.sh <knulli.img | /dev/sdX> <output dir>
#   KMODS_DIR=<output dir> DEVICE=trimui-smart-pro-s ./build.sh
#
# Knulli's root file system is a squashfs file on its big first FAT/ext partition. On the Smart Pro S the
# display stack is probably built as modules that live there, not in the ramdisk, so RG OS needs its own copy.
# Linux only; needs: losetup, mount, find, and `unsquashfs` (apt install squashfs-tools).
#
# Which modules/firmware are copied:
#   DEVICE=trimui-smart-pro   only the Allwinner XR829 Wi-Fi driver (xradio_*_tsp.ko, in Knulli's load order) and its
#                             firmware. The Smart Pro's boot partition is a fixed 15 MiB, so the whole 49 MiB module tree
#                             does not fit, and the GPU/camera modules in it are not wanted anyway.
#   anything else             every module (and the common Wi-Fi/BT firmware) found, as before.
#   KMODS_KEEP="a.ko b.ko"    override: copy only these modules, in this load order (names, no paths)
#   FW_KEEP="fw_x.bin dir*"   override: copy only these firmware files/dirs (shell globs, relative to lib/firmware)
#   USB_WIFI=1                add drivers (and firmware) for common OTG USB Wi-Fi dongles (Realtek rtl8xxxu/8188eu/8821cu/
#                             88x2bu/8812au/8192eu, MediaTek mt7601u/mt76x*u, Ralink rt2800usb, Atheros ath9k_htc/carl9170)
#                             that exist in Knulli's module tree, with their dependencies. Off by default on the Smart Pro/
#                             Brick because the 15 MiB boot partition is tight; names missing from the tree are skipped.
#                             USB_WIFI_KMODS="a.ko b.ko" and USB_WIFI_FW="glob ..." override the lists.
#   KMODS_VER=4.9.191         which /lib/modules/<version> to use (default: the first one; the Knulli A133 root file
#                             system also carries 4.9.191_v90s, which belongs to the Powkiddy V90S)
# Checked against knulli-a133-trimui-smart-pro-scarab-20260511 (root fs = boot/knulli, a squashfs holding
# lib/modules/4.9.191 and lib/firmware). Not run against the S image. If it reports nothing, run it with DEBUG=1.
set -euo pipefail
src="${1:?usage: $0 <knulli.img|/dev/sdX> <output dir>}"; out="${2:?usage: $0 <knulli.img|/dev/sdX> <output dir>}"
[[ $EUID -eq 0 ]] || { echo "run as root (needs losetup/mount)" >&2; exit 1; }
command -v unsquashfs >/dev/null || { echo "need unsquashfs (apt install squashfs-tools)" >&2; exit 1; }
# per-device default: the Smart Pro and Brick (A133, same TG5040 board) have the XR829 Wi-Fi chip; Knulli loads these three, in this order, on it
if [[ -z "${KMODS_KEEP:-}" && "${DEVICE:-}" == trimui-smart-pro || "${DEVICE:-}" == trimui-brick ]]; then
    KMODS_KEEP="xradio_mac_tsp.ko xradio_core_tsp.ko xradio_wlan_tsp.ko"
    [[ -n "${FW_KEEP:-}" ]] || FW_KEEP="boot_xr829.bin fw_xr829.bin etf_xr829.bin sdd_xr829.bin"   # the driver also opens sdd_xr829.bin: without it xradio_wlan init fails with ENOENT
fi
# H700 (RG35XX-H / RG34XX-SP): Knulli's whole module tree is far bigger than the boot partition's ramdisk budget (build.sh then
# threw ALL modules and firmware away: "No Wi-Fi driver in this image"). Copy only the Wi-Fi/rfkill stack (+ its modules.dep
# dependencies) and the Realtek firmware. KMODS_ALL=1 restores the old copy-everything behaviour.
# Only the SDIO radio drivers (RTL8821CS on the RG35XX-H/RG34XX-SP; Knulli's S03modules insmods just 8821cs.ko). The old pattern
# (^rtw|^rtl|^8[0-9]{3}|...) also pulled in every USB dongle driver (rtlwifi, rtl8192cu, 8812au, 8188eu: ~21 MB, ~6.4 MB gzipped),
# which blew the 3.3 MB ramdisk budget, so build.sh dropped ALL modules. 8821cs.ko alone is ~1 MB gzipped. It has no module
# dependencies (cfg80211/rfkill are built into the kernel) and embeds its firmware. USB dongles: use USB_WIFI=1 / WIFI_RE=... instead.
WIFI_RE="${WIFI_RE:-^(8[0-9]{3}[a-z]?s|cfg80211|mac80211|libarc4|rfkill|sunxi[-_]?wlan|bcmdhd|aic8800|xradio)}"
WIFI_ONLY=""
if [[ -z "${KMODS_KEEP:-}" && -z "${KMODS_ALL:-}" && ( "${DEVICE:-}" == anbernic-rg35xx-h || "${DEVICE:-}" == anbernic-rg34xx-sp ) ]]; then
    WIFI_ONLY=1
    [[ -n "${FW_KEEP:-}" ]] || FW_KEEP="regulatory.db regulatory.db.p7s"   # 8821cs embeds its Wi-Fi firmware; Knulli names the BT dir rtlbt (not rtl_bt) and BT is not loaded here
fi
KMODS_KEEP="${KMODS_KEEP:-}"; FW_KEEP="${FW_KEEP:-}"
USB_WIFI="${USB_WIFI:-}"
USB_WIFI_KMODS="${USB_WIFI_KMODS:-rtl8xxxu.ko rtl8192cu.ko r8188eu.ko 8188eu.ko 8821cu.ko 88x2bu.ko 8812au.ko 8192eu.ko 8723du.ko mt7601u.ko mt76x0u.ko mt76x2u.ko rt2800usb.ko ath9k_htc.ko carl9170.ko}"
USB_WIFI_FW="${USB_WIFI_FW:-rtlwifi rtl_nic/rtl8* mt7601u.bin mt7610* mt7662* rt2870.bin htc_9271.fw htc_7010.fw ath9k_htc carl9170-1.fw}"
t="$(mktemp -d)"; dev="$src"; loop=""
cleanup() { mountpoint -q "$t/p" 2>/dev/null && umount "$t/p"; [[ -n "$loop" ]] && losetup -d "$loop" || true; rm -rf "$t"; }
trap cleanup EXIT
if [[ -f "$src" ]]; then loop="$(losetup -fP --show "$src")"; dev="$loop"; fi
mkdir -p "$t/p" "$out"
found=0
# copy_wifi_modules <version dir>: modules whose name matches WIFI_RE plus everything modules.dep says they need, deps first
copy_wifi_modules() {
    local dir="$1"
    python3 - "$dir" "$out" "$WIFI_RE" <<'PY'
import os, re, shutil, sys
d, out, rx = sys.argv[1:4]
rx = re.compile(rx)
base = lambda n: re.sub(r"\.(gz|xz)$", "", os.path.basename(n))
paths, dep = {}, {}
for root, _, fs in os.walk(d):
    for f in fs:
        if re.search(r"\.ko(\.gz|\.xz)?$", f): paths[base(f)] = os.path.join(root, f)
dd = next((os.path.join(r, "modules.dep") for r, _, fs in os.walk(d) if "modules.dep" in fs), None)
if dd:
    for l in open(dd, errors="replace"):
        if ":" in l:
            k, _, v = l.partition(":"); dep[base(k.strip())] = [base(x) for x in v.split()]
order = []
def add(m):
    if m in order or m not in paths: return
    for x in dep.get(m, []): add(x)                 # dependencies first
    order.append(m)
for m in sorted(paths):
    if rx.search(m): add(m)
if not order: sys.exit(1)
os.makedirs(out, exist_ok=True)
for m in order: shutil.copy(paths[m], os.path.join(out, os.path.basename(paths[m])))
open(os.path.join(out, "modules.order"), "w").write("\n".join(order) + "\n")
print("Wi-Fi modules (%d): %s" % (len(order), " ".join(order)))
PY
}
# copy_modules <version dir>: everything, or only KMODS_KEEP (in that order; modules.order records it for /init)
copy_modules() {
    local dir="$1" m f
    if [[ -n "$WIFI_ONLY" ]]; then copy_wifi_modules "$dir" && return 0; echo "warning: no Wi-Fi modules matched $WIFI_RE in $dir; copying everything" >&2; fi
    if [[ -z "$KMODS_KEEP" ]]; then cp -r "$dir/." "$out/"; return 0; fi
    : > "$out/modules.order"
    for m in $KMODS_KEEP; do
        f="$(find "$dir" -name "$m" -o -name "$m.gz" -o -name "$m.xz" 2>/dev/null | head -1)"
        if [[ -z "$f" ]]; then echo "warning: $m not found in $dir" >&2; continue; fi
        cp "$f" "$out/"; echo "$m" >> "$out/modules.order"
    done
    [[ -s "$out/modules.order" ]] || { rm -f "$out/modules.order"; return 1; }
    echo "modules (KMODS_KEEP): $(tr '\n' ' ' < "$out/modules.order")"
    copy_usb_wifi_modules "$dir"
}
# copy_usb_wifi_modules <version dir>: USB_WIFI=1 adds the dongle drivers that exist in the tree. Each one is copied
# after its dependencies (from modules.dep), and everything lands in modules.order so /init loads it in that order.
# Loading them at boot is what makes hot-plugging a dongle later work: the USB core binds a registered driver by ID.
copy_usb_wifi_modules() {
    local dir="$1" m f
    [[ -n "$USB_WIFI" ]] || return 0
    [[ -f "$dir/modules.dep" ]] || echo "warning: no modules.dep in $dir: USB Wi-Fi modules are copied without dependencies" >&2
    python3 - "$dir" "$out" $USB_WIFI_KMODS <<'PY'
import os, re, shutil, sys
d, out, want = sys.argv[1], sys.argv[2], sys.argv[3:]
def base(n): return re.sub(r"\.(ko)(\.gz|\.xz)?$", r".ko", os.path.basename(n))
deps, paths = {}, {}
for root, _, files in os.walk(d):
    for f in files:
        if re.search(r"\.ko(\.gz|\.xz)?$", f): paths[base(f)] = os.path.join(root, f)
dep = os.path.join(d, "modules.dep")
if os.path.exists(dep):
    for line in open(dep):
        if ":" in line:
            k, v = line.split(":", 1)
            deps[base(k)] = [base(x) for x in v.split()]
order, seen = [], set(open(os.path.join(out, "modules.order")).read().split()) if os.path.exists(os.path.join(out, "modules.order")) else set()
have = set(seen)
def add(m):
    if m in have or m in order: return
    for x in deps.get(m, []): add(x)
    if m in paths: order.append(m)
    else: print("warning: dependency %s not found in %s" % (m, d), file=sys.stderr)
for m in want:
    if m in paths: add(m)
    else: print("note: USB Wi-Fi module %s not in this kernel's tree, skipped" % m, file=sys.stderr)
with open(os.path.join(out, "modules.order"), "a") as o:
    for m in order:
        shutil.copy(paths[m], out)
        o.write(m + "\n")
print("USB Wi-Fi modules: %s" % (" ".join(order) or "(none of the dongle drivers exist in this tree)"))
PY
    return 0
}
# copy_firmware <lib/firmware dir>: the common Wi-Fi/BT blobs, or only FW_KEEP
copy_firmware() {
    local src="$1" f
    mkdir -p "$out/firmware"
    if [[ -n "$FW_KEEP" ]]; then
        [[ -n "$USB_WIFI" ]] && FW_KEEP="$FW_KEEP $USB_WIFI_FW"      # dongle firmware; names that do not exist only warn
        for f in $FW_KEEP; do
            # shellcheck disable=SC2086
            ( cd "$src" && for g in $f; do [[ -e "$g" ]] && cp -rL --parents "$g" "$out/firmware/" || echo "warning: firmware $g not found" >&2; done )
        done
    elif [[ -n "${FW_ALL:-}" ]]; then cp -r "$src/." "$out/firmware/"
    else
        for f in "$src"/*; do
            case "$(basename "$f")" in
                rtlwifi|rtw88|rtw89|rtl_bt|rtl_nic|brcm|cypress|ath*|mediatek|mrvl|aic8800*|aic*|xr*|uwe*|*regulatory*|*.bin|*.hcd|*.txt|*.ini|*.cfg) cp -r "$f" "$out/firmware/" ;;
            esac
        done
    fi
    echo "firmware: $(find "$out/firmware" -type f | wc -l) files (FW_ALL=1 copies everything)"
}
# fetch_sdd <squashfs>: the XR829 driver opens /lib/firmware/sdd_xr829.bin. Knulli may keep it outside lib/firmware
# (or only as a symlink), so when it was not copied above look for it anywhere in the image and copy it in.
fetch_sdd() {
    local sq="$1" rel tgt
    [[ "$FW_KEEP" == *xr829* ]] || return 0
    [[ -e "$out/firmware/sdd_xr829.bin" ]] && return 0
    rel="$(unsquashfs -l "$sq" 2>/dev/null | sed -En 's|^squashfs-root/||; /(^|\/)sdd_xr829\.bin$/{p;q}' )"
    [[ -n "$rel" ]] || { echo "warning: sdd_xr829.bin not found anywhere in $sq (Wi-Fi will not work)" >&2; return 0; }
    rm -rf "$t/sdd"; unsquashfs -n -d "$t/sdd" "$sq" "$rel" >/dev/null 2>&1 || true
    if [[ -L "$t/sdd/$rel" ]]; then      # symlink: extract what it points at, then copy that
        tgt="$(readlink "$t/sdd/$rel")"
        [[ "$tgt" == /* ]] || tgt="$(dirname "$rel")/$tgt"
        tgt="$(realpath -m --relative-to=/ "/$tgt")"
        unsquashfs -n -d "$t/sdd" "$sq" "$tgt" >/dev/null 2>&1 || true
        rel="$tgt"
    fi
    if [[ -f "$t/sdd/$rel" ]]; then
        mkdir -p "$out/firmware"; cp -L "$t/sdd/$rel" "$out/firmware/sdd_xr829.bin"
        echo "firmware: sdd_xr829.bin taken from $rel"
    else
        echo "warning: could not extract sdd_xr829.bin ($rel) from $sq (Wi-Fi will not work)" >&2
    fi
    rm -rf "$t/sdd"
}
for part in "${dev}"p[0-9]* "${dev}"[0-9]*; do
    [[ -b "$part" ]] || continue
    mount -o ro "$part" "$t/p" 2>/dev/null || continue
    [[ -n "${DEBUG:-}" ]] && { echo "== $part"; ls "$t/p" | head -20; }
    # 1) modules lying around in plain files
    if mods="$(find "$t/p" -type d -path '*lib/modules/*' -name 'kernel' 2>/dev/null | head -1)" && [[ -n "$mods" ]]; then
        copy_modules "$(dirname "$mods")" && found=1
    fi
    # 2) modules inside a squashfs (Batocera: boot/batocera, Knulli: boot/knulli): found by its magic, not its name
    while IFS= read -r sq; do
        [[ -n "${DEBUG:-}" ]] && echo "squashfs candidate: $sq"
        # (unsquashfs's -e takes a *file list*, not a path: the paths to extract are plain trailing arguments)
        if unsquashfs -n -d "$t/sq" "$sq" lib/modules >/dev/null 2>&1; then
            ver="${KMODS_VER:-$(ls "$t/sq/lib/modules" 2>/dev/null | sort | head -1)}"
            [[ -n "$ver" && -d "$t/sq/lib/modules/$ver" ]] && { echo "kernel modules: $sq lib/modules/$ver"; copy_modules "$t/sq/lib/modules/$ver" && found=1; }
            rm -rf "$t/sq"
            # firmware for the Wi-Fi / Bluetooth chips (the driver loads fine but finds no radio without it)
            if unsquashfs -n -d "$t/fw" "$sq" lib/firmware >/dev/null 2>&1 && [[ -d "$t/fw/lib/firmware" ]]; then
                copy_firmware "$t/fw/lib/firmware"
            fi
            rm -rf "$t/fw"
            fetch_sdd "$sq"
        fi
    done < <(find "$t/p" -maxdepth 3 -type f -size +1M 2>/dev/null | while IFS= read -r f; do
                 [[ "$(head -c4 "$f" 2>/dev/null)" == hsqs ]] && printf '%s\n' "$f"    # squashfs magic (little endian)
             done)
    umount "$t/p"
    (( found )) && break
done
(( found )) || { echo "no kernel modules found; run again with DEBUG=1 and paste the output" >&2; exit 2; }
n="$(find "$out" -name '*.ko*' | wc -l)"
echo "copied $n modules to $out (modules.dep: $([[ -f "$out/modules.dep" ]] && echo yes || echo no))"
echo "now: KMODS_DIR=$out DEVICE=${DEVICE:-trimui-smart-pro-s} ./build.sh"
