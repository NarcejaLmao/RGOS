# Building RG OS

## Quick start

```sh
./build.sh                                   # TrimUI Smart Pro (default)
DEVICE=trimui-smart-pro-s ./build.sh         # TrimUI Smart Pro S
DEVICE=trimui-brick ./build.sh               # TrimUI Brick (also: ./build.sh brick)
DEVICE=anbernic-rg35xx-h ./build.sh          # Anbernic RG35XX H
DEVICE=anbernic-rg34xx-sp ./build.sh         # Anbernic RG34XX-SP
```

The result is `out/RG OS-<device>.img.gz`. Flash it with the steps on the
[device page](../devices/TRIMUI_SMART_PRO.md). `dd` overwrites whatever you point it at,
so double-check the target with `lsblk`.

`./build.sh` just calls `scripts/build.sh`. `make build`, `make test`, `make clean`
(removes `work/` and `out/`) and `make distclean` (also removes `.cache/`) are
available too.

## Host requirements

Linux with internet access (not root): `curl git make python3 gzip` plus Buildroot's
requirements. On Debian/Ubuntu:

```sh
sudo apt install build-essential patch perl rsync wget cpio unzip bc file xz-utils
```

## What gets built

RG OS takes the bootloader, partition table and vendor kernel from a Knulli release
image and replaces everything above that: a static `/init`, the launcher, RetroArch
with a framebuffer video driver, and the emulator cores. The userland is cross-built by
Buildroot (a pinned aarch64 glibc toolchain) through the `RGOS` external tree. The libretro cores are the
prebuilt aarch64 buildbot packages, downloaded at build time (`CORES_URL`), packed into the payload
and installed to `SHARE/cores/` on first launch. See
the header of `scripts/build.sh` for the full description.

## Common environment variables

| Variable | Meaning |
|---|---|
| `DEVICE` | Device id; selects the Knulli asset and launcher profile |
| `KNULLI_TAG`, `KNULLI_CODENAME`, `KNULLI_IMG_URL` | Which Knulli image to take boot files from |
| `BOOT_FS` | `raw` (default) or `fat` boot partition layout |
| `CMDLINE` | Extra kernel command line, e.g. `rgos.rot=270 rgos.fb=native` |
| `GPU_DIR` | GPU stack for hardware-rendered cores (Flycast): libEGL/libGLESv2 + vendor libs, GPU modules and firmware, Knulli's GLES Flycast (`tools/grab_gpu.sh`). Smart Pro / Brick only |
| `KMODS_DIR` | Extra kernel modules to put in the ramdisk (`tools/grab_kmods.sh`) |
| `CORES_URL` | Base URL of the libretro buildbot cores packed into the image |
| `BUILDROOT_VERSION`, `BUILDROOT_SHA256` | Buildroot release and optional checksum |
| `WORK`, `OUT` | Work and output directories |

Point `CORES_URL` at a pinned mirror when you need a reproducible build.

## GitHub Actions

| Workflow | Use |
|---|---|
| `build-<device>.yml` | Build one device's image |
| `release-all-devices.yml` | Build the selected devices and publish a release (tag `YYYYMMDD`) |

Run them from the Actions tab with **Run workflow**.

## Tests

```sh
make test        # or: bash projects/RGOS/tests/run.sh
```

Host-only tests, no hardware or Buildroot needed: launcher device profiles, the input
self-test, the quit effect at every rotation, favorites/history storage and the
RetroArch framebuffer driver.

## Adding a system

