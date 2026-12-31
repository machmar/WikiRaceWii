#!/usr/bin/env python3
"""Makes what the Wii app carries with it: the letters as one picture, and an
article to read. Run it again after changing either; the results are checked in,
so building the app needs neither this nor Pillow.

    python wii/make_data.py [path to a .ttf]
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
import wikirace  # noqa: E402

FONT = sys.argv[1] if len(sys.argv) > 1 else r"C:\Windows\Fonts\SourceSansPro-Regular.ttf"
SIZE, EM = 512, 24
CHARS = [*range(0x20, 0x7F), *range(0xA0, 0x180), *range(0x391, 0x3CA),
         0x2013, 0x2014, 0x2018, 0x2019, 0x201A, 0x201C, 0x201D, 0x201E, 0x2020, 0x2022, 0x2026,
         0x2032, 0x2033, 0x20AC, 0x2190, 0x2192, 0x2212, 0x2248, 0x2260, 0x2264, 0x2265]

font = ImageFont.truetype(FONT, EM)
up, down = font.getmetrics()
height = up + down
sheet = Image.new("L", (SIZE, SIZE), 0)
draw = ImageDraw.Draw(sheet)
# The corner is solid, so a plain box is drawn like any letter.
draw.rectangle((0, 0, 7, 7), fill=255)
x, y, rows = 12, 0, []
for c in CHARS:
    ch = chr(c)
    wide = round(font.getlength(ch))
    if x + wide + 6 > SIZE:
        x, y = 0, y + height + 2
    assert y + height <= SIZE, "the letters don't fit"
    draw.text((x + 2, y), ch, font=font, fill=255)
    # Two pixels either side, for letters that lean out of their own width.
    rows.append((c, x, y, wide))
    x += wide + 6

with open(os.path.join(HERE, "source", "font.h"), "w", newline="\n") as f:
    f.write("/* Made by make_data.py from Source Sans Pro (SIL Open Font License). */\n"
            "#define FONT_SHEET %d\n#define FONT_EM %d\n#define FONT_HEIGHT %d\n"
            "static const struct { unsigned short c, x, y, w; } glyphs[] = {\n" % (SIZE, EM, height))
    f.writelines("\t{%d,%d,%d,%d},\n" % r for r in rows)
    f.write("};\n")

# The Wii reads a picture in blocks of 8 by 4.
px, out = sheet.load(), bytearray()
for by in range(0, SIZE, 4):
    for bx in range(0, SIZE, 8):
        out += bytes(px[bx + i, by + j] for j in range(4) for i in range(8))
with open(os.path.join(HERE, "data", "font.bin"), "wb") as f:
    f.write(out)

title, parts = wikirace.wii_article("Moon", "en", False, False)
with open(os.path.join(HERE, "data", "article.bin"), "wb") as f:
    f.write(("<h1>%s</h1>%s" % (title, "".join(parts))).encode("utf-8") + b"\0")

icon = Image.new("RGB", (128, 48), "#0d1117")
ImageDraw.Draw(icon).text((64, 24), "WikiRace", font=ImageFont.truetype(FONT, 28), fill="#58a6ff", anchor="mm")
icon.save(os.path.join(HERE, "hbc", "icon.png"))
