# Cover art

The launcher shows the image that matches the selected game beside the ROM list. You can
supply the images yourself, or let **Settings > Scraper** download them from the LaunchBox
Games Database (see [Scraping](#scraping-settings--scraper) below). Either way the images
are plain files on the SHARE partition, so you can mix both and replace any of them.

## Where to put files

On the SHARE partition (visible as a normal drive when you plug the SD card into a PC):

```
SHARE/boxart/<system-folder>/<name>.<ext>
```

`<system-folder>` is the same folder name used under `roms/` (see
[SYSTEMS_AND_ROMS.md](../games/SYSTEMS_AND_ROMS.md)). `<name>` can be either:

- the full ROM filename: `Super Mario World.sfc.png`
- the ROM filename without its extension: `Super Mario World.png`

Example:

```
SHARE/roms/snes/Super Mario World.sfc
SHARE/boxart/snes/Super Mario World.png
```

## Supported images

PNG, JPG/JPEG, BMP, GIF (first frame) and TGA, in any pixel size and colour depth
(progressive JPEG, interlaced PNG, 8/16-bit, transparency). Extensions can be upper or
lower case. The launcher tries them in this order: png, jpg, jpeg, bmp, gif, tga.

## How it is drawn

- The image is decoded once, scaled down to fit the panel with its aspect ratio kept
  (small images are enlarged at most 4x), and cached until you select another game.
- Transparent areas are blended onto the panel's card colour.
- Images over about 40 megapixels show **Image too large**, so the device does not run
  out of RAM. Resize those first.
- A corrupt or unknown file shows **Unsupported image**; no file shows **No cover art**.

## Tips

- Cover art is only shown in the ROM list of a system, not on Favorites or History.
- Small files load fastest. Something around 400x400 pixels is plenty for the panel.
- Names must match exactly, including spaces and punctuation.

## Scraping (Settings > Scraper)

**Settings > Scraper** downloads box art for the games you already have.

| Row | What it does |
|---|---|
| **Start scraping** / **Stop scraping** | Starts a run for the selected systems, or stops the one in progress. |
| **Update database** | Downloads a fresh copy of the LaunchBox database. |
| **Select all / none** | Switches every system on, or every system off. |
| *one row per system* | Switch (A) to include that system. Only systems that have games and that LaunchBox knows are listed. |

Your selection is remembered in `SHARE/scraper/systems.txt`.

**Needs:** the SHARE partition mounted and Wi-Fi connected (Settings > Connectivity).

**How a run goes**

1. The first run downloads the LaunchBox database (`Metadata.zip`, one large file) to
   `SHARE/scraper/`. It is kept, so later runs skip this step; use **Update database** to refresh it.
2. Every game of the selected systems that has no art yet is matched by system and title.
   Region tags such as `(USA)`, a leading or trailing "The", and punctuation are ignored, so
   `Legend of Zelda, The (USA).nes` finds *The Legend of Zelda*. Matching takes a few minutes.
3. For each match the best available image is downloaded into `SHARE/boxart/<system-folder>/`
   under the ROM's name. **3D art comes first**, then flat art, in this order:

   1. Box - 3D
   2. Cart - 3D
   3. Box - Front (then the reconstructed front, then fan art of the front)
   4. Cart - Front
   5. Title screenshot
   6. Gameplay screenshot

   Within one type, North America is preferred, then World / unspecified, then other regions.
   A game with none of these types is skipped.

The progress line shows at the top of the screen ("Downloading 12 of 87", "Done: 80 of 87 games
got art"). A run keeps going if you leave the Scraper screen, and is stopped when you start a game.

**Good to know**

- Games that already have art are skipped and never overwritten. To get new art for a game, delete
  its image from `SHARE/boxart/` first.
- A run handles up to 8192 games; run it again for the rest.
- Matching is by title, so it works best with normal No-Intro or Redump style names. Arcade ROM
  sets (CPS, FBNeo, MAME) are named by short codes like `sf2.zip`, but LaunchBox lists games by their
  full title, so those usually need art supplied by hand.
- 3D box art has a transparent background; it is blended onto the panel as described above.

**If a run fails**

The top line names the reason, and every step is also logged as `scraper: ...` in `SHARE/logs/rgos.log`
(the exact curl / unzip message is on the same line).

| Message | Meaning |
|---|---|
| *Database download failed: TLS error (is the date right?)* | Every download is HTTPS, and a certificate is only valid on the right date. The handheld has no network time, only its battery-backed clock. The Scraper reads the time from a plain-HTTP reply and sets the system clock when it is more than 5 minutes off, then tries once more. If it still fails, check that the clock at the top of the screen shows the right time. |
| *... DNS lookup failed* / *cannot connect* / *timed out* | Wi-Fi is joined but the internet is not reachable, or too weak. Run Settings > Connectivity > Test connection. |
| *... server refused it* | LaunchBox answered with an error (403 / 404). The exact status is in `rgos.log`. |
| *Art download failed: ...* | The first 8 images in a row failed (25 once some worked): the run stops instead of trying thousands more. |
| *No titles matched the database* | No ROM name matched a LaunchBox title for that system. See the note on names above. |
| *Matched N games, but none has art* | The titles exist but LaunchBox has none of the image types listed above for them. |
| *Database damaged: start again* | `Metadata.zip` was incomplete (Wi-Fi dropped, card full). It was deleted; start again. |

