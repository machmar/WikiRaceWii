# -*- coding: utf-8 -*-
"""The Wii's half of the server: the articles it is sent, and the race it is told about.

Runs the server inside this script on a free port, with Wikipedia replaced by
the page below, so it needs neither the internet nor Playwright.

    python .claude/tools/test_wii.py

Prints PASS/FAIL per check and exits non-zero on failure.
"""
import json
import os
import re
import subprocess
import sys
import threading
import urllib.error
import urllib.parse
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, ROOT)
import wikirace as w  # noqa: E402

PAGE = """<div class="mw-parser-output"><style>.x{}</style>
<table class="infobox"><tr><th>Orbits</th><td><a href="/wiki/Earth">Earth</a><table><tr><td>inner</td></tr></table></td></tr></table>
<p>Near <a href="/wiki/Star_Wars:_A_New_Hope#Plot">a <i>film</i></a>, <a href="/wiki/France">France</a><sup class="reference"><a href="#n">[1]</a></sup>
<img src="//thumb.wikimedia.org/a%20b.jpg" width="250" height="180"><img src="//upload.wikimedia.org/flag.png" width="23" height="15">
and <a href="/wiki/Help:Contents">help</a> &lt;b&gt;.<br></p><div class="noprint"><div>clutter<br></div></div>
<h2>Next</h2><ul><li>One<ul><li><a href="/wiki/Caf%C3%A9_%22X%22">two</a></li></ul></li></ul>
<div style="display: none">hidden</div>
<div class="navbox"><a href="/wiki/Earth">foot</a></div></div>"""
LINKS = [{"ns": 0, "title": t} for t in ("Earth", "Star Wars: A New Hope", "France", 'Café "X"')] + \
        [{"ns": 12, "title": "Help:Contents"}]
fails = []


def check(label, ok, detail=""):
    print(("  PASS  " if ok else "  FAIL  ") + label + ("" if ok else "   " + str(detail)))
    if not ok:
        fails.append(label)


def fake_wikipedia(lang, **params):
    if params["page"] == "Nowhere":
        return {"error": {"info": "missing"}}
    return {"parse": {"title": params["page"], "text": PAGE, "links": LINKS}}


real_ask, w.ask_wikipedia = w.ask_wikipedia, fake_wikipedia
w.save_history = lambda state: None
state = w.GameState("host", 0)
net = w.PeerNet(state, discover=False)
server = w.GameServer(("127.0.0.1", 0), w.make_handler(state, net, w.Hub()))
threading.Thread(target=server.serve_forever, daemon=True).start()
BASE = "http://127.0.0.1:%d" % server.server_address[1]


def ask(path, body=None):
    req = urllib.request.Request(BASE + path, None if body is None else json.dumps(body).encode())
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return json.loads(r.read())
    except urllib.error.HTTPError as e:
        return json.loads(e.read())


def text(path, post=False):
    with urllib.request.urlopen(urllib.request.Request(BASE + path, b"" if post else None), timeout=10) as r:
        return r.read().decode()


SEAT = ("phase", "secs", "clock", "ends", "score", "back", "goal", "name", "guest")


def wii(*seats):
    """/api/wii as a dict, with a seat's line under its own name."""
    out = {}
    for line in text("/api/wii?seats=" + ",".join(seats)).splitlines():
        word, *rest = line.split("\t")
        if word == "seat":
            out[rest[0]] = dict(zip(SEAT, rest[1:]))
        else:
            out[word] = rest
    return out


def go(sid, how, title="", elapsed=0, race=None, pictures=0):
    q = urllib.parse.urlencode({"sid": sid, "race": race or state.active_race_id, "how": how,
                                "title": title, "elapsed": elapsed, "pictures": pictures})
    head, _, rest = text("/api/wii/go?" + q, True).partition("\n")
    name, _, page = rest.partition("\n")
    return dict(zip(("word", "note", "fine", "wait", "score", "back", "goal", "sound"), head.split("\t"))), name, page


