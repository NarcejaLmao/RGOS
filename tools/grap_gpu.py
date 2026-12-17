#!/usr/bin/env python3
"""grab_gpu.py - stage the GPU user-space stack and kernel modules out of a Knulli root file system for RG OS.

  tools/grab_gpu.py <knulli rootfs: squashfs file | extracted directory> <output dir>
  (tools/grab_gpu.sh does the loop-mount for a whole Knulli .img / SD card and calls this)

Output layout (build.sh picks it up with GPU_DIR=<output dir>):
  lib/*            libEGL / libGLESv2 / the vendor driver libraries + every non-libc DT_NEEDED they pull in (symlinks kept)
  modules/*.ko     GPU kernel modules, dependencies first, with a modules.dep that knulli_tool.py kmods understands
  modules/firmware GPU firmware blobs (go to /lib/firmware in the image)
  etc/powervr.ini  driver tuning file, if Knulli ships one
  GPU_MANIFEST.txt what was found

Only the TrimUI Smart Pro / Brick (Allwinner A133, PowerVR GE8300) are known to use this stack. Nothing here was run against a
real Knulli image: if it finds no libEGL, run it with DEBUG=1 and look at the names it lists.
"""
import os, re, shutil, subprocess, sys, tempfile

SEEDS = re.compile(r"^(libEGL|libGLESv1_CM|libGLESv2|libGLES_CM|libsrv_um|libusc|libglslcompiler|libpvr[A-Za-z0-9_]*|"
                   r"libPVR[A-Za-z0-9_]*|libIMG[A-Za-z0-9_]*|libgsl|libsunxi[A-Za-z0-9_]*|libufwriter)\.so")
LIBC = re.compile(r"^(ld-linux.*|(libc|libm|libdl|libpthread|librt|libutil|libresolv|libnsl|libstdc\+\+|libgcc_s)\.so.*)$")
MODS = re.compile(r"^(pvrsrvkm|dc_sunxi|pvr[a-z0-9_]*|mali[a-z0-9_]*)\.ko(\.gz|\.xz)?$")
FW = re.compile(r"^(rgx|powervr|pvr)")
LIBDIRS = ["lib", "usr/lib", "lib64", "usr/lib64", "lib/aarch64-linux-gnu", "usr/lib/aarch64-linux-gnu"]

def die(m): print("grab_gpu: " + m, file=sys.stderr); sys.exit(1)

def needed(path):
    r = subprocess.run(["readelf", "-d", path], capture_output=True, text=True)
    return re.findall(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]", r.stdout)

def is_elf(path):
    try:
        with open(path, "rb") as f: return f.read(4) == b"\x7fELF"
    except OSError: return False

