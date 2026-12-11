#!/usr/bin/env python3
"""Converts the frames written by build/shots (native little-endian RGB565, 320x240) to PNG."""
import glob
import os
import sys

from PIL import Image

for path in sorted(glob.glob(os.path.join(sys.argv[1], "*.rgb565"))):
    data = open(path, "rb").read()
    w, h = 320, 240
    img = Image.new("RGB", (w, h))
    px = []
    for i in range(0, len(data), 2):
        v = data[i] | data[i + 1] << 8
        r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
        px.append((r * 255 // 31, g * 255 // 63, b * 255 // 31))
    img.putdata(px)
    img = img.resize((w * 2, h * 2), Image.NEAREST)  # easier to look at
    img.save(path[:-7] + ".png")
    os.remove(path)
    print(path[:-7] + ".png")
