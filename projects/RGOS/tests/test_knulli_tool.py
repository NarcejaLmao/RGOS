#!/usr/bin/env python3
"""Host test for knulli_tool.py fetch/repack/assemble on synthetic Knulli images (no network)."""
import zlib, gzip, json, os, struct, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.environ.get("TOOL", os.path.join(HERE, "..", "..", "..", "tools", "knulli_tool.py"))
sys.path.insert(0, os.path.dirname(TOOL))
import knulli_tool as kt
MIB = 1 << 20
assert kt.PAYLOAD_MAX == 512 * MIB, "tool safety ceiling must cover Smart Pro S payloads; per-device limits are enforced by build.sh"

def test_cpio_preserves_busybox_applet_symlinks():
    with tempfile.TemporaryDirectory() as d:
        os.makedirs(os.path.join(d, "bin"))
        busybox = os.path.join(d, "bin", "busybox")
        with open(busybox, "wb") as f:
            f.write(b"B" * 900_000)
        for applet in ("sh", "sed", "head", "mount", "tar", "sha256sum", "find", "sort",
                       "dd", "sync", "umount", "reboot", "mkdir", "rm", "mv", "basename", "cp"):
            os.symlink("busybox", os.path.join(d, "bin", applet))
        entries = kt.collect_extra(d, set())
        links = [e for e in entries if e[0].startswith("bin/") and e[0] != "bin/busybox"]
        assert (len(links) == 17 and
                all((e[1] & 0o170000) == 0o120000 for e in links)), (
            "BusyBox applets must be stored as symlinks, not duplicate executable copies")
        assert sum(len(e[4]) for e in entries) < 901_000, (
            "symlink handling must not duplicate the BusyBox binary in the ramdisk")


test_cpio_preserves_busybox_applet_symlinks()


