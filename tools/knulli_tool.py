#!/usr/bin/env python3
"""Helpers for build.sh: stream the interesting head of a Knulli image,
repack its Android boot.img with a new ramdisk/cmdline, assemble the result
(FAT32 boot partition + patched U-Boot environment included)."""
import argparse
import gzip
import io
import hashlib
import json
import os
import re
import struct
import sys
import urllib.request
import urllib.error
import urllib.parse
import zlib

SECTOR = 512
MIB = 1 << 20
PAYLOAD_MAGIC = b"RGOSPAY1"
PAYLOAD_HDR = 4096                  # header page in front of the payload cpio
PAYLOAD_MAX = 512 * MIB             # hard safety ceiling; build.sh enforces the per-device partition limit
HDR_FMT = "<8s9II16s512s32s1024s"   # Android boot header v0 (+dt_size at offset 40)
HDR_SIZE = struct.calcsize(HDR_FMT)  # 1632


def die(msg, code=1):
    sys.stdout.flush()
    print(f"error: {msg}", file=sys.stderr, flush=True)
    sys.exit(code)


def dump_head(head):
    """Diagnostics printed when the partition table cannot be understood."""
    print("--- diagnostics: first sectors of the Knulli image ---", flush=True)
    print(f"sector0 signature (510..512): {head[510:512].hex()}", flush=True)
    for i in range(4):
        print(f"  mbr entry {i + 1}: {head[446 + 16 * i:462 + 16 * i].hex()}", flush=True)
    print(f"sector1 first 16 bytes: {head[SECTOR:SECTOR + 16]!r}", flush=True)
    if head[SECTOR:SECTOR + 8] == b"EFI PART":
        print(f"gpt header: {head[SECTOR:SECTOR + 92].hex()}", flush=True)
        el, n, es = gpt_info(head)
        print(f"gpt entries_lba={el} num={n} esize={es} head_len={len(head)}", flush=True)
        for i in range(min(n, 8)):
            o = el * SECTOR + i * es
            print(f"  gpt entry {i + 1}: {head[o:o + 128].hex()}", flush=True)
    print("hexdump of first 128 bytes:", flush=True)
    print(head[:128].hex(" ", 16), flush=True)


def pad(n, page):
    return (n + page - 1) // page * page


class Stream:
    """Sequential reader over a gzip stream (never needs the whole image)."""

    def __init__(self, raw):
        self.f = gzip.GzipFile(fileobj=raw)
        self.pos = 0

    def read(self, n):
        buf = bytearray()
        while len(buf) < n:
            chunk = self.f.read(min(n - len(buf), MIB))
            if not chunk:
                die("Knulli image stream ended early")
            buf += chunk
        self.pos += n
        return bytes(buf)

    def read_upto(self, n):
        """Like read(), but a stream that ends early just returns what there was."""
        buf = bytearray()
        while len(buf) < n:
            chunk = self.f.read(min(n - len(buf), MIB))
            if not chunk:
                break
            buf += chunk
        self.pos += len(buf)
        return bytes(buf)

    def skip(self, n):
        while n > 0:
            chunk = self.f.read(min(n, MIB))
            if not chunk:
                die("Knulli image stream ended early")
            n -= len(chunk)
            self.pos += len(chunk)


def gpt_info(head):
    hdr = head[SECTOR:2 * SECTOR]
    entries_lba, = struct.unpack_from("<Q", hdr, 72)
    n, esize = struct.unpack_from("<II", hdr, 80)
    return entries_lba, n, esize


def gpt_bytes_needed(head):
    """Bytes of the image needed to hold the whole primary GPT entry array."""
    if head[SECTOR:SECTOR + 8] != b"EFI PART":
        return 0
    entries_lba, n, esize = gpt_info(head)
    if esize < 128 or esize > 1024 or n > 1024:
        return 0
    return entries_lba * SECTOR + n * esize


def _parse_gpt(head):
    parts = []
    entries_lba, n, esize = gpt_info(head)
    print(f"GPT header: entries_lba={entries_lba} num_entries={n} entry_size={esize}", flush=True)
    if esize < 128 or esize > 1024:
        return parts
    base = entries_lba * SECTOR
    for i in range(n):
        off = base + i * esize
        # Allwinner boot0 lives at 8 KiB; if the entry array sits in front of
        # it, it overlays the unused tail, so never read entries from there.
        if base < 8192 and off + esize > 8192:
            break
        if off + esize > len(head):
            break
        e = head[off:off + esize]
        if e[:16] == bytes(16):
            continue
        first, last = struct.unpack_from("<QQ", e, 32)
        if first > last:
            continue
        name = e[56:128].decode("utf-16-le", "ignore").split("\0")[0]
        parts.append({"index": i + 1, "name": name, "start": first, "end": last})
    return parts


def _parse_mbr(head):
    parts = []
    for i in range(4):
        e = head[446 + 16 * i:462 + 16 * i]
        ptype = e[4]
        start, size = struct.unpack_from("<II", e, 8)
        # Raw partitions (boot.img, U-Boot env) are often written with type
        # 0x00, so only the size decides whether an entry is in use. 0xEE is
        # the GPT protective entry, never a real partition.
        if size and start and ptype != 0xEE:
            parts.append({"index": i + 1, "name": f"mbr-type-{ptype:02x}",
                          "start": start, "end": start + size - 1})
    return parts


def parse_partitions(head):
    """Return partitions as [{'index','name','start','end'}] (LBA), GPT then MBR."""
    parts = []
    if head[SECTOR:SECTOR + 8] == b"EFI PART":
        parts = _parse_gpt(head)
    if not parts and head[510:512] == b"\x55\xaa":
        parts = _parse_mbr(head)
    if not parts:
        dump_head(head)
        die("no usable GPT or MBR partitions found at start of Knulli image", 2)
    return sorted(parts, key=lambda p: p["start"])


def parse_bootimg(b):
    if b[:8] != b"ANDROID!":
        die("not an Android boot image (missing ANDROID! magic)", 2)
    (ksz, kaddr, rsz, raddr, ssz, saddr, taddr, page, dtsz,
     osver, name, cmdline, _id, extra) = struct.unpack_from(HDR_FMT, b, 0)[1:]
    # Offset 40 is header_version in AOSP and dt_size in the legacy/Allwinner
    # layout. 0 is valid for both (v0 header, no DT section: the DTB comes from
    # U-Boot's boot_package), so only 1..4 means a real AOSP v1-v4 header,
    # which has a different layout this tool does not handle.
    if 1 <= dtsz <= 4:
        die(f"boot.img header looks like AOSP v{dtsz}, which this tool does not support", 2)
    if page < 2048 or page & (page - 1):
        die(f"implausible boot.img page size {page}", 2)
    off = page
    sections = []
    for size in (ksz, rsz, ssz, dtsz):
        sections.append(b[off:off + size])
        if len(sections[-1]) != size:
            die("boot.img is truncated", 2)
        off += pad(size, page)
    return {
        "kernel": sections[0], "ramdisk": sections[1], "second": sections[2], "dt": sections[3],
        "kaddr": kaddr, "raddr": raddr, "saddr": saddr, "taddr": taddr, "page": page,
        "osver": osver, "name": name, "extra": extra,
        "cmdline": cmdline.split(b"\0")[0].decode("ascii", "replace"),
        "total": off,
    }


def bootimg_total_size(first_page_bytes):
    """Size in bytes of a boot.img given at least its first 2 KiB."""
    if first_page_bytes[:8] != b"ANDROID!":
        die("boot partition does not start with an Android boot image", 2)
    f = struct.unpack_from(HDR_FMT, first_page_bytes, 0)
    ksz, rsz, ssz, page, dtsz = f[1], f[3], f[5], f[8], f[9]
    return page + sum(pad(x, page) for x in (ksz, rsz, ssz, dtsz))


