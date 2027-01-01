#!/usr/bin/env python3
"""Makes the channel out of what build.sh has built: build/wikirace-channel.wad, for a
WAD manager. Needs Pillow and libWiiPy (a venv will do), and the network the first
time, for the certificates every channel comes with.

    python wii/channel/make_channel.py

The Wii Menu reads the picture and the banner of every channel when it starts, and a
bad one keeps it from starting. So everything in here keeps to what the Homebrew
Channel's own banner does (github.com/fail0verflow/hbc, channel/banner), and
check_channel.py takes the finished file apart again. Run that after this, and try a
changed one in Dolphin, with the real Wii Menu, before it goes near a Wii.
"""
import hashlib
import io
import math
import os
import random
import struct
import wave

from PIL import Image, ImageDraw, ImageFont
import libWiiPy

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.join(HERE, "build")
BOLD, PLAIN = (r"C:\Windows\Fonts\SourceSansPro-%s.ttf" % w for w in ("Semibold", "Regular"))
NAME = "WikiRace"
TITLE = bytes.fromhex("00010001") + b"OWKR"
VERSION = 2
IOS = 58                    # what the Homebrew Channel runs on, and so the app
SECOND = 60                 # frames

up = lambda n, to=32: -(-n // to) * to
pad = lambda data, to=32: data + bytes(up(len(data), to) - len(data))
fixed = lambda text, n: text.encode("ascii").ljust(n, b"\0")


# ---- textures ----

def tpl(image, kind):
    """One picture. Every kind here has two bytes a pixel, in tiles of 4 by 4."""
    w, h = image.size
    assert not (w % 4 or h % 4) and max(w, h) <= 1024, image.size
    px, out = image.convert("RGBA").load(), bytearray()
    for ty in range(0, h, 4):
        for tx in range(0, w, 4):
            for y in range(ty, ty + 4):
                for x in range(tx, tx + 4):
                    r, g, b, a = px[x, y]
                    if kind == "RGB565":
                        # Spread over neighbours, or a smooth sky comes out in stripes.
                        n = (0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5)[y % 4 * 4 + x % 4]
                        r, g, b = min(255, r + n // 2), min(255, g + n // 4), min(255, b + n // 2)
                        v = r >> 3 << 11 | g >> 2 << 5 | b >> 3
                    elif kind == "IA8":
                        v = a << 8 | r
                    else:
                        v = 0x8000 | r >> 3 << 10 | g >> 3 << 5 | b >> 3 if a > 0xEF else a >> 5 << 12 | r >> 4 << 8 | g >> 4 << 4 | b >> 4
                    out += struct.pack(">H", v)
    head = struct.pack(">IIIII", 0x0020AF30, 1, 0x0C, 0x14, 0)
    # Held at the edges, and smooth both ways.
    head += struct.pack(">HHIIIIIIfBBBB", h, w, {"IA8": 3, "RGB565": 4, "RGB5A3": 5}[kind], 0x40, 0, 0, 1, 1, 0.0, 0, 0, 0, 0)
    return pad(head, 0x40) + bytes(out)


# ---- layout and movement ----

def section(magic, body):
    return magic.encode() + struct.pack(">I", 8 + len(pad(body, 4))) + pad(body, 4)


def brlyt(size, pictures):
    """pictures: (name, texture, (x, y, w, h)), the lowest first."""
    textures = [p[1] + ".tpl" for p in pictures]
    names, offsets = b"", b""
    for t in textures:
        offsets += struct.pack(">II", 8 * len(textures) + len(names), 0)
        names += t.encode() + b"\0"
    parts = [section("lyt1", struct.pack(">B3xff", 1, *size)), section("txl1", struct.pack(">HH", len(textures), 0) + offsets + names)]
    materials, at = b"", b""
    for i, (name, *_) in enumerate(pictures):
        at += struct.pack(">I", 12 + 4 * len(pictures) + len(materials))
        materials += fixed(name, 20) + struct.pack(">12h", *[0] * 4, *[255] * 8) + b"\xff" * 16
        # One texture, where it lies, how that is worked out, and every pixel drawn.
        materials += struct.pack(">I", 1 | 1 << 4 | 1 << 8 | 1 << 23) + struct.pack(">HBB", i, 0, 0) + struct.pack(">5f", 0, 0, 0, 1, 1) + bytes((1, 4, 30, 0, 0x77, 0, 0, 0))
    parts.append(section("mat1", struct.pack(">HH", len(pictures), 0) + at + materials))
    pane = lambda name, x, y, w, h, flags=1: struct.pack(">BBBB", flags, 4, 255, 0) + fixed(name, 24) + struct.pack(">10f", x, y, 0, 0, 0, 0, 1, 1, w, h)
    # 4 is for a widescreen television: what lies on this isn't stretched there.
    parts += [section("pan1", pane("RootPane", 0, 0, *size, 1 | 4)), section("pas1", b"")]
    for i, (name, _, box) in enumerate(pictures):
        parts.append(section("pic1", pane(name, *box) + b"\xff" * 16 + struct.pack(">HBB", i, 1, 0) + struct.pack(">8f", 0, 0, 1, 0, 0, 1, 1, 1)))
    parts += [section("pae1", b""), section("grp1", fixed("RootGroup", 16) + struct.pack(">HH", 0, 0))]
    body = b"".join(parts)
    return struct.pack(">4sIIHH", b"RLYT", 0xFEFF0008, 16 + len(body), 16, len(parts)) + body


UP, TURN, WIDER, TALLER, SEEN = ("RLPA", 1), ("RLPA", 5), ("RLPA", 6), ("RLPA", 7), ("RLVC", 16)


def brlan(frames, loops, moves):
    """moves: {picture: {what: [(frame, value, slope)]}}"""
    def listed(head, items):
        """An offset to each, from the start of the whole, and then they themselves."""
        at, body, first = b"", b"", len(head) + 4 * len(items)
        for item in items:
            at += struct.pack(">I", first + len(body))
            body += item
        return head + at + body
    panes = []
    for name, by in moves.items():
        tags = []
        for tag in sorted({k[0] for k in by}):
            tracks = [struct.pack(">BBBBHHI", 0, what, 2, 0, len(keys), 0, 12) + b"".join(struct.pack(">fff", *k) for k in keys)
                      for (t, what), keys in sorted(by.items()) if t == tag]
            tags.append(listed(tag.encode() + struct.pack(">B3x", len(tracks)), tracks))
        panes.append(listed(fixed(name, 20) + struct.pack(">BBH", len(tags), 0, 0), tags))
    head = struct.pack(">HBBHHI", frames, loops, 0, 0, len(panes), 20)
    body = listed(b"pai1" + bytes(4) + head, panes)
    body = body[:4] + struct.pack(">I", len(body)) + body[8:]
    return struct.pack(">4sIIHH", b"RLAN", 0xFEFF0008, 16 + len(body), 16, 1) + body


def swing(frames, times, low, high):
    """There and back, slowing down at both ends, and ending where it began."""
    step = frames / times / 2
    return [(i * step, high if i % 2 else low, 0) for i in range(times * 2 + 1)]


# ---- packing ----

def u8(tree):
    """An archive. tree: {name: bytes or another tree}"""
    nodes, names, files = [], b"", []

    def walk(name, what, parent):
        nonlocal names
        me = len(nodes)
        nodes.append([isinstance(what, dict), len(names), parent, 0])
        names += name.encode() + b"\0"
        if isinstance(what, dict):
            for k, v in what.items():
                walk(k, v, me)
            nodes[me][3] = len(nodes)
        else:
            files.append((me, what))
    walk("", tree, 0)
    table = 12 * len(nodes) + len(names)
    start = up(32 + table)
    data = b""
    for me, what in files:
        nodes[me][2:] = [start + len(data), len(what)]
        data += pad(what)
    head = struct.pack(">IIII16x", 0x55AA382D, 32, table, start)
    return pad(head + b"".join(struct.pack(">III", folder << 24 | n, a, b) for folder, n, a, b in nodes) + names) + data


def imd5(data):
    return struct.pack(">4sI8x", b"IMD5", len(data)) + hashlib.md5(data).digest() + data


def packed(arc):
    small = libWiiPy.archive.compress_lz77(arc)
    small = small if small[:4] == b"LZ77" else b"LZ77" + small
    assert libWiiPy.archive.decompress_lz77(small) == arc
    return imd5(pad(small, 4))


def opening(icon, banner, sound):
    arc = u8({"meta": {"banner.bin": packed(banner), "icon.bin": packed(icon), "sound.bin": imd5(sound)}})
    head = bytes(64) + struct.pack(">4s6I", b"IMET", 0x600, 3, len(icon), len(banner), len(sound), 0)
    head += NAME.encode("utf-16-be").ljust(84, b"\0") * 10
    head = head.ljust(0x600 - 16, b"\0") + bytes(16)
    return bytes(64) + head[:-16] + hashlib.md5(head).digest() + arc


# ---- what it looks and sounds like ----

def backdrop(w, h, seed, dots):
    """The app's own: dark blue, with a web of articles behind."""
    im = Image.new("RGB", (w, h))
    d = ImageDraw.Draw(im)
    for y in range(h):
        t = y / h
        d.line((0, y, w, y), fill=(int(12 + 16 * t), int(17 + 32 * t), int(28 + 62 * t)))
    rnd = random.Random(seed)
    at = [(rnd.uniform(0, w), rnd.uniform(0, h)) for _ in range(dots)]
    web = Image.new("L", (w * 2, h * 2))
    d = ImageDraw.Draw(web)
    for i, a in enumerate(at):
        for b in sorted(at, key=lambda p: math.dist(p, a))[1:3]:
            d.line([2 * v for v in a + b], fill=46, width=2)
        r = rnd.choice((3, 4, 6))
        d.ellipse((2 * a[0] - r, 2 * a[1] - r, 2 * a[0] + r, 2 * a[1] + r), fill=110)
    im.paste((110, 170, 255), (0, 0), web.resize((w, h), Image.LANCZOS))
    return im


def words(text, font, px, w, h, tint="#ffffff"):
    im = Image.new("L", (w, h))
    f = ImageFont.truetype(font, px)
    assert f.getlength(text) < w - 2, (text, f.getlength(text))
    ImageDraw.Draw(im).text((w / 2, h / 2), text, font=f, fill=255, anchor="mm")
    out = Image.new("RGBA", (w, h), tint)
    out.putalpha(im)
    return out


def glow(size):
    im = Image.new("L", (size, size))
    for y in range(size):
        for x in range(size):
            r = math.dist((x + .5, y + .5), (size / 2, size / 2)) / (size / 2)
            im.putpixel((x, y), int(150 * max(0, 1 - r) ** 2))
    out = Image.new("RGBA", (size, size), "#8fb8ff")
    out.putalpha(im)
    return out


def chime():
    """Four notes up, each left to ring. 16 bits, both ears, 32000 a second."""
    rate, out = 32000, []
    notes = [(0.00, 523.25), (0.13, 659.25), (0.26, 783.99), (0.39, 1046.5)]
    n = int(rate * 2.2)
    for i in range(n):
        t, x = i / rate, 0.0
        for start, pitch in notes:
            if t >= start:
                s = t - start
                x += math.sin(2 * math.pi * pitch * s) * math.exp(-3.2 * s) + .25 * math.sin(4 * math.pi * pitch * s) * math.exp(-6 * s)
        out.append(x * min(1, (n - i) / (rate * .2)) * min(1, i / 60))
    top = max(map(abs, out))
    f = io.BytesIO()
    with wave.open(f, "wb") as w:
        w.setnchannels(2), w.setsampwidth(2), w.setframerate(rate)
        w.writeframes(b"".join(struct.pack("<hh", *[int(x / top * 15000)] * 2) for x in out))
    return pad(f.getvalue())


def pictures():
    globe = Image.open(os.path.join(HERE, "globe.png")).convert("RGBA")
    shine = tpl(glow(64), "IA8")
    # As wide as a widescreen television shows; an older one cuts off the sides.
    small = [("back", "icon_back", (0, 0, 170, 96)), ("glow", "icon_glow", (0, 12, 110, 110)),
             ("globe", "icon_globe", (0, 13, 48, 48)), ("title", "icon_title", (0, -28, 112, 28))]
    icon = u8({"arc": {
        "anim": {"icon.brlan": brlan(8 * SECOND, 1, {"globe": {UP: swing(8 * SECOND, 2, 11, 15), TURN: swing(8 * SECOND, 1, -9, 9)}})},
        "blyt": {"icon.brlyt": brlyt((170, 96), small)},
        "timg": {"icon_back.tpl": tpl(backdrop(172, 96, 4, 16), "RGB565"), "icon_glow.tpl": shine,
                 "icon_globe.tpl": tpl(globe.resize((64, 64), Image.LANCZOS), "RGB5A3"),
                 "icon_title.tpl": tpl(words(NAME, BOLD, 50, 224, 56), "IA8")}}})
    # The two buttons of the Wii Menu cover everything below -115.
    large = [("back", "banner_back", (0, 0, 810, 456)), ("glow", "banner_glow", (0, 110, 420, 420)),
             ("globe", "banner_globe", (0, 110, 140, 140)), ("title", "banner_title", (0, -16, 400, 100)),
             ("line", "banner_line", (0, -80, 400, 40))]
    come = lambda first, last: [(0, 0, 0), (first, 0, 0), (last, 255, 0)]
    start = brlan(70, 0, {
        "glow": {SEEN: come(5, 60)}, "globe": {SEEN: come(5, 35), UP: [(0, 68, 0), (5, 68, 0), (50, 104, 0), (70, 104, 0)], TURN: [(0, -60, 0), (5, -60, 0), (60, -8, 0), (70, -8, 0)],
                                               WIDER: [(0, .6, 0), (5, .6, 0), (50, 1, 0)], TALLER: [(0, .6, 0), (5, .6, 0), (50, 1, 0)]},
        "title": {SEEN: come(20, 50), UP: [(0, -36, 0), (20, -36, 0), (55, -16, 0)]}, "line": {SEEN: come(38, 68)}})
    still = lambda *names: {n: {SEEN: [(0, 255, 0), (8 * SECOND, 255, 0)]} for n in names}
    loop = still("title", "line", "glow")
    loop["globe"] = {SEEN: [(0, 255, 0), (8 * SECOND, 255, 0)], UP: swing(8 * SECOND, 2, 104, 116), TURN: swing(8 * SECOND, 1, -8, 8)}
    banner = u8({"arc": {
        "anim": {"banner_Loop.brlan": brlan(8 * SECOND, 1, loop), "banner_Start.brlan": start},
        "blyt": {"banner.brlyt": brlyt((810, 456), large)},
        "timg": {"banner_back.tpl": tpl(backdrop(408, 228, 7, 46), "RGB565"), "banner_glow.tpl": shine,
                 "banner_globe.tpl": tpl(globe, "RGB5A3"), "banner_title.tpl": tpl(words(NAME, BOLD, 92, 400, 100), "IA8"),
                 "banner_line.tpl": tpl(words("Race through Wikipedia", PLAIN, 30, 400, 40, "#a9c4ee"), "IA8")}}})
    return icon, banner


# ---- the title ----

def program():
    """The launcher, with the piece the Wii starts at put in as one more section."""
    with open(os.path.join(BUILD, "launcher.dol"), "rb") as f:
        dol = bytearray(pad(f.read()))
    with open(os.path.join(BUILD, "start.bin"), "rb") as f:
        first = pad(f.read())
    sizes = struct.unpack_from(">7I", dol, 0x90)
    free = sizes.index(0)
    assert 0x80003400 + len(first) <= min(a for a in struct.unpack_from(">18I", dol, 0x48) if a)
    for at, value in ((0, len(dol)), (0x48, 0x80003400), (0x90, len(first))):
        struct.pack_into(">I", dol, at + 4 * free, value)
    return bytes(dol) + first


def certificates():
    """Public, and the same on every channel. Kept out of the repo all the same."""
    path = os.path.join(BUILD, "certs.bin")
    if not os.path.exists(path):
        with open(path, "wb") as f:
            f.write(libWiiPy.title.download_cert_chain())
    with open(path, "rb") as f:
        return f.read()


def wad(contents):
    key = hashlib.sha1(b"WikiRace channel").digest()[:16]
    ticket = bytearray(0x2A4)
    tmd = bytearray(0x1E4 + 36 * len(contents))
    for raw, who in ((ticket, "XS00000003"), (tmd, "CP00000004")):
        struct.pack_into(">I", raw, 0, 0x00010001)
        raw[0x140:0x180] = fixed("Root-CA00000001-" + who, 64)
    ticket[0x1BF:0x1CF] = libWiiPy.title.encrypt_title_key(key, 0, TITLE)
    ticket[0x1DC:0x1E4] = TITLE
    struct.pack_into(">HH", ticket, 0x1E4, 0xFFFF, VERSION)
    ticket[0x222:0x262] = b"\xff" * 64
    struct.pack_into(">II8sIH", tmd, 0x184, 1, IOS, TITLE, 1, 0x3031)
    struct.pack_into(">H", tmd, 0x19C, 3)                   # for a Wii from anywhere
    struct.pack_into(">IHHH", tmd, 0x1D8, 0, VERSION, len(contents), 1)
    region = b""
    for i, data in enumerate(contents):
        struct.pack_into(">IHHQ20s", tmd, 0x1E4 + 36 * i, i, i, 1, len(data), hashlib.sha1(data).digest())
        region = pad(region, 64) + libWiiPy.title.encrypt_content(data, key, i)
    signed = []
    for raw, kind in ((ticket, libWiiPy.title.Ticket), (tmd, libWiiPy.title.TMD)):
        it = kind()
        it.load(bytes(raw))
        it.fakesign()
        signed.append(it.dump())
    out = libWiiPy.title.WAD()
    out.wad_type, out.wad_version = "Is", b"\0\0"
    out.set_cert_data(certificates()), out.set_crl_data(b""), out.set_meta_data(b"")
    out.set_ticket_data(signed[0]), out.set_tmd_data(signed[1]), out.set_content_data(region)
    return out.dump()


if __name__ == "__main__":
    icon, banner = pictures()
    made = wad([opening(icon, banner, chime()), program()])
    path = os.path.join(BUILD, "wikirace-channel.wad")
    with open(path, "wb") as f:
        f.write(made)
    print(path, len(made) // 1024, "KB; unpacked: icon", len(icon) // 1024, "KB, banner", len(banner) // 1024, "KB")
