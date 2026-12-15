#!/usr/bin/env python3
"""Checks for the RG OS squashfs/ext4 partition: boot.img only carries the stage-1 loader."""
import os, shutil, subprocess, sys, tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import knulli_tool as kt

build = (ROOT / "scripts/build.sh").read_text()
stage1 = (ROOT / "distributions/RGOS/src/init/stage1.c").read_text()
updater = (ROOT / "distributions/RGOS/src/init/rgos-update.sh.in").read_text()
launcher = (ROOT / "work/rgos-frontend/launcher.c").read_text()
share = (ROOT / "distributions/RGOS/src/init/share.c").read_text()
ok_all = True
def check(cond, label):
    global ok_all
    print(("ok" if cond else "FAIL") + ": " + label)
    ok_all &= bool(cond)

check("ROOTFS_FS" in build and "mksquashfs" in build and "mkfs.ext4" in build, "build.sh can build a squashfs or an ext4 partition image")
check("cp \"$st1\" \"$WORK/init\"" in build and "RD_MAX" not in build, "boot.img ramdisk is only rgos-stage1 (no RD_MAX juggling any more)")
check("rgos-stage1" in build and "rgos-stage1" in (ROOT / "projects/RGOS/buildroot/Config.in").read_text()
      or "rgos-stage1/Config.in" in (ROOT / "projects/RGOS/buildroot/Config.in").read_text(), "stage1 is a Buildroot package")
for d in ("rgos_defconfig", "rgos_tsps_defconfig"):
    check("BR2_PACKAGE_RGOS_STAGE1=y" in (ROOT / "config/buildroot" / d).read_text(), f"{d} enables rgos-stage1")
check('cp "$T/opt/rgos/init" "$ROOTFS/init"' in build and 'cp "$T/opt/rgos/bin/rgos-launcher"' in build, "real /init and the launcher go into the partition image")
check(': > "$ROOTFS/.rgosfs"' in build and ".rgosfs" in stage1 and ".rgosfs" in launcher, "image marker is written by build.sh and checked by stage 1 and the launcher")
check("DEV_PAYLOAD_PART" in stage1 and 'mount(dev, ROOT_MNT, fs[i], MS_RDONLY' in stage1 and '"squashfs", "ext4"' in stage1, "stage 1 mounts the DEV_PAYLOAD_PART partition read-only as squashfs or ext4")
check("wdt_feed" in stage1 and "execv(ROOT_INIT" in stage1, "stage 1 feeds the watchdog and execs the real init")
check("RGOS_UPDATE_RAM" in updater and 'does not fit the $PAYLOAD_PART partition' in updater, "updater runs from RAM and refuses an image that does not fit")
check("262144, 32768" in share, "first-boot setup keeps a 128 MiB boot-resource partition for the image")
check("rgosfs_cores_copy" in launcher and "RGOSFS_MARK" in launcher, "launcher uses the mounted partition instead of unpacking a payload")

# stage 1 builds statically-linkable on every profile
with tempfile.TemporaryDirectory() as d:
    for prof in ("", "-DRGOS_DEVICE_TSPS", "-DRGOS_DEVICE_RG35XXH", "-DRGOS_DEVICE_RG34XXSP", "-DRGOS_DEVICE_TSB"):
        r = subprocess.run(["gcc", "-Wall", "-Wextra", "-Werror", prof, f"-I{ROOT}/distributions/RGOS/src/common",
                            "-o", f"{d}/s1", str(ROOT / "distributions/RGOS/src/init/stage1.c")] if prof else
                           ["gcc", "-Wall", "-Wextra", "-Werror", f"-I{ROOT}/distributions/RGOS/src/common",
                            "-o", f"{d}/s1", str(ROOT / "distributions/RGOS/src/init/stage1.c")],
                           capture_output=True, text=True)
        check(r.returncode == 0, f"stage1.c compiles ({prof or '-DRGOS_DEVICE_TSP'})" + ("" if r.returncode == 0 else "\n" + r.stderr))

    # real images are recognised by the assembler
    tree = Path(d) / "tree"
    (tree / "bin").mkdir(parents=True); (tree / "lib").mkdir(); (tree / "etc").mkdir()
    (tree / ".rgosfs").write_bytes(b""); (tree / "init").write_bytes(b"#!/bin/true\n"); os.chmod(tree / "init", 0o755)
    (tree / "bin/busybox").write_bytes(os.urandom(200_000)); os.symlink("busybox", tree / "bin/sh")
    if shutil.which("mksquashfs"):
        img = Path(d) / "sq.img"
        subprocess.run(["mksquashfs", str(tree), str(img), "-noappend", "-all-root", "-no-xattrs", "-no-progress",
                        "-comp", "gzip", "-b", "131072"], check=True, capture_output=True)
        check(kt.payload_kind(img.read_bytes()) == "squashfs", "payload_kind recognises mksquashfs output")
        if shutil.which("unsquashfs"):
            out = subprocess.run(["unsquashfs", "-ll", str(img)], capture_output=True, text=True).stdout
            check(".rgosfs" in out and "bin/sh -> busybox" in out and "init" in out, "squashfs holds the marker, /init and the BusyBox links")
    else:
        print("skip: mksquashfs not installed")
    if shutil.which("mkfs.ext4"):
        img = Path(d) / "ext.img"
        subprocess.run(["truncate", "-s", "8M", str(img)], check=True)
        r = subprocess.run(["mkfs.ext4", "-q", "-F", "-L", "rgosfs", "-m", "0", "-O", "^has_journal", "-E", "root_owner=0:0",
                            "-d", str(tree), str(img)], capture_output=True, text=True)
        check(r.returncode == 0 and kt.payload_kind(img.read_bytes()) == "ext4", "payload_kind recognises mkfs.ext4 output (no journal, -d populate)")
    else:
        print("skip: mkfs.ext4 not installed")
    check(kt.payload_kind(b"junk" * 1000) is None, "payload_kind rejects anything else")

    # the ramdisk is tiny: stage 1 + skeleton only
    s1 = Path(d) / "s1"
    rd = Path(d) / "rd.cpio.gz"
    extra = Path(d) / "extra"; (extra / "rgos").mkdir(parents=True)
    r = subprocess.run([sys.executable, "-I", str(ROOT / "tools/knulli_tool.py"), "cpio", "--init", str(s1),
                        "--extra", str(extra), "--output", str(rd)], capture_output=True, text=True)
    def cpio_names(blob):                                  # every entry (cpio_unpack only lists regular files)
        out, i = [], 0
        while blob[i:i + 6] == b"070701":
            f = [int(blob[i + 6 + 8 * k:i + 14 + 8 * k], 16) for k in range(13)]
            fsz, nsz = f[6], f[11]
            name = blob[i + 110:i + 110 + nsz - 1].decode()
            i = (i + 110 + nsz + 3) & ~3
            if name == "TRAILER!!!":
                break
            out.append(name)
            i = (i + fsz + 3) & ~3
        return out
    names = cpio_names(kt.unwrap_ramdisk(rd.read_bytes())) if r.returncode == 0 else []
    check(r.returncode == 0 and "init" in names and "rgos" in names and "dev/console" in names and not any(n.startswith("lib/modules") for n in names),
          f"stage-1 ramdisk has /init, /rgos, /dev/console and no modules ({len(names)} entries)")
sys.exit(0 if ok_all else 1)