DROP_PREFIXES = ("root=", "rootfstype=", "rootflags=", "rootwait", "init=", "rdinit=",
                 "panic=", "console=", "loglevel=", "ro", "rw", "quiet", "splash",
                 "initrd=", "androidboot.selinux", "earlycon")


def merge_cmdline(knulli, ours):
    """Keep the vendor kernel's hardware tokens (cma=, clk_ignore_unused, ...),
    drop anything that points at Knulli's rootfs/console, then append ours."""
    kept = [t for t in knulli.split() if not t.startswith(DROP_PREFIXES) and t not in ("ro", "rw")]
    return " ".join(kept + ours.split())


def build_bootimg(info, ramdisk, cmdline):
    cmd = cmdline.encode("ascii")
    if len(cmd) > 511:
        die("kernel cmdline longer than 511 bytes")
    sha = hashlib.sha1()
    for blob in (info["kernel"], ramdisk, info["second"], info["dt"]):
        sha.update(blob)
        sha.update(struct.pack("<I", len(blob)))
    img_id = sha.digest().ljust(32, b"\0")
    hdr = struct.pack(
        HDR_FMT, b"ANDROID!",
        len(info["kernel"]), info["kaddr"], len(ramdisk), info["raddr"],
        len(info["second"]), info["saddr"], info["taddr"], info["page"], len(info["dt"]),
        info["osver"], info["name"], cmd.ljust(512, b"\0"), img_id, info["extra"])
    page = info["page"]
    out = bytearray(hdr.ljust(page, b"\0"))
    for blob in (info["kernel"], ramdisk, info["second"], info["dt"]):
        out += blob.ljust(pad(len(blob), page), b"\0")
    return bytes(out)


# ---------------------------------------------------------------------------
# FAT32 boot partition. Pure python so the build needs no mkfs/mtools/root.
# The volume holds one file, /BOOT.IMG, which U-Boot loads with fatload.
# ---------------------------------------------------------------------------
FAT_RSVD = 32                              # reserved sectors (boot sector, FSInfo, backups)
FAT_NAME = b"BOOT    IMG"                  # 8.3 name of the boot image in the root directory
FAT_LABEL = b"RGOS BOOT  "                 # volume label, 11 bytes
FAT_DATE = ((2026 - 1980) << 9) | (1 << 5) | 1   # fixed date: keeps the build reproducible
FAT_EOC = 0x0FFFFFFF


