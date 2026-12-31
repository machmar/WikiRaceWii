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
JOIN, CONTROLS, SERVER, SIZE, LEAVE = range(5)
SHOTS = os.environ.get("WIKIRACE_SHOTS")
WORDS = " ".join("Some words to fill the page up with, number %d." % i for i in range(120))
PAGES = {"Moon": ["Earth", "Sun", 'Café "X" & co'], "Sun": ["Moon", "Earth"], "Earth": ["Moon"],
         'Café "X" & co': ["Sun"], "Broken": []}
slow, broken, asked = 0, False, []
fails = []


def check(label, ok, detail=""):
    print(("  PASS  " if ok else "  FAIL  ") + label + ("" if ok else "   " + str(detail)), flush=True)
    if not ok:
        fails.append(label)


def fake_wikipedia(lang, **params):
    title = params["page"]
    asked.append(title)
    time.sleep(slow)
    if broken:
        raise OSError("no")
    links = PAGES.get(title, ["Moon"])
    body = "<p>About %s. %s</p><h2>More</h2><ul>%s</ul>" % (
        w.html.escape(title), WORDS, "".join('<li><a href="/wiki/%s">%s</a></li>' % (
            w.urllib.parse.quote(x), w.html.escape(x)) for x in links))
    return {"parse": {"title": title, "text": body, "links": [{"ns": 0, "title": x} for x in links]}}


w.ask_wikipedia = fake_wikipedia
w.save_history = lambda state: None
state = w.GameState("host", 0)


def serve(port=0):
    s = w.GameServer(("127.0.0.1", port), w.make_handler(state, w.PeerNet(state, discover=False), w.Hub()))
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s


server = serve()
PORT = server.server_address[1]
program = os.path.join(tempfile.mkdtemp(prefix="wii-"), "wii_host")
subprocess.run(["gcc", "-std=gnu2x", "-g", "-O1", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-Wno-format-truncation", "-fsanitize=address,undefined",
                "-I", os.path.join(ROOT, "wii", "source"), "-o", program, os.path.join(HERE, "wii_host.c"),
                os.path.join(ROOT, "wii", "source", "net.c"), "-lpthread", "-lm"], check=True)


