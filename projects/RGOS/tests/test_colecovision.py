#!/usr/bin/env python3
"""Static integration checks for ColecoVision / Gearcoleco support."""
from pathlib import Path
ROOT = Path(__file__).resolve().parents[3]
launcher = (ROOT / "work/rgos-frontend/launcher.c").read_text()
docs = (ROOT / "distributions/RGOS/docs/games/SYSTEMS_AND_ROMS.md").read_text()
assert '{"ColecoVision", "colecovision", "gearcoleco_libretro.so", ".col .cv .bin .rom .zip", "1.3333"}' in launcher
assert '{"gearcoleco_libretro.so", "Gearcoleco (ColecoVision)"}' in launcher
assert '`colecovision` | Gearcoleco' in docs and 'bios/colecovision.rom' in docs
print("ColecoVision / Gearcoleco integration: ok")
