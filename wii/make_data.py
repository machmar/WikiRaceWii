#!/usr/bin/env python3
"""Makes what the Wii app carries with it: its letters as one picture, its sounds
and its icon. The results are checked in, so building the app needs none of what
this does: Pillow, fontTools and node.

    python wii/make_data.py [path to Source Sans Pro .ttf]
"""
import base64
import io
import math
import os
import random
import re
import struct
import subprocess
import sys
import types

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
FONT = sys.argv[1] if len(sys.argv) > 1 else r"C:\Windows\Fonts\SourceSansPro-Regular.ttf"

# ---- letters ----

WIDE, HIGH, EM = 1024, 1024, 24
CHARS = [*range(0x20, 0x7F), *range(0xA0, 0x180), *range(0x391, 0x3CA),
         0x2013, 0x2014, 0x2018, 0x2019, 0x201A, 0x201C, 0x201D, 0x201E, 0x2020, 0x2022, 0x2026,
         0x2032, 0x2033, 0x20AC, 0x2190, 0x2192, 0x2212, 0x2248, 0x2260, 0x2264, 0x2265]
font = ImageFont.truetype(FONT, EM)
up, down = font.getmetrics()
height = up + down
sheet = Image.new("L", (WIDE, HIGH), 0)
draw = ImageDraw.Draw(sheet)
# The corner is solid, so a plain box is drawn like any letter.
draw.rectangle((0, 0, 7, 7), fill=255)
at = [12, 0]


def put(ch, face, rise, height=height):
    """Draws a letter where there is room, and says where: x, y, width. Two pixels
    either side are for letters that lean out of their own width."""
    wide = max(1, round(face.getlength(ch)))
    if at[0] + wide + 6 > WIDE:
        at[:] = 0, at[1] + height + 2
    assert at[1] + height <= HIGH, "the letters don't fit"
    cell = Image.new("L", (wide + 4, height), 0)
    ImageDraw.Draw(cell).text((2, rise), ch, font=face, fill=255, anchor="ls")
    sheet.paste(cell, tuple(at))
    x = at[0]
    at[0] += wide + 6
    return x, at[1], wide


rows = [(c, *put(chr(c), font, up)) for c in CHARS]


def unpack(data):
    """fontTools wants a brotli module for web fonts, and node has one built in."""
    script = "const z=require('zlib');const c=[];process.stdin.on('data',d=>c.push(d)).on('end',()=>process.stdout.write(z.brotliDecompressSync(Buffer.concat(c))))"
    return subprocess.run(["node", "-e", script], input=data, stdout=subprocess.PIPE, check=True).stdout


sys.modules["brotli"] = types.SimpleNamespace(decompress=unpack, error=Exception)
from fontTools.ttLib import TTFont  # noqa: E402

css = open(os.path.join(HERE, "..", "foul-fonts.css"), encoding="utf-8").read()
# Three quarters of the size, which is about what they are shown at.
ODD = .75
odd_height = round(height * ODD)
at[:] = 0, at[1] + height + 2
odd = []
# The sizes that make them about as big as each other are ui.html's.
for (name, data), size in zip(re.findall(r"font-family:'([^']+)'.*?base64,([^)]+)\)", css),
                              (1.15, 1.25, .68, 1.2, .62, .8, .85, .85, 1.05, .85)):
    plain = io.BytesIO()
    f = TTFont(io.BytesIO(base64.b64decode(data)))
    f.flavor = None
    f.save(plain)
    has = f.getBestCmap()
    plain.seek(0)
    face = ImageFont.truetype(plain, round(EM * size * .9 * ODD))
    odd.append([put(chr(c), face, round(up * ODD), odd_height) if c in has else (0, 0, 0) for c in range(0x21, 0x7F)])
print(len(odd), "strange fonts, letters end at row", at[1] + odd_height, "of", HIGH)

with open(os.path.join(HERE, "source", "font.h"), "w", newline="\n") as f:
    f.write("/* Made by make_data.py from Source Sans Pro and the ten fonts of foul-fonts.css:\n"
            "   Special Elite and Homemade Apple are under the Apache License 2.0, the rest\n"
            "   under the SIL Open Font License 1.1. */\n"
            "#define SHEET_W %d\n#define SHEET_H %d\n#define FONT_HEIGHT %d\n#define ODD_HEIGHT %d\n"
            "static const struct { unsigned short c, x, y, w; } glyphs[] = {\n" % (WIDE, HIGH, height, odd_height))
    f.writelines("\t{%d,%d,%d,%d},\n" % r for r in rows)
    f.write("};\n/* From ! to ~. No width: that font hasn't got it. */\n"
            "static const struct { unsigned short x, y, w; } odd[%d][94] = {\n" % len(odd))
    f.writelines("\t{%s},\n" % ",".join("{%d,%d,%d}" % g for g in face) for face in odd)
    f.write("};\n")

# The Wii reads a picture in blocks of 8 by 4.
px, out = sheet.load(), bytearray()
for by in range(0, HIGH, 4):
    for bx in range(0, WIDE, 8):
        out += bytes(px[bx + i, by + j] for j in range(4) for i in range(8))
