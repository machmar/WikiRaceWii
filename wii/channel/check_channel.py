#!/usr/bin/env python3
"""Takes the finished channel apart again, without any of make_channel.py, and goes
through all of it as the Wii Menu would: every size, place, sum and name. Draws the
picture and the banner from what it finds, into build/, for somebody to look at.

    python wii/channel/check_channel.py
"""
import hashlib
import math
import os
import struct
import zlib
import sys

from PIL import Image
import libWiiPy

BUILD = os.path.join(os.path.dirname(os.path.abspath(__file__)), "build")
be = lambda form, data, at=0: struct.unpack_from(">" + form, data, at)
text = lambda raw: raw.split(b"\0")[0].decode("ascii")


def files(arc):
    """{path: (where, bytes)} of an archive."""
    magic, first, table, start = be("4I", arc)
    assert magic == 0x55AA382D and first == 32 and start >= 32 + table
    count = be("I", arc, 32 + 8)[0]
    names, out, folders = 32 + 12 * count, {}, [(count, "")]
    for i in range(1, count):
        kind, a, b = be("3I", arc, 32 + 12 * i)
        while i >= folders[-1][0]:
            folders.pop()
        path = folders[-1][1] + text(arc[names + (kind & 0xFFFFFF):])
        assert names + (kind & 0xFFFFFF) < 32 + table
        if kind >> 24:
            assert i < b <= folders[-1][0] and a == max([0] + [j for j in range(1, i) if arc[32 + 12 * j] and be("I", arc, 40 + 12 * j)[0] > i]), path
            folders.append((b, path + "/"))
        else:
            assert a % 32 == 0 and start <= a and a + b <= len(arc), path
            out[path] = (a, arc[a:a + b])
    return out


def unwrapped(data):
    magic, size, summed = be("4sI8x16s", data)
    assert magic == b"IMD5" and size == len(data) - 32 and summed == hashlib.md5(data[32:]).digest()
    return data[32:]


def sections(data, magic):
    head = be("4sHHIHH", data)
    assert head[:3] == (magic, 0xFEFF, 8) and head[3] == len(data) and head[4] == 16
    at, out = 16, []
    for _ in range(head[5]):
        name, size = be("4sI", data, at)
        assert size >= 8 and size % 4 == 0 and at + size <= len(data), name
        out.append((name.decode(), data[at:at + size]))
        at += size
    assert at == len(data)
    return out


