# Building RGOS for MiniLoong Pocket 1

Run **Actions → Build RGOS - MiniLoong Pocket 1 → Run workflow**. The workflow builds the RGOS userspace with Buildroot, packages the stage-1 initramfs, assembles the GPT SD-card layout, and uploads `RGOS-miniloong-pocket-1.img.gz`.

For a native Ubuntu 24.04 build, install the packages listed in the workflow, then run:

```sh
DEVICE=miniloong-pocket-1 \
ROOTFS_FS=squashfs ROOTFS_COMP=gzip ROOTFS_MAX=1073741824 \
PREINSTALL_CORES=1 \
bash ./scripts/build.sh
```

The assembler needs `sudo` for loop devices and filesystem creation. Output is written to `out/`.

## Important boot-chain limitation

The supplied asset archive contains `uboot.img` (a 4 MiB RK3566 FIT image), but does not contain a separate `idbloader.img` or a reference factory SD image/GPT dump. The current assembler writes that FIT image at the commonly used 8 MiB offset and uses the experimental partition map in `partition-map.json`. This is sufficient to produce a complete, structurally partitioned RGOS image, but it does **not** prove that the MiniLoong Pocket 1 BootROM can start it. Some RK3566 boards require idbloader stages or board-specific raw offsets that are not present in the supplied archive.

The image must be tested on a removable SD card with a recoverable stock backup. Do not write it to internal eMMC. Validate the bootloader handoff and serial console before treating it as a release image.

The initial device profile uses Linux evdev input and does not drive guessed power GPIOs. Controls, display rotation, audio, Wi-Fi/Bluetooth, suspend, and shutdown still require physical-device validation.


## Included software and hardware-module limitations

The GitHub Actions workflow sets `PREINSTALL_CORES=1`. It downloads every core listed by the RGOS frontend's core table, validates each AArch64 shared object and its required shared libraries, and places the core ZIP packages in the RGOS system image for first-boot installation. A missing or invalid core fails the build instead of silently producing a partial core set.

The supplied MiniLoong bundle contains a kernel image and device trees, but no matching `/lib/modules` tree or standalone kernel-module archive. The build therefore cannot safely invent or reuse modules from another SoC/kernel build. Wi-Fi and any other hardware requiring loadable modules remain unavailable until a module bundle built for this exact kernel is supplied. Kernel built-in drivers continue to work without a module bundle.
