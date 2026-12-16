# MiniLoong Pocket 1 KNULLI boot assets

These are the exact board boot assets supplied in `miniloong pocket 1.zip`.

- SoC: Rockchip RK3566
- Board ID: `rk3566-miniloong`
- Kernel: KNULLI `linux` (40,696,320 bytes in the supplied archive)
- Main DTB: `rk3566-miniloong.dtb`
- Initramfs: KNULLI `initrd.lz4`
- U-Boot: supplied `0.uboot.img` (renamed `uboot.img`)
- Resource image: supplied `resource.img`
- Boot arguments and board revision example are retained verbatim.

Do not substitute an H700/A133 kernel or DTB. The supplied `extlinux.conf` is the
source boot entry and uses `/boot/linux`, `/boot/initrd.lz4`, `/fdts`, and the
`hwrev` environment value. `knulli-boot.conf` is KNULLI's Batocera-style
configuration template; it is preserved as an input/reference, not treated as a
partition table.

The supplied archive does not contain a disk image or GPT/partition map. Thus
these assets can be staged and validated, but a flashable SD image still needs a
verified RK3566 partition layout/bootloader environment. The build must not guess
those sector offsets.


The standard CI build preinstalls the complete set of cores declared by the RGOS frontend. The supplied KNULLI asset ZIP does not include a matching kernel-module tree, so hardware requiring loadable modules (including Wi-Fi, if its driver is modular) needs a matching module bundle before it can be enabled.
