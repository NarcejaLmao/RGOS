# MiniLoong Pocket 1 experimental SD layout

This is an RGOS-authored *proposed* layout because the supplied asset bundle contains no reference disk image/GPT dump. It is not represented as a verified KNULLI factory layout.

## Raw offsets (512-byte sectors)

| Region | Start | End (exclusive) | Size | Use |
|---|---:|---:|---:|---|
| BootROM loader reservation | 64 | 16384 | 8 MiB minus 32 KiB | Reserved; no supplied idbloader |
| U-Boot FIT | 16384 | 24576 | 4 MiB | `0.uboot.img` at 8 MiB |
| Alignment gap | 24576 | 32768 | 2 MiB | Reserved |

The raw FIT image identifies itself as a FIT containing ATF/OP-TEE/U-Boot/MCU. The archive does not provide a separate `idbloader.img`. Some RK3566 boards require that stage separately, so this package does not claim the 8 MiB write alone is sufficient to boot every production unit.

## GPT partitions (1 MiB aligned)

| # | Name | Size | Filesystem | Purpose |
|---:|---|---:|---|---|
| 1 | BOOT | 768 MiB | FAT32 | extlinux, kernel, initramfs, DTB, hwrev and boot config |
| 2 | RESOURCE | 16 MiB | raw | supplied `resource.img` |
| 3 | RGOS | 1024 MiB | ext4/squashfs payload | RGOS system payload |
| 4 | SHARE | remaining | exFAT | ROMs, BIOS, saves, states and logs |

The image builder must grow SHARE to the card's final usable sector and keep the GPT backup header at the end. BOOT paths follow the supplied KNULLI extlinux layout: `/boot/linux`, `/boot/initrd.lz4`, and `/fdts/rk3566-miniloong.dtb`.

## Environment

`boot-env/boot.env.txt` is a text environment intended for U-Boot `env import -t` from BOOT. `hwrev.ini` is also placed on BOOT for the supplied KNULLI board-detection script. This avoids inventing a binary `uboot.env` size, CRC, redundant-copy layout, or sector offset absent from the archive.

`extlinux.conf` supplies a fixed MiniLoong DTB and board argument. If U-Boot's compiled-in extlinux support is absent, this boot method will need a board-specific `bootcmd` script; the supplied ZIP does not include the U-Boot `.config` or source to prove that feature set.

## Validation required before release

1. Confirm serial U-Boot prompt and whether `idbloader` is already in SPI/eMMC or required on SD.
2. Confirm the board's actual U-Boot raw write offset and resource partition expectation.
3. Confirm U-Boot supports extlinux and FAT on the selected MMC device.
4. Boot with serial console and validate LCD, audio, controls, Wi-Fi, Bluetooth, suspend and shutdown.

Do not flash this experimental layout to internal eMMC. Test on a removable SD card with a recoverable backup.

## RGOS build output behavior

The RGOS builder creates its own small gzip-compressed `newc` initramfs containing the RGOS stage-1 loader, because the stock KNULLI initramfs starts the KNULLI userspace rather than mounting the RGOS partition. The original supplied `initrd.lz4` is retained on BOOT as `/boot/knulli-initrd.lz4` for diagnostics/recovery. The supplied kernel, both MiniLoong DTBs, U-Boot FIT, resource image, board metadata, core manifest and boot configuration are retained in the image.