def texture(data):
    assert be("5I", data) == (0x0020AF30, 1, 12, 20, 0)
    h, w, kind, at, s, t, low, high, _, *rest = be("HHIIIIIIf4B", data, 20)
    assert kind in (3, 4, 5) and at % 32 == 0 and len(data) == at + w * h * 2 and not any((s, t, *rest)) and max(w, h) <= 1024 and w % 4 == h % 4 == 0
    assert low == high == 1
    im = Image.new("RGBA", (w, h))
    px = im.load()
    for i, (v,) in enumerate(struct.iter_unpack(">H", data[at:])):
        tile, y, x = i // 16, i // 4 % 4, i % 4
        if kind == 3:
            c = (v & 255,) * 3 + (v >> 8,)
        elif kind == 4:
            c = ((v >> 11) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31, 255)
        elif v & 0x8000:
            c = tuple((v >> n & 31) * 255 // 31 for n in (10, 5, 0)) + (255,)
        else:
            c = tuple((v >> n & 15) * 17 for n in (8, 4, 0)) + ((v >> 12) * 255 // 7,)
        px[tile % (w // 4) * 4 + x, tile // (w // 4) * 4 + y] = c
    return im


def layout(data, timg):
    parts = sections(data, b"RLYT")
    names = [n for n, _ in parts]
    assert names[:5] == ["lyt1", "txl1", "mat1", "pan1", "pas1"] and names[-2:] == ["pae1", "grp1"] and set(names[5:-2]) == {"pic1"}
    by = dict(parts[:4])
    centred, w, h = be("B3xff", by["lyt1"], 8)
    assert centred == 1
    textures = [text(by["txl1"][12 + be("I", by["txl1"], 12 + 8 * i)[0]:]) for i in range(be("H", by["txl1"], 8)[0])]
    assert set(textures) == set(timg), (textures, list(timg))
    m, materials = by["mat1"], []
    places = [*be("%dI" % be("H", m, 8)[0], m, 12), len(m)]
    for a, b in zip(places, places[1:]):
        flags = be("I", m, a + 60)[0]
        assert flags == 1 << 23 | 0x111 and b - a == 64 + 4 + 20 + 4 + 4
        assert be("12h16B", m, a + 20) == (0,) * 4 + (255,) * 24
        which, s, t = be("HBB", m, a + 64)
        assert s == t == 0 and be("5f", m, a + 68) == (0, 0, 0, 1, 1) and m[a + 88:b] == bytes((1, 4, 30, 0, 0x77, 0, 0, 0))
        materials.append(which)
    panes = []
    for kind, p in parts[3:]:
        if kind not in ("pan1", "pic1"):
            continue
        assert p[8:12] == bytes((5 if kind == "pan1" else 1, 4, 255, 0)) and len(p) == (76 if kind == "pan1" else 128)
        box = be("10f", p, 36)
        if kind == "pan1":
            assert text(p[12:28]) == "RootPane" and box[8:] == (w, h)
            continue
        material, sets, _ = be("HBB", p, 92)
        assert sets == 1 and p[76:92] == b"\xff" * 16 and be("8f", p, 96) == (0, 0, 1, 0, 0, 1, 1, 1)
        panes.append({"name": text(p[12:28]), "texture": textures[materials[material]], **{k: box[i] for k, i in
                      (("x", 0), ("y", 1), ("turn", 5), ("wider", 6), ("taller", 7), ("w", 8), ("h", 9))}, "seen": 255.0})
    assert text(parts[-1][1][8:24]) == "RootGroup" and len(parts[-1][1]) == 28 and parts[-1][1][24:] == bytes(4)
    assert len({p["name"] for p in panes}) == len(panes)
    return (w, h), panes


WHAT = {(b"RLPA", 0): "x", (b"RLPA", 1): "y", (b"RLPA", 5): "turn", (b"RLPA", 6): "wider", (b"RLPA", 7): "taller", (b"RLVC", 16): "seen"}


def movement(data, panes, loops):
    (name, p), = sections(data, b"RLAN")
    frames, loop, _, used, count, at = be("HBBHHI", p, 8)
    assert name == "pai1" and frames and loop == loops and not used and at == 20
    out = {}
    for a in be("%dI" % count, p, at):
        pane, tags, kind = text(p[a:a + 20]), p[a + 20], p[a + 21]
        assert pane in {q["name"] for q in panes} and kind == 0, pane
        for b in be("%dI" % tags, p, a + 24):
            b += a
            tag = p[b:b + 4]
            for c in be("%dI" % p[b + 4], p, b + 8):
                c += b
                index, what, curve, _, n, _, first = be("BBBBHHI", p, c)
                keys = [be("3f", p, c + first + 12 * i) for i in range(n)]
                assert index == 0 and curve == 2 and first == 12 and n > 1 and c + 12 + 12 * n <= len(p)
                assert keys[0][0] == 0 and keys[-1][0] <= frames and all(x[0] < y[0] for x, y in zip(keys, keys[1:]))
                assert all(math.isfinite(v) for k in keys for v in k)
                if loops:
                    assert keys[0][1:] == keys[-1][1:], (pane, "jumps when it goes round")
                out.setdefault(pane, {})[WHAT[tag, what]] = keys
    return frames, out


def at_frame(keys, f):
    if f <= keys[0][0]:
        return keys[0][1]
    for (fa, va, sa), (fb, vb, sb) in zip(keys, keys[1:]):
        if f <= fb:
            n = fb - fa
            t = (f - fa) / n
            return va * (2 * t ** 3 - 3 * t * t + 1) + vb * (3 * t * t - 2 * t ** 3) + n * (sa * (t ** 3 - 2 * t * t + t) + sb * (t ** 3 - t * t))
    return keys[-1][1]


def draw(size, panes, images, moves, f):
    w, h = map(int, size)
    im = Image.new("RGBA", (w, h), "black")
    for p in panes:
        now = {**p, **{k: at_frame(v, f) for k, v in moves.get(p["name"], {}).items()}}
        pw, ph = max(1, round(now["w"] * now["wider"])), max(1, round(now["h"] * now["taller"]))
        pic = images[p["texture"]].resize((pw, ph), Image.LANCZOS).rotate(now["turn"], Image.BICUBIC, expand=True)
        pic.putalpha(pic.getchannel("A").point(lambda a: a * max(0, min(255, now["seen"])) / 255))
        over = Image.new("RGBA", (w, h))
        over.paste(pic, (round(w / 2 + now["x"] - pic.width / 2), round(h / 2 - now["y"] - pic.height / 2)))
        im = Image.alpha_composite(im, over)
    return im


def main():
    path = os.path.join(BUILD, "wikirace-channel.wad")
    with open(path, "rb") as f:
        raw = f.read()
    title = libWiiPy.title.Title()
    title.load_wad(raw)
    tmd = title.tmd
    assert title.get_is_fakesigned() and tmd.title_id == "000100014f574b52", tmd.title_id
    assert tmd.ios_tid == "000000010000003a" and tmd.boot_index == 1 and tmd.num_contents == 2 and tmd.region == 3
    # These look at the sums themselves.
    opening, dol = (title.get_content_by_index(i) for i in (0, 1))
    chain = libWiiPy.title.CertificateChain()
    chain.load(title.wad.get_cert_data())
    assert libWiiPy.title.verify_ca_cert(chain.ca_cert) and all(libWiiPy.title.verify_cert_sig(chain.ca_cert, c) for c in (chain.tmd_cert, chain.ticket_cert))
    print("title", bytes.fromhex(tmd.title_id)[4:].decode(), "on IOS", int(tmd.ios_tid[8:], 16), "-", title.get_title_size_blocks(), "blocks")

    assert opening[:128] == bytes(128)
    magic, size, version, *sizes, flags = be("4s6I", opening, 128)
    assert (magic, size, version, flags) == (b"IMET", 0x600, 3, 0)
    names = {opening[156 + 84 * i:240 + 84 * i].decode("utf-16-be").rstrip("\0") for i in range(10)}
    assert names == {"WikiRace"}, names
    head = opening[64:0x640]
    assert hashlib.md5(head[:-16] + bytes(16)).digest() == head[-16:]
    meta = files(opening[0x640:])
    assert set(meta) == {"meta/banner.bin", "meta/icon.bin", "meta/sound.bin"}
    found = []
    for part, want, anims in (("icon", sizes[0], ["icon"]), ("banner", sizes[1], ["banner_Start", "banner_Loop"])):
        small = unwrapped(meta["meta/%s.bin" % part][1])
        assert small[:5] == b"LZ77\x10" and int.from_bytes(small[5:8], "little") == want
        arc = libWiiPy.archive.decompress_lz77(small)
        assert len(arc) == want
        inside = files(arc)
        assert set(inside) == {"arc/blyt/%s.brlyt" % part} | {"arc/anim/%s.brlan" % a for a in anims} | {k for k in inside if k.startswith("arc/timg/")}
        images = {k[9:]: texture(v) for k, (_, v) in inside.items() if k.startswith("arc/timg/")}
        shape, panes = layout(inside["arc/blyt/%s.brlyt" % part][1], images)
        for a in anims:
            frames, moves = movement(inside["arc/anim/%s.brlan" % a][1], panes, 0 if a == "banner_Start" else 1)
            for f in (0, frames // 4, frames // 2, frames):
                found.append((a, f, draw(shape, panes, images, moves, f)))
        print(part, shape, [p["name"] for p in panes], "-", want // 1024, "KB unpacked")
    sound = unwrapped(meta["meta/sound.bin"][1])
    assert len(sound) == sizes[2] and sound[:4] == b"RIFF" and sound[8:16] == b"WAVEfmt " and struct.unpack_from("<HHIIHH", sound, 20) == (1, 2, 32000, 128000, 4, 16)

    starts, to, size = be("18I", dol), be("18I", dol, 72), be("18I", dol, 144)
    entry, used = be("I", dol, 224)[0], sorted((t, t + n, a) for a, t, n in zip(starts, to, size) if n)
    assert used[0][0] == 0x80003400 and all(x[1] <= y[0] for x, y in zip(used, used[1:])) and all(a + e - t <= len(dol) for t, e, a in used)
    assert any(t <= entry < e for t, e, _ in used[1:]) and used[-1][1] < 0x81200000
    with open(os.path.join(BUILD, "..", "..", "boot.dol"), "rb") as f:
        app = f.read()
    at = dol.index(b"\x1f\x8b\x08\0\0\0\0\0\x02\x03")
    assert zlib.decompressobj(31).decompress(dol[at:]) == app, "another app than boot.dol is packed in"
    print("program", len(dol) // 1024, "KB, starts at 0x80003400, then %#x" % entry)
    for part in ("icon", "banner"):
        row = [im for a, f, im in found if a.startswith(part)]
        w, h = row[0].size
        sheet = Image.new("RGB", ((w + 6) * 4, (h + 6) * (len(row) // 4)), "#777")
        for i, im in enumerate(row):
            sheet.paste(im.convert("RGB"), (i % 4 * (w + 6), i // 4 * (h + 6)))
        sheet.save(os.path.join(BUILD, part + ".png"))
    print("all of it is as it should be")


if __name__ == "__main__":
    sys.exit(main())
