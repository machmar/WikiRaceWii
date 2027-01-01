#!/usr/bin/env python3
"""Makes what the Wii app carries with it: its letters, shapes, icons and little
pictures, its sounds and its own icon. The results are checked in, so building the
app needs none of what this does: Pillow, fontTools, matplotlib and node.

    python wii/make_data.py

The fonts are read from where they are on this machine (FONTS below). All of them
are free to pass on: Source Sans Pro and Liberation under the SIL Open Font
License 1.1, Material Icons under the Apache License 2.0, and the pictures are
Twemoji, by Twitter and others, under CC BY 4.0.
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
import unicodedata

import matplotlib
matplotlib.use("Agg")
from matplotlib.figure import Figure  # noqa: E402
from matplotlib.patches import PathPatch  # noqa: E402
from matplotlib.path import Path  # noqa: E402
from fontTools.pens.basePen import BasePen  # noqa: E402
from fontTools.ttLib import TTFont  # noqa: E402
from PIL import Image, ImageDraw, ImageFilter, ImageFont  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
LIBERATION = r"C:\Program Files\OpenSCAD\fonts\Liberation-2.00.1\ttf\Liberation"
FONTS = {
    "ui": r"C:\Windows\Fonts\SourceSansPro-Regular.ttf", "bold": r"C:\Windows\Fonts\SourceSansPro-Semibold.ttf",
    "body": LIBERATION + "Sans-Regular.ttf", "body_b": LIBERATION + "Sans-Bold.ttf",
    "body_i": LIBERATION + "Sans-Italic.ttf", "serif": LIBERATION + "Serif-Regular.ttf",
    "icons": r"C:\Program Files\NVIDIA Corporation\NVIDIA GeForce Experience\www\material-icons-regular.ttf",
    "art": r"C:\Program Files\Mozilla Firefox\fonts\TwemojiMozilla.ttf",
}

# ---- letters, shapes and icons: two sheets that only say how solid a dot is ----

SIZE = 1024
LATIN = [*range(0x20, 0x7F), *range(0xA0, 0x180), 0x2013, 0x2014, 0x2018, 0x2019, 0x201A, 0x201C, 0x201D, 0x201E,
         0x2020, 0x2022, 0x2026, 0x2032, 0x2033, 0x20AC, 0x2190, 0x2192, 0x2212]
WIDE = sorted(LATIN + [*range(0x391, 0x3CA), 0x2248, 0x2260, 0x2264, 0x2265])
SHORT = [c for c in range(0x20, 0x180) if chr(c).isprintable() and (c < 0x7F or chr(c).isalpha() or c == 0xB7)]


class Sheet:
    def __init__(self):
        self.image = Image.new("L", (SIZE, SIZE), 0)
        self.x = self.y = self.row = 0

    def place(self, cell):
        """Puts a drawing where there is room, and says where that is."""
        w, h = cell.size
        if self.x + w > SIZE:
            self.x, self.y, self.row = 0, self.y + self.row + 1, 0
        assert self.y + h <= SIZE, "the sheet is full"
        self.image.paste(cell, (self.x, self.y))
        at = self.x, self.y
        self.x += w + 1
        self.row = max(self.row, h)
        return at


sheets = [Sheet(), Sheet()]
# The corner is solid, so a plain box is drawn like any letter.
sheets[0].place(Image.new("L", (8, 8), 255))
sheets[1].place(Image.new("L", (8, 8), 255))


def letters(sheet, path, em, chars):
    """One font's letters: (height, base line, [(character, x, y, width)]). Two dots
    either side are for letters that lean out of their own width."""
    face = ImageFont.truetype(path, em)
    has = TTFont(path if isinstance(path, str) else io.BytesIO(path.getvalue()), fontNumber=0).getBestCmap()
    up, down = face.getmetrics()
    rows = []
    for c in chars:
        if c not in has:
            continue
        wide = max(1, round(face.getlength(chr(c))))
        cell = Image.new("L", (wide + 4, up + down), 0)
        ImageDraw.Draw(cell).text((2, up), chr(c), font=face, fill=255, anchor="ls")
        rows.append((c, *sheets[sheet].place(cell), wide))
    return up + down, up, rows


faces = [("F_UI", 0, 22, *letters(0, FONTS["ui"], 22, WIDE)), ("F_BOLD", 0, 22, *letters(0, FONTS["bold"], 22, LATIN)),
         ("F_BIG", 0, 46, *letters(0, FONTS["bold"], 46, SHORT)),
         ("F_BODY", 1, 21, *letters(1, FONTS["body"], 21, WIDE)), ("F_BODY_B", 1, 21, *letters(1, FONTS["body_b"], 21, LATIN)),
         ("F_BODY_I", 1, 21, *letters(1, FONTS["body_i"], 21, LATIN)), ("F_SERIF", 1, 30, *letters(1, FONTS["serif"], 30, SHORT))]


def unpack(data):
    """fontTools wants a brotli module for web fonts, and node has one built in."""
    script = "const z=require('zlib');const c=[];process.stdin.on('data',d=>c.push(d)).on('end',()=>process.stdout.write(z.brotliDecompressSync(Buffer.concat(c))))"
    return subprocess.run(["node", "-e", script], input=data, stdout=subprocess.PIPE, check=True).stdout


sys.modules["brotli"] = types.SimpleNamespace(decompress=unpack, error=Exception)
css = open(os.path.join(HERE, "..", "foul-fonts.css"), encoding="utf-8").read()
# The sizes that make them about as big as each other are ui.html's.
for (name, data), size in zip(re.findall(r"font-family:'([^']+)'.*?base64,([^)]+)\)", css),
                              (1.15, 1.25, .68, 1.2, .62, .8, .85, .85, 1.05, .85)):
    plain = io.BytesIO()
    f = TTFont(io.BytesIO(base64.b64decode(data)))
    f.flavor = None
    f.save(plain)
    plain.seek(0)
    em = round(17 * size)
    faces.append(("F_ODD" if name == "Comic Neue" else "", 1, round(em / size), *letters(1, plain, em, range(0x21, 0x7F))))

shapes = []


def shape(name, cell):
    shapes.append((name, *sheets[0].place(cell), *cell.size))


def smooth(size, draw, blur=0):
    big = Image.new("L", (size * 4, size * 4), 0)
    draw(ImageDraw.Draw(big))
    small = big.resize((size, size), Image.LANCZOS)
    return small.filter(ImageFilter.GaussianBlur(blur)) if blur else small


# Corners are cut out of these, so a box with round ones can be any size.
shape("S_ROUND", smooth(48, lambda d: d.ellipse((0, 0, 191, 191), fill=255)))
shape("S_SHADOW", smooth(48, lambda d: d.rounded_rectangle((40, 40, 151, 151), 40, fill=255), 5))
shape("S_GLOW", smooth(64, lambda d: d.ellipse((60, 60, 195, 195), fill=255), 10))
hand = [(0, 0), (0, 148), (34, 116), (58, 172), (86, 160), (62, 105), (108, 105)]
shape("S_POINTER", smooth(44, lambda d: d.polygon([(x + 8, y + 8) for x, y in hand], fill=255)))
shape("S_POINTER_EDGE", smooth(44, lambda d: (d.polygon([(x + 8, y + 8) for x, y in hand], fill=255),
                                              d.line([(x + 8, y + 8) for x, y in hand + hand[:2]], fill=255, width=15, joint="curve"))))
shape("S_SPINNER", smooth(40, lambda d: d.arc((12, 12, 147, 147), 0, 260, fill=255, width=16)))

ICONS = {"home": 0xe88a, "search": 0xe8b6, "settings": 0xe8b8, "people": 0xe7fb, "flag": 0xe153, "timer": 0xe425, "back": 0xe5c4,
         "close": 0xe5cd, "list": 0xe896, "sound": 0xe050, "silent": 0xe04f, "picture": 0xe3f4, "palette": 0xe40a, "size": 0xe245,
         "help": 0xe887, "server": 0xe875, "tv": 0xe333, "leave": 0xe879, "random": 0xe043, "yes": 0xe5ca, "ready": 0xe86c,
         "person": 0xe7fd, "eye": 0xe8f4, "hidden": 0xe8f5, "keys": 0xe312, "delete": 0xe14a, "up": 0xe5ce, "down": 0xe5cf,
         "star": 0xe838, "link": 0xe157, "wifi": 0xe63e, "error": 0xe000, "info": 0xe88e, "place": 0xe0c8, "coin": 0xe227,
         "run": 0xe566, "wait": 0xe88b, "edit": 0xe3c9, "play": 0xe037, "vote": 0xe8dc}
icon_face = ImageFont.truetype(FONTS["icons"], 32)
icon_has = TTFont(FONTS["icons"]).getBestCmap()
for name, code in ICONS.items():
    assert code in icon_has, name
    cell = Image.new("L", (32, 32), 0)
    ImageDraw.Draw(cell).text((16, 32), chr(code), font=icon_face, fill=255, anchor="ms")
    box = cell.getbbox()
    middle = Image.new("L", (32, 32), 0)
    middle.paste(cell.crop(box), ((32 - box[2] + box[0]) // 2, (32 - box[3] + box[1]) // 2))
    shape("I_" + name.upper(), middle)
print("sheets end at", [s.y + s.row for s in sheets], "of", SIZE)

# ---- little pictures, in their own colours ----

ART = {
    "colours": "\U0001f3a8", "invert": "\U0001f504", "font": "\U0001f524", "hide": "\U0001f648", "cookie": "\U0001f36a", "captcha": "\U0001f916",
    "blur": "\U0001f453", "redact": "\U0001f58d", "flip": "\U0001f643", "all": "\U0001f517", "torch": "\U0001f526", "tomato": "\U0001f345",
    "ransom": "\U0001f4b0", "bluff": "\U0001f3ad", "close": "\U0001f50d", "robin": "\U0001f3f9", "mirror": "\U0001fa9e", "pickpocket": "\U0001f99d",
    "decoy": "\U0001f986", "cloak": "\U0001f47b", "antidote": "\U0001f48a", "pull": "\U0001f9f2", "stop": "\U0001f6d1", "target": "\U0001f3af",
    "rabbit": "\U0001f407", "flag": "\U0001f3c1", "cup": "\U0001f3c6", "first": "\U0001f947", "second": "\U0001f948", "third": "\U0001f949",
    "globe": "\U0001f30d", "white": "\U0001f3f3", "book": "\U0001f4d6", "map": "\U0001f5fa", "quiz": "\U00002753", "party": "\U0001f389",
    "sailing boat": "\u26f5", "speedboat": "\U0001f6a4", "ship": "\U0001f6a2", "canoe": "\U0001f6f6", "ferry": "\u26f4",
    "duck": "\U0001f986", "owl": "\U0001f989", "eagle": "\U0001f985", "penguin": "\U0001f427", "parrot": "\U0001f99c",
    "apple": "\U0001f34e", "banana": "\U0001f34c", "grapes": "\U0001f347", "strawberry": "\U0001f353", "pear": "\U0001f350",
    "guitar": "\U0001f3b8", "trumpet": "\U0001f3ba", "violin": "\U0001f3bb", "drum": "\U0001f941", "saxophone": "\U0001f3b7",
    "football": "\u26bd", "basketball": "\U0001f3c0", "tennis ball": "\U0001f3be", "volleyball": "\U0001f3d0", "American football": "\U0001f3c8",
    "top hat": "\U0001f3a9", "sun hat": "\U0001f452", "cap": "\U0001f9e2", "graduation cap": "\U0001f393", "helmet": "\u26d1",
}
CELL, ACROSS, ART_SIZE = 64, 8, 512


class Outline(BasePen):
    def __init__(self, glyphs):
        super().__init__(glyphs)
        self.points, self.codes = [], []

    def _add(self, code, *points):
        self.points += points
        self.codes += [code] * len(points)

    def _moveTo(self, p):
        self._add(Path.MOVETO, p)

    def _lineTo(self, p):
        self._add(Path.LINETO, p)

    def _curveToOne(self, a, b, c):
        self._add(Path.CURVE4, a, b, c)

    def _closePath(self):
        self._add(Path.CLOSEPOLY, (0, 0))


emoji = TTFont(FONTS["art"])
emoji_map, emoji_set = emoji.getBestCmap(), emoji.getGlyphSet()
paint = emoji["CPAL"].palettes[0]


def picture(char, size=CELL):
    """Twemoji keeps each picture as flat shapes, one colour each, in a pile."""
    fig = Figure(figsize=(4, 4), dpi=CELL)
    ax = fig.add_axes((0, 0, 1, 1))
    ax.axis("off")
    low, high = [1e9, 1e9], [-1e9, -1e9]
    for layer in emoji["COLR"][emoji_map[ord(char)]]:
        pen = Outline(emoji_set)
        emoji_set[layer.name].draw(pen)
        if not pen.points:
            continue
        c = paint[layer.colorID]
        path = Path(pen.points, pen.codes)
        box = path.get_extents()
        low, high = [min(low[0], box.x0), min(low[1], box.y0)], [max(high[0], box.x1), max(high[1], box.y1)]
        ax.add_patch(PathPatch(path, facecolor=(c.red / 255, c.green / 255, c.blue / 255, c.alpha / 255), linewidth=0))
    half = max(high[0] - low[0], high[1] - low[1]) / 2 * 1.04
    mid = [(low[0] + high[0]) / 2, (low[1] + high[1]) / 2]
    ax.set_xlim(mid[0] - half, mid[0] + half)
    ax.set_ylim(mid[1] - half, mid[1] + half)
    fig.patch.set_alpha(0)
    out = io.BytesIO()
    fig.savefig(out, format="png", transparent=True)
    out.seek(0)
    return Image.open(out).convert("RGBA").resize((size, size), Image.LANCZOS)


assert len(ART) <= ACROSS * (ART_SIZE * 2 // CELL), len(ART)
art = Image.new("RGBA", (ART_SIZE, ART_SIZE * 2), (0, 0, 0, 0))
for i, char in enumerate(ART.values()):
    art.paste(picture(char), (i % ACROSS * CELL, i // ACROSS * CELL))

# ---- what goes into the app ----

with open(os.path.join(HERE, "source", "font.h"), "w", newline="\n") as f:
    f.write("/* Made by make_data.py, which says whose the fonts and pictures are. */\n"
            "#define SHEET %d\n#define ART_CELL %d\n#define ART_W %d\n#define ART_H %d\n"
            "typedef struct { unsigned short c, x, y, w; } Glyph;\n" % (SIZE, CELL, ART_SIZE, ART_SIZE * 2))
    for i, (_, _, _, _, _, rows) in enumerate(faces):
        f.write("static const Glyph glyphs_%d[] = {\n" % i)
        f.write("".join("{%d,%d,%d,%d}," % r + ("\n" if k % 8 == 7 else "") for k, r in enumerate(rows)) + "\n};\n")
    f.write("/* em: the size they are drawn at. up: from the top of a cell to the line. */\n"
            "typedef struct { const Glyph *glyphs; short count, sheet, em, high, up; } Face;\nstatic const Face FACES[] = {\n")
    f.writelines("\t{glyphs_%d, %d, %d, %d, %d, %d},\n" % (i, len(rows), sheet, em, high, up)
                 for i, (_, sheet, em, high, up, rows) in enumerate(faces))
    f.write("};\n")
    f.write("typedef struct { unsigned short x, y, w, h; } Shape;\nstatic const Shape SHAPES[] = {\n")
    f.writelines("\t{%d,%d,%d,%d},\n" % s[1:] for s in shapes)
    f.write("};\n")
with open(os.path.join(HERE, "source", "font.h"), "a", newline="\n") as f:
    plain = [(unicodedata.normalize("NFD", chr(c).lower())[0]) for c in range(0xC0, 0x180)]
    f.write("/* From U+00C0 to U+017F: the letter it is without its marks. */\nstatic const unsigned short FOLD[] = {%s};\n" % ",".join(str(ord(c)) for c in plain))
with open(os.path.join(HERE, "source", "art.h"), "w", newline="\n") as f:
    f.write("/* Made by make_data.py. */\n#pragma once\nenum { %s };\n" % ", ".join(n for n, *_ in faces if n))
    f.write("enum { %s };\n" % ", ".join(s[0] for s in shapes))
    f.write("/* The little pictures, by the names the server uses. */\nstatic const char *const ART[] = {%s};\n" % ", ".join('"%s"' % n for n in ART))


def tiles(image, size, block):
    """The Wii reads a picture in blocks."""
    out, px, (bw, bh) = bytearray(), image.load(), block
    for by in range(0, size[1], bh):
        for bx in range(0, size[0], bw):
            dots = [px[bx + i, by + j] for j in range(bh) for i in range(bw)]
            if image.mode == "L":
                out += bytes(dots)
            else:       # alpha and red first, then green and blue
                out += b"".join(bytes((d[3], d[0])) for d in dots) + b"".join(bytes((d[1], d[2])) for d in dots)
    return bytes(out)


with open(os.path.join(HERE, "data", "font.bin"), "wb") as f:
    for s in sheets:
        f.write(tiles(s.image, (SIZE, SIZE), (8, 4)))
with open(os.path.join(HERE, "data", "art.bin"), "wb") as f:
    f.write(tiles(art, art.size, (4, 4)))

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
d = ImageDraw.Draw(icon)
for y in range(48):
    d.line((0, y, 128, y), fill=(13 + y // 3, 17 + y // 2, 23 + y))
icon.paste(picture(ART["globe"]).resize((34, 34), Image.LANCZOS), (6, 7), picture(ART["globe"]).resize((34, 34), Image.LANCZOS))
d.text((84, 24), "WikiRace", font=ImageFont.truetype(FONTS["bold"], 20), fill="#e6edf3", anchor="mm")
icon.save(os.path.join(HERE, "hbc", "icon.png"))
picture(ART["globe"], 160).save(os.path.join(HERE, "channel", "globe.png"))      # for make_channel.py
if os.path.isdir(os.path.join(HERE, "build")):
    for i, s in enumerate(sheets):
        s.image.save(os.path.join(HERE, "build", "sheet%d.png" % i))
    Image.alpha_composite(Image.new("RGBA", art.size, "#1b232e"), art).save(os.path.join(HERE, "build", "art.png"))
