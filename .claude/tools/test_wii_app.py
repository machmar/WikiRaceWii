# -*- coding: utf-8 -*-
"""The Wii app itself, playing races against a real server, on a computer.

Builds wii_host.c (the app's own code with a pretend television) and drives it
with pretend remotes. Wikipedia is made up here, so there is no internet needed.
It wants gcc and threads, so run it where the app is built:

    wsl -d devkitpro -u root -- python3 /mnt/d/<checkout>/.claude/tools/test_wii_app.py

Set WIKIRACE_SHOTS to a folder to keep pictures. Prints PASS/FAIL per check and
exits non-zero on failure.
"""
import os
import resource
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, ROOT)
import wikirace as w  # noqa: E402

A, UP, DOWN, LEFT, RIGHT, PLUS, MINUS, B, ONE, TWO, HOME = (1 << i for i in range(11))
JOIN, PICTURES, SOUNDS, CONTROLS, SERVER, SIZE, LEAVE = range(7)
NO_MENU, CONTENTS, WHO, THIS_RACE, SETTINGS, CARDS, COVER, QUIT, NAMES, MAKE = range(10)
# The address sanitizer reserves tens of gigabytes that WSL 1 really takes from
# Windows, so four of them at once leave nothing for anybody else. It is only
# used when asked for, on one part at a time: WII_MEMORY=1 ... cards
CHECKS = ["-fsanitize=address,undefined"] if os.environ.get("WII_MEMORY") and len(sys.argv) > 1 else ["-fsanitize=undefined"]
# Whatever goes wrong in here stays in here: the app gets 2 GB and no more.
if not os.environ.get("WII_MEMORY"):
    resource.setrlimit(resource.RLIMIT_AS, (2 << 30, 2 << 30))
SHOTS = os.environ.get("WIKIRACE_SHOTS")
WORDS = " ".join("Some words to fill the page up with, number %d." % i for i in range(120))
PAGES = {"Moon": ["Earth", "Sun", 'Caf\u00e9 "X" & co'], "Sun": ["Moon", "Earth"], "Earth": ["Moon"],
         'Caf\u00e9 "X" & co': ["Sun"], "Mars": ["Moon", "Sun"], "Gold": ["Moon"], "Broken": []}
slow, broken, asked = 0, False, []
fails = []


def check(label, ok, detail=""):
    print(("  PASS  " if ok else "  FAIL  ") + label + ("" if ok else "   " + str(detail)[:1500]), flush=True)
    if not ok:
        fails.append(label)


def fake_wikipedia(lang, **params):
    if params["action"] == "opensearch":
        return [params["search"], [t for t in w.wii_pool() if params["search"].lower() in t.lower()][:12]]
    if params["action"] == "query":
        if params.get("prop") == "linkshere":
            return {"query": {"pages": [{"title": params["titles"], "linkshere": [
                {"title": t} for t, to in PAGES.items() if params["titles"] in to]}]}}
        return {"query": {"pages": [{"title": t, "length": len(t), "description": "About " + t, "langlinks": [{"title": t + " cz"}]}
                                    for t in params["titles"].split("|")]}}
    title = params["page"]
    asked.append(title)
    time.sleep(slow)
    if broken:
        raise OSError("no")
    links = PAGES.get(title, ["Moon"])
    body = '<p>About %s. %s</p><figure><img src="//upload.wikimedia.org/a/%s.jpg" width="250" height="150"></figure>' \
           "<h2>More of it</h2><ul>%s</ul><h3>Deeper</h3><p>%s</p>" % (
               w.html.escape(title), WORDS[:900], w.urllib.parse.quote(title), "".join('<li><a href="/wiki/%s">%s</a></li>' % (
                   w.urllib.parse.quote(x), w.html.escape(x)) for x in links), WORDS)
    return {"parse": {"title": title, "text": body, "links": [{"ns": 0, "title": x} for x in links]}}


if len(sys.argv) < 2:
    # Each part has a server and a Wii of its own, so they run side by side.
    runs = [(name, subprocess.Popen([sys.executable, __file__, name], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True))
            for name in ("races", "hunts", "cards", "coins", "making")]
    bad = 0
    for name, run in runs:
        print(run.communicate()[0], flush=True)
        bad += run.returncode != 0
    print("%d of 5 parts failed" % bad if bad else "all passed")
    sys.exit(1 if bad else 0)

w.ask_wikipedia = fake_wikipedia
w.wii_picture = lambda path: b"\xff\xd8" + path.encode()
w.save_history = lambda state: None
state = w.GameState("host", 0)
net = w.PeerNet(state, discover=False)
net.start()


def serve(port=0):
    s = w.GameServer(("127.0.0.1", port), w.make_handler(state, net, w.Hub()))
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s


server = serve()
PORT = server.server_address[1]
program = os.path.join(tempfile.mkdtemp(prefix="wii-"), "wii_host")
subprocess.run(["gcc", "-std=gnu2x", "-g", "-O1", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-Wno-format-truncation",
                *CHECKS, "-I", os.path.join(ROOT, "wii", "source"), "-o", program,
                os.path.join(HERE, "wii_host.c"), os.path.join(ROOT, "wii", "source", "net.c"), "-lpthread", "-lm"], check=True)


