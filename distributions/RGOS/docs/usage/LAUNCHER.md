# Using the launcher

## Controls

| Button | Action |
|---|---|
| D-pad | Move; in game lists, left/right jumps 10 entries |
| A or Start | Select / play |
| B | Back |
| X | Add or remove a favorite (in game lists) |
| L / R | Adjust a value (in Settings); in the Scraper's system list, jump 5 rows |
| Select + Start | Quit the running game back to the launcher |
| Menu + Start | Force-quit the running game (TrimUI) |

RetroArch's in-game menu also has a **Quit game** entry.

## Home screen

Six buttons, three per row by default: **Games**, **Favorites**, **History**,
**Settings**, **Restart** and **Power off**.

- **Games**: pick a system, then a game. Systems without games are hidden. Cover art
  appears beside the list, see [COVER_ART.md](../artwork/COVER_ART.md).
- **Favorites**: games you starred with X. Kept sorted by system, then name.
- **History**: the last 30 distinct games you played, newest first.


Favorites and history are plain text files, `SHARE/config/favorites.txt` and
`history.txt`, with one `<rom folder>/<file name>` per line. You can edit them on a PC.

## Settings

- **General**: timezone, 12-hour clock, brightness.
- **Controller**: run the button mapper again, flip the X or Y axis of both sticks, and recalibrate the sticks. On first boot, RG OS asks you to map every face, shoulder, trigger, Start/Select and D-pad control. The H700 mapper also learns the four analog stick axes; the TrimUI Smart Pro mapper learns the UART button-bit assignments and uses the existing stick calibration.
- **Customizability**: **Color scheme** — Midnight (default), Daylight, Forest, Sunset, Violet or Mono. A or R = next, L = previous; it applies immediately.
  - **Joystick LEDs** (Smart Pro only): White (default), Red, Orange, Yellow, Green, Cyan, Blue, Purple, Pink or Off. A or R = next, L = previous; it applies immediately and is remembered.
  - **Home layout**: choose how many buttons sit in a row (2, 3 or 4; L/R or A), show or hide each home button (A) and reorder them (L = up, R = down). **Settings** can't be hidden, so you can always get back here. **Reset layout** restores the default.

- **Connectivity**: **Wi-Fi** switch, **Network** (scan with X, connect with A; secured networks ask
  for the password, 8 to 63 characters), **Test connection** (checks that you are connected, have an
  IP address and can reach the internet by address and by name, and says which step failed) and
  **Forget network**. The network is saved in
  `SHARE/config/wifi.conf`. The Wi-Fi driver is bundled for the Smart Pro; if it cannot start, the
  status line says why and `SHARE/logs/wifi.log` has details.

- **Scraper**: downloads cover art for your games from the LaunchBox Games Database, 3D box art
  first. **Start scraping** / **Stop scraping**, **Update database**, **Select all / none**, and one
  switch per system to choose which systems are scraped (the choice is remembered). Needs Wi-Fi.
  Details in [COVER_ART.md](../artwork/COVER_ART.md#scraping-settings--scraper).

Settings and controller mappings are saved in `SHARE/config/rgos.cfg`, so they survive restarts and OS updates that preserve SHARE. The first-boot mapper starts after SHARE is mounted and the controller is detected.

## Cores

The cores shipped in the image (libretro buildbot packages) are installed once, the first time the
launcher runs with SHARE mounted. There is no on-device installer: a core you delete from
`SHARE/cores/` stays deleted, and a core is only added by building the image with it.

## Troubleshooting

- **"SHARE partition not mounted"**: first-boot setup has not finished or the card is
  not the one RG OS was flashed to. See the device page for first-boot details.
- **A game does not appear**: check the folder name and extension against
  [SYSTEMS_AND_ROMS.md](../games/SYSTEMS_AND_ROMS.md).
- **"Core not installed"**: the system's core is missing from `SHARE/cores/`. It is installed on the first launch after flashing; if you deleted it, reflash or copy the aarch64 `<core>_libretro.so` back into `SHARE/cores/`.
- **A game starts and returns immediately**: read `SHARE/logs/retroarch.log`; a missing
  BIOS or wrong ROM-set version is the usual cause.
