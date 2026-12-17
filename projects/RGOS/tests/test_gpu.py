#!/usr/bin/env python3
"""Host test: tools/grab_gpu.py stages the EGL/GLES libraries (with their non-libc closure), GPU modules in dependency
order and firmware from a fake Knulli root; the staged modules go through knulli_tool.py kmods; patch_retroarch.py
registers the GLES preferred-context hook."""
import os, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.abspath(os.path.join(HERE, "../../.."))
fails = 0
def check(ok, msg):
    global fails; print(("ok   : " if ok else "FAIL : ") + msg); fails += not ok
d = tempfile.mkdtemp(); r = f"{d}/root"; os.makedirs(f"{r}/usr/lib"); os.makedirs(f"{r}/lib/modules/4.9.191/kernel/gpu"); os.makedirs(f"{r}/lib/firmware"); os.makedirs(f"{r}/etc")
def so(name, needs=(), real=None):
    src = f"{d}/{name}.c"; open(src, "w").write("int %s_f(void){return 1;}\n" % name.replace(".", "_").replace("-", "_"))
    cmd = ["gcc", "-shared", "-fPIC", "-Wl,--no-as-needed", "-o", f"{r}/usr/lib/{real or name}", src] + [f"-l:{n}" for n in needs] + [f"-L{r}/usr/lib"]
    subprocess.run(cmd, check=True)
so("libsrv_um.so.1"); so("libusc.so.1", ["libsrv_um.so.1"]); so("libhelper.so.2")
so("libGLESv2.so.1.0.0", ["libusc.so.1", "libm.so.6"]); so("libEGL.so.1.0.0", ["libsrv_um.so.1", "libhelper.so.2", "libc.so.6"])
os.symlink("libEGL.so.1.0.0", f"{r}/usr/lib/libEGL.so.1"); os.symlink("libGLESv2.so.1.0.0", f"{r}/usr/lib/libGLESv2.so.2")
so("libunrelated.so.1")
os.makedirs(f"{r}/usr/lib/libretro"); open(f"{r}/usr/lib/libretro/flycast_libretro.so", "wb").write(b"CORE")
m = f"{r}/lib/modules/4.9.191"
for n in ("pvrsrvkm", "dc_sunxi", "other"): open(f"{m}/kernel/gpu/{n}.ko", "wb").write(b"KO")
open(f"{m}/modules.dep", "w").write("kernel/gpu/dc_sunxi.ko: kernel/gpu/pvrsrvkm.ko\nkernel/gpu/pvrsrvkm.ko:\nkernel/gpu/other.ko:\n")
open(f"{r}/lib/firmware/rgx.fw.22.102.54.38", "wb").write(b"FW"); open(f"{r}/lib/firmware/wifi.bin", "wb").write(b"W"); open(f"{r}/etc/powervr.ini", "w").write("[default]\n")
out = f"{d}/out"
p = subprocess.run([sys.executable, f"{ROOT}/tools/grab_gpu.py", r, out], capture_output=True, text=True)
check(p.returncode == 0, "grab_gpu runs: " + p.stderr.strip()[:100])
libs = sorted(os.listdir(f"{out}/lib")) if os.path.isdir(f"{out}/lib") else []
check(set(libs) == {"libEGL.so.1", "libEGL.so.1.0.0", "libGLESv2.so.2", "libGLESv2.so.1.0.0", "libusc.so.1", "libsrv_um.so.1", "libhelper.so.2"}, f"libraries + DT_NEEDED closure, no libc/unrelated: {libs}")
check(os.path.islink(f"{out}/lib/libEGL.so.1"), "symlinks kept")
check(open(f"{out}/cores/flycast_libretro.so", "rb").read() == b"CORE", "Knulli GLES flycast core staged")
check(open(f"{out}/modules/modules.dep").read().splitlines()[0].startswith("pvrsrvkm.ko:"), "pvrsrvkm before dc_sunxi")
check(sorted(f for f in os.listdir(f"{out}/modules") if f.endswith(".ko")) == ["dc_sunxi.ko", "pvrsrvkm.ko"], "only GPU modules copied")
check(os.path.exists(f"{out}/modules/firmware/rgx.fw.22.102.54.38") and not os.path.exists(f"{out}/modules/firmware/wifi.bin"), "GPU firmware only")
check(os.path.exists(f"{out}/etc/powervr.ini"), "powervr.ini copied")
# staged modules are accepted by knulli_tool kmods
sys.path.insert(0, f"{ROOT}/tools"); import knulli_tool as kt
os.makedirs(f"{d}/k"); info = dict(kernel=b"K" * 3000, ramdisk=b"R", second=b"", dt=b"D" * 100, kaddr=1, raddr=2, saddr=3, taddr=4, page=2048, osver=0, name=bytes(16), extra=bytes(1024))
open(f"{d}/k/boot.img", "wb").write(kt.build_bootimg(info, b"R", "x"))
q = subprocess.run([sys.executable, f"{ROOT}/tools/knulli_tool.py", "kmods", "--knulli-dir", f"{d}/k", "--output", f"{d}/o", "--extra-dir", f"{out}/modules"], capture_output=True, text=True)
check(q.returncode == 0 and open(f"{d}/o/lib/modules/modules.load").read().split() == ["pvrsrvkm.ko", "dc_sunxi.ko"], "kmods loads GPU modules in order")
check(os.path.exists(f"{d}/o/lib/firmware/rgx.fw.22.102.54.38"), "GPU firmware lands in /lib/firmware")
# empty root: loud failure
os.makedirs(f"{d}/empty/lib")
check(subprocess.run([sys.executable, f"{ROOT}/tools/grab_gpu.py", f"{d}/empty", f"{d}/o2"], capture_output=True).returncode != 0, "no libEGL: fails loudly")
# RetroArch patch + driver wiring
pa = open(f"{ROOT}/distributions/RGOS/src/retroarch/patch_retroarch.py").read(); g = open(f"{ROOT}/distributions/RGOS/src/retroarch/rgos_gfx.c").read()
check("RETRO_HW_CONTEXT_OPENGLES3" in pa and "-DRGOS_HW_GLES -DHAVE_OPENGLES -DHAVE_OPENGLES3" in pa, "patch grants GLES and prefers ES3 for rgos")
check("RGOS_POKE_FB" in g and "glReadPixels" in g and "RETRO_HW_FRAME_BUFFER_VALID" in g, "rgos_gfx.c has the HW path")
print("GPU stack: " + ("ok" if not fails else "FAILED")); sys.exit(1 if fails else 0)