class App:
    def __init__(self, server, wide=854, edges="40 20", names=""):
        self.wide = wide
        self.p = subprocess.Popen([program, os.path.join(ROOT, "wii", "data"), server, str(wide), edges, names],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8",
                                  env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0", MALLOC_CHECK_="3", MALLOC_PERTURB_="165",
                                           UBSAN_OPTIONS="halt_on_error=1"))

    def do(self, line, answers=0):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        got = [self.p.stdout.readline().rstrip("\n") for _ in range(answers)]
        return got[0] if answers == 1 else got

    def press(self, who, bits):
        return self.do("press %d %d" % (who, bits), 1)

    def say(self):
        top, *rows = [x.split("\t") for x in self.do("say", 5)]
        names = ("stage", "loading", "elapsed", "width", "at", "size", "goal", "score", "back", "name", "news", "menu", "theme", "fx",
                 "pictures", "drawn", "page", "shows")
        return top, [dict(zip(names, r)) for r in rows]

    strict = False

    def until(self, label, want, seconds=8):
        end = time.time() + seconds
        while True:
            self.do("run 60")
            top, players = self.say()
            if want(top, players) or time.time() > end:
                check(label, want(top, players), (top, players))
                if self.strict and not want(top, players):
                    sys.exit("stopped there: what comes next builds on it")
                return players

    def click(self, who, link):
        found = self.do("link %d %s" % (who, link), 1)
        self.press(who, A)
        return found == "1"

    def menu(self, item):
        """Points at a box of the main menu and presses A."""
        assert self.say()[0][1] == "menu", self.say()[0]
        left = (self.wide - 540) / 2
        x, y = (self.wide / 2, 200) if item == JOIN else (left + 86 + (item - 1) % 3 * 184, 285 + (item - 1) // 3 * 88)
        self.do("aim 0 %d %d" % (x, y))
        return self.press(0, A)

    def play(self, n):
        self.menu(JOIN)
        self.do("aim 0 %d 230" % ((self.wide - 584) / 2 + (n - 1) * 150 + 67))
        self.press(0, A)

    def shot(self, name):
        if SHOTS:
            self.do("shot %s" % os.path.join(SHOTS, name + ".ppm"))


def phone(path, body, sid="phone"):
    req = w.urllib.request.Request("http://127.0.0.1:%d%s?sid=%s" % (PORT, path, sid), w.json.dumps(body).encode())
    with w.urllib.request.urlopen(req, timeout=5) as r:
        return w.json.loads(r.read())


def start_race(**rules):
    """What a phone does."""
    said = phone("/api/start_race", dict({"kind": "classic", "start": "Moon", "target": "Earth", "lang": "en"}, **rules))
    assert said["ok"], said


def on(stage, *who):
    return lambda top, p: all(p[i]["stage"] == stage and p[i]["loading"] == "0" for i in who)


def shows(who, menu, *words):
    return lambda top, p: int(p[who]["menu"]) == menu and all(x in p[who]["shows"] for x in words)


def me(n):
    return state.locals["wii-test-%d" % (n + 1)]


def results(name):
    return next(r for r in state.active_race()["results"].values() if r["name"] == name)


# ---- the menus before the game, and who is playing ----

def races():
    global app, server, slow, broken, WORDS
    old = {"race_id": "old", "created": 1, "kind": "classic", "start": "Moon", "target": "Earth",
           "results": {"marek": {"name": "Marek", "peer_id": "x", "finished": True, "clicks": 2, "elapsed": 9.0, "path": ["Moon", "Earth"], "times": [0, 9]}}}
    state.races["old"] = old
    app = App("127.0.0.1:%d" % PORT)
    app.until("it finds the server and says which", lambda top, p: top[0] == "1" and top[2] == "127.0.0.1:%d" % PORT)
    check("it opens on the menu", app.say()[0][1] == "menu")
    app.shot("menu")
    # One points at Controls and won't keep still while the other presses Pictures.
    app.do("aim 1 243 285")
    app.do("aim 0 611 285")
    app.do("aim 0 614 287")
    app.press(1, A)
    top = app.say()[0]
    check("everybody presses what they point at themselves", (top[1], top[3]) == ("menu", "options.txt 0 1 0"), top)
    app.do("aim 1 250 285")
    app.press(1, A)
    app.press(0, RIGHT)
    app.press(0, LEFT)
    check("and the arrows still work for one who points at something else", app.say()[0][3] == "options.txt 1 1 0")
    app.menu(CONTROLS)
    app.shot("controls")
    check("Controls opens", app.say()[0][1] == "controls")
    app.press(1, B)
    app.play(3)
    app.until("three are seated without another press", on("lobby", 0, 1, 2))
    app.until("as guests", lambda top, p: [x["name"] for x in p[:3]] == ["Wii 1", "Wii 2", "Wii 3"])
    app.click(0, "*names")
    app.until("the names of everybody who has raced are there to pick", shows(0, NAMES, "Marek", "Type a name"))
    app.shot("names")
    app.click(0, "*do:what=name&name=Marek")
    app.until("picking one is being them", lambda top, p: p[0]["name"] == "Marek" and p[0]["menu"] == "0")
    app.until("and it is remembered", lambda top, p: top[3] == "players.txt" or "Marek" in p[0]["page"])
    app.click(1, "*names")
    app.until("a new name can be typed", shows(1, NAMES, "Type a name"))
    app.click(1, "*keys name")
    app.do("type 1 zoe b")
    app.do("run 250")
    app.shot("keys-name")
    check("with big letters where they belong", app.say()[1][1]["shows"] == "Zoe B")
    app.do("enter 1")
    app.until("and is theirs", lambda top, p: p[1]["name"] == "Zoe B" and not me(1).guest)
    app.click(1, "*names")
    app.until("a guest again", shows(1, NAMES, "A guest"))
    app.click(1, "*do:what=name&guest=1")
    app.until("is Wii 2", lambda top, p: p[1]["name"] == "Wii 2")
    app.click(0, "*do:what=ready")
    app.until("ready is said to everybody", lambda top, p: "Ready!" in p[0]["page"] and "+Ready" in p[1]["page"])
    check("on the server too", me(0).ready and not me(1).ready)
    app.shot("lobby")
    check("so their scores count", me(0).name == "Marek" and not me(0).guest)

    # ---- a race with everything allowed ----

    start_race(toc=2)
    app.until("a race started on a phone starts here", lambda top, p: p[0]["stage"] == p[1]["stage"] == p[2]["stage"] == "count", 3)
    app.shot("count")
    app.until("and counts down to the page", on("race", 0, 1, 2))
    app.do("hold 1 %d" % DOWN)
    app.until("holding down scrolls that page and nobody else's", lambda top, p: float(p[1]["at"]) > 150 and p[0]["at"] == "0")
    app.do("hold 1 0")
    app.until("the picture is fetched and shown", lambda top, p: p[0]["pictures"] == "1" and p[1]["drawn"] == "1")
    app.shot("picture")

    app.press(0, LEFT)
    players = app.until("left opens the contents", shows(0, CONTENTS, "More of it", "Deeper"))
    app.do("run 200")
    app.shot("contents")
    app.click(0, "*heading 1")
    app.do("run 60")
    top, players = app.say()
    check("a chapter goes there and closes it", players[0]["menu"] == "0" and float(players[0]["at"]) > 100, players[0])
    app.press(0, LEFT)
    app.until("left has finding words too", shows(0, CONTENTS, "Find words on this page"))
    app.click(0, "*keys 1")
    app.do("type 0 number 7")
    app.do("run 300")
    app.shot("keys-find")
    found, at = app.do("found 0", 1).split()
    check("which finds them", int(found) > 1 and at == "0", found)
    app.press(0, RIGHT)
    app.do("run 500")
    check("and right goes to the next", app.do("found 0", 1).split()[1] == "1" and float(app.say()[1][0]["at"]) > 0, app.say()[1][0])
    app.do("enter 0")
    app.do("run 60")
    check("until it is closed", app.do("found 0", 1).split()[0] and app.say()[1][0]["shows"] == "")
    app.press(0, RIGHT)
    app.until("right shows where the others are", shows(0, WHO, "Wii 2", "On Moon", "+One click away!"))
    app.do("run 200")
    app.shot("who")
    app.do("run 700")
    at = app.say()[1][0]["at"]
    app.do("hold 0 %d" % DOWN)
    app.do("run 300")
    app.do("hold 0 0")
    check("up and down move the menu and not the page", abs(float(app.say()[1][0]["at"]) - float(at)) < 8, (at, app.say()[1][0]["at"]))
    app.press(0, RIGHT)
    check("the same way closes it", app.say()[1][0]["menu"] == "0")
    app.press(0, RIGHT)
    app.press(0, LEFT)
    check("and so does the other", app.say()[1][0]["menu"] == "0")
    app.press(0, PLUS)
    app.until("plus shows the race and its rules", shows(0, THIS_RACE, "Get to Earth", "Fastest time wins", 'n="0 of 4"'))
    app.shot("this")
    app.click(0, "*do:what=vote&value=yes")
    app.until("a vote to read the target counts", shows(0, THIS_RACE, 'n="1 of 4"'))
    app.until("and the others hear of it", lambda top, p: "wants to read the target" in p[1]["news"])
    app.press(0, PLUS)
    app.press(0, MINUS)
    app.until("minus opens the settings", shows(0, SETTINGS, "Size of the text"))
    app.shot("settings")
    size = float(app.say()[1][0]["size"])
    app.click(0, "*size +")
    app.click(0, "*theme 1")
    app.do("run 60")
    players = app.say()[1]
    check("bigger text and other colours", float(players[0]["size"]) > size and players[0]["theme"] == "1" and players[1]["theme"] == "0", players[0])
    app.say()
    app.click(0, "*hear")
    app.do("run 60")
    check("a sound can be tried", "0win" in app.say()[0][-1])
    app.click(0, "*speaker")
    app.until("and so can the other way of getting it there", shows(0, SETTINGS, "Way 2 of 2", "7 sent"))
    app.do("run 2800")         # quiet while the speaker comes on again
    app.click(0, "*size -")
    app.press(0, B)
    top, players = app.say()
    check("B closes a menu rather than going back", players[0]["menu"] == "0" and players[0]["stage"] == "race")
    check("the menus are heard from the right remote", "0close" in top[-1], top)
    app.press(0, TWO)
    check("2 has nothing to show without cards", "no cards" in app.say()[1][0]["news"])

    check("a link with quotes and an ampersand is there", app.click(0, 'Caf\u00e9 "X" & co'))
    app.until("and leads where it says", lambda top, p: p[0]["score"] == "1 click" and "Caf" in p[0]["page"][:20] and p[0]["back"] == "B: back")
    app.press(0, B)
    app.until("B goes back, for free", lambda top, p: p[0]["score"] == "1 click" and "About Moon" in p[0]["page"] and p[0]["back"] == "")
    app.press(1, ONE)
    app.until("1 asks first", shows(1, QUIT, "Do you want to give up?"))
    app.do("run 200")
    app.shot("giveup")
    app.press(1, B)
    check("and B is no", app.say()[1][1]["stage"] == "race" and app.say()[1][1]["menu"] == "0")
    app.press(1, ONE)
    app.press(1, ONE)
    app.until("1 again is yes", on("done", 1))
    slow = 1.2
    w.wii_source.cache_clear()
    w.wii_article.cache_clear()
    app.click(0, "Sun")
    app.do("run 200")
    before = float(app.say()[1][0]["elapsed"])
    app.do("run 600")
    check("waiting for Wikipedia doesn't cost time", float(app.say()[1][0]["elapsed"]) == before)
    slow = 0
    app.until("the page comes", lambda top, p: p[0]["score"] == "2 clicks" and p[0]["loading"] == "0")
    app.click(0, "Earth")
    app.until("the target ends it, and the results name everybody",
              lambda top, p: p[0]["stage"] == "done" and "1. Marek" in p[0]["page"] and 't="Wii 2" s="Gave up"' in p[0]["page"] and "You made it!" in p[0]["page"])
    won = results("Marek")
    check("the server has the route under their own name",
          (won["path"], won["clicks"], won["finished"], won["guest"]) == (["Moon", "Sun", "Earth"], 3, True, False), won)
    app.shot("results")
    app.press(2, ONE)
    app.press(2, ONE)
    phone("/api/give_up", {})
    app.until("the last one out leaves a button for the next race", lambda top, p: on("done", 2)(top, p) and "Random race" in p[0]["page"])
    app.click(1, "*do:what=random")
    app.until("which starts one for all three", on("race", 0, 1, 2), 10)
    check("on the server too", state.active_race()["initiator"] == "Wii 2")

    # ---- rules, trouble ----

    start_race(checkpoints=["Sun"], time_limit=6, allow_back=False, allow_find=False)
    app.until("a race over a race takes everybody along", lambda top, p: on("race", 0, 1, 2)(top, p) and p[0]["goal"] == "Get to Sun \u2192 Earth")
    app.click(0, "Earth")
    app.until("the target without the stop says what is missing", lambda top, p: p[0]["stage"] == "race" and "Still to visit: Sun" in p[0]["news"])
    app.press(0, B)
    check("no going back where the race forbids it", "no going back" in app.say()[1][0]["news"])
    app.press(0, LEFT)
    check("nor a contents list where it has none", "No contents and no finding" in app.say()[1][0]["news"])
    app.until("the time limit ends it", on("done", 0, 1, 2), 12)

    start_race(lost=True, kind="lost", start="", starts=["Moon", "Gold", "Mars", "Sun"])
    app.until("Lost drops everybody somewhere else", on("race", 0, 1, 2))
    check("each on a page of their own", len({me(i).run["path"][0] for i in range(3)}) == 3)
    broken = True
    w.wii_source.cache_clear()
    w.wii_article.cache_clear()
    link = PAGES[me(1).run["path"][0]][0]
    app.click(1, link)
    app.until("a page that won't come is said, and not counted",
              lambda top, p: "Wikipedia" in p[1]["news"] and p[1]["score"] == "0 clicks" and p[1]["loading"] == "0")
    broken = False
    server.shutdown()
    server.server_close()
    app.until("the server gone is said at the top", lambda top, p: top[0] == "0")
    server = serve(PORT)
    app.until("and it goes on when it is back", lambda top, p: top[0] == "1" and on("race", 0, 1, 2)(top, p), 12)

    app.p.stdin.close()
    check("nothing went wrong in memory", app.p.wait(10) == 0)


# ---- Scavenger ----

def hunts():
    global app, server, slow, broken, WORDS
    app = App("127.0.0.1:%d" % PORT, names="Marek\t\t\t")
    app.until("it connects", lambda top, p: top[0] == "1")
    app.play(3)
    app.until("three are in", on("lobby", 0, 1, 2))
    start_race(kind="scavenger", list=["Sun", "Gold"], time_limit=60)
    app.until("Scavenger starts here", lambda top, p: on("race", 0, 1, 2)(top, p) and p[0]["goal"] == "0 of 2 found")
    app.click(0, "Sun")
    app.until("a find counts", lambda top, p: p[0]["goal"] == "1 of 2 found" and "1 of 2: Sun" in p[0]["news"])
    app.press(0, PLUS)
    app.until("and is off the list", shows(0, THIS_RACE, 'pills="Gold"', 'pills="+Sun"'))
    app.shot("scavenger")
    app.press(0, PLUS)
    state.active_race()["time_limit"] = 1
    app.until("the end of the time is a finish, not a failure", on("done", 0, 1, 2))
    check("with what was found", (results("Marek")["finished"], results("Marek")["score"]) == (True, 1), results("Marek"))

    # ---- Rabbit ----

    w.RABBIT_SAFE = w.RABBIT_CATCH_BACK = 999
    w.PEER_TIMEOUT = 999
    phone("/api/give_up", {})
    state.locals.pop("phone", None)
    start_race(kind="rabbit", target="", targets=["Gold", "Mars", "Broken", "Elsewhere"], turn_limit=300)
    state.locals.pop("phone", None)
    race = state.active_race()
    if race["rabbit"]["id"] not in {me(i).id for i in range(3)}:
        state.new_turn(race, me(1).id, "Wii 2")
    app.until("Rabbit starts here", on("race", 0, 1, 2))
    who = next(i for i in range(3) if race["rabbit"]["id"] == me(i).id)
    other = (who + 1) % 3
    app.until("the rabbit is told, and given somewhere to go",
              lambda top, p: p[who]["goal"].startswith("You're the rabbit! Get to ") and not p[who]["goal"].endswith("..."))
    check("and it isn't a click away", race["rabbit"]["target"] in ("Gold", "Mars", "Broken", "Elsewhere"), race["rabbit"])
    app.until("the hunters are told whom to catch, and where", lambda top, p: p[other]["goal"].startswith("Catch ") and "on Moon" in p[other]["goal"])
    app.shot("rabbit")
    app.click(who, "Sun")
    app.until("the rabbit scores for a new page", lambda top, p: p[who]["score"] == "1 point")
    check("the rabbit can't go back", app.say()[1][who]["back"] == "")
    w.RABBIT_SAFE = 0
    app.click(other, "Sun")
    app.until("landing on its page is a catch, and turns it round",
              lambda top, p: p[other]["goal"].startswith("You're the rabbit!") and "caught" in p[who]["news"])
    check("a catch pays", app.say()[1][other]["score"] == "10 points", app.say()[1][other])
    state.active_race()["turn_limit"] = 1
    app.until("and the end of a turn ends the game", on("done", 0, 1, 2))
    check("with points in the results", "caught" in app.say()[1][0]["page"], app.say()[1][0])

    app.p.stdin.close()
    check("nothing went wrong in memory", app.p.wait(10) == 0)


def deal(i, *cards):
    """Gives a player these cards and nothing else."""
    f = state.foul.players[me(i).id]
    f["hand"] = [w.Foul.held(c) for c in cards]
    f["hits"], f["trap"] = [], None
    return f


def throw(i, card, whom, then=""):
    app.press(i, TWO)
    app.until("%s: the hand opens" % card, shows(i, CARDS, w.html.escape(w.FOUL_NAMES[card])))
    app.click(i, "*do:what=card&id=" + state.foul.players[me(i).id]["hand"][0]["id"])
    app.until("%s: it says what it does" % card, shows(i, CARDS, "Sell it for", me(whom).name))
    if card == "tomato":
        app.shot("card")
    held = state.foul.players[me(i).id]["hand"][0]["id"]
    app.click(i, "*do:what=%s&id=%s&on=%s" % ("card" if card == "colours" else "play", held, me(whom).id))
    if then:
        app.until("%s: and then" % card, shows(i, CARDS, "Wikipedia"))
        app.click(i, "*do:what=play&id=%s&on=%s&scheme=%s" % (held, me(whom).id, then))


# ---- Foul play ----

def cards():
    global app, server, slow, broken, WORDS
    app = App("127.0.0.1:%d" % PORT, names="Marek\t\t\t")
    app.until("it connects", lambda top, p: top[0] == "1")
    app.play(3)
    app.until("three are in", on("lobby", 0, 1, 2))
    start_race(kind="foul", start="Moon", target="Elsewhere", targets=["Gold", "Mars", "Broken"],
               bounties=[{"title": "Sun", "hint": "It is very hot"}], see_state=True)
    app.until("Foul play starts here", on("race", 0, 1, 2))
    FX = {"invert": 1, "font": 2, "hide": 4, "blur": 8, "redact": 16, "flip": 32, "all": 64, "torch": 2048}
    heard = ""
    for card in FX:
        deal(1)
        deal(0, card)
        app.do("run 900")
        app.say()
        throw(0, card, 1)
        app.until("%s lands" % card, lambda top, p: int(p[1]["fx"], 16) & FX[card] and p[0]["menu"] == "0")
        app.do("aim 1 600 160")
        for _ in range(6):          # on from the first time it is heard of, without a gap
            app.do("run 150")
            on_now = int(app.say()[1][1]["fx"], 16) & FX[card]
            if not on_now:
                check("%s stays on" % card, False, app.say())
        app.shot("fx-" + card)
        if card == "all":
            app.press(1, A)
            check("a word that only looks like a link says so", "isn't really a link" in app.say()[1][1]["news"])
        if card == "flip":
            check("a link can still be hit upside down", app.click(1, "Sun"))
            app.until("and following it leaves the card behind", lambda top, p: "About Sun" in p[1]["page"] and not int(p[1]["fx"], 16))
            app.until("a bounty pays", lambda top, p: "You found a bounty" in p[1]["news"] or "coins" in p[1]["score"])
            check("going back costs seconds here, and says so", app.say()[1][1]["back"] == "B: back (5s)", app.say()[1][1])
            t = float(app.say()[1][1]["elapsed"])
            app.press(1, B)
            app.until("they are paid", lambda top, p: "About Moon" in p[1]["page"] and float(p[1]["elapsed"]) > t + 4.5)
    deal(1)
    deal(0, "colours")
    throw(0, "colours", 1, "light")
    app.until("the flash changes the colours", lambda top, p: p[1]["theme"] == "1")
    deal(0, "tomato")
    throw(0, "tomato", 1)
    app.do("aim 0 200 200")
    app.do("run 60")
    app.shot("aim")
    app.say()
    app.press(0, A)
    app.until("a tomato lands where it was aimed", lambda top, p: int(p[1]["fx"], 16) & 4096 and "1splat" in top[-1])
    hit = state.foul.players[me(1).id]["hits"][-1]
    check("there", abs(hit["x"] - 157 / 378) < .03, hit)
    app.do("run 300")
    app.shot("tomato")

    deal(1)
    deal(0, "cookie")
    throw(0, "cookie", 1)
    app.until("a cookie banner covers the page", shows(1, COVER, "We value your privacy", "Biscuits"))
    app.do("run 200")
    app.shot("cookie")
    app.press(1, B)
    check("and can't just be closed", app.say()[1][1]["menu"] == str(COVER))
    for i in range(6):
        app.click(1, "*do:what=cookie&i=%d" % i)
        app.until("switch %d" % i, lambda top, p: p[1]["shows"].count('on="1"') == 5 - i)
    app.click(1, "*do:what=cookies")
    app.until("all off costs nothing, and gives the page back", lambda top, p: p[1]["menu"] == "0" and "no charge" in p[1]["news"])
    deal(1)
    deal(0, "captcha")
    throw(0, "captcha", 1)
    app.until("a captcha asks", shows(1, COVER, "Pick every"))
    app.shot("captcha")
    for left in (1, 0):
        c = me(1).wii["cover"]
        for n, t in enumerate(sorted(c["right"])):
            app.click(1, "*do:what=tile&t=" + w.urllib.parse.quote_plus(t))
            app.until("picked", lambda top, p: p[1]["shows"].count('on="1"') == n + 1)
        app.click(1, "*do:what=check")
        app.until("the right ones go on" if left else "twice, and it is gone",
                  (lambda top, p: "One more" in p[1]["shows"]) if left else (lambda top, p: p[1]["menu"] == "0"))
    f = deal(1)
    f["coins"] = 5
    deal(0, "ransom")
    throw(0, "ransom", 1)
    app.until("a ransom names its price", shows(1, COVER, "Marek has your article", "Pay 3 of your"))
    app.click(1, "*do:what=pay")
    app.until("and paying ends it", lambda top, p: p[1]["menu"] == "0" and not int(p[1]["fx"], 16) & 0x4000)

    deal(1, "mirror")
    app.press(1, TWO)
    app.until("a trap", shows(1, CARDS, "Mirror", "The shop"))
    app.until("the shop says why it won't sell another", shows(1, CARDS, "One defence card at a time", "Play or sell your Mirror", "Locked"))
    app.click(1, "*do:what=card&id=" + state.foul.players[me(1).id]["hand"][0]["id"])
    app.until("says what it does", shows(1, CARDS, "bounces back"))
    app.click(1, "*do:what=play")
    app.until("is set", lambda top, p: "Mirror is set" in p[1]["news"])
    deal(0, "blur")
    throw(0, "blur", 1)
    app.until("and sends a card back", lambda top, p: int(p[0]["fx"], 16) & 8 and not int(p[1]["fx"], 16) & 8)
    f = deal(0)
    f["coins"] = 40
    app.click(0, "Sun")
    app.until("off to another page", lambda top, p: "About Sun" in p[0]["page"] and p[0]["loading"] == "0")
    f["coins"], f["had"] = 6, ["mirror"]
    app.press(0, TWO)
    app.until("with no defence card, another can be had", lambda top, p: "4 coins" in p[0]["shows"] and "Locked" not in p[0]["shows"] and "Pull to me" in p[0]["shows"])
    app.click(0, "*do:what=card&buy=cloak")
    app.until("for four", shows(0, CARDS, "Buy it for 4 coins"))
    app.click(0, "*do:what=play&buy=cloak")
    app.until("and it's in the hand", lambda top, p: [h["card"] for h in f["hand"]] == ["cloak"] and f["coins"] == 2)
    if not app.say()[1][0]["menu"] == str(CARDS):
        app.press(0, TWO)
    app.until("and the rest are locked", shows(0, CARDS, "Play or sell your Cloak"))
    app.press(0, TWO)
    f["hand"], f["coins"] = [], 40
    app.press(0, TWO)
    app.until("the shop has the big ones", shows(0, CARDS, "Pull to me", "New target"))
    app.click(0, "*do:what=card&buy=pull")
    app.until("with a price", shows(0, CARDS, "Buy it for 12 coins"))
    app.click(0, "*do:what=play&buy=pull")
    app.until("Pull to me drags everybody along", lambda top, p: "About Sun" in p[1]["page"] and "About Sun" in p[2]["page"])
    app.do("run 800")
    check("with no way back", app.say()[1][1]["back"] == "" and me(1).run["jumps"] == [len(me(1).run["path"]) - 1], me(1).run)
    app.press(1, RIGHT)
    app.until("the others' coins are there to see when the race says so", shows(1, WHO, "$", "On Sun"))
    app.press(1, RIGHT)
    for i in range(3):
        app.press(i, ONE)
        app.press(i, ONE)
    app.until("everybody out", on("done", 0, 1, 2))
    app.press(0, HOME)
    check("HOME goes to the menu when nobody is racing", app.say()[0][1] == "menu")
    app.p.stdin.close()
    check("nothing went wrong in memory", app.p.wait(10) == 0)


# ---- coins on a page ----

def coins():
    global app, server, slow, broken, WORDS
    app = App("", 854, "")
    app.do("run 100")
    check("the first start asks for the size of the screen", app.say()[0][1] == "size")
    app.press(0, A)
    check("and then for a server", app.say()[0][1] == "address")
    app.p.stdin.close()
    app.p.wait(10)
    handler = w.make_handler(state, net, w.Hub())
    start_race(kind="foul", target="Elsewhere", targets=["Gold", "Mars", "Broken"], bounties=[])
    app = App("127.0.0.1:%d" % PORT, 640, "30 15", "Marek\t\t\t")
    app.until("switched off and on", lambda top, p: top[0] == "1")
    app.play(1)
    app.until("they are still who they were", lambda top, p: on("race", 0)(top, p) and p[0]["name"] == "Marek")
    rid = state.active_race()["race_id"]
    WORDS = "In the year 1969 somebody went there for the very first time ever. " + WORDS
    pages = ["Page %d" % i for i in range(300)]
    odds = (("golden", 3), ("hidden", 4), ("quiz", 4))
    # A page with each of them, and with neither of the others.
    seeds = {what: next(t for t in pages if [o for o, m in odds if w.page_seed(rid, t, o) % m == 0] == [what]) for what, _ in odds}
    PAGES["Moon"][:] = list(seeds.values()) + ["Sun", "Earth"]
    tin = ["Tin", "Zinc", "Lead", "Iron", "Neon"]
    PAGES[seeds["golden"]] = tin
    for t in tin:
        PAGES[t] = ["Moon", "Sun", "Mars", "Gold", "Earth", "Tin"]
    w.wii_source.cache_clear()
    w.wii_article.cache_clear()
    app.click(0, "Sun")
    app.until("away", lambda top, p: "About Sun" in p[0]["page"])
    app.click(0, "Moon")
    app.until("and round again", lambda top, p: seeds["quiz"] in p[0]["page"] and p[0]["loading"] == "0")
    app.click(0, seeds["hidden"])
    app.until("a coin under a word", lambda top, p: '<a rel="*coin">' in p[0]["page"])
    check("which can be pointed at", app.click(0, "*coin"), app.say())
    app.until("pays", lambda top, p: "A hidden coin: 2 coins" in p[0]["news"])
    app.press(0, B)
    app.until("back", lambda top, p: "About Moon" in p[0]["page"] and p[0]["loading"] == "0")
    app.click(0, seeds["quiz"])
    app.until("a pop quiz", lambda top, p: "Pop quiz" in p[0]["page"] and "year ____" in p[0]["page"])
    app.shot("quiz")
    check("with the right year in it", app.click(0, "*do:what=quiz&page=%s&year=1969" % w.urllib.parse.quote_plus(seeds["quiz"])))
    app.until("pays too", lambda top, p: "Right: 2 coins" in p[0]["news"])
    app.press(0, B)
    app.until("back again", lambda top, p: "About Moon" in p[0]["page"] and p[0]["loading"] == "0")
    app.click(0, seeds["golden"])
    app.until("a page with gold on it", lambda top, p: "About " + seeds["golden"] in p[0]["page"])
    app.until("which shows up by itself, on the first visit", lambda top, p: app.do("gold 0", 1) != "0")
    app.shot("gold")
    app.click(0, state.wii_gold[(rid, seeds["golden"].lower())])
    app.until("that pays three", lambda top, p: "The golden link: 3 coins" in p[0]["news"])
    app.p.stdin.close()
    check("nothing went wrong in memory there either", app.p.wait(10) == 0)


def making():
    """Setting up every kind of game on the Wii."""
    global app
    app = App("127.0.0.1:%d" % PORT, names="Marek\t\t\t")
    app.strict = True
    app.until("it connects", lambda top, p: top[0] == "1")
    app.play(2)
    app.until("two are in", on("lobby", 0, 1))
    draft = lambda: me(0).wii_draft

    def make(kind):
        app.until("%s: the lobby offers it" % kind, lambda top, p: "Create a game" in p[0]["page"], 10)
        app.click(0, "*make")
        app.until("%s: setup opens" % kind, lambda top, p: p[0]["menu"] == str(MAKE) and p[0]["shows"])
        if "Which game?" not in app.say()[1][0]["shows"]:
            app.click(0, "*do:what=modes")
            app.until("%s: the games" % kind, shows(0, MAKE, "Which game?"))
        if kind == "classic":
            app.do("run 600")
            app.shot("make-modes")
        app.click(0, "*do:what=kind&game=" + kind)
        app.until("%s: its setup" % kind, shows(0, MAKE, "Start the game", "How hard?"))

    def launch(kind, *who):
        app.click(0, "*do:what=launch")
        app.until("%s: starts for everybody on the Wii" % kind, on("race", 0, 1), 10)
        race = state.active_race()
        check("%s: as that game" % kind, race["kind"] == kind and race["initiator"] == "Marek", race["kind"])
        return race

    def out():
        for i in (0, 1):
            app.press(i, ONE)
            app.press(i, ONE)
        app.until("everybody out", on("done", 0, 1))

    make("classic")
    app.do("run 700")
    app.shot("make-classic")
    check("a start and a target are there already", draft()["start"] and draft()["target"], draft())
    app.until("the other one hears of it", lambda top, p: "$Setting up Classic" in p[1]["page"])
    app.click(1, "*do:what=ready")
    app.until("and can get ready meanwhile", shows(0, MAKE, "1 of 1 ready"))
    app.click(0, "*do:what=pick&for=target")
    app.until("picking a target offers some", shows(0, MAKE, "Where to?", "Some ideas"))
    app.press(0, B)
    app.until("B goes back to the setup, not out of it", shows(0, MAKE, "Start the game"))
    app.click(0, "*do:what=pick&for=target")
    app.until("again", shows(0, MAKE, "Where to?"))
    app.click(0, "*keys title target")
    app.do("type 0 black ho")
    app.do("run 250")
    app.shot("make-search")
    app.do("enter 0")
    app.until("a title can be searched for", shows(0, MAKE, "Found for", "Black hole"))
    app.do("run 600")
    app.shot("make-found")
    app.click(0, "*do:what=set&page=Black+hole")
    app.until("and picked", lambda top, p: draft()["target"] == "Black hole" and "Start the game" in p[0]["shows"])
    app.click(0, "*do:what=preset&k=hard")
    app.until("Hard is hard", lambda top, p: draft()["ban_hubs"] and draft()["time_limit"] == 600)
    app.click(0, "*do:what=rule&k=allow_back")
    app.until("and one rule of it can be changed", lambda top, p: draft()["allow_back"])
    top, players = app.say()
    check("without losing the place on the page", players[0]["menu"] == str(MAKE), players[0])
    start = draft()["start"]
    race = launch("classic")
    check("with what was chosen", (race["start"], race["target"], race["ban_hubs"], race["allow_back"], race["time_limit"]) ==
          (start, "Black hole", True, True, 600), race)
    app.click(0, "*make")
    check("nobody sets one up in the middle of a race", app.say()[1][0]["menu"] == "0")
    out()

    make("advanced")
    for title in ("Gold", "Moon"):
        app.click(0, "*do:what=pick&for=stop")
        app.until("a stop", shows(0, MAKE, "By way of?"))
        app.click(0, "*keys title stop")
        app.do("type 0 " + title.lower())
        app.do("enter 0")
        app.until("found", shows(0, MAKE, "Found for", title))
        app.click(0, "*do:what=set&page=%s&" % title)
        app.until("%s is a stop" % title, lambda top, p: title in draft()["stops"] and "Start the game" in p[0]["shows"])
    app.click(0, "*do:what=rule&k=in_order")
    app.until("in order", lambda top, p: draft()["in_order"])
    app.click(0, "*do:what=wins&mode=clicks")
    app.until("fewest clicks", lambda top, p: draft()["mode"] == "clicks")
    app.do("run 500")
    app.shot("make-advanced")
    race = launch("advanced")
    check("the stops, their order and who wins", (race["checkpoints"], race["checkpoint_slots"], race["mode"]) == (["Gold", "Moon"], [1, 2], "clicks"), race)
    out()

    app.click(1, "*make")
    app.until("two can each make one", shows(1, MAKE, "Which game?"))
    make("lost")
    race = launch("lost")
    check("and a race starting puts the other's away", app.say()[1][1]["menu"] == "0", app.say()[1][1])
    check("everybody starts somewhere else", len({me(i).run["path"][0] for i in (0, 1)}) == 2 and len(race["starts"]) == 12)
    out()

    make("scavenger")
    race = launch("scavenger")
    check("twenty to find, none of them the start", len(race["list"]) == 20 and race["start"] not in race["list"] and race["time_limit"] == 600, race)
    out()

    make("rabbit")
    app.click(0, "*do:what=cycle&k=turn_limit")
    app.until("longer turns", lambda top, p: draft()["turn_limit"] == 480)
    race = launch("rabbit")
    check("a rabbit with somewhere to go", race["turn_limit"] == 480 and race["rabbit"], race)
    out()

    make("foul")
    app.click(0, "*do:what=rule&k=see_state")
    app.until("open hands", lambda top, p: draft()["see_state"])
    app.click(0, "*do:what=langs")
    app.until("the languages", shows(0, MAKE, "Which Wikipedia?"))
    app.click(0, "*do:what=lang&k=cs")
    app.until("in Czech, with other articles", lambda top, p: draft()["lang"] == "cs" and draft()["start"].endswith(" cz"), 10)
    app.do("run 500")
    app.shot("make-foul")
    race = launch("foul")
    check("cards, bounties and the language", race["see_state"] and race["lang"] == "cs" and len(state.foul.bounties) == 2, race)
    out()
    app.click(1, "*do:what=random")
    app.until("a random race is still one press", on("race", 0, 1), 10)
    out()
    app.press(0, HOME)
    app.play(4)
    app.until("four are in", on("lobby", 2, 3), 10)
    for i in (2, 3):
        app.until("each is offered it", lambda top, p: "Create a game" in p[i]["page"], 10)
        app.click(i, "*make")
        app.until("and gets the games", shows(i, MAKE, "Which game?"))
    app.click(3, "*do:what=kind&game=classic")
    app.until("in a small box too", shows(3, MAKE, "Start the game"))
    app.do("run 600")
    app.shot("make-four")
    app.p.stdin.close()
    check("nothing went wrong in memory", app.p.wait(10) == 0)


PARTS = {"races": races, "hunts": hunts, "cards": cards, "coins": coins, "making": making}
if len(sys.argv) > 1:
    PARTS[sys.argv[1]]()
    print("%s: %s" % (sys.argv[1], "%d failed" % len(fails) if fails else "all passed"), flush=True)
    os._exit(1 if fails else 0)
