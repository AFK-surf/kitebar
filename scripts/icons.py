"""Repack the supplied 1024px artwork. Only regeneration needs Pillow."""
from pathlib import Path

from PIL import Image

assets = Path(__file__).resolve().parents[1] / "packaging"
for system in ("macos", "windows"):
    (assets / system).mkdir(exist_ok=True)
# The source already includes ~10% transparent padding on each side.
with Image.open(assets / "Kitebar.png") as icon:
    assert icon.size == (1024, 1024) and icon.mode == "RGBA"
    icon.save(assets / "macos/Kitebar.icns")
    icon.save(assets / "windows/Kitebar.ico",
              sizes=[(n, n) for n in (16, 20, 24, 32, 40, 48, 64, 128, 256)])
