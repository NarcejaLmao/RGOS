# RG OS — TrimUI Smart Pro S (TG5050 / Allwinner A523)

The Smart Pro S is a separate RG OS target. It is **not** the TrimUI Smart Pro (TG5040 / A133), and it does not use the Smart Pro's Buildroot CPU profile or its default hardware assumptions.

## Target architecture

- SoC: Allwinner A523, ARM64 Cortex-A55 CPU cluster.
- Display: 1280×720 class panel; the launcher now trusts the framebuffer geometry and stride reported by the active kernel. It does not force a portrait framebuffer layout.
- Input: Linux evdev gamepad devices are supported and forwarded to a stable RG OS virtual gamepad. The legacy `ttyAS` MCU path remains available as a fallback.
- Kernel/boot chain: this target continues to use the matching KNULLI vendor bootloader, kernel and DTB. The mainline A523 work is not selected as the default boot path because its current public status reports that the display pipeline binds but still does not produce a usable image on hardware.
- Userland: a dedicated Buildroot defconfig targets Cortex-A55 (`rgos_tsps_defconfig`). The Smart Pro's A133/Cortex-A53 configuration is not used for this device.

## Build

```sh
DEVICE=trimui-smart-pro-s ./build.sh
```

The GitHub Actions workflow is `.github/workflows/build-trimui-smart-pro-s.yml`. It is independent of the Smart Pro and RG35XX H workflows.

## Input behavior

The launcher scans `/dev/input/event*`, identifies gamepad-capable devices, and forwards their Linux key/axis events to the RG OS uinput device. This is the default input path. To use the legacy UART MCU parser on a kernel that exposes the controllers only as serial streams, explicitly add `rgos.padl=ttyAS7 rgos.padr=ttyAS5` to the kernel command line. The UART ports are not opened by default, avoiding competition with a kernel input driver.

No GPIO is driven by default. The former PK15/GPIO 335 setting was an unverified board-level assumption and is no longer enabled automatically. If the serial controller path is needed and the controller rail is not already enabled by the kernel, collect hardware diagnostics first and then set an explicit `rgos.pwr=` override only after the correct GPIO has been confirmed.

Optional kernel-command-line overrides remain supported:

- `rgos.padl=ttyAS7` and `rgos.padr=ttyAS5` — serial controller endpoints.
- `rgos.baud=9600` — serial baud rate.
- `rgos.pwr=` — explicitly disable GPIO handling; a non-empty value is only for a confirmed board pinout.
- `rgos.fb=native` — use the kernel-reported framebuffer geometry.
- `rgos.fb=portrait` — force the legacy portrait-memory interpretation only if a device boot log proves it is required.
- `rgos.rot=0|90|180|270` — set display rotation.
- `rgos.tz=<POSIX TZ>` — initial timezone; the saved SHARE setting takes precedence.

## Image layout and storage

The Smart Pro S workflow uses the KNULLI Smart Pro S image as the source of the board-specific boot chain and keeps its stock partition table unchanged, like every other device (`boot-resource`, `env`, `boot`, `ramdisk`, `userdata`). RG OS writes its boot image to `boot`, its stage-1 ramdisk to `ramdisk`, and the RetroArch payload to the start of Knulli's 512 MiB `userdata` partition (`boot-resource` stays Knulli's). The build refuses a payload that does not fit. Because `userdata` is the last partition, the flashed image is about 6 GiB (the gzip is small). `COMPACT_LAYOUT=1` builds the experimental re-laid-out table instead.

The first boot creates the exFAT `SHARE` partition in free card space. ROMs and user data are stored under `/share`, for example `/share/roms/nes` and `/share/saves`.

## Diagnostics and validation

The Smart Pro S boot log collector remains enabled for this target. It records kernel command line, framebuffer and DRM nodes, loaded modules, process list, kernel log, first-boot SHARE output and launcher progress to the reserved diagnostic area. Use:

```sh
python3 tools/read_log.py /dev/sdX       # Linux
python3 tools/read_log.py \\.\PhysicalDrive2  # Windows, elevated terminal
```

A successful cross-build or image assembly is not proof of hardware compatibility. The firmware still needs to be boot-tested on a real Smart Pro S. In particular, verify:

1. the kernel reaches `/init` and creates `SHARE`;
2. `/dev/fb0` is present and its reported `xres`, `yres`, `line_length` and virtual size match the actual panel memory layout;
3. the controller appears as an evdev gamepad or the UART diagnostic counters receive valid frames;
4. all kernel modules and firmware required by the vendor kernel are available at boot;
5. sleep, reboot and power-off behavior work correctly.

Do not use the Smart Pro's `device.h` profile or its A133 Buildroot defconfig as a substitute for this target.

See [SYSTEMS_AND_ROMS.md](../games/SYSTEMS_AND_ROMS.md) for ROM folders, file types and BIOS files for every system.


## Diagnostic logs

All RG OS device builds write diagnostic logs to the `logs/` folder on the `SHARE` partition. The boot collector retries mounting SHARE while first-boot partition setup completes and records snapshots at approximately 12, 25 and 90 seconds after startup. The main files are:

- `logs/boot.log` — boot snapshots, device discovery, mounts, processes and init status.
- `logs/dmesg.log` — kernel ring-buffer snapshots from `dmesg`.
- `logs/share.log`, `logs/modload.log`, `logs/updater.log` and `logs/launcher-progress.log` — individual subsystem logs.
- `logs/rgos.log`, `logs/retroarch.log` and `logs/wifi.log` — init/launcher, game-session and Wi-Fi diagnostics. Wi-Fi interface snapshots are recorded during boot; RetroArch output appears after a game is launched.

The boot snapshots are collected on every supported RG OS device, not only the Smart Pro S.
