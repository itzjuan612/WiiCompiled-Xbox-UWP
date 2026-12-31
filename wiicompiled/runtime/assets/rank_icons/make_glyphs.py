#!/usr/bin/env python3
"""Puts new digits into rank_glyphs.bin: python make_glyphs.py <number sheet.png> [rank_glyphs.bin]

The sheet shows 0-4 in one row and 5-9 in the next, coloured shapes inside black outlines on a white
background. Each shape becomes a coverage mask 416 pixels high (104 at the icon's 1x). The suffixes in
the file (st, nd, rd, th) stay as they are. Needs Pillow; takes about half a minute.

The file: "MKRG", version 1, count; then per glyph (big-endian) the name (2 bytes), ink left and top
from the pen on the baseline, advance (16.16), width and height, then width*height coverage bytes.
"""
import struct, sys
from pathlib import Path
from PIL import Image, ImageChops, ImageDraw, ImageFilter

HEIGHT, GAP = 104 * 4, 7 * 4

def shapes(path):
    """Every coloured shape inside a black outline: (box, coverage mask)."""
    r, g, b = Image.open(path).convert('RGB').split()
    value = ImageChops.lighter(ImageChops.lighter(r, g), b)
    ink = value.point(lambda x: 255 if x > 110 else 0)
    ImageDraw.floodfill(ink, (0, 0), 0)
    soft = value.point(lambda x: max(0, min(255, round((x - 40) * 255 / 140))))
    out = []
    for y in range(0, ink.height, 4):
        for x in range(0, ink.width, 4):
            if ink.getpixel((x, y)) != 255: continue
            ImageDraw.floodfill(ink, (x, y), 128)
            one = ink.point(lambda q: 255 if q == 128 else 0)
            ink = ink.point(lambda q: 0 if q == 128 else q)
            x0, y0, x1, y1 = one.getbbox()
            if (x1 - x0) * (y1 - y0) < 600: continue
            box = (x0 - 3, y0 - 3, x1 + 3, y1 + 3)
            out.append((box, ImageChops.multiply(one.crop(box).filter(ImageFilter.MaxFilter(5)), soft.crop(box))))
    return out

def read(path):
    data = path.read_bytes(); at = 8; glyphs = {}
    for _ in range(struct.unpack_from('>H', data, 6)[0]):
        name, left, top, advance, w, h = struct.unpack_from('>2shhIHH', data, at); at += 14
        glyphs[name.decode().strip()] = (left, top, advance, w, h, data[at:at + w * h]); at += w * h
    return glyphs

def main():
    target = Path(sys.argv[2]) if len(sys.argv) > 2 else Path(__file__).with_name('rank_glyphs.bin')
    glyphs = read(target)
    # The ten digits are the first ten tall shapes: top row, then the second, each left to right.
    tall = sorted((s for s in shapes(sys.argv[1]) if s[0][3] - s[0][1] > 180), key=lambda s: s[0][1])[:10]
    if len(tall) != 10: sys.exit(f'{len(tall)} digits found, expected 10')
    rows = sorted(tall[:5], key=lambda s: s[0][0]) + sorted(tall[5:], key=lambda s: s[0][0])
    for digit, (_, mask) in enumerate(rows):
        mask = mask.crop(mask.point(lambda q: 255 if q > 100 else 0).getbbox())
        mask = mask.resize((round(mask.width * HEIGHT / mask.height), HEIGHT), Image.Resampling.LANCZOS)
        glyphs[str(digit)] = (GAP // 2, -HEIGHT, (mask.width + GAP) * 65536, *mask.size, mask.tobytes())
    target.write_bytes(struct.pack('>4sHH', b'MKRG', 1, len(glyphs)) + b''.join(
        struct.pack('>2shhIHH', k.encode().ljust(2, b' '), *g[:5]) + g[5] for k, g in glyphs.items()))

if __name__ == '__main__':
    main()
