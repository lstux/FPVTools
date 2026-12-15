#!/usr/bin/env python3
"""Test data for test_png: an OSM-like palette PNG tile and the raw tile make_tiles.py would write for it
(theme "osm": RGB565 big-endian, no recolouring)."""
import sys

from PIL import Image, ImageDraw

img = Image.new("RGB", (256, 256), (242, 239, 233))
d = ImageDraw.Draw(img)
d.rectangle([20, 30, 120, 90], fill=(170, 211, 223))           # water
d.line([0, 200, 255, 140], fill=(247, 250, 191), width=9)      # road
d.line([128, 0, 128, 255], fill=(255, 255, 255), width=5)
d.ellipse([150, 20, 230, 100], fill=(205, 235, 176))           # park
d.text((10, 230), "OSM", fill=(0, 0, 0))
pal = img.convert("P", palette=Image.ADAPTIVE, colors=64)       # OSM serves 8-bit palette PNGs
pal.save(sys.argv[1], optimize=True)
rgb = pal.convert("RGB").tobytes()
raw = bytearray()
for i in range(0, len(rgb), 3):
    v = ((rgb[i] & 0xF8) << 8) | ((rgb[i + 1] & 0xFC) << 3) | (rgb[i + 2] >> 3)
    raw += bytes((v >> 8, v & 0xFF))
open(sys.argv[2], "wb").write(raw)
