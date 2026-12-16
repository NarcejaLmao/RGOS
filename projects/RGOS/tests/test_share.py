#!/usr/bin/env python3
"""Host test for distributions/RGOS/src/init/share.c (first-boot SHARE partition) on synthetic card images.
Covers the Smart Pro S layout (boot-resource, env, boot, ramdisk, userdata), the Smart Pro (A133) layout,
running twice, and layouts it must refuse."""
import os, struct, subprocess, sys, tempfile, zlib
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "../../.."))
MIB = 1 << 20
SEC = 512
EBD = bytes([0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44, 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7])


def build_gpt(img, parts, old_end):
    """Primary + backup GPT as build.sh's compact layout writes them: backup at `old_end`, not at the card's end."""
    nent, esz = 128, 128
    arr = bytearray(nent * esz)
    for i, (name, start, size) in enumerate(parts):
        e = bytearray(esz)
        e[0:16] = bytes([0x11] * 16)
        e[16:32] = bytes([0x22 + i] * 16)
        struct.pack_into("<QQ", e, 32, start // SEC, (start + size) // SEC - 1)
        e[56:56 + 2 * len(name)] = name.encode("utf-16-le")
        arr[i * esz:(i + 1) * esz] = e
    tsec = old_end // SEC
    ecrc = zlib.crc32(bytes(arr)) & 0xFFFFFFFF

    def header(cur, alt, elba):
        g = bytearray(SEC)
        g[0:8] = b"EFI PART"
        struct.pack_into("<IIIIQQQQ", g, 8, 0x00010000, 92, 0, 0, cur, alt, 34, tsec - 34)
        g[56:72] = bytes([0x77] * 16)
        struct.pack_into("<QIII", g, 72, elba, nent, esz, ecrc)
        struct.pack_into("<I", g, 16, zlib.crc32(bytes(g[:92])) & 0xFFFFFFFF)
        return bytes(g)

    img.seek(446 + 4); img.write(b"\xee")
    img.seek(510); img.write(b"\x55\xaa")
    img.seek(SEC); img.write(header(1, tsec - 1, 2))
    img.seek(2 * SEC); img.write(bytes(arr))
    img.seek((tsec - 33) * SEC); img.write(bytes(arr))
    img.seek((tsec - 1) * SEC); img.write(header(tsec - 1, 1, tsec - 33))


def read_parts(path):
    with open(path, "rb") as f:
        f.seek(SEC); h = f.read(SEC)
        assert h[:8] == b"EFI PART", "no GPT"
        hs = struct.unpack_from("<I", h, 12)[0]
        t = bytearray(h[:hs]); t[16:20] = bytes(4)
        assert zlib.crc32(bytes(t)) & 0xFFFFFFFF == struct.unpack_from("<I", h, 16)[0], "primary header CRC"
        elba, nent, esz, ecrc = struct.unpack_from("<QIII", h, 72)
        alt, first, lastu = struct.unpack_from("<QQQ", h, 32)
        f.seek(elba * SEC); arr = f.read(nent * esz)
        assert zlib.crc32(arr) & 0xFFFFFFFF == ecrc, "entry array CRC"
        out = {}
        for i in range(nent):
            e = arr[i * esz:(i + 1) * esz]
            if any(e[:16]):
                nm = e[56:128].decode("utf-16-le").split("\0")[0]
                out[nm] = struct.unpack_from("<QQ", e, 32)
        f.seek(alt * SEC); b = f.read(SEC)
        assert b[:8] == b"EFI PART", "backup header missing at the alternate LBA"
        bt = bytearray(b[:hs]); bt[16:20] = bytes(4)
        assert zlib.crc32(bytes(bt)) & 0xFFFFFFFF == struct.unpack_from("<I", b, 16)[0], "backup header CRC"
        bel = struct.unpack_from("<Q", b, 72)[0]
        f.seek(bel * SEC); assert f.read(nent * esz) == arr, "backup entries differ from primary"
        return out, alt, lastu


def exfat_ok(path, start, nsec):
    with open(path, "rb") as f:
        f.seek(start * SEC); r = f.read(12 * SEC)
    assert r[3:11] == b"EXFAT   " and r[510:512] == b"\x55\xaa", "exFAT boot sector"
    assert struct.unpack_from("<Q", r, 72)[0] == nsec, "exFAT volume length"
    s = 0
    for i in range(11 * SEC):
        if i in (106, 107, 112):
            continue
        s = (((s << 31) | (s >> 1)) & 0xFFFFFFFF) + r[i] & 0xFFFFFFFF
    assert all(struct.unpack_from("<I", r, 11 * SEC + 4 * i)[0] == s for i in range(128)), "exFAT boot checksum"


def make(path, parts, card_mib, old_end_mib):
    with open(path, "wb") as f:
        f.truncate(card_mib * MIB)
        build_gpt(f, parts, old_end_mib * MIB)
        for n, s, _ in parts:
            if n == "boot":
                f.seek(s); f.write(b"ANDROID!")


def run_share(bin_, img):
    r = subprocess.run([bin_, img], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def main():
    d = tempfile.mkdtemp()
    subprocess.check_call([sys.executable, os.path.join(ROOT, "tools", "gen_upcase.py"), f"{d}/upcase.h"])
    bin_ = f"{d}/share_t"
    subprocess.check_call(["gcc", "-Wall", "-Wextra", "-DSHARE_TEST", f"-I{d}", "-o", bin_,
                           os.path.join(ROOT, "distributions", "RGOS", "src", "init", "share.c")])
    fails = 0

    def check(ok, msg):
        nonlocal fails
        print(("ok   : " if ok else "FAIL : ") + msg)
        fails += not ok

    # --- Smart Pro S, the layout seen in Disk Management: 36 MiB head, then 8/16/25/4/17 MiB ---
    s_parts = [("boot-resource", 36 * MIB, 8 * MIB), ("env", 44 * MIB, 16 * MIB), ("boot", 60 * MIB, 25 * MIB),
               ("ramdisk", 85 * MIB, 4 * MIB), ("userdata", 89 * MIB, 17 * MIB)]
    img = f"{d}/s.img"
    make(img, s_parts, 1024, 107)
    rc, out = run_share(bin_, img)
    check(rc == 0 and "done" in out, f"S layout: share job runs and finishes (rc={rc})")
    if rc == 0:
        parts, alt, lastu = read_parts(img)
        for n, s, z in s_parts:
            check(parts[n] == (s // SEC, (s + z) // SEC - 1), f"S layout: {n} untouched")
        sh = parts.get("SHARE")
        check(sh is not None and sh[0] == 108 * MIB // SEC, "S layout: SHARE starts right behind userdata (4 MiB aligned)")
        check(alt == 1024 * MIB // SEC - 1, "S layout: backup GPT moved to the real end of the card")
        if sh:
            check(sh[1] <= lastu and (lastu - sh[1]) < 4096, "S layout: SHARE takes (nearly) all the remaining space")
            exfat_ok(img, sh[0], sh[1] - sh[0] + 1)
            check(True, "S layout: exFAT volume has a valid boot region")
        rc2, out2 = run_share(bin_, img)
        check(rc2 == 0 and "already exists" in out2, "S layout: second run does nothing")

    # --- Smart Pro (A133) layout must behave exactly as before ---
    a_parts = [("boot", 36 * MIB, 15 * MIB), ("env", 51 * MIB, 16 * MIB), ("env-redund", 67 * MIB, 16 * MIB),
               ("boot-resource", 83 * MIB, 600 * MIB), ("userdata", 683 * MIB, 128 * MIB)]
    img = f"{d}/a.img"
    make(img, a_parts, 2048, 811)
    rc, out = run_share(bin_, img)
    check(rc == 0 and "done" in out, f"A133 layout: share job runs and finishes (rc={rc})")
    if rc == 0:
        parts, alt, lastu = read_parts(img)
        br, ud = parts["boot-resource"], parts["userdata"]
        check(br[1] - br[0] + 1 == 262144 and ud[1] - ud[0] + 1 == 32768, "A133 layout: boot-resource keeps 128 MiB for the RG OS image, userdata shrunk to 16 MiB")
        check(parts["boot"] == (36 * MIB // SEC, 51 * MIB // SEC - 1), "A133 layout: boot untouched")
        check("SHARE" in parts and parts["SHARE"][0] >= ud[1], "A133 layout: SHARE behind userdata")

    # --- RGOS-owned Smart Pro layout (boot, env, boot-resource; no env-redund/userdata); payload partition of 129 MiB ---
    r_parts = [("boot", 36 * MIB, 15 * MIB), ("env", 51 * MIB, MIB), ("boot-resource", 52 * MIB, 129 * MIB)]
    img = f"{d}/r.img"
    make(img, r_parts, 2048, 181)
    rc, out = run_share(bin_, img)
    check(rc == 0 and "done" in out, f"RGOS TSP layout: share job runs and finishes (rc={rc})")
    if rc == 0:
        parts, alt, lastu = read_parts(img)
        br = parts["boot-resource"]
        check(br == (52 * MIB // SEC, 181 * MIB // SEC - 1), "RGOS TSP layout: a 129 MiB payload partition is not cut back to 128 MiB")
        check("SHARE" in parts and parts["SHARE"][0] > br[1], "RGOS TSP layout: SHARE behind boot-resource")

    # --- must refuse ---
    img = f"{d}/x.img"
    make(img, s_parts + [("weird", 107 * MIB, MIB)], 1024, 109)
    rc, out = run_share(bin_, img)
    check(rc == 1 and "unknown partition" in out, "unknown partition name: skipped")
    img = f"{d}/y.img"
    make(img, s_parts, 1024, 107)
    with open(img, "r+b") as f:
        f.seek(60 * MIB); f.write(bytes(8))
    rc, out = run_share(bin_, img)
    check(rc == 1 and "no boot image" in out, "boot partition without a boot image: skipped")
    img = f"{d}/z.img"
    make(img, s_parts + [("env-redund", 107 * MIB, MIB)], 1024, 109)
    rc, out = run_share(bin_, img)
    check(rc == 1 and "ramdisk and env-redund" in out, "ramdisk + env-redund together: skipped")

    print("all passed" if not fails else f"{fails} FAILED")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
