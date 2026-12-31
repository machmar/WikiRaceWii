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


def wii(*seats):
    """/api/wii as a dict, with a seat's line under its own name."""
    out = {}
    for line in text("/api/wii?seats=" + ",".join(seats)).splitlines():
        word, *rest = line.split("\t")
        out[rest[0] if word == "seat" else word] = rest[1:] if word == "seat" else rest
    return out


def go(sid, how, title="", elapsed=0, race=None):
    q = urllib.parse.urlencode({"sid": sid, "race": race or state.active_race_id, "how": how,
                                "title": title, "elapsed": elapsed})
    head, _, rest = text("/api/wii/go?" + q, True).partition("\n")
    name, _, page = rest.partition("\n")
    return head.split("\t"), name, page


RULES = {"kind": "classic", "start": "Moon", "target": "Earth", "lang": "en"}
check("with no race there is the room and who is in it", wii("b") == {"room": ["default"], "here": ["Player 1"]}, wii("b"))
ask("/api/start_race?sid=a", RULES)
got = go("p", "start")[2]
check("a colon in a title is still an article, and the section is dropped",
      '<a rel="Star Wars: A New Hope">a film</a>' in got, got)
check("a page outside the encyclopedia is plain text", "help" in got and "Help:Contents" not in got, got)
check("a title with quotes survives as an attribute", 'rel="Caf\u00e9 &quot;X&quot;"' in got, got)
check("text that looks like a tag stays text", "&lt;b&gt;" in got, got)
check("clutter, footnotes and hidden text are gone", not re.search(r"clutter|\[1\]|hidden|\.x", got), got)
check("the tables at the foot are gone", "foot" not in got, got)
check("the infobox comes after the introduction", got.index("Near") < got.index("Orbits") < got.index("Next"), got)
check("a list in a list is two items", got.count('class="li"') == 2, got)
try:
    real_ask("evil.example/", action="query")
    check("a language that isn't one never becomes an address", False)
except ValueError:
    check("a language that isn't one never becomes an address", True)

s = wii("b")
check("and which race it is, for the menu", s["now"] == ["Moon \u2192 Earth"], s)
check("a Wii player hears of the race", s["race"][1:3] == ["1", "1"] and s["b"][0] == "new" and s["b"][2] == "Earth", s)
check("nobody can click before they start", go("b", "click", "Gold")[0][0] == "error")
check("the start is a page and no click", go("b", "start")[:2] == (["ok", "", "0", "1", "Earth"], "Moon"))
check("a link is a click", go("b", "click", "Gold", 3.2)[0] == ["ok", "", "1", "2", "Earth"])
check("a page that isn't there says so and doesn't count",
      go("b", "click", "Nowhere", 4)[0][0] == "error" and wii("b")["b"][1] == "3.2")
check("back is free", go("b", "back", "", 5)[:2] == (["ok", "", "1", "1", "Earth"], "Moon"))
check("asking to start again carries on", go("b", "start", "", 6)[0][2] == "1")
check("an old race takes no moves", go("b", "click", "Gold", race="old")[0][0] == "error")
check("reaching the target wins", go("b", "click", "Earth", 7.5)[0][0] == "won")
s = wii("b")
check("and is a result with the time and the clicks",
      s["b"][0] == "done" and s["results"] == ["<p>1. %s \u00b7 0:07 \u00b7 2 clicks</p>" % state.locals["b"].name], s)
run = state.locals["b"].run
check("the route is kept for the replay", (run["path"], run["times"]) == (["Moon", "Earth"], [5.0, 7.5]), run)
ask("/api/give_up?sid=a", {})
ask("/api/give_up?sid=p", {})
check("somebody who comes too late is told so", wii("late")["late"][0] == "late")

ask("/api/start_race?sid=a", dict(RULES, allow_tables=True, ban_hubs=True, allow_back=False,
                                  checkpoints=["Sun", "Mars"], checkpoint_slots=[0, 2]))
got = go("b", "start")
check("the race can allow the tables", "foot" in got[2], got)
check("a banned hub is not a link", "France" in got[2] and 'rel="France"' not in got[2], got)
check("the stops are in the goal", got[0][4] == "Sun \u2192 2. Mars \u2192 Earth", got[0])
check("no going back where the race forbids it", go("b", "click", "Gold")[0][0] == "ok" and go("b", "back")[0][0] == "error")
got = go("b", "click", "Earth", 9)[0]
check("a target reached without the stops is not a win", got[:2] == ["ok", "Still to visit: Sun, Mars"], got)
check("a stop made leaves the goal", go("b", "click", "Sun")[0][4] == "2. Mars \u2192 Earth")
with open(os.path.join(ROOT, "ui.html"), encoding="utf-8") as f:
    listed = re.search(r"const HUB_ARTICLES = \[(.*?)\]", f.read(), re.S).group(1)
check("both lists of hubs are the same", re.findall(r'"([^"]+)"', listed) == list(w.HUB_ARTICLES))

ask("/api/start_race?sid=a", {"target": "Earth", "lost": True, "starts": ["Gold", "Moon"], "kind": "lost", "lang": "en"})
first = go("b", "start")[1]
check("a lost player gets a start of their own", first in ("Gold", "Moon") and go("b", "start")[1] == first)

ask("/api/start_race?sid=a", {"kind": "scavenger", "start": "Moon", "list": ["Earth"], "lang": "en"})
s = wii("c")
check("a game the Wii can't play seats nobody new", s["race"][1] == "0" and "c" not in state.locals, s)

server.shutdown()
print("\n%d failed" % len(fails) if fails else "\nall passed")
sys.exit(1 if fails else 0)
