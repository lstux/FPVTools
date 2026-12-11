#!/usr/bin/env python3
"""Writes made-up map tiles (dark theme) in the BikeCopilot SD layout, for the PC screenshots only.
Usage: fake_tiles.py <sd dir>   ->  <sd>/tiles_dark/<z>/<x>/<y>.raw  (RGB565 big-endian 256x256) + route.gpx
The 'map' is random roads, a river and parks around Angers: it only has to look like a map."""
import math
import os
import random
import sys

from PIL import Image, ImageDraw

LAT, LON = 47.4784, -0.5632
RX, RY = 6, 4  # tiles around the centre at z15 (scaled for other zooms)


def world(lat, lon, z):
    n = 256 * 2 ** z
    s = math.sin(math.radians(lat))
    return (lon + 180) / 360 * n, (0.5 - math.log((1 + s) / (1 - s)) / (4 * math.pi)) * n


def main(out):
    rnd = random.Random(7)
    # features in z15 world pixels
    cx, cy = world(LAT, LON, 15)
    x0, y0 = (int(cx // 256) - RX) * 256, (int(cy // 256) - RY) * 256
    W, H = (2 * RX + 1) * 256, (2 * RY + 1) * 256
    parks = [(rnd.uniform(0, W), rnd.uniform(0, H), rnd.uniform(30, 90), rnd.uniform(20, 60)) for _ in range(9)]
    river = [(-50, H * 0.7)] + [(W * t, H * (0.7 - 0.35 * t) + 40 * math.sin(t * 9)) for t in [i / 20 for i in range(1, 21)]]
    roads = []
    for _ in range(26):  # minor streets
        a = (rnd.uniform(0, W), rnd.uniform(0, H))
        ang = rnd.choice([0, 90, 30, 120]) + rnd.uniform(-8, 8)
        L = rnd.uniform(150, 500)
        b = (a[0] + L * math.cos(math.radians(ang)), a[1] + L * math.sin(math.radians(ang)))
        roads.append((a, b, 1))
    for i in range(5):  # main roads
        y = H * (i + 0.5) / 5 + rnd.uniform(-40, 40)
        roads.append(((-50, y), (W + 50, y + rnd.uniform(-120, 120)), 2))
    roads.append(((W * 0.3, -50), (W * 0.45, H + 50), 3))
    roads.append(((W * 0.8, -50), (W * 0.6, H + 50), 3))
    cols = {1: (150, 190, 230), 2: (240, 210, 110), 3: (250, 150, 70)}
    for z in (14, 15, 16):
        k = 2 ** (z - 15)
        img = Image.new("RGB", (int(W * k), int(H * k)), (14, 18, 24))
        d = ImageDraw.Draw(img)
        for (px, py, w, h) in parks:
            d.ellipse([px * k, py * k, (px + w) * k, (py + h) * k], fill=(20, 42, 30))
        d.line([(x * k, y * k) for x, y in river], fill=(18, 40, 70), width=int(18 * k))
        for a, b, lvl in sorted(roads, key=lambda r: r[2]):
            wd = {1: 2, 2: 4, 3: 6}[lvl] * k
            d.line([a[0] * k, a[1] * k, b[0] * k, b[1] * k], fill=cols[lvl], width=max(1, int(wd)))
        tx0, ty0 = int(x0 * k) // 256, int(y0 * k) // 256
        for ty in range(img.height // 256):
            for tx in range(img.width // 256):
                tile = img.crop((tx * 256, ty * 256, tx * 256 + 256, ty * 256 + 256))
                p = os.path.join(out, "tiles_dark", str(z), str(tx0 + tx))
                os.makedirs(p, exist_ok=True)
                rgb = tile.tobytes()
                raw = bytearray()
                for i in range(0, len(rgb), 3):
                    v = ((rgb[i] & 0xF8) << 8) | ((rgb[i + 1] & 0xFC) << 3) | (rgb[i + 2] >> 3)
                    raw += bytes((v >> 8, v & 0xFF))
                open(os.path.join(p, "%d.raw" % (ty0 + ty)), "wb").write(raw)
    # a route along the river
    pts = []
    for t in [i / 30 for i in range(31)]:
        wx = x0 + W * (0.1 + 0.8 * t)
        wy = y0 + H * (0.7 - 0.35 * (0.1 + 0.8 * t)) - 30
        n = 256 * 2 ** 15
        lon = wx / n * 360 - 180
        lat = math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * wy / n))))
        pts.append('<trkpt lat="%.6f" lon="%.6f"/>' % (lat, lon))
    open(os.path.join(out, "route.gpx"), "w").write("<gpx><trk><trkseg>%s</trkseg></trk></gpx>" % "".join(pts))


if __name__ == "__main__":
    main(sys.argv[1])