with open(os.path.join(HERE, "data", "font.bin"), "wb") as f:
    f.write(out)

# ---- sounds ----
#
# For the speaker in a Wii Remote: 6000 samples a second, tinny, and nothing
# below about 300 Hz comes out of it.

RATE = 6000
rnd = random.Random(1)


def tone(secs, pitch, loud=lambda t: 1 - t, shape="sine", noise=0.0):
    """pitch and loud are given how far through it is, 0 to 1."""
    out, phase, held = [], 0.0, 0.0
    n = int(secs * RATE)
    for i in range(n):
        t = i / n
        phase += (pitch(t) if callable(pitch) else pitch) / RATE
        x = math.sin(2 * math.pi * phase)
        if shape == "square":
            x = .6 if x > 0 else -.6
        # Noise that follows the pitch, so that a whoosh goes somewhere.
        if int(phase * 2) != int((phase - (pitch(t) if callable(pitch) else pitch) / RATE) * 2):
            held = rnd.uniform(-1, 1)
        out.append((x * (1 - noise) + held * noise) * loud(t))
    return out


def rest(secs):
    return [0.0] * int(secs * RATE)


def mix(*parts):
    return [sum(p[i] for p in parts if i < len(p)) / 1.2 for i in range(max(map(len, parts)))]


swell = lambda t: math.sin(math.pi * t) ** .7
SOUNDS = {
    "click": tone(.03, 1900, shape="square"),
    "open": tone(.16, lambda t: 600 + 2200 * t, swell, noise=.85),
    "close": tone(.16, lambda t: 2800 - 2200 * t, swell, noise=.85),
    "whoosh": tone(.35, lambda t: 500 + 2300 * math.sin(math.pi * t), swell, noise=.9),
    "page": tone(.05, 900) + tone(.05, 1300),
    "yes": tone(.06, 1050, shape="square") + tone(.1, 1570, shape="square"),
    "no": tone(.09, 420, shape="square") + rest(.03) + tone(.14, 340, shape="square"),
    "ask": tone(.09, 880) + rest(.04) + tone(.14, 1180),
    "quit": tone(.12, 780, shape="square") + tone(.12, 620, shape="square") + tone(.28, 440, shape="square"),
    "coin": tone(.06, 1480, shape="square") + tone(.28, 1980, shape="square"),
    "throw": tone(.3, lambda t: 700 + 1500 * t, swell, noise=.5),
    # A slap, then something sliding down the glass.
    "splat": mix(tone(.09, 1500, noise=1), tone(.09, lambda t: 700 - 400 * t)) +
             tone(.45, lambda t: 900 - 500 * t + 120 * math.sin(40 * t), lambda t: .55 * (1 - t), noise=.7),
    "flash": tone(.05, 2600, noise=1) + tone(.75, 2500, lambda t: .8 * (1 - t) ** 1.5),
    "hit": mix(tone(.16, lambda t: 900 - 550 * t, shape="square"), tone(.08, 1800, noise=1)),
    "pop": tone(.07, lambda t: 500 + 1300 * t) + rest(.05) + tone(.07, lambda t: 500 + 1300 * t),
    "alarm": (tone(.11, 1250, lambda t: .9, "square") + tone(.11, 940, lambda t: .9, "square")) * 3,
    "glass": mix(*(rest(.02 * i) + tone(.3, 1500 + 190 * i * i % 1300, lambda t: .7 * (1 - t) ** 2) for i in range(6))),
    "yank": tone(.3, lambda t: 400 + 1900 * t * t, lambda t: .9, noise=.25),
    "tick": tone(.07, 1000, shape="square"),
    "go": tone(.35, 2000, shape="square"),
    "win": [x for f, s in ((1047, .11), (1319, .11), (1568, .11), (2093, .4)) for x in tone(s, f, lambda t: 1 - .6 * t, "square")],
}
pcm, table = bytearray(), []
for name, wave in SOUNDS.items():
    top = max(map(abs, wave))
    wave += [0.0] * (-len(wave) % 40)          # a packet to the remote holds 40
    table.append((name, len(pcm) // 2, len(wave)))
    pcm += b"".join(struct.pack(">h", int(x / top * 26000)) for x in wave)
with open(os.path.join(HERE, "data", "sounds.bin"), "wb") as f:
    f.write(pcm)
with open(os.path.join(HERE, "source", "sounds.h"), "w", newline="\n") as f:
    f.write("/* Made by make_data.py. Where each sound is in sounds.bin, in samples. */\n"
            "static const struct { const char *name; int at, length; } SOUNDS[] = {\n")
    f.writelines('\t{"%s", %d, %d},\n' % row for row in table)
    f.write("};\n")
print(len(table), "sounds,", len(pcm) // 1024, "KB")

icon = Image.new("RGB", (128, 48), "#0d1117")
ImageDraw.Draw(icon).text((64, 24), "WikiRace", font=ImageFont.truetype(FONT, 28), fill="#58a6ff", anchor="mm")
icon.save(os.path.join(HERE, "hbc", "icon.png"))
sheet.save(os.path.join(HERE, "build", "sheet.png")) if os.path.isdir(os.path.join(HERE, "build")) else None