def stage(root, out):
    libs = {}                                  # name -> path (first hit wins, in LIBDIRS order)
    for d in LIBDIRS:
        p = os.path.join(root, d)
        if os.path.isdir(p):
            for n in sorted(os.listdir(p)):
                libs.setdefault(n, os.path.join(p, n))
    seeds = sorted(n for n in libs if SEEDS.match(n))
    if os.environ.get("DEBUG"): print("seed candidates:", " ".join(seeds) or "(none)")
    if not any(n.startswith("libEGL.so") for n in seeds) or not any(n.startswith("libGLESv2.so") for n in seeds):
        die("no libEGL.so / libGLESv2.so in %s (looked in %s)" % (root, ", ".join(LIBDIRS)))
    want, queue, missing = [], list(seeds), set()
    while queue:                               # seed libraries + their DT_NEEDED closure, minus the libc family
        n = queue.pop()
        if n in want or LIBC.match(n): continue
        if n not in libs: missing.add(n); continue
        want.append(n)
        real = os.path.realpath(libs[n])
        if os.path.isfile(real) and is_elf(real): queue += needed(real)
        if os.path.islink(libs[n]):            # keep the symlink's target as well (libEGL.so.1 -> libEGL.so.1.0.0)
            queue.append(os.path.basename(os.readlink(libs[n])))
    odir = os.path.join(out, "lib"); os.makedirs(odir, exist_ok=True)
    for n in sorted(want):
        dst = os.path.join(odir, n)
        if os.path.lexists(dst): os.remove(dst)
        src = libs[n]
        if os.path.islink(src): os.symlink(os.path.basename(os.readlink(src)), dst)
        else: shutil.copy2(src, dst)
    # glibc symbol floor: warn when a staged library needs a newer glibc than RG OS ships
    floor = (0, 0)
    for n in want:
        f = os.path.join(odir, n)
        if os.path.isfile(f) and not os.path.islink(f) and is_elf(f):
            v = subprocess.run(["readelf", "-V", f], capture_output=True, text=True).stdout
            for m in re.findall(r"GLIBC_(\d+)\.(\d+)", v): floor = max(floor, (int(m[0]), int(m[1])))
    # kernel modules
    mroot = os.path.join(root, "lib", "modules")
    ver = os.environ.get("KMODS_VER") or (sorted(os.listdir(mroot))[0] if os.path.isdir(mroot) and os.listdir(mroot) else None)
    mods, dep, paths = [], {}, {}
    if ver:
        vd = os.path.join(mroot, ver)
        base = lambda n: re.sub(r"\.(gz|xz)$", "", os.path.basename(n))
        for r, _, fs in os.walk(vd):
            for f in fs:
                if re.search(r"\.ko(\.gz|\.xz)?$", f): paths[base(f)] = os.path.join(r, f)
        dd = os.path.join(vd, "modules.dep")
        if os.path.isfile(dd):
            for l in open(dd, errors="replace"):
                if ":" in l:
                    k, _, v = l.partition(":"); dep[base(k.strip())] = [base(x) for x in v.split()]
        def add(m):
            if m in mods or m not in paths: return
            for x in dep.get(m, []): add(x)
            mods.append(m)
        for m in sorted(paths):
            if MODS.match(m + ""): add(m)
            elif MODS.match(m + ".gz"): add(m)
    mdir = os.path.join(out, "modules"); os.makedirs(mdir, exist_ok=True)
    for m in mods: shutil.copy2(paths[m], os.path.join(mdir, os.path.basename(paths[m])))
    with open(os.path.join(mdir, "modules.dep"), "w") as f:
        for m in mods: f.write("%s: %s\n" % (m, " ".join(x for x in dep.get(m, []) if x in mods)))
    nfw = 0
    fwd = os.path.join(root, "lib", "firmware")
    if os.path.isdir(fwd):
        for n in sorted(os.listdir(fwd)):
            if FW.match(n):
                dst = os.path.join(mdir, "firmware", n); os.makedirs(os.path.dirname(dst), exist_ok=True)
                s = os.path.join(fwd, n)
                if os.path.isdir(s): shutil.copytree(s, dst, symlinks=True, dirs_exist_ok=True)
                else: shutil.copy2(s, dst)
                nfw += 1
    ini = os.path.join(root, "etc", "powervr.ini")
    if os.path.isfile(ini):
        os.makedirs(os.path.join(out, "etc"), exist_ok=True); shutil.copy2(ini, os.path.join(out, "etc", "powervr.ini"))
    # Flycast must be a GLES build: the libretro buildbot core asks for Vulkan / desktop OpenGL only (see the boot log), so take the
    # one Knulli built for this GPU, if it ships one
    core = None
    for d in ("usr/lib/libretro", "usr/lib/libretro/cores", "usr/lib64/libretro", "lib/libretro"):
        cd = os.path.join(root, d)
        if os.path.isdir(cd):
            hit = sorted(n for n in os.listdir(cd) if re.match(r"^flycast.*_libretro\.so$", n))
            if hit: core = os.path.join(cd, hit[0]); break
    if core:
        os.makedirs(os.path.join(out, "cores"), exist_ok=True); shutil.copy2(core, os.path.join(out, "cores", "flycast_libretro.so"))
    lines = ["libraries (%d): %s" % (len(want), " ".join(sorted(want))),
             "not found (need to be built into RG OS or are optional): %s" % (" ".join(sorted(missing)) or "none"),
             "kernel modules (%s, load order): %s" % (ver, " ".join(mods) or "NONE FOUND - the GPU driver may be built into Knulli's kernel"),
             "firmware entries: %d" % nfw, "flycast core (GLES build for this GPU): %s" % (os.path.basename(core) if core else "not in Knulli's rootfs: use a GLES-built Flycast"), "highest GLIBC symbol version needed: %d.%d" % floor]
    with open(os.path.join(out, "GPU_MANIFEST.txt"), "w") as f: f.write("\n".join(lines) + "\n")
    print("\n".join(lines))
    if not mods: print("warning: no GPU kernel modules found", file=sys.stderr)
    if missing: print("warning: unresolved libraries: " + " ".join(sorted(missing)), file=sys.stderr)

def main():
    if len(sys.argv) != 3: die("usage: grab_gpu.py <squashfs|rootfs dir> <output dir>")
    src, out = sys.argv[1:]
    if os.path.isdir(src): return stage(src, out)
    if not shutil.which("unsquashfs"): die("need unsquashfs (apt install squashfs-tools)")
    t = tempfile.mkdtemp()
    try:
        paths = ["lib", "usr/lib", "lib64", "usr/lib64", "etc/powervr.ini"]   # usr/lib includes usr/lib/libretro
        subprocess.run(["unsquashfs", "-n", "-d", t + "/r", src] + paths, capture_output=True)   # missing paths only warn
        stage(t + "/r", out)
    finally: shutil.rmtree(t, ignore_errors=True)
main()
