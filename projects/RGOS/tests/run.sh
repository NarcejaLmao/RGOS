#!/usr/bin/env bash
# Host tests (no hardware, no Buildroot): launcher device profiles + the RetroArch fb driver.
set -euo pipefail
cd "$(dirname "$0")/../../.."
python3 projects/RGOS/tests/test_ramdisk_symlinks.py
python3 projects/RGOS/tests/test_boot_logs.py
python3 projects/RGOS/tests/test_gpu.py
python3 projects/RGOS/tests/test_updater.py
bash scripts/fetch-frontend.sh work/rgos-frontend   # launcher tests run against the rgos-frontend repo
echo "== RG OS squashfs/ext4 partition + stage-1 loader =="
python3 projects/RGOS/tests/test_rootfs.py || rc_rootfs=1
python3 projects/RGOS/tests/test_colecovision.py || rc_rootfs=1
python3 projects/RGOS/tests/test_c64.py || rc_rootfs=1
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
rc=${rc_rootfs:-0}
for prof in "" "-DRGOS_DEVICE_TSPS" "-DRGOS_DEVICE_RG35XXH" "-DRGOS_DEVICE_RG34XXSP" "-DRGOS_DEVICE_TSB"; do
    echo "== launcher: profile ${prof:--DRGOS_DEVICE_TSP} =="
    gcc -Wall -Wextra -Wno-unused-parameter $prof -Idistributions/RGOS/src/common -o "$T/dev" projects/RGOS/tests/test_device.c -lm
    "$T/dev" || rc=1
done
echo "== launcher: evdev pad -> normalised RG OS pad (RG35XX H) =="
gcc -w -DRGOS_DEVICE_RG35XXH -Idistributions/RGOS/src/common -o "$T/evpad" projects/RGOS/tests/test_evpad.c -lm
"$T/evpad" | tail -3 || rc=1
echo "== launcher: original input selftest =="
gcc -DRGOS_SELFTEST -Wall -Idistributions/RGOS/src/common -o "$T/self" work/rgos-frontend/launcher.c -lm 2>/dev/null
"$T/self" input >/dev/null && echo "ok" || rc=1
mkdir -p "$T/cfg-map"
"$T/self" inputmap "$T/cfg-map" >/dev/null && echo "ok: input mapper config round-trip" || rc=1
echo "== launcher: quit effect (static + CRT switch-off) keeps the panel layout, all rotations =="
for r in 0 90 180 270; do
    "$T/self" $r > "$T/plain.ppm"; "$T/self" $r fx 0 > "$T/fx.ppm" 2>/dev/null
    cmp -s "$T/plain.ppm" "$T/fx.ppm" || { echo "FAIL: rot $r"; rc=1; }
    for ms in 450 1000 1100 1300 1500 1700; do "$T/self" $r fx $ms >/dev/null 2>&1 || { echo "FAIL: rot $r @ ${ms}ms"; rc=1; }; done
done
echo ok
echo "== launcher: favorites + history storage =="
mkdir -p "$T/cfg"
if "$T/self" lists "$T/cfg" >"$T/lists.out"; then echo "ok"; else cat "$T/lists.out"; rc=1; fi
echo "== rgos_gfx.c: rotation + RGOS_FB =="
mkdir -p "$T/gfx/drivers"
cp projects/RGOS/tests/stubs/*.h "$T/"; cp -r projects/RGOS/tests/stubs/gfx/video_driver.h "$T/gfx/"; cp distributions/RGOS/src/retroarch/rgos_gfx.c "$T/gfx/drivers/"
gcc -Wall -I"$T" -o "$T/gfx_t" "$T/gfx/drivers/rgos_gfx.c" projects/RGOS/tests/test_gfx.c \
    -Wl,--wrap=open,--wrap=close,--wrap=mmap,--wrap=ioctl -w 2>&1 | head -20
"$T/gfx_t" || rc=1
echo "== share.c: first-boot SHARE partition (S + A133 layouts) =="
python3 projects/RGOS/tests/test_share.py | tail -4 || rc=1
python3 projects/RGOS/tests/test_share.py >/dev/null || rc=1
echo "== cores (preinstalled from the payload, no installer screen) =="
python3 projects/RGOS/tests/test_cores.py | tail -3 || rc=1
python3 projects/RGOS/tests/test_cores.py >/dev/null || rc=1
echo "== kernel modules (KMODS_DIR) + compact layout =="
python3 projects/RGOS/tests/test_kmods.py >/dev/null && echo ok || rc=1
python3 projects/RGOS/tests/test_tsps_target.py || rc=1
echo "== Smart Pro Wi-Fi driver (xradio) reaches the ramdisk =="
python3 projects/RGOS/tests/test_tsp_wifi.py | tail -1 || rc=1
python3 projects/RGOS/tests/test_tsp_wifi.py >/dev/null || rc=1
python3 projects/RGOS/tests/test_rg34xxsp_target.py || rc=1
python3 projects/RGOS/tests/test_tsb_target.py || rc=1
exit $rc

