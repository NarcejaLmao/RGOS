# Systems and ROMs

Games live on the **SHARE** partition, an exFAT partition that RG OS creates in the free
space of the SD card on first boot. It shows up as a normal drive on any PC.

## SHARE layout

| Folder | What it is for |
|---|---|
| `roms/<system>/` | Your games, one folder per system (table below) |
| `boxart/<system>/` | Optional cover art, see [COVER_ART.md](../artwork/COVER_ART.md) |
| `bios/` | BIOS and system files the cores need (RetroArch `system_directory`) |
| `saves/` | In-game saves |
| `states/` | Save states |
| `cores/` | Installed libretro cores (preinstalled from the image on first launch); `cores/install/` is scratch space for that step |
| `config/` | Launcher settings (`rgos.cfg`), `favorites.txt`, `history.txt` and `wifi.conf` |
| `logs/` | `rgos.log`, `retroarch.log` and `wifi.log`, useful for bug reports |

A system's core must be present in `cores/` (it is preinstalled on first launch). Only systems that have at least one game in their folder appear in the Games menu.

## Systems

| System | ROM folder | Core | File types |
|---|---|---|---|
| NES | `nes` | fceumm | .nes .fds .unf .unif .zip |
| Atari 2600 | `atari2600` | stella2014 | .a26 .bin .zip |
| Atari 5200 | `atari5200` | a5200 | .a52 .bin .car .zip |
| Atari 7800 | `atari7800` | prosystem | .a78 .bin .zip |
| Atari Lynx | `lynx` | Handy | .lnx .lyx .zip |
| Game Boy | `gb` | gambatte | .gb .dmg .zip |
| Game Boy Color | `gbc` | gambatte | .gbc .zip |
| Game Boy Advance | `gba` | mGBA | .gba .agb .zip |
| Commodore 64 | `c64` | VICE x64 | .d64 .d71 .d81 .g64 .x64 .t64 .tap .prg .p00 .crt .m3u .zip |
| ColecoVision | `colecovision` | Gearcoleco | .col .cv .bin .rom .zip |
| Game Gear | `gamegear` | Genesis Plus GX | .gg .bin .zip |
| Sega Master System | `mastersystem` | Genesis Plus GX | .sms .bin .zip |
| Sega Genesis | `genesis` | Genesis Plus GX | .md .mdx .gen .smd .bin .zip |
| Super Nintendo | `snes` | Snes9x | .sfc .smc .swc .fig .bs .zip |
| WonderSwan | `wswan` | Beetle Cygne | .ws .zip |
| WonderSwan Color | `wswanc` | Beetle Cygne | .wsc .pc2 .zip |
| Capcom CPS1 / CPS2 / CPS3 | `cps1` `cps2` `cps3` | FBAlpha 2012 | .zip |
| FinalBurn Neo | `fbneo` | FBNeo | .zip .7z |
| MAME | `mame` | MAME 2003-Plus | .zip .7z |
| MAME 2003-Plus | `mame2003plus` | MAME 2003-Plus | .zip .7z |
| Neo Geo | `neogeo` | Geolith | .neo .cue .chd |
| Neo Geo Pocket | `ngp` | Beetle NeoPop | .ngp .ngc .zip .7z |
| Neo Geo Pocket Color | `ngpc` | Beetle NeoPop | .ngp .ngc .zip .7z |
| PC Engine | `pce` | Beetle PCE Fast | .pce .cue .ccd .chd .iso .img .bin |
| PICO-8 | `pico8` | Retro8 | .p8 .png |
| PlayStation | `psx` | PCSX-ReARMed | .cue .chd .pbp .iso .bin .img .mdf .toc .cbn .ccd .m3u .exe |
| Sega Dreamcast | `dreamcast` | Flycast | .gdi .cdi .chd .cue .m3u |

The authoritative list is the `SYSTEMS[]` table in `launcher.c` in the rgos-frontend repo.

## Arcade notes

Arcade ROM sets must match the core's version. CPS1/2/3 use sets from the FBA 0.2.97.29
era, FBNeo and current MAME use their own current sets, and MAME 2003-Plus uses MAME
0.78-era sets. A set from the wrong version usually fails to start; check
`SHARE/logs/retroarch.log` for the reason. Keep `.zip` files zipped.

## Limits

- Up to 1024 games are listed per system.
- Filenames must be shorter than 96 bytes.
- Hidden files (starting with `.`) are ignored.


## Logs

Diagnostic logs are stored in `SHARE/logs/` so they can be opened directly from a computer. Boot, kernel, init, updater, SHARE, module-loader, launcher and Wi-Fi diagnostics are collected during startup. `retroarch.log` is populated when RetroArch is launched for a game. Logs are appended incrementally and are not cleared by later boot snapshots.

**ColecoVision BIOS:** Gearcoleco needs the ColecoVision BIOS as `bios/colecovision.rom` on the SHARE partition. RG OS does not ship it; supply your own copy.

**Commodore 64:** VICE x64 is started with the gamepad as joystick only (no keyboard), so games that need typing or keys cannot be played. The core normally needs no external BIOS.
