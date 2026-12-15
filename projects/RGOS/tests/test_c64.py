#!/usr/bin/env python3
"""Static integration checks for Commodore 64 / VICE x64 support."""
from pathlib import Path
ROOT = Path(__file__).resolve().parents[3]
launcher = (ROOT / "work/rgos-frontend/launcher.c").read_text()
docs = (ROOT / "distributions/RGOS/docs/games/SYSTEMS_AND_ROMS.md").read_text()
assert '{"Commodore 64", "c64", "vice_x64_libretro.so", ".d64' in launcher
assert '{"vice_x64_libretro.so", "VICE x64 (Commodore 64)"}' in launcher
assert '`c64` | VICE x64' in docs
print("Commodore 64 / VICE x64 integration: ok")