def fat32_geometry(total, spc):
    """(sectors per FAT, cluster count) of a FAT32 volume of `total` sectors."""
    fat = 1
    while True:
        clusters = (total - FAT_RSVD - 2 * fat) // spc
        if clusters < 1:
            return fat, 0
        need = -(-((clusters + 2) * 4) // SECTOR)
        if need <= fat:
            return fat, clusters
        fat = need


def fat32_pick(total):
    """Largest cluster size that still gives >= 65525 clusters (the FAT32 minimum)."""
    for spc in (64, 32, 16, 8, 4, 2, 1):
        fat, clusters = fat32_geometry(total, spc)
        if clusters >= 65525:
            return spc, fat, clusters, True
    fat, clusters = fat32_geometry(total, 1)
    return 1, fat, clusters, False


def fat32_build(data, total, hidden):
    """Lay out a FAT32 volume of `total` sectors that holds `data` as /BOOT.IMG.
    Returns ([(byte offset, bytes)], info); anything not listed stays zero (sparse)."""
    spc, fat, clusters, compliant = fat32_pick(total)
    cbytes = spc * SECTOR
    nfile = max(1, -(-len(data) // cbytes))
    if clusters < 1 or nfile + 1 > clusters:
        die(f"boot.img ({len(data)} B) does not fit a FAT32 volume of {total * SECTOR} B "
            f"({clusters} clusters of {cbytes} B)", 2)

    bs = bytearray(SECTOR)
    bs[0:3] = b"\xEB\x58\x90"
    bs[3:11] = b"RGOS    "
    struct.pack_into("<HBHBHHBHHHIIIHHIHH12sBBBI11s8s", bs, 11,
                     SECTOR, spc, FAT_RSVD, 2, 0, 0, 0xF8, 0, 63, 255,
                     hidden & 0xFFFFFFFF, total, fat, 0, 0, 2, 1, 6, bytes(12),
                     0x80, 0, 0x29, zlib.crc32(data) & 0xFFFFFFFF, FAT_LABEL, b"FAT32   ")
    bs[510:512] = b"\x55\xaa"

    fsi = bytearray(SECTOR)
    struct.pack_into("<I", fsi, 0, 0x41615252)
    struct.pack_into("<I", fsi, 484, 0x61417272)
    struct.pack_into("<II", fsi, 488, clusters - 1 - nfile, 3 + nfile)   # free clusters, next free
    struct.pack_into("<I", fsi, 508, 0xAA550000)

    tab = bytearray(fat * SECTOR)
    struct.pack_into("<III", tab, 0, 0x0FFFFFF8, 0x0FFFFFFF, FAT_EOC)    # media, reserved, root dir (cluster 2)
    for i in range(nfile):                                               # BOOT.IMG: cluster chain from 3
        c = 3 + i
        struct.pack_into("<I", tab, 4 * c, c + 1 if i < nfile - 1 else FAT_EOC)

    root = bytearray(cbytes)
    ent = "<11sBBBHHHHHHHI"
    struct.pack_into(ent, root, 0, FAT_LABEL, 0x08, 0, 0, 0, FAT_DATE, FAT_DATE, 0, 0, FAT_DATE, 0, 0)
    struct.pack_into(ent, root, 32, FAT_NAME, 0x20, 0, 0, 0, FAT_DATE, FAT_DATE, 0, 0, FAT_DATE, 3, len(data))

    data0 = (FAT_RSVD + 2 * fat) * SECTOR
    segs = [(0, bytes(bs)), (SECTOR, bytes(fsi)), (6 * SECTOR, bytes(bs)), (7 * SECTOR, bytes(fsi)),
            (FAT_RSVD * SECTOR, bytes(tab)), ((FAT_RSVD + fat) * SECTOR, bytes(tab)),
            (data0, bytes(root)), (data0 + cbytes, bytes(data))]
    return segs, {"spc": spc, "clusters": clusters, "compliant": compliant, "fat_sectors": fat}


def fat32_read(f, base):
    """Read /BOOT.IMG back out of the FAT32 volume at byte offset `base` (build self-check)."""
    f.seek(base)
    bs = f.read(SECTOR)
    if bs[510:512] != b"\x55\xaa" or bs[82:90] != b"FAT32   ":
        die("verify: partition 1 is not a FAT32 volume")
    bps, spc, rsvd, nfats = struct.unpack_from("<HBHB", bs, 11)
    fatsz, = struct.unpack_from("<I", bs, 36)
    root, = struct.unpack_from("<I", bs, 44)
    if bps != SECTOR:
        die(f"verify: unexpected sector size {bps}")
    f.seek(base + rsvd * bps)
    fat = f.read(fatsz * bps)
    data0 = base + (rsvd + nfats * fatsz) * bps

    def chain(c):
        out = []
        while 2 <= c < 0x0FFFFFF8:
            if len(out) > len(fat) // 4:
                die("verify: FAT chain loops")
            out.append(c)
            c = struct.unpack_from("<I", fat, 4 * c)[0] & 0x0FFFFFFF
        return out

    def read_chain(c):
        buf = bytearray()
        for n in chain(c):
            f.seek(data0 + (n - 2) * spc * bps)
            buf += f.read(spc * bps)
        return bytes(buf)

    rd = read_chain(root)
    for i in range(0, len(rd), 32):
        e = rd[i:i + 32]
        if e[0] == 0:
            break
        if e[:11] == FAT_NAME and not e[11] & 0x18:
            hi, = struct.unpack_from("<H", e, 20)
            lo, = struct.unpack_from("<H", e, 26)
            size, = struct.unpack_from("<I", e, 28)
            return read_chain((hi << 16) | lo)[:size]
    die("verify: BOOT.IMG not found in the FAT32 root directory")


# ---------------------------------------------------------------------------
# U-Boot environment: the vendor U-Boot runs `sunxi_flash read <addr> boot`, a raw read of the
# partition named "boot". With a FAT32 boot partition it has to `fatload` the file instead, so
# the environment (4-byte CRC32 + NUL-separated name=value strings) is rewritten and re-CRC'd.
# ---------------------------------------------------------------------------
def env_locate(blob):
    """(header length, total length) of the CRC-protected part of an env image, or None.
    Header is the CRC32 (4 bytes), plus a flag byte in the redundant-env format (5 bytes)."""
    if len(blob) < 16:
        return None
    stored, = struct.unpack_from("<I", blob, 0)
    sizes = sorted({1 << k for k in range(9, 27) if (1 << k) <= len(blob)} | {len(blob)})
    for hdr in (4, 5):
        for total in sizes:
            if zlib.crc32(blob[hdr:total]) & 0xFFFFFFFF == stored:
                return hdr, total
    for hdr in (4, 5):               # unusual size: content ends at the first double NUL, then padding
        end = blob.find(b"\0\0", hdr)
        if end < 0:
            continue
        end += 2
        pad = blob[end:end + 1]
        if pad not in (b"\0", b"\xff"):
            continue
        crc, total, limit = zlib.crc32(blob[hdr:end]), end, min(len(blob), end + 4 * MIB)
        while True:
            if crc & 0xFFFFFFFF == stored:
                return hdr, total
            if total >= limit:
                break
            crc = zlib.crc32(pad, crc)
            total += 1
    return None


def env_entries(blob, loc):
    area = blob[loc[0]:loc[1]]
    end = area.find(b"\0\0")
    return area, (area[:end].split(b"\0") if end > 0 else [])


def env_patch_boot(blob, mmc, part):
    """Point every `sunxi_flash read <addr> boot` at `fatload mmc <mmc>:<part> <addr> boot.img`."""
    loc = env_locate(blob)
    if not loc:
        print("--- diagnostics: U-Boot env partition ---", flush=True)
        print(f"first 64 bytes: {blob[:64].hex(' ', 16)}", flush=True)
        die("cannot make sense of the Knulli U-Boot environment (CRC does not match any size); "
            "use BOOT_FS=raw to keep the raw boot partition", 2)
    area, entries = env_entries(blob, loc)
    # Knulli's env writes the partition either literally (`boot`) or via `${boot_partition}`,
    # which the env itself sets to `boot`.
    bp = [e.split(b"=", 1)[1] for e in entries if e.startswith(b"boot_partition=")]
    names = [b"boot"] + ([re.escape(b"${boot_partition}")] if bp and bp[0].strip() == b"boot" else [])
    pat = re.compile(rb"sunxi_flash\s+read\s+(\S+)\s+(?:" + b"|".join(names) + rb")(?=[\s;]|$)")
    repl = rb"fatload mmc %d:%d \1 boot.img" % (mmc, part)
    out, hits = [], []
    for e in entries:
        e2, k = pat.subn(repl, e)
        if k:
            hits.append(e2)
        out.append(e2)
    if not hits:
        print("--- diagnostics: boot related U-Boot env entries ---", flush=True)
        for e in entries:
            if b"boot" in e or b"flash" in e:
                print("  " + e.decode("ascii", "replace"), flush=True)
        die("no `sunxi_flash read <addr> boot` (or ${boot_partition}) found in the Knulli U-Boot environment; "
            "use BOOT_FS=raw to keep the raw boot partition", 2)
    new = b"\0".join(out) + b"\0\0"
    if len(new) > len(area):
        die("patched U-Boot environment does not fit its original size", 2)
    new += bytes(len(area) - len(new))
    for h in hits:
        print("U-Boot env     : " + h.decode("ascii", "replace"))
    return struct.pack("<I", zlib.crc32(new) & 0xFFFFFFFF) + blob[4:loc[0]] + new + blob[loc[1]:]


def pick_partitions(parts):
    """(boot, env) partitions. By GPT name when both exist (the Smart Pro S table is not in
    boot/env order: boot-resource, env, boot, ramdisk, userdata), else the first two by offset
    (MBR images, unnamed entries). The A133 table gives the same answer either way."""
    named = {}
    for p in parts:
        named.setdefault(p["name"], p)
    if "boot" in named and "env" in named:
        return named["boot"], named["env"]
    return parts[0], parts[1]


def open_image_url(url):
    """Open a Knulli image URL, resolving GitHub release assets through the API on 404.

    GitHub's human-facing release page can list an asset even when its legacy
    /releases/download URL is temporarily unavailable. Looking up the asset ID
    through the release API gives us GitHub's canonical asset download endpoint.
    Non-GitHub URLs and non-404 failures retain their original behavior.
    """
    headers = {"User-Agent": "RGOS-build"}
    try:
        return urllib.request.urlopen(urllib.request.Request(url, headers=headers), timeout=60)
    except urllib.error.HTTPError as exc:
        if exc.code != 404:
            raise
        parsed = urllib.parse.urlparse(url)
        match = re.match(r"^/([^/]+)/([^/]+)/releases/download/([^/]+)/(.+)$", parsed.path)
        if parsed.netloc.lower() not in ("github.com", "www.github.com") or not match:
            raise
        owner, repo, tag, filename = match.groups()
        api_url = (f"https://api.github.com/repos/{owner}/{repo}/releases/tags/"
                   f"{urllib.parse.quote(tag, safe='')}")
        api_req = urllib.request.Request(api_url, headers={
            **headers, "Accept": "application/vnd.github+json",
            "X-GitHub-Api-Version": "2022-11-28",
        })
        with urllib.request.urlopen(api_req, timeout=30) as api_resp:
            release = json.loads(api_resp.read().decode("utf-8"))
        asset = next((item for item in release.get("assets", [])
                      if item.get("name") == filename), None)
        if asset is None:
            available = ", ".join(item.get("name", "") for item in release.get("assets", []))
            raise RuntimeError(
                f"GitHub release {owner}/{repo}@{tag} has no asset named {filename!r}. "
                f"Available assets: {available or '(none)'}"
            ) from exc
        asset_req = urllib.request.Request(asset["url"], headers={
            **headers, "Accept": "application/octet-stream",
            "X-GitHub-Api-Version": "2022-11-28",
        })
        print(f"Resolved Knulli image through GitHub release asset API (asset id {asset['id']})",
              flush=True)
        return urllib.request.urlopen(asset_req, timeout=60)


def cmd_download(a):
    """Download a release asset to disk, using the same GitHub API fallback as fetch."""
    os.makedirs(os.path.dirname(os.path.abspath(a.output)), exist_ok=True)
    total = 0
    with open_image_url(a.url) as resp, open(a.output, "wb") as out:
        while True:
            chunk = resp.read(MIB)
            if not chunk:
                break
            out.write(chunk)
            total += len(chunk)
    print(f"downloaded: {a.output} ({total} bytes)", flush=True)


def cmd_fetch(a):
    os.makedirs(a.outdir, exist_ok=True)
    max_bytes = int(a.max_gib * (1 << 30))
    with open_image_url(a.url) as resp:
        s = Stream(resp)
        head = s.read(MIB)
        need = gpt_bytes_needed(head)
        if need > len(head):
            if need > 64 * MIB:
                die(f"GPT entry array at implausible offset {need}", 2)
            head += s.read(pad(need, SECTOR) - len(head))
        parts = parse_partitions(head)
        print("Knulli partition table:")
        for p in parts:
            print(f"  #{p['index']} {p['name']!r:20} start={p['start'] * SECTOR:>12} "
                  f"size={(p['end'] - p['start'] + 1) * SECTOR:>12}")
        if len(parts) < 2:
            dump_head(head)
            die("expected at least 2 partitions (boot + env) in the Knulli image", 2)
        p1, p2 = pick_partitions(parts)
        res = next((p for p in parts if p["name"] == "boot-resource"), None)
        p1_off, p1_size = p1["start"] * SECTOR, (p1["end"] - p1["start"] + 1) * SECTOR
        p2_off, p2_size = p2["start"] * SECTOR, (p2["end"] - p2["start"] + 1) * SECTOR
        # Everything in front of the first partition: boot0, boot_package, GPT.
        head_end = parts[0]["start"] * SECTOR
        if head_end < len(head) or p1_off > max_bytes:
            die(f"unexpected partition layout: first partition at {head_end} "
                f"(already read {len(head)}), boot at {p1_off}", 2)
        head += s.read(head_end - len(head))

        # The stream is sequential and the partitions are not necessarily in boot/env order,
        # so visit the two we need in disk order.
        boot = env = None
        wanted = [("boot", p1, p1_off, p1_size)]
        if a.env:
            wanted.append(("env", p2, p2_off, p2_size))
        rd = next((q for q in parts if q["name"] == "ramdisk"), None)   # Smart Pro S: U-Boot's own ramdisk partition
        rd_off = rd["start"] * SECTOR if rd else 0
        rd_size = (rd["end"] - rd["start"] + 1) * SECTOR if rd else 0
        rd_head, rd_full = b"", b""
        if rd and rd_off + 4096 <= max_bytes:
            wanted.append(("ramdisk", rd, rd_off, rd_size))
        for kind, p, off, size in sorted(wanted, key=lambda w: w[2]):
            if off < s.pos:
                if kind == "boot":
                    die(f"boot partition at {off} overlaps data already read ({s.pos})", 2)
                if kind == "ramdisk":
                    print("note: ramdisk partition lies before the data already read; not copied")
                    rd_off = rd_size = 0
                    continue
                print("note: env partition overlaps other data; skipping env copy")
                continue
            if kind == "ramdisk" and off < s.pos:
                continue
            if kind == "env" and off + min(size, 64 * MIB) > max_bytes:
                print("note: env partition too far away; skipping env copy")
                continue
            s.skip(off - s.pos)
            if kind == "boot":
                first = s.read(4096)
                total = bootimg_total_size(first)
                boot = (first + s.read(max(0, total - 4096)))[:total]
            elif kind == "ramdisk":
                rd_full = s.read_upto(min(size, 64 * MIB))
                rd_head = rd_full[:4096]
            else:
                env = s.read(min(size, 64 * MIB))
        if rd_head:
            print(f"Knulli ramdisk : partition 'ramdisk', {rd_size} bytes, starts {rd_head[:8].hex(' ')} ({ramdisk_kind(rd_head)})")
        info = parse_bootimg(boot)
        print(f"Knulli boot.img: {len(boot)} bytes (partition #{p1['index']} {p1['name']!r}), "
              f"page {info['page']}, ramdisk {len(info['ramdisk'])}, dtb {len(info['dt'])}")
        print(f"Knulli cmdline : {info['cmdline']}")
        env = env or b""

    with open(os.path.join(a.outdir, "head.bin"), "wb") as f:
        f.write(head[:head_end])
    with open(os.path.join(a.outdir, "boot.img"), "wb") as f:
        f.write(boot)
    if env:
        with open(os.path.join(a.outdir, "env.img"), "wb") as f:
            f.write(env)
    if rd_head:
        with open(os.path.join(a.outdir, "ramdisk-head.bin"), "wb") as f:
            f.write(rd_head)
        with open(os.path.join(a.outdir, "ramdisk-orig.bin"), "wb") as f:
            f.write(rd_full)
    data = next((q for q in parts if q["name"] == "userdata"), None)
    with open(os.path.join(a.outdir, "layout.json"), "w") as f:
        json.dump({"rd_offset": rd_off if rd_head else 0, "rd_size": rd_size if rd_head else 0,
                   "data_offset": data["start"] * SECTOR if data else 0,
                   "data_size": (data["end"] - data["start"] + 1) * SECTOR if data else 0,
                   "head_size": head_end, "p1_index": p1["index"], "p1_offset": p1_off, "p1_size": p1_size,
                   "p2_offset": p2_off, "p2_size": p2_size, "env": bool(env),
                   "res_offset": res["start"] * SECTOR if res else 0}, f)


def cmd_repack(a):
    with open(a.input, "rb") as f:
        info = parse_bootimg(f.read())
    with open(a.ramdisk, "rb") as f:
        ramdisk = f.read()
    cmdline = merge_cmdline(info["cmdline"], a.cmdline) if a.merge_cmdline else a.cmdline
    print(f"Knulli cmdline : {info['cmdline']}")
    print(f"Final cmdline  : {cmdline}")
    new = build_bootimg(info, ramdisk, cmdline)
    # Round-trip check: kernel + dtb untouched, ramdisk/cmdline as requested.
    chk = parse_bootimg(new)
    assert chk["kernel"] == info["kernel"] and chk["dt"] == info["dt"], "kernel/dtb changed"
    assert chk["ramdisk"] == ramdisk and chk["cmdline"] == cmdline, "ramdisk/cmdline mismatch"
    assert chk["total"] == len(new), "size mismatch"
    with open(a.output, "wb") as f:
        f.write(new)
    print(f"boot.img repacked: {len(new)} bytes, ramdisk {len(ramdisk)}")


def ramdisk_kind(head):
    """How Knulli's U-Boot expects the `ramdisk` partition to look, from its first bytes."""
    if head[:2] == b"\x1f\x8b":
        return "gzip"
    if head[:6] == b"070701":
        return "cpio"
    if head[:4] == b"\x27\x05\x19\x56":
        return "uimage"
    if head[:8] == b"ANDROID!":
        return "android"
    return "unknown"


def ramdisk_partition_image(head, ramdisk):
    """Our ramdisk in the container Knulli's own ramdisk partition uses (gzip/cpio: raw; uImage: header rebuilt)."""
    kind = ramdisk_kind(head)
    if kind == "uimage":
        h = bytearray(head[:64])
        struct.pack_into(">I", h, 4, 0)
        struct.pack_into(">I", h, 8, 0)                       # timestamp (reproducible)
        struct.pack_into(">I", h, 12, len(ramdisk))
        struct.pack_into(">I", h, 24, zlib.crc32(ramdisk) & 0xFFFFFFFF)
        struct.pack_into(">I", h, 4, zlib.crc32(bytes(h)) & 0xFFFFFFFF)
        return bytes(h) + ramdisk, kind
    return ramdisk, kind


def env_report(blob):
    """Print the boot related entries of Knulli's U-Boot environment (and warn about the ones that make a
    RG OS card boot to a black screen: a separate ramdisk/slot partition, or a fixed mmc device)."""
    loc = env_locate(blob)
    if not loc:
        print("U-Boot env     : not readable, cannot report boot entries")
        return
    _, entries = env_entries(blob, loc)
    keys = (b"boot", b"ramdisk", b"initrd", b"sunxi_flash", b"mmc", b"slot", b"bootargs", b"root")
    shown = [e.decode("ascii", "replace") for e in entries if any(k in e for k in keys)]
    print("--- U-Boot env: boot related entries (paste these when a build does not boot) ---")
    for e in shown:
        print("  " + e)
    print("--- end of U-Boot env entries ---")
    text = " ".join(shown)
    if re.search(r"(sunxi_flash|read)\s+\S+\s+ramdisk\b", text):
        print("warning: U-Boot reads a separate `ramdisk` partition; RG OS leaves it empty. If the card gives a "
              "black screen, that is the first thing to look at.")
    if re.search(r"boot_(a|b)\b|boot_slot|slot_suffix", text):
        print("warning: the environment selects A/B boot slots; RG OS only writes the plain `boot` partition.")


def compact_gpt(head, lay, boot_len, rd_len, pay_len, env_len):
    """The Smart Pro S table starts with a 5 GiB boot-resource, which makes the image ~5.4 GB although nothing
    is stored in it. Re-lay the partitions back to back (names, types, GUIDs and order unchanged, sizes just
    big enough for what RG OS puts in them) and rewrite the primary GPT + a backup GPT at the end.
    Returns (new head bytes, {name: (offset, size)}, total image bytes, backup GPT bytes)."""
    h = bytearray(head)
    if h[512:520] != b"EFI PART":
        die("compact layout needs a GPT in the Knulli image", 2)
    elba, nent, esz = struct.unpack_from("<QII", h, 512 + 72)
    if esz != 128 or not 0 < nent <= 128:
        die("unexpected GPT entry array", 2)
    ents = [bytearray(h[elba * SECTOR + i * esz: elba * SECTOR + (i + 1) * esz]) for i in range(nent)]
    used = []
    for i, e in enumerate(ents):
        if any(e[:16]):
            nm = e[56:128].decode("utf-16-le", "replace").split("\0")[0]
            first, last = struct.unpack_from("<QQ", e, 32)
            used.append((first, i, nm, (last - first + 1) * SECTOR))
    used.sort()
    need = {"boot": boot_len + MIB, "ramdisk": rd_len + MIB, "userdata": pay_len + MIB, "env": env_len,
            "boot-resource": 8 * MIB}
    cur, placed = pad(used[0][0] * SECTOR, MIB), {}
    for _, i, nm, size in used:
        want = pad(max(need.get(nm, MIB), MIB), MIB)
        # userdata is last, and boot/ramdisk are looked up by GPT name (the layout is rewritten anyway), so these
        # three may grow past Knulli's sizes: a ramdisk that carries kernel modules is far bigger than Knulli's.
        size_new = want if nm in ("userdata", "boot", "ramdisk") else min(want, size)
        if nm == "env" and size_new < need[nm]:
            die(f"{nm} ({need[nm]} B needed) does not fit Knulli's {nm} partition ({size} B)")
        struct.pack_into("<QQ", ents[i], 32, cur // SECTOR, (cur + size_new) // SECTOR - 1)
        placed[nm] = (cur, size_new)
        cur += size_new
    total = pad(cur, MIB) + MIB
    tsec = total // SECTOR
    arr = b"".join(bytes(e) for e in ents)
    ecrc = zlib.crc32(arr) & 0xFFFFFFFF
    disk_guid = bytes(h[512 + 56:512 + 72])
    # Allwinner keeps the primary entry array at LBA `elba` (160 on Knulli's image), clear of boot0 (LBA 256)
    # and boot_package, and the first usable LBA is where the retained boot partition starts. The header
    # must keep pointing at the array where it really is; naming the textbook LBA 2 here left the firmware
    # and the kernel reading an empty table, so no partition (not even `boot`) could be found.
    first_usable = struct.unpack_from("<Q", h, 512 + 40)[0]

    def header(cur_lba, alt_lba, ent_lba):
        g = bytearray(SECTOR)
        g[0:8] = b"EFI PART"
        struct.pack_into("<IIIIQQQQ", g, 8, 0x00010000, 92, 0, 0, cur_lba, alt_lba, 34, tsec - 34)
        g[56:72] = disk_guid
        struct.pack_into("<QIII", g, 72, ent_lba, nent, esz, ecrc)
        struct.pack_into("<I", g, 16, zlib.crc32(bytes(g[:92])) & 0xFFFFFFFF)
        return bytes(g)

    h[512:1024] = header(1, tsec - 1, 2)
    h[elba * SECTOR:elba * SECTOR + len(arr)] = arr
    backup = arr + header(tsec - 1, 1, tsec - 33)
    return bytes(h), placed, total, backup


def trimui_smart_pro_gpt(head, lay, boot_len, pay_len, env_len):
    """Build RGOS's own minimal Smart Pro GPT: boot, env, boot-resource.

    The Allwinner boot0/U-Boot bytes before partition 1 are retained verbatim. The
    boot and env partition start LBAs/sizes are also retained because the vendor
    U-Boot may use fixed offsets. KNULLI's remaining GPT entries are removed.
    SHARE is intentionally left for the existing first-boot SHARE creator, which
    adds it after boot-resource and formats it exFAT.
    """
    h = bytearray(head)
    if h[512:520] != b"EFI PART":
        die("TrimUI Smart Pro custom layout requires a GPT source image", 2)
    elba, nent, esz = struct.unpack_from("<QII", h, 512 + 72)
    if esz != 128 or not 0 < nent <= 128:
        die("unexpected GPT entry array", 2)
    entries = [bytearray(h[elba * SECTOR + i * esz:elba * SECTOR + (i + 1) * esz]) for i in range(nent)]
    found = {}
    for i, e in enumerate(entries):
        if not any(e[:16]):
            continue
        name = e[56:128].decode("utf-16-le", "replace").split("\0")[0]
        if name in ("boot", "env", "boot-resource"):
            found[name] = i
    for name in ("boot", "env", "boot-resource"):
        if name not in found:
            die(f"KNULLI source GPT is missing required '{name}' partition", 2)
    boot_i, env_i, payload_i = (found[n] for n in ("boot", "env", "boot-resource"))
    boot_e, env_e, payload_e = (entries[i] for i in (boot_i, env_i, payload_i))
    boot_start, boot_end = struct.unpack_from("<QQ", boot_e, 32)
    env_start, env_end = struct.unpack_from("<QQ", env_e, 32)
    boot_size = (boot_end - boot_start + 1) * SECTOR
    env_size = (env_end - env_start + 1) * SECTOR
    if boot_len > boot_size:
        die(f"boot.img ({boot_len} B) exceeds preserved Smart Pro boot partition ({boot_size} B)", 2)
    if env_len > env_size:
        die(f"U-Boot environment ({env_len} B) exceeds preserved env partition ({env_size} B)", 2)
    # Keep fixed boot/env starts and sizes; place the only RGOS payload partition
    # after both on a 1 MiB boundary. No stock KNULLI userdata/rootfs/etc.
    if not (boot_end < env_start or env_end < boot_start):
        die("preserved boot and env partitions overlap", 2)
    payload_start = pad((max(boot_end, env_end) + 1) * SECTOR, MIB) // SECTOR
    payload_size = pad(max(128 * MIB, pay_len + MIB), MIB) // SECTOR
    struct.pack_into("<QQ", payload_e, 32, payload_start, payload_start + payload_size - 1)
    # Clear every KNULLI-only entry other than the three retained partitions.
    keep = {boot_i, env_i, payload_i}
    for i, e in enumerate(entries):
        if i not in keep:
            entries[i] = bytearray(esz)
    arr = b"".join(bytes(e) for e in entries)
    ecrc = zlib.crc32(arr) & 0xFFFFFFFF
    disk_guid = bytes(h[512 + 56:512 + 72])
    # Allwinner keeps the primary entry array at LBA `elba` (160 on Knulli's image), clear of boot0 (LBA 256)
    # and boot_package, and the first usable LBA is where the retained boot partition starts. The header
    # must keep pointing at the array where it really is; naming the textbook LBA 2 here left the firmware
    # and the kernel reading an empty table, so no partition (not even `boot`) could be found.
    first_usable = struct.unpack_from("<Q", h, 512 + 40)[0]
    last_part = payload_start + payload_size - 1
    total_sectors = ((last_part + 1) * SECTOR + 33 * SECTOR + MIB - 1) // MIB * (MIB // SECTOR)
    total_sectors += MIB // SECTOR
    last_lba = total_sectors - 1
    last_usable = last_lba - 33
    def make_header(cur, alt, ent_lba):
        g = bytearray(SECTOR)
        g[:8] = b"EFI PART"
        struct.pack_into("<IIIIQQQQ", g, 8, 0x00010000, 92, 0, 0, cur, alt, first_usable, last_usable)
        g[56:72] = disk_guid
        struct.pack_into("<QIII", g, 72, ent_lba, nent, esz, ecrc)
        struct.pack_into("<I", g, 16, zlib.crc32(bytes(g[:92])) & 0xffffffff)
        return bytes(g)
    h[512:1024] = make_header(1, last_lba, elba)
    # Keep a valid protective MBR whose size matches the newly generated image.
    h[446 + 4] = 0xEE
    struct.pack_into("<II", h, 446 + 8, 1, min(last_lba, 0xFFFFFFFF))
    h[elba * SECTOR:elba * SECTOR + len(arr)] = arr
    backup = arr + make_header(last_lba, 1, last_lba - 32)
    placed = {
        "boot": (boot_start * SECTOR, boot_size),
        "env": (env_start * SECTOR, env_size),
        "boot-resource": (payload_start * SECTOR, payload_size),
    }
    total = total_sectors * SECTOR
    return bytes(h), placed, total, backup


def cpio_unpack(blob):
    """(name, data) for the regular files of a newc cpio archive, or [] when it is not one."""
    out, i = [], 0
    while blob[i:i + 6] == b"070701":
        f = [int(blob[i + 6 + 8 * k:i + 14 + 8 * k], 16) for k in range(13)]
        mode, fsz, nsz = f[1], f[6], f[11]
        name = blob[i + 110:i + 110 + nsz - 1].decode("ascii", "replace")
        i = (i + 110 + nsz + 3) & ~3
        if name == "TRAILER!!!":
            break
        if mode & 0o170000 == 0o100000:
            out.append((name, blob[i:i + fsz]))
        i = (i + fsz + 3) & ~3
    return out


def unwrap_ramdisk(blob):
    """Decompress a ramdisk container (uImage, gzip, xz) down to its cpio archive; b"" when unknown."""
    import lzma
    for _ in range(3):
        if blob[:4] == b"\x27\x05\x19\x56":
            blob = blob[64:]
        elif blob[:2] == b"\x1f\x8b":
            try:
                blob = gzip.GzipFile(fileobj=io.BytesIO(blob)).read()
            except (OSError, EOFError):
                return b""
        elif blob[:6] == b"\xfd7zXZ\x00":
            try:
                blob = lzma.decompress(blob)
            except lzma.LZMAError:
                return b""
        else:
            break
    return blob if blob[:6] == b"070701" else b""


def read_module_dir(path):
    """({basename.ko: bytes}, load order) from a directory tree of kernel modules, e.g. /lib/modules/<ver> of
    Knulli's root file system (*.ko, *.ko.gz, *.ko.xz; modules.dep gives the order, modules.order as fallback)."""
    import lzma

    def base(x):
        return os.path.basename(x).removesuffix(".gz").removesuffix(".xz")
    kos, dep, order = {}, {}, []
    for root, _, files in os.walk(path):
        for fn in sorted(files):
            full = os.path.join(root, fn)
            if fn.endswith((".ko", ".ko.gz", ".ko.xz")):
                with open(full, "rb") as f:
                    data = f.read()
                if fn.endswith(".gz"):
                    data, fn = gzip.decompress(data), fn[:-3]
                elif fn.endswith(".xz"):
                    data, fn = lzma.decompress(data), fn[:-3]
                kos.setdefault(fn, data)
            elif fn == "modules.dep":
                for line in open(full, errors="replace"):
                    if ":" in line:
                        k, _, v = line.partition(":")
                        dep[base(k.strip())] = [base(x) for x in v.split()]
            elif fn == "modules.order" and not order:
                order = [base(l.strip()) for l in open(full, errors="replace") if l.strip()]
    names, seen = [], set()

    def visit(n, depth=0):
        if n in seen or n not in kos or depth > 64:
            return
        seen.add(n)
        for dd in dep.get(n, []):
            visit(dd, depth + 1)
        names.append(n)
    for n in order + sorted(kos):
        visit(n)
    return kos, names


def cmd_kmods(a):
    """Copy kernel modules (*.ko) that Knulli ships in its boot.img ramdisk / `ramdisk` partition into
    <output>/lib/modules (flat, decompressed), plus modules.load (load order). --extra-dir adds modules from a
    directory the builder supplies (KMODS_DIR, see tools/grab_kmods.sh); those win over the ramdisks' copies."""
    srcs = []
    with open(os.path.join(a.knulli_dir, "boot.img"), "rb") as f:
        srcs.append(("boot.img ramdisk", parse_bootimg(f.read())["ramdisk"]))
    rp = os.path.join(a.knulli_dir, "ramdisk-orig.bin")
    if os.path.exists(rp):
        with open(rp, "rb") as f:
            srcs.append(("ramdisk partition", f.read()))
    dest = os.path.join(a.output, "lib", "modules")
    kos, order = {}, []
    for label, blob in srcs:
        files = cpio_unpack(unwrap_ramdisk(blob))
        n = 0
        for name, data in files:
            base = os.path.basename(name)
            if base.endswith(".ko.gz"):
                data, base = gzip.decompress(data), base[:-3]
            if base.endswith(".ko"):
                kos.setdefault(base, data)
                n += 1
            elif base in ("modules.load", "modules.order") and not order:
                order = [os.path.basename(l.strip()).removesuffix(".gz") for l in data.decode("ascii", "replace").splitlines()
                         if l.strip()]
        print(f"kernel modules : {label}: {len(files)} files, {n} modules")
    extra_names = []
    for d in a.extra_dir or []:
        if not os.path.isdir(d):
            die(f"KMODS_DIR {d!r} is not a directory")
        ek, en = read_module_dir(d)
        print(f"kernel modules : {d}: {len(ek)} modules")
        for k, v in ek.items():
            kos[k] = v                      # the builder's modules win over what the ramdisks had
        extra_names += [n for n in en if n not in extra_names]
    if not kos:
        print("kernel modules : none found in Knulli's ramdisks (the display driver may live in its root file system)")
        print("warning: NO kernel modules in the RG OS ramdisk. If the Smart Pro S shows a grey/black screen, the display\n"
              "         driver is probably a module in Knulli's root file system; on the Smart Pro, Wi-Fi (xradio) lives there too.\n"
              "         Extract /lib/modules from it with\n"
              "         tools/grab_kmods.sh and rebuild with KMODS_DIR=<that directory> (see distributions/RGOS/docs/TRIMUI_SMART_PRO_S.md).",
              file=sys.stderr)
        return
    if extra_names:
        order = extra_names + [n for n in order if n not in extra_names]
    os.makedirs(dest, exist_ok=True)
    for d in a.extra_dir or []:                 # Wi-Fi/Bluetooth firmware blobs: the kernel looks in /lib/firmware
        fw = os.path.join(d, "firmware")
        if os.path.isdir(fw):
            n = skipped = 0
            for root, _, files in os.walk(fw, followlinks=True):
                for fn in files:
                    sp = os.path.join(root, fn)
                    if not os.path.isfile(sp):      # dangling symlink (target not shipped in the image): skip
                        skipped += 1
                        continue
                    out = os.path.join(a.output, "lib", "firmware", os.path.relpath(sp, fw))
                    os.makedirs(os.path.dirname(out), exist_ok=True)
                    with open(sp, "rb") as src, open(out, "wb") as dst:
                        dst.write(src.read())
                    n += 1
            print(f"firmware       : {fw}: {n} files -> /lib/firmware"
                  + (f" ({skipped} dangling symlinks skipped)" if skipped else ""))
    for base, data in kos.items():
        with open(os.path.join(dest, base), "wb") as f:
            f.write(data)
    names = [n for n in order if n in kos] + sorted(n for n in kos if n not in order)
    with open(os.path.join(dest, "modules.load"), "w") as f:
        f.write("\n".join(names) + "\n")
    print(f"kernel modules : {len(kos)} modules, {sum(map(len, kos.values()))} bytes -> {dest}")


def payload_kind(blob):
    """What the file written to the payload partition is: a squashfs image, an ext4 image (both are mounted by
    /init's stage 1), or the legacy raw cpio payload of older RG OS builds. None = something else."""
    if blob[:4] == b"hsqs":
        return "squashfs"
    if len(blob) > 1082 and blob[1080:1082] == b"\x53\xef":
        return "ext4"
    if blob[:8] == PAYLOAD_MAGIC:
        return "legacy-cpio"
    return None


def cmd_assemble(a):
    with open(os.path.join(a.knulli_dir, "layout.json")) as f:
        lay = json.load(f)
    with open(os.path.join(a.knulli_dir, "head.bin"), "rb") as f:
        head = f.read()
    with open(a.boot, "rb") as f:
        boot = f.read()
    if len(head) != lay.get("head_size", lay["p1_offset"]):
        die("head.bin size does not match the saved layout")
    env = None
    env_path = os.path.join(a.knulli_dir, "env.img")
    if lay["env"] and os.path.exists(env_path):
        with open(env_path, "rb") as f:
            env = f.read()
        env_report(env)

    if a.boot_fs == "fat":
        if env is None:
            die("BOOT_FS=fat needs Knulli's U-Boot environment (KNULLI_ENV=1) so that it can be "
                "pointed at the FAT32 partition", 2)
        part = lay.get("p1_index", 1)
        env = env_patch_boot(env, a.mmc_dev, part)
        segs, info = fat32_build(boot, lay["p1_size"] // SECTOR, lay["p1_offset"] // SECTOR)
        print(f"boot partition : FAT32 #{part}, {lay['p1_size'] >> 20} MiB, "
              f"{info['spc'] * SECTOR} B clusters x {info['clusters']}, BOOT.IMG {len(boot)} B")
        if not info["compliant"]:
            print("warning: partition 1 is too small for a standard FAT32 (< 65525 clusters); "
                  "Linux and U-Boot read it fine, but some PC tools may not recognise it")
    else:
        if len(boot) > lay["p1_size"] and not a.compact:
            die(f"boot.img ({len(boot)} B) does not fit partition 1 ({lay['p1_size']} B)")
        segs = [(0, boot)]

    rd_img = None
    if a.ramdisk and lay.get("rd_offset"):
        hp = os.path.join(a.knulli_dir, "ramdisk-head.bin")
        with open(hp, "rb") as f:
            rd_head = f.read()
        with open(a.ramdisk, "rb") as f:
            rd_raw = f.read()
        rd_img, rd_kind = ramdisk_partition_image(rd_head, rd_raw)
        if len(rd_img) > lay["rd_size"] and not a.compact:
            die(f"ramdisk ({len(rd_img)} B) does not fit Knulli's ramdisk partition ({lay['rd_size']} B)")
        print(f"ramdisk part.  : our ramdisk written to Knulli's `ramdisk` partition ({rd_kind} format, {len(rd_img)} B)")
        if rd_kind in ("android", "unknown"):
            print("warning: unrecognised format in Knulli's ramdisk partition; wrote a plain gzip cpio there")

    # Where the RetroArch payload goes. The Smart Pro keeps it in `boot-resource`; on the Smart Pro S that
    # partition is Knulli's own boot data, so the payload goes to the start of `userdata` there.
    pay_key = "data_offset" if a.payload_part == "userdata" else "res_offset"
    payload = None
    if a.payload:
        if not lay.get(pay_key):
            die(f"the Knulli image has no '{'userdata' if pay_key == 'data_offset' else 'boot-resource'}' "
                "partition to store the RetroArch payload in", 2)
        with open(a.payload, "rb") as f:
            payload = f.read()
        kind = payload_kind(payload)
        if kind is None or len(payload) > PAYLOAD_MAX:
            die("payload file is not a valid RG OS partition image (squashfs/ext4) or is larger than "
                f"{PAYLOAD_MAX} B")
        print(f"payload kind   : {kind}, {len(payload)} B")
        if pay_key == "data_offset" and not a.compact and not a.tsp_layout and lay.get("data_size") \
                and len(payload) > lay["data_size"]:
            die(f"payload ({len(payload)} B) does not fit Knulli's userdata partition ({lay['data_size']} B); "
                "shrink it (ROOTFS_COMP=xz, PREINSTALL_CORES=0) or build with COMPACT_LAYOUT=1", 2)

    backup = None
    total = 0
    if a.tsp_layout:
        if a.boot_fs != "raw":
            die("the TrimUI Smart Pro custom layout currently requires BOOT_FS=raw", 2)
        if rd_img is not None:
            die("the TrimUI Smart Pro custom layout embeds the ramdisk in boot.img; separate ramdisk partitions are disabled", 2)
        head, pl, total, backup = trimui_smart_pro_gpt(
            head, lay, len(boot), len(payload) if payload else 0, len(env) if env else 0)
        # The custom GPT relocates boot-resource after the preserved boot/env
        # partitions. Update every offset used below before writing the payload;
        # otherwise the GPT points at the new location while the filesystem image
        # is written at KNULLI's old boot-resource offset (stage 1 then cannot find
        # /.rgosfs and the handheld appears to boot to a black screen).
        lay["p1_offset"], lay["p1_size"] = pl["boot"]
        lay["p2_offset"], lay["p2_size"] = pl["env"]
        lay["res_offset"], lay["res_size"] = pl["boot-resource"]
        print("RGOS Smart Pro layout: boot + env + boot-resource; SHARE is created on first boot")
        print(f"  boot-resource payload offset: {lay['res_offset']} bytes ({lay['res_offset'] // MIB} MiB)")
    elif a.compact:
        head, pl, total, backup = compact_gpt(head, lay, len(boot), len(rd_img) if rd_img else 0,
                                              len(payload) if payload else 0, len(env) if env else 0)
        for nm, key_o, key_s in (("boot", "p1_offset", "p1_size"), ("env", "p2_offset", None),
                                 ("ramdisk", "rd_offset", None), ("userdata", "data_offset", None),
                                 ("boot-resource", "res_offset", None)):
            if nm in pl:
                lay[key_o] = pl[nm][0]
                if key_s:
                    lay[key_s] = pl[nm][1]
        print("compact layout : " + ", ".join(f"{n} {o >> 20}+{z >> 20} MiB" for n, (o, z) in pl.items())
              + f" -> image {total >> 20} MiB")
    end = len(head)
    with open(a.output, "wb") as out:
        out.write(head)
        for off, data in segs:
            out.seek(lay["p1_offset"] + off)
            out.write(data)
            end = max(end, lay["p1_offset"] + off + len(data))
        if env is not None:
            out.seek(lay["p2_offset"])
            out.write(env)
            end = max(end, lay["p2_offset"] + len(env))
        if rd_img is not None:
            out.seek(lay["rd_offset"])
            out.write(rd_img)
            end = max(end, lay["rd_offset"] + len(rd_img))
        if payload is not None:
            out.seek(lay[pay_key])
            out.write(payload)
            end = max(end, lay[pay_key] + len(payload))
        if backup is not None:
            out.seek(total - len(backup))
            out.write(backup)
            end = total
        out.truncate(pad(end, SECTOR))

    if a.boot_fs == "fat":              # read the result back from the finished image
        with open(a.output, "rb") as f:
            if fat32_read(f, lay["p1_offset"]) != boot:
                die("verify: BOOT.IMG read back from the FAT32 partition differs from boot.img")
            f.seek(lay["p2_offset"])
            chk = f.read(len(env))
        loc = env_locate(chk)
        if not loc or b"fatload mmc" not in chk[loc[0]:loc[1]]:
            die("verify: patched U-Boot environment does not read back correctly")
        print("verify         : BOOT.IMG and U-Boot environment read back OK")
    if payload is not None:
        with open(a.output, "rb") as f:
            f.seek(lay[pay_key])
            if f.read(len(payload)) != payload:
                die("verify: payload read back from the image differs")
        print(f"payload        : {len(payload)} B at byte offset {lay[pay_key]} ({a.payload_part}), read back OK")
    print(f"image written: {a.output} ({os.path.getsize(a.output)} bytes)")


def newc_pack(ents):
    """newc cpio archive from (name, mode, rdev major, rdev minor, data) tuples."""
    out = bytearray()
    for ino, (name, mode, rmaj, rmin, data) in enumerate(ents, 1):
        nm = name.encode() + b"\0"
        out += b"070701" + b"".join(b"%08X" % v for v in (
            ino, mode, 0, 0, 1, 0, len(data), 0, 0, rmaj, rmin, len(nm), 0))
        out += nm + b"\0" * (-(110 + len(nm)) % 4)
        out += data + b"\0" * (-len(data) % 4)
    nm = b"TRAILER!!!\0"
    out += b"070701" + b"".join(b"%08X" % v for v in (0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, len(nm), 0))
    out += nm + b"\0" * (-(110 + len(nm)) % 4)
    return bytes(out)


def collect_extra(extra, have):
    """Return cpio entries for a directory tree, preserving symlinks.

    In particular, BusyBox applet links must stay symlinks: following each link
    and embedding the BusyBox executable again made the boot ramdisk enormous.
    """
    ents = []
    base = os.path.abspath(extra)
    have = set(have)
    for root, dirs, files in os.walk(base, followlinks=False):
        dirs.sort()
        rel = os.path.relpath(root, base)
        if rel != "." and rel not in have:
            ents.append((rel, 0o040755, 0, 0, b""))
            have.add(rel)

        # os.walk lists symlinked directories in dirs even when it does not
        # follow them. Emit them as symlinks and remove them from traversal.
        for dn in list(dirs):
            path = os.path.join(root, dn)
            if os.path.islink(path):
                name = os.path.normpath(os.path.join(rel, dn))
                ents.append((name, 0o120777, 0, 0, os.fsencode(os.readlink(path))))
                dirs.remove(dn)

        for fn in sorted(files):
            path = os.path.join(root, fn)
            name = os.path.normpath(os.path.join(rel, fn))
            if os.path.islink(path):
                mode = 0o120777
                data = os.fsencode(os.readlink(path))
            else:
                mode = 0o100755 if name.split("/")[0] in ("bin", "sbin", "lib") else 0o100644
                with open(path, "rb") as f:
                    data = f.read()
            ents.append((name, mode, 0, 0, data))
    return ents


def cmd_cpio(a):
    """Pack /init plus the bare directory skeleton into a gzip'd newc cpio (the boot.img ramdisk)."""
    with open(a.init, "rb") as f:
        init = f.read()
    ents = [  # name, mode, rdev major, rdev minor, data
        ("dev", 0o040755, 0, 0, b""),
        ("proc", 0o040755, 0, 0, b""),
        ("sys", 0o040755, 0, 0, b""),
        ("tmp", 0o041777, 0, 0, b""),
        ("run", 0o040755, 0, 0, b""),
        ("share", 0o040755, 0, 0, b""),
        ("mnt", 0o040755, 0, 0, b""),           # bootlog.c mounts SHARE on /mnt/rgos-share
        ("lib64", 0o120777, 0, 0, b"lib"),     # glibc built for aarch64 may look in /lib64
        ("dev/console", 0o020600, 5, 1, b""),   # kernel opens this before init runs
        ("init", 0o100755, 0, 0, init),
    ]
    if a.extra:
        ents += collect_extra(a.extra, {e[0] for e in ents})
    with open(a.output, "wb") as f:
        f.write(gzip.compress(newc_pack(ents), 9, mtime=0))
    print(f"ramdisk written: {a.output} ({os.path.getsize(a.output)} bytes)")


def cmd_payload(a):
    """RetroArch + core + libs as a raw (uncompressed) newc cpio behind a 4 KiB header. /init reads
    it straight from the SD card, so it cannot be gzip'd and does not have to fit boot.img."""
    raw = newc_pack(collect_extra(a.extra, set()))
    blob = (PAYLOAD_MAGIC + struct.pack("<Q", len(raw))).ljust(PAYLOAD_HDR, b"\0") + raw
    if len(blob) > PAYLOAD_MAX:
        die(f"payload is {len(blob)} B, but only {PAYLOAD_MAX} B (128 MiB) are reserved for it", 2)
    with open(a.output, "wb") as f:
        f.write(blob)
    print(f"payload written: {a.output} ({len(blob)} bytes, limit {PAYLOAD_MAX})")

def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    d = sub.add_parser("download")
    d.add_argument("--url", required=True)
    d.add_argument("--output", required=True)
    d.set_defaults(fn=cmd_download)
    f = sub.add_parser("fetch")
    f.add_argument("--url", required=True)
    f.add_argument("--outdir", required=True)
    f.add_argument("--env", type=int, default=1)
    f.add_argument("--max-gib", type=float, default=8.0)
    f.set_defaults(fn=cmd_fetch)
    r = sub.add_parser("repack")
    r.add_argument("--input", required=True)
    r.add_argument("--ramdisk", required=True)
    r.add_argument("--cmdline", required=True)
    r.add_argument("--output", required=True)
    r.add_argument("--merge-cmdline", type=int, default=0)
    r.set_defaults(fn=cmd_repack)
    m = sub.add_parser("assemble")
    m.add_argument("--knulli-dir", required=True)
    m.add_argument("--boot", required=True)
    m.add_argument("--output", required=True)
    m.add_argument("--boot-fs", choices=("fat", "raw"), default="raw")
    m.add_argument("--mmc-dev", type=int, default=0)
    m.add_argument("--payload", default=None)
    m.add_argument("--payload-part", choices=("boot-resource", "userdata"), default="boot-resource")
    m.add_argument("--ramdisk", default=None)
    m.add_argument("--compact", type=int, default=0)
    m.add_argument("--tsp-layout", type=int, default=0)
    m.set_defaults(fn=cmd_assemble)
    k = sub.add_parser("kmods")
    k.add_argument("--knulli-dir", required=True)
    k.add_argument("--output", required=True)
    k.add_argument("--extra-dir", action="append", default=[])
    k.set_defaults(fn=cmd_kmods)
    c = sub.add_parser("cpio")
    c.add_argument("--init", required=True)
    c.add_argument("--extra", default=None)
    c.add_argument("--output", required=True)
    c.set_defaults(fn=cmd_cpio)
    y = sub.add_parser("payload")
    y.add_argument("--extra", required=True)
    y.add_argument("--output", required=True)
    y.set_defaults(fn=cmd_payload)
    a = ap.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
