<img src="https://raw.githubusercontent.com/RGOS-CFW/RGOS/main/projects/RGOS/logos/rgos-logo.png" width=192>

---

RG OS is an open source Linux emulation distribution for retro handhelds built on Buildroot using the Knulli Linux kernel and Device Trees and developed by a small community of enthusiasts. Our goal is to produce an operating system that has the features and capabilities that we need, and to have fun as we develop it.

# Guides
| I want to… | Guide |
|---|---|
| Install RG OS | [Flash to an SD card](https://rgos-cfw.github.io/docs/install-guide.html) |
| Check my device | [Supported devices](https://rgos-cfw.github.io/docs/devices.html) |
| Check supported systems| [Supported systems](https://rgos-cfw.github.io/docs/systems.html) |
| Update my device | [How to update](https://rgos-cfw.github.io/docs/updates.html) |
| Add games | [How to add games](https://rgos-cfw.github.io/docs/add-games.html) |

# Join the Discord!
By joining our [Discord Server](https://discord.gg/PmQeRvpGa), you can help grow our community as well as chat with us, get support and much more.

# Credits & Thanks
- Credits to Knulli for the Linux kernel, bootloader and Device Trees RG OS boots with.
- Thanks to the Buildroot, RetroArch and libretro projects and the authors of the emulator cores RG OS ships.
- The launcher uses the Inter typeface, licensed under the SIL Open Font License.
- Thanks to our testers for testing out RG OS, reporting bugs and giving feedback. 

## MiniLoong Pocket 1 (RK3566)

The MiniLoong target includes an experimental GPT proposal and U-Boot text environment based on the supplied KNULLI assets. See `devices/miniloong-pocket-1/PARTITIONING.md` and the device documentation. The proposed offsets are not vendor-verified; validate the BootROM/idbloader path and resource partition on a removable SD card before release.