1. Add an entry to `SYSTEMS[]` and the core to `CORES[]` in `launcher.c` in the [rgos-frontend](https://github.com/RGOS-CFW/rgos-frontend) repo
   (`CORES[]` is also the list `scripts/build.sh` downloads).
2. Make sure the core's `<name>_libretro.so.zip` exists on the buildbot (`CORES_URL`), and add it to the
   download list in `scripts/build.sh`.
3. Document it in [SYSTEMS_AND_ROMS.md](../games/SYSTEMS_AND_ROMS.md).


## Installing updates

Every device build also creates `out/RGOS-<device>.tar`. To update an existing RG OS
card without reflashing it, copy the matching device archive into the `update` folder
at the root of the SHARE partition (create the folder if it does not exist), safely
eject the card, and boot the handheld. RG OS checks `SHARE/update` before starting
the launcher, verifies the archive checksums and device target, updates the boot and
RetroArch payload partitions, moves the archive into `SHARE/update/applied`, and
reboots. Use only the archive built for the exact device and keep power connected
during the update. Do not interrupt the update.

## The RG OS partition (squashfs / ext4)

`boot.img` only contains Knulli's kernel plus a ~1 MB static stage-1 loader
(`distributions/RGOS/src/init/stage1.c`). Everything else - the real `/init`, `rgos-launcher`,
BusyBox, RetroArch, the glibc runtime, Knulli's kernel modules/firmware and the preinstalled cores -
is packed into one read-only image that is written to the payload partition of the SD card
(`boot-resource`; `userdata` on the Smart Pro S). At boot, stage 1 waits for that partition, mounts it
on `/rgos` (squashfs, then ext4), links `/bin /sbin /lib` and the contents of `/etc` into it and
`exec`s `/rgos/init`. Nothing is unpacked into RAM any more.

| Variable | Default | Meaning |
| --- | --- | --- |
| `ROOTFS_FS` | `squashfs` | `squashfs` (needs `mksquashfs`) or `ext4` (needs `mkfs.ext4` from e2fsprogs >= 1.43; no journal, read-only) |
| `ROOTFS_COMP` | `gzip` | squashfs compressor: `gzip`, `xz`, `zstd`, `lzo`, `lz4` - the kernel needs the matching decompressor |
| `ROOTFS_MAX` | 128 MiB | largest image; the build fails (it never drops cores) if the image is bigger |

Install the tools with `apt install squashfs-tools e2fsprogs`.

Notes:

* First-boot setup now keeps a 128 MiB `boot-resource` partition for the image (and shrinks `userdata` to
  16 MiB). Cards that were set up by an older RG OS have 64 MiB there: re-flash them with the full
  image. The in-place updater refuses an update image that does not fit the partition.
* The updater copies itself and BusyBox to RAM before it overwrites the partition it is running from.
* The archive is unpacked into `SHARE/update/.work`, not into RAM. An archive that is damaged, has a bad checksum,
  targets another device or does not fit the partitions is moved to `SHARE/update/failed` (the reason is in
  `logs/updater.log`) so it is not retried on every boot.
* If stage 1 cannot find or mount the partition it prints the reason on the console/UART, feeds the
  watchdog for two minutes and then reboots.

## GPU stack (Dreamcast / Flycast)

```
sudo tools/grab_gpu.sh <knulli-a133-trimui-smart-pro .img> gpu     # prints GPU_MANIFEST.txt
GPU_DIR=$PWD/gpu DEVICE=trimui-smart-pro ./build.sh
```

The libraries are the GPU vendor's (proprietary, taken from Knulli, not redistributed by this repo). RetroArch does not link
them: `rgos_gfx.c` `dlopen()`s `libEGL.so`/`libGLESv2.so`, makes an EGL pbuffer context, gives the core an FBO and reads each
finished frame back into the normal scale/rotate path. `/init` loads the GPU modules (`pvrsrvkm`, `dc_sunxi`) with the other
modules; check `/tmp/modload.log` and `/dev/pvrsrvkm` on the device. Flycast has to be a GLES build: the buildbot core only
requests Vulkan / desktop OpenGL, so `grab_gpu.sh` also takes Knulli's Flycast if present. Set `RGOS_GPU_LIBDIR` to point the
driver at another library directory. Untested on hardware.