def do(sid, **what):
    head, _, page = text("/api/wii/do?" + urllib.parse.urlencode(dict(what, sid=sid, race=state.active_race_id or "")), True).partition("\n")
    return head.split("\t"), page


RULES = {"kind": "classic", "start": "Moon", "target": "Earth", "lang": "en"}
do("b", what="name", name="Bea")
check("with no race there is the room and who is in it",
      [wii("b")[k] for k in ("room", "here")] == [["default"], ["Bea"]] and wii("b")["b"]["phase"] == "none", wii("b"))
ask("/api/start_race?sid=a", RULES)
got = go("p", "start")[2]
check("a colon in a title is still an article, and the section is dropped",
      '<a rel="Star Wars: A New Hope">a <i>film</i></a>' in got, got)
check("a page outside the encyclopedia is plain text", "help" in got and "Help:Contents" not in got, got)
check("a title with quotes survives as an attribute", 'rel="Caf\u00e9 &quot;X&quot;"' in got, got)
check("text that looks like a tag stays text", "&lt;b&gt;" in got, got)
check("clutter, footnotes and hidden text are gone", not re.search(r"clutter|\[1\]|hidden|\.x", got), got)
check("the tables at the foot are gone", "foot" not in got, got)
check("the infobox comes after the introduction", got.index("Near") < got.index("Orbits") < got.index("Next"), got)
check("a list in a list is two items, one further in", 'class="li1">One<' in got and 'class="li2"><a' in got, got)
check("the infobox is a frame with its rows in it", '<box><row><k>Orbits</k><v><a rel="Earth">Earth</a> inner</v></row></box>' in got, got)
check("no pictures unless they are asked for", "<img" not in got)
got = go("p", "again", pictures=1)[2]
check("a picture is a line of its own, and an icon is nothing",
      got.count("<img") == 1 and '<img rel="//thumb.wikimedia.org/a%20b.jpg" w="250" h="180">' in got, got)
for bad in ("//evil.example/a.jpg", "//upload.wikimedia.org@evil.example/a.jpg", "https://upload.wikimedia.org/a.jpg", "//upload.wikimedia.org/../a"):
    try:
        w.wii_picture(bad)
        check("only Wikipedia's pictures are fetched: " + bad, False)
    except ValueError:
        check("only Wikipedia's pictures are fetched: " + bad, True)
try:
    real_ask("evil.example/", action="query")
    check("a language that isn't one never becomes an address", False)
except ValueError:
    check("a language that isn't one never becomes an address", True)

s = wii("b")
check("and which race it is, for the menu", s["now"] == ["Moon \u2192 Earth"], s)
check("a Wii player hears of the race", s["race"][1:3] == ["1", "classic"] and s["b"]["phase"] == "new" and s["b"]["goal"] == "Get to Earth", s)
check("nobody can click before they start", go("b", "click", "Gold")[0]["word"] == "error")
got = go("b", "start")
check("the start is a page and no click", (got[0]["word"], got[0]["score"], got[0]["back"], got[1]) == ("ok", "0 clicks", "", "Moon"), got[0])
got = go("b", "click", "Gold", 3.2)[0]
check("a link is a click, and there is a way back", (got["score"], got["back"]) == ("1 click", "B: back"), got)
check("a page that isn't there says so and doesn't count",
      go("b", "click", "Nowhere", 4)[0]["word"] == "error" and wii("b")["b"]["secs"] == "3.2")
check("back is free", go("b", "back", "", 5)[0]["score"] == "1 click")
check("asking to start again carries on", go("b", "start", "", 6)[0]["score"] == "1 click")
check("an old race takes no moves", go("b", "click", "Gold", race="old")[0]["word"] == "error")
check("reaching the target wins", go("b", "click", "Earth", 7.5)[0]["word"] == "won")
s = wii("b")
check("and is a result with the time, the clicks and the points",
      s["b"]["phase"] == "done" and 'n="+' in s["page"][0] and 't="1. Bea" s="0:07 \u00b7 2 clicks"' in s["page"][0], s)