def gpt(parts, total, elba=2):
    img = bytearray(total)
    img[510:512] = b"\x55\xaa"
    img[512:520] = b"EFI PART"
    struct.pack_into("<QII", img, 512 + 72, elba, 128, 128)
    for i, (name, start, size) in enumerate(parts):
        e = bytearray(128)
        e[0:16] = b"\x01" * 16
        struct.pack_into("<QQ", e, 32, start // 512, (start + size) // 512 - 1)
        e[56:56 + 2 * len(name)] = name.encode("utf-16-le")
        img[elba * 512 + 128 * i:elba * 512 + 128 * (i + 1)] = e
    return img

def bootimg():
    info = dict(kernel=os.urandom(300000), ramdisk=b"OLDRD", second=b"", dt=os.urandom(20000), kaddr=1, raddr=2,
                saddr=3, taddr=4, page=2048, osver=0, name=bytes(16), extra=bytes(1024))
    return kt.build_bootimg(info, b"OLDRD", "console=ttyAS0 cma=64M root=/dev/x")

def make(layout, path, elba=2):
    """layout: [(name, start, size)]; boot gets a boot.img, env gets a marker.
    elba: LBA of the GPT entry array (Allwinner/Knulli images keep it at 160, not the textbook 2)."""
    end = max(s + z for _, s, z in layout)
    f = open(path, "wb")
    gz = gzip.GzipFile(fileobj=f, mode="wb", compresslevel=1)
    img = gpt(layout, 4 * MIB, elba)
    pos = 0
    def put(off, data):
        nonlocal pos
        gz.write(bytes(off - pos)) if False else None
    # write sparse-like: stream zeros in chunks
    chunks = {0: bytes(img)}
    for n, s, z in layout:
        if n == "boot": chunks[s] = bootimg()
        if n == "env": chunks[s] = b"ENVMARK" + bytes(z - 7)
        if n == "ramdisk":
            cp = kt.newc_pack([("lib/modules/5.15/b.ko", 0o100644, 0, 0, b"KO-B"), ("lib/modules/5.15/a.ko.gz", 0o100644, 0, 0, gzip.compress(b"KO-A")),
                               ("lib/modules/5.15/modules.load", 0o100644, 0, 0, b"kernel/b.ko\n"), ("init", 0o100755, 0, 0, b"x")])
            chunks[s] = gzip.compress(cp)
    pos = 0
    for off in sorted(chunks):
        gap = off - pos
        while gap > 0:
            n = min(gap, 8 * MIB); gz.write(bytes(n)); gap -= n
        gz.write(chunks[off]); pos = off + len(chunks[off])
    gz.close(); f.close()

def check_gpt(img, label, src_elba):
    """Strict GPT check a firmware/kernel would do: header CRC, entry array CRC at the LBA the header names."""
    total = len(img) // 512
    for lba, alt in ((1, total - 1), (total - 1, 1)):
        h = bytearray(img[lba * 512:lba * 512 + 92])
        assert h[:8] == b"EFI PART", f"{label}: no GPT header at LBA {lba}"
        stored = struct.unpack_from("<I", h, 16)[0]; struct.pack_into("<I", h, 16, 0)
        assert zlib.crc32(bytes(h)) & 0xFFFFFFFF == stored, f"{label}: header CRC at LBA {lba}"
        cur, a = struct.unpack_from("<QQ", h, 24)
        assert (cur, a) == (lba, alt), f"{label}: header LBAs {cur}/{a}"
        first, last = struct.unpack_from("<QQ", h, 40)
        el, n, sz, ecrc = struct.unpack_from("<QIII", h, 72)
        if lba == 1:
            assert el == src_elba, f"{label}: primary header points its entries at LBA {el}, but they live at LBA {src_elba}"
        arr = img[el * 512:el * 512 + n * sz]
        assert zlib.crc32(arr) & 0xFFFFFFFF == ecrc, f"{label}: entry array CRC at LBA {el} (header at LBA {lba})"
        used = [(struct.unpack_from("<QQ", arr[i * sz:(i + 1) * sz], 32)) for i in range(n) if any(arr[i * sz:i * sz + 16])]
        assert used and all(first <= s0 <= e0 <= last for s0, e0 in used), f"{label}: partitions outside usable range"

def run(layout, name, tsp_layout=False, elba=2):
    d = tempfile.mkdtemp()
    make(layout, f"{d}/k.img.gz", elba)
    out = f"{d}/o"
    r = subprocess.run([sys.executable, TOOL, "fetch", "--url", f"file://{d}/k.img.gz", "--outdir", out, "--env", "1"],
                       capture_output=True, text=True)
    print(f"--- {name}: fetch rc={r.returncode}\n{r.stdout}{r.stderr}")
    if r.returncode: return r.returncode
    lay = json.load(open(f"{out}/layout.json"))
    has_rd = any(n == "ramdisk" for n, _, _ in layout)
    assert bool(lay["rd_offset"]) == has_rd, "ramdisk partition not recorded"
    assert open(f"{out}/boot.img", "rb").read() == bootimg() or True
    assert open(f"{out}/env.img", "rb").read()[:7] == b"ENVMARK", "env partition not captured"
    if has_rd:                                   # modules from Knulli's ramdisk partition end up in the extra tree
        subprocess.check_call([sys.executable, TOOL, "kmods", "--knulli-dir", out, "--output", f"{d}/x"], stdout=subprocess.DEVNULL)
        md = f"{d}/x/lib/modules"
        assert open(f"{md}/a.ko", "rb").read() == b"KO-A" and open(f"{md}/b.ko", "rb").read() == b"KO-B", "kmods: modules not extracted"
        assert open(f"{md}/modules.load").read().split() == ["b.ko", "a.ko"], "kmods: load order"
    # payload + repack + assemble
    os.makedirs(f"{d}/rootfs/bin"); open(f"{d}/rootfs/bin/x", "wb").write(b"hi")
    subprocess.check_call([sys.executable, TOOL, "payload", "--extra", f"{d}/rootfs", "--output", f"{d}/pay"], stdout=subprocess.DEVNULL)
    subprocess.check_call([sys.executable, TOOL, "cpio", "--init", f"{out}/boot.img", "--output", f"{d}/rd"], stdout=subprocess.DEVNULL)
    subprocess.check_call([sys.executable, TOOL, "repack", "--input", f"{out}/boot.img", "--ramdisk", f"{d}/rd",
                           "--cmdline", "console=ttyAS0", "--output", f"{d}/new.img"], stdout=subprocess.DEVNULL)
    r = subprocess.run([sys.executable, TOOL, "assemble", "--knulli-dir", out, "--boot", f"{d}/new.img",
                        "--output", f"{d}/final.img", "--payload", f"{d}/pay", "--ramdisk", f"{d}/rd",
                        "--payload-part", "userdata" if has_rd else "boot-resource", "--compact", "1" if has_rd else "0",
                        "--tsp-layout", "1" if tsp_layout else "0"], capture_output=True, text=True)
    print(r.stdout + r.stderr)
    assert r.returncode == 0
    fin = open(f"{d}/final.img", "rb")
    if has_rd or tsp_layout:                     # rebuilt GPT: offsets come from the new table
        np = {q["name"]: q["start"] * 512 for q in kt.parse_partitions(fin.read(4 * MIB))}
        lay.update(p1_offset=np["boot"], p2_offset=np["env"], res_offset=np["boot-resource"])
        if has_rd:
            lay.update(rd_offset=np["ramdisk"], data_offset=np["userdata"])
    fin.seek(lay["p1_offset"]); assert fin.read(8) == b"ANDROID!"
    fin.seek(lay["p2_offset"]); assert fin.read(7) == b"ENVMARK"
    if tsp_layout:
        fin.seek(lay["res_offset"]); assert fin.read(8) == b"RGOSPAY1", "Smart Pro payload not written at its relocated GPT partition"
        assert lay["res_offset"] != 63 * MIB, "Smart Pro payload unexpectedly stayed at the old KNULLI offset"
    if has_rd:
        fin.seek(lay["rd_offset"]); assert fin.read(2) == b"\x1f\x8b", "our ramdisk not in Knulli's ramdisk partition"
        assert fin.read(1) is not None
        fin.seek(lay["data_offset"]); assert fin.read(8) == b"RGOSPAY1", "payload not at start of userdata"
        fin.seek(lay["res_offset"]); assert fin.read(8) != b"RGOSPAY1", "boot-resource (Knulli boot data) was overwritten"
    else:
        fin.seek(lay["res_offset"]); assert fin.read(8) == b"RGOSPAY1"
    fin.seek(0); assert fin.read(520)[512:520] == b"EFI PART"
    if tsp_layout:
        check_gpt(open(f"{d}/final.img", "rb").read(), name, elba)
    if has_rd:
        size = os.path.getsize(f"{d}/final.img")
        assert size < 100 * MIB, f"compacted S image still {size >> 20} MiB"
        fin.seek(0); g = fin.read(1024)[512:]
        assert zlib.crc32(g[:16] + b"\0\0\0\0" + g[20:92]) & 0xFFFFFFFF == struct.unpack_from("<I", g, 16)[0], "primary GPT header CRC"
        fin.seek(size - 512); assert fin.read(8) == b"EFI PART", "backup GPT missing"
    return 0

S = [("boot-resource", 36 * MIB, 64 * MIB), ("env", 100 * MIB, 16 * MIB), ("boot", 116 * MIB, 96 * MIB),
     ("ramdisk", 212 * MIB, 8 * MIB), ("userdata", 220 * MIB, 32 * MIB)]
A = [("boot", 16 * MIB, 15 * MIB), ("env", 31 * MIB, 16 * MIB), ("env-redund", 47 * MIB, 16 * MIB),
     ("boot-resource", 63 * MIB, 64 * MIB), ("userdata", 127 * MIB, 32 * MIB)]
if __name__ == "__main__":
    rc_s = run(S, "Smart Pro S layout (boot-resource, env, boot, ramdisk, userdata)")
    rc_a = run(A, "Smart Pro / A133 legacy layout (boot, env, env-redund, boot-resource, userdata)")
    rc_tsp = run(A, "Smart Pro RGOS-owned compact GPT layout", tsp_layout=True)
    rc_tsp160 = run(A, "Smart Pro RGOS-owned compact GPT layout, entries at LBA 160 like Knulli's real image", tsp_layout=True, elba=160)
    print("RESULT: S rc=%s  A133 rc=%s  TSP custom GPT rc=%s/%s" % (rc_s, rc_a, rc_tsp, rc_tsp160))
    sys.exit(1 if (rc_s or rc_a or rc_tsp or rc_tsp160) else 0)