class App:
    def __init__(self, server, wide=854, edges="40 20"):
        self.p = subprocess.Popen([program, os.path.join(ROOT, "wii", "data", "font.bin"), server, str(wide), edges],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8",
                                  env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0"))

    def do(self, line, answers=0):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        got = [self.p.stdout.readline().rstrip("\n") for _ in range(answers)]
        return got[0] if answers == 1 else got

    def press(self, who, bits):
        return self.do("press %d %d" % (who, bits), 1)

    def say(self):
        top, *rows = [x.split("\t") for x in self.do("say", 5)]
        names = ("stage", "clicks", "loading", "elapsed", "width", "at", "goal", "note", "page")
        return top, [dict(zip(names, r)) for r in rows]

    def until(self, label, want, seconds=8):
        end = time.time() + seconds
        while True:
            self.do("run 60")
            top, players = self.say()
            if want(top, players) or time.time() > end:
                check(label, want(top, players), (top, players))
                return players

    def click(self, who, link):
        found = self.do("link %d %s" % (who, link), 1)
        self.press(who, A)
        return found == "1"

    def menu(self, item):
        """Goes down the menu with the arrows. The menu remembers where it was, and so does this."""
        assert self.say()[0][1] == "menu", self.say()[0]
        for _ in range((item - self.at) % 5):
            self.press(0, DOWN)
        self.at = item
        self.press(0, A)

    at = 0

    def play(self, n):
        self.menu(JOIN)
        for _ in range((n - 1 - self.chosen) % 4):
            self.press(0, RIGHT)
        self.chosen = n - 1
        self.press(0, A)

    chosen = 0

    def shot(self, name):
        if SHOTS:
            self.do("shot %s" % os.path.join(SHOTS, name + ".ppm"))


def start_race(**rules):
    """What a phone does."""
    body = dict({"kind": "classic", "start": "Moon", "target": "Earth", "lang": "en"}, **rules)
    req = w.urllib.request.Request("http://127.0.0.1:%d/api/start_race?sid=phone" % PORT, w.json.dumps(body).encode())
    w.urllib.request.urlopen(req, timeout=5).read()


def on(stage, *who):
    return lambda top, p: all(p[i]["stage"] == stage and p[i]["loading"] == "0" for i in who)


app = App("127.0.0.1:%d" % PORT)
app.until("it finds the server and says which", lambda top, p: top[0] == "1" and top[2] == "127.0.0.1:%d" % PORT)
check("it opens on the menu", app.say()[0][1] == "menu")
app.shot("menu")
app.menu(CONTROLS)
app.shot("controls")
check("Controls opens", app.say()[0][1] == "controls")
app.press(1, B)
app.menu(JOIN)
app.shot("players")
check("joining asks how many", app.say()[0][1] == "players" and not state.locals, app.say()[0])
app.press(0, B)
app.play(2)
app.until("two are seated without another press", on("lobby", 0, 1))
check("they are guests on the server", sorted((p.name, p.guest) for p in state.locals.values()) == [("Wii 1", True), ("Wii 2", True)])
app.do("aim 0 200 200")
app.do("aim 1 600 200")
app.shot("lobby")

app.click(0, "*back")
app.do("run 60")
check("going back can be turned off for races started here", "not allowed" in app.say()[1][1]["page"])
app.click(0, "*random")
app.until("and is, for everybody", on("race", 0, 1))
check("the server heard", state.active_race()["allow_back"] is False)
app.press(0, HOME)
check("HOME asks before leaving a race", app.say()[0][1] == "game")
app.press(0, HOME)
check("and then goes to the menu", app.say()[0][1] == "menu")
app.until("nobody is left racing on the server", lambda top, p: not state.race_live(state.active_race()))
app.play(3)
app.until("three come back to its results", on("done", 0, 1), 6)
app.click(0, "*back")
start_race()
app.until("a race started on a phone starts here", lambda top, p: p[0]["stage"] == p[1]["stage"] == p[2]["stage"] == "count", 3)
app.shot("count")
players = app.until("and counts down to the page", on("race", 0, 1, 2))
check("the clock starts at nothing", float(players[0]["elapsed"]) < 0.5, players[0])
check("the panes stay inside the edges", int(players[0]["width"]) == (854 - 80 - 4) // 2, players[0])
app.shot("race2")
app.do("hold 1 %d" % DOWN)
app.do("run 400")
app.do("hold 1 0")
check("holding down scrolls that page and nobody else's", float(app.say()[1][1]["at"]) > 20 and app.say()[1][0]["at"] == "0", app.say())

check("a link with quotes and an ampersand is there", app.click(0, 'Café "X" & co'))
app.until("and leads where it says", lambda top, p: p[0]["clicks"] == "1" and "Caf\u00e9" in p[0]["page"])
app.shot("race3")
app.press(0, B)
app.until("B goes back, for free", lambda top, p: p[0]["clicks"] == "1" and "About Moon" in p[0]["page"] and p[0]["loading"] == "0")
app.press(1, ONE)
check("giving up takes two presses", app.say()[1][1]["stage"] == "race")
app.press(1, ONE)
app.until("and then it is done", on("done", 1))
slow = 1.5
PAGES["Moon"].append("Slow")
w.wii_article.cache_clear()
app.click(0, "Sun")
app.do("run 200")
before = float(app.say()[1][0]["elapsed"])
app.do("run 700")
check("waiting for Wikipedia doesn't cost time", float(app.say()[1][0]["elapsed"]) == before)
slow = 0
app.until("the page comes", lambda top, p: p[0]["clicks"] == "2" and p[0]["loading"] == "0")
check("and still hasn't", float(app.say()[1][0]["elapsed"]) - before < 0.5, app.say()[1][0])
app.click(0, "Earth")
app.until("the target ends it, and the results name everybody",
          lambda top, p: p[0]["stage"] == "done" and "1. Wii 1" in p[0]["page"] and "Wii 2 gave up" in p[0]["page"])
race = state.active_race()
won = next(r for r in race["results"].values() if r["name"] == "Wii 1")
check("the server has the route", (won["path"], won["clicks"], won["finished"]) == (["Moon", "Sun", "Earth"], 3, True), won)
app.press(2, ONE)
app.press(2, ONE)
app.until("the last one out leaves a button for the next race", lambda top, p: on("done", 2)(top, p) and "Start a random race" in p[0]["page"])
app.shot("results")

app.click(1, "*random")
app.until("which starts one for all three", on("race", 0, 1, 2))
check("on the server too", state.active_race()["race_id"] != race["race_id"] and state.active_race()["initiator"] == "Wii 2")

start_race(checkpoints=["Sun"], time_limit=7, allow_back=False)
app.until("a race over a race takes everybody along", lambda top, p: on("race", 0, 1, 2)(top, p) and p[0]["goal"] == "Sun \u2192 Earth")
app.click(0, "Earth")
app.until("the target without the stop says what is missing", lambda top, p: p[0]["stage"] == "race" and "Still to visit: Sun" in p[0]["note"])
app.press(0, B)
check("no going back where the race forbids it", "No going back" in app.say()[1][0]["note"])
app.until("the time limit ends it", on("done", 0, 1, 2), 12)

start_race()
app.until("another", on("race", 0, 1, 2))
broken = True
w.wii_article.cache_clear()
app.click(1, "Sun")
app.until("a page that won't come is said, and not counted",
          lambda top, p: "Wikipedia" in p[1]["note"] and p[1]["clicks"] == "0" and p[1]["loading"] == "0")
broken = False
server.shutdown()
server.server_close()
app.click(0, "Sun")
app.until("the server gone is said at the top", lambda top, p: top[0] == "0")
server = serve(PORT)
app.until("and the click goes on when it is back, or the page is as it was", lambda top, p: top[0] == "1" and on("race", 0)(top, p), 12)
app.p.stdin.close()
check("nothing went wrong in memory", app.p.wait(10) == 0)

app = App("127.0.0.1:%d" % PORT, 640)
app.until("switched off and on", lambda top, p: top[0] == "1")
app.play(1)
app.until("a player is back in the race they were in", lambda top, p: on("race", 0)(top, p) and "count" != p[0]["stage"], 3)
app.shot("one")
app.press(0, ONE)
app.press(0, ONE)
app.until("out", on("done", 0))
start_race(kind="scavenger", list=["Sun"])
app.until("a game the Wii can't play is said to be one", lambda top, p: p[0]["stage"] == "lobby" and "phone or a computer" in p[0]["page"])
app.press(0, HOME)
app.menu(SERVER)
app.shot("setup")
for _ in range(17):
    app.press(0, LEFT)
for want, was in zip("127000000001%05d" % PORT, "127000000001%05d" % PORT):
    app.press(0, UP)
    app.press(0, DOWN)
    app.press(0, RIGHT)
app.press(0, A)
top = app.say()[0]
check("an address typed with a remote is kept", top[1] == "menu" and top[3].split() == ["server.txt", "127.0.0.1:%d" % PORT], top)
app.until("and used", lambda top, p: top[0] == "1")
app.menu(SIZE)
app.do("hold 0 %d" % (LEFT | DOWN))
app.do("run 400")
app.do("hold 0 0")
app.shot("size")
app.press(0, A)
top = app.say()[0]
name, x, y = top[3].split()
check("the screen can be made smaller, and that is kept", name == "screen.txt" and float(x) > 41 and float(y) > 21 and top[1] == "menu", top)
app.do("aim 0 320 388")
check("pointing at Leave and pressing A leaves", app.press(0, A) == "1")
app.p.stdin.close()
check("nothing went wrong in memory there either", app.p.wait(10) == 0)

app = App("", 854, "")
app.do("run 100")
check("the first start asks for the size of the screen", app.say()[0][1] == "size")
app.press(0, A)
check("and then for a server", app.say()[0][1] == "address")
app.p.stdin.close()
app.p.wait(10)

print("\n%d failed" % len(fails) if fails else "\nall passed", flush=True)
os._exit(1 if fails else 0)