run = state.locals["b"].run
check("the route is kept for the replay", (run["path"], run["times"]) == (["Moon", "Earth"], [5.0, 7.5]), run)
check("the others hear of it", wii("p")["news"] == ["", "Bea finished in 2 clicks / 7.5s"])
check("once", "news" not in wii("p"))
check("a name in the race can't be taken by somebody else", do("p", what="name", name="Bea")[0][0] == "error")
ask("/api/give_up?sid=a", {})
do("p", what="quit")
s = wii("late")
check("somebody who comes too late is told so, and can be ready for the next", s["late"]["phase"] == "late" and "what=ready" in s["page"][0], s)
check("ready is kept and shown to the others", do("late", what="ready", value=1)[0][0] == "ok" and state.locals["late"].ready and
      't="%s" pills="+Ready"' % state.locals["late"].name in wii("b")["page"][0], wii("b")["page"])
check("everybody who has a score is there to play as", "Bea" in do("late", what="names")[1] or
      "Bea" in [r["name"] for r in state.leaderboard()])

ask("/api/start_race?sid=a", dict(RULES, allow_tables=True, ban_hubs=True, allow_back=False,
                                  checkpoints=["Sun", "Mars"], checkpoint_slots=[0, 2]))
got = go("b", "start")
check("the race can allow the tables", "foot" in got[2], got)
check("a banned hub is not a link", "France" in got[2] and 'rel="France"' not in got[2], got)
check("the stops are in the goal", got[0]["goal"] == "Get to Sun \u2192 2. Mars \u2192 Earth", got[0])
check("no going back where the race forbids it", go("b", "click", "Gold")[0]["back"] == "" and go("b", "back")[0]["word"] == "error")
got = go("b", "click", "Earth", 9)[0]
check("a target reached without the stops is not a win", (got["word"], got["note"]) == ("ok", "Still to visit: Sun, Mars"), got)
check("a stop made leaves the goal", go("b", "click", "Sun")[0]["goal"] == "Get to 2. Mars \u2192 Earth")
check("the target is not to be read before the vote", do("b", what="target")[0][0] == "error")
check("nothing is there under a name that isn't a menu", do("b", what="__init__")[0][0] == "error")
with open(os.path.join(ROOT, "ui.html"), encoding="utf-8") as f:
    page = f.read()
listed = re.search(r"const HUB_ARTICLES = \[(.*?)\]", page, re.S).group(1)
check("both lists of hubs are the same", re.findall(r'"([^"]+)"', listed) == list(w.HUB_ARTICLES))
check("every card has its words", set(w.WII_CARDS) == set(w.FOUL_GROUP) and
      all('"%s"' % said in page for said in w.WII_DID.values()), [x for x in w.WII_DID.values() if '"%s"' % x not in page])
# Worked out by ui.html's pageSeed, in a browser's own arithmetic.
node = """const S={raceId:"abc123"};const norm=t=>(t||"").replace(/_/g," ").trim().toLowerCase();""" + \
    re.search(r"function pageSeed\(.*?\n}", page, re.S).group(0) + 'console.log(pageSeed("Karel IV. \u010d\u00e9", "golden"), pageSeed("Moon", "quiz"))'
try:
    said = subprocess.run(["node", "-e", node], capture_output=True, text=True, check=True).stdout.split()
    check("a coin is on the same pages as for a phone",
          said == [str(w.page_seed("abc123", "Karel IV. \u010d\u00e9", "golden")), str(w.page_seed("abc123", "Moon", "quiz"))], said)
except OSError:
    print("  (no node here, so pageSeed wasn't compared)")

server.shutdown()
print("\n%d failed" % len(fails) if fails else "\nall passed")
sys.exit(1 if fails else 0)
