# MiniLoong Pocket 1

**SoC:** Rockchip RK3566  
**Boot source:** KNULLI assets supplied for the MiniLoong Pocket 1  
**Kernel/DTB:** `devices/miniloong-pocket-1/linux` and `rk3566-miniloong.dtb`

RGOS now has a distinct `MINILOONG` launcher hardware profile and a dedicated
workflow that validates and packages the exact KNULLI boot assets. The profile
uses Linux evdev input, does not assume UART gamepad MCUs or guessed power GPIOs,
and leaves framebuffer orientation to the kernel-reported geometry.

## Supplied boot chain

The device bundle preserves the KNULLI RK3566 kernel, MiniLoong DTB, LZ4
initramfs, U-Boot image, resource image, extlinux entry, board identifier,
hardware-revision example, and core manifest. The extlinux entry loads
`/boot/linux`, uses `/fdts`, and passes the `hwrev` environment value.

## Experimental partition map and U-Boot environment

RGOS now defines a manual, experimental GPT proposal in `devices/miniloong-pocket-1/partition-map.json` and `PARTITIONING.md`. It reserves the first 16 MiB for Rockchip boot stages, places the supplied 4 MiB FIT U-Boot image at the conventional 8 MiB offset, then defines BOOT (768 MiB FAT32), RESOURCE (16 MiB raw), RGOS (1 GiB payload), and SHARE (remaining card space). `tools/mk_miniloong_partition_map.sh` creates this GPT on an image file.

The text environment is in `devices/miniloong-pocket-1/boot-env/boot.env.txt`; `hwrev.ini` forces the MiniLoong board profile, and `extlinux.conf` points at the supplied kernel/initramfs/DTB. No binary environment blob is fabricated because the bundle does not specify environment size, CRC, redundant-copy layout, or sector offset.

**This is an engineering proposal, not a verified vendor map.** The supplied `0.uboot.img` is a FIT containing ATF/OP-TEE/U-Boot/MCU, but the archive does not include a separate `idbloader.img`. Confirm whether idbloader is in SPI/eMMC or required on SD, confirm the U-Boot offset and RESOURCE partition expectations, and test extlinux support over serial before public flashing. Do not write this experimental layout to internal eMMC.

## Build and validation status

Run **Package RGOS - MiniLoong Pocket 1 (KNULLI RK3566)** from GitHub Actions to package the boot files, partition proposal, and environment files. A complete, hardware-validated flashable RGOS image still requires the actual RGOS rootfs payload and serial validation of the board's early boot stages.
