#!/usr/bin/env python3
"""
WikiRace - multiplayer Wikipedia racing.

Two ways to run it. On a local network every player can run this script and
the copies find each other over UDP, with no server at all: state is gossiped
between peers and each derives the leaderboard itself, so no machine is
special. Or run one copy with --host and everybody else just opens a browser
at it - which is also how you leave it running on an always-on box.

    py wikirace.py                       # play, finding others on the LAN
    py wikirace.py --name Marek          # set your display name
    py wikirace.py --host                # let browsers connect to this machine
    py wikirace.py --host --code SECRET  # ...and require a code to get in

Requires Python 3.9+. Standard library only.
"""

import argparse
import gzip
import hashlib
import html
import itertools
import json
import os
import random
import re
import signal
import socket
import sqlite3
import struct
import sys
import threading
import time
import urllib.parse
import urllib.request
import uuid
import webbrowser
from functools import lru_cache
from html.parser import HTMLParser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))

# The interface, read from disk on every request - so editing it needs no
# restart. The docs/ location is still understood, for copies that predate
# the move back.
UI_CANDIDATES = [
    os.path.join(HERE, "ui.html"),
    os.path.join(HERE, "docs", "index.html"),
]


def ui_path():
    for candidate in UI_CANDIDATES:
        if os.path.exists(candidate):
            return candidate
    return UI_CANDIDATES[0]


_page = {}


def ui_page():
    """The interface as (bytes, the same gzipped, etag).

    It is a third of a megabyte of text, which a phone waits for on every visit
    and every refresh. Compressing it is slow enough to do once per edit rather
    than once per request, and the etag lets a browser that already has this
    version keep it.
    """
    path = ui_path()
    stamp = (path, os.stat(path).st_mtime_ns)
    page = _page.get(stamp)
    if page is None:
        with open(path, "rb") as f:
            body = f.read()
        page = (body, gzip.compress(body, 9), 'W/"%s"' % hashlib.md5(body).hexdigest())
        _page.clear()
        _page[stamp] = page
    return page

MCAST_GRP = "239.255.42.99"
DISCOVERY_PORT = 8421
DEFAULT_HTTP_PORT = 8420

HEARTBEAT_INTERVAL = 1.0      # seconds between idle presence broadcasts
RACE_TICK_INTERVAL = 0.35     # seconds between position broadcasts while racing
PEER_TIMEOUT = 12.0           # drop peers unheard from this long
DIGEST_INTERVAL = 5.0         # seconds between history digest broadcasts
# Races the game keeps in hand for standings, replays and syncing with peers.
# Every race ever played stays in the database; this is only the working set.
MAX_RACES_KEPT = 60

# Finishing pays, and so does every player a finisher beat: winning against one
# rival is worth 4, against seven 16. A fixed list of prizes paid the same for
# beating one player as seven, which only shows when a few people race while
# the rest are away from the table (issue #34).
POINTS_FOR_FINISHING = 2
POINTS_PER_PLAYER_BEATEN = 2
# No more than the gap between neighbouring places, which is what beating one
# more player pays, so the bonus can lift a runner-up level with the winner but
# never past them (issue #41). If that changes, so should this.
POINTS_FEWEST_CLICKS = 2
# Every rule that made a race harder adds this much to everything it pays. One
# step for every rule, big or small, so a table can count them on its fingers
# instead of looking up a weight.
HARD_RULE_PERCENT = 20
# A limit this tight changes how people play; a looser one is a formality.
TIGHT_TIME_LIMIT = 600

ROUTE_STEPS = 250           # how much of a route is kept; twenty minutes against the clock passes 150
LIVE_PATH_STEPS = 25        # recent trail sent live; the full path ships in the result
HANDICAP_SECONDS = [10, 5]  # start delay for 1st and 2nd in the standings

# Rabbit. A new rabbit starts on the page it made its catch on, so nobody can
# catch it at first, and the player it caught has to wait longer still.
RABBIT_SAFE = 15.0
RABBIT_CATCH_BACK = 30.0
RABBIT_SHOW_UP = 20.0       # how long a game waits for a player who hasn't loaded a page
RABBIT_CHOOSE = 5.0         # how long the rabbit's browser has to pick a target
RABBIT_CATCH_POINTS = 10
RABBIT_ARTICLE_POINTS = 10  # at most this many a turn, so a catch is never worth less than running

# Foul play. Starting guesses, all in one place so that an evening of playing
# can change them.
FOUL_CARDS = {
    "easy": ("colours", "invert", "font", "hide", "cookie", "captcha", "blur", "redact"),
    "fancy": ("flip", "all", "torch", "tomato", "ransom", "bluff", "close", "robin"),
    "defence": ("mirror", "pickpocket", "decoy", "cloak", "antidote"),
    "powerful": ("pull", "stop", "target"),
}
FOUL_GROUP = {card: group for group, cards in FOUL_CARDS.items() for card in cards}
FOUL_NAMES = {
    "colours": "New colours", "invert": "Inverted text", "font": "Strange font", "hide": "Hidden links",
    "cookie": "Cookie banner", "captcha": "Captcha", "blur": "Blur", "redact": "Redacted",
    "flip": "Upside down", "all": "Everything's a link", "torch": "Flashlight", "tomato": "Tomato",
    "ransom": "Ransom", "bluff": "Bluff", "close": "Am I close?", "robin": "Robin Hood",
    "mirror": "Mirror", "pickpocket": "Pickpocket", "decoy": "Decoy", "cloak": "Cloak", "antidote": "Antidote",
    "pull": "Pull to me", "stop": "Extra stop", "target": "New target",
}
FOUL_DEAL = {"easy": 3, "fancy": 2, "defence": 1}
FOUL_PRICES = {"easy": 2, "fancy": 4, "defence": 4, "pull": 12, "stop": 12, "target": 15}
FOUL_SECONDS = {"cookie": 45, "captcha": 45, "ransom": 40, "tomato": 40, "cloak": 60}
FOUL_COINS = {"start": 3, "golden": 3, "hidden": 2, "quiz": 2, "bounty": 5, "stop": 2, "hit": 1, "aim": 2}
FOUL_RANSOM = 3
FOUL_BOUNTIES = 2
FOUL_ON_PAGE = ("invert", "font", "hide", "blur", "redact", "flip", "all", "torch")   # gone when they click onwards
FOUL_COVERS = ("cookie", "captcha", "ransom")        # each covers the whole article, so one at a time
FOUL_TRAPS = ("mirror", "pickpocket", "decoy")       # wait for the next card, so one at a time
FOUL_OPPOSITES = {"hide": "all", "all": "hide"}      # the newer one replaces the older
FOUL_THEMES = ("light", "wiki", "dark")

LOCAL_PLAYER_GRACE = 45.0   # how long a browser keeps its seat after disconnecting
QUIET_RACER = 120.0         # and mid-race, when leaving would open the results to the room
QUIET_PHONE = 300.0         # and mid-race on a phone, which drops off whenever it locks

PALETTE = [
    "#f97583", "#79c0ff", "#7ee787", "#ffa657", "#d2a8ff",
    "#56d4dd", "#f2cc60", "#ff9bce", "#a5d6ff", "#b4f1b4",
]


# What the room screen is sent of a race that is still on, and of each player.
# Everybody can see that screen, so these name what may go on it: a field added
# to the game later stays off the wall until it is added here on purpose.
DISPLAY_RACE = ("race_id", "start", "target", "lost", "kind", "lang", "mode", "checkpoints",
                "checkpoint_slots", "toc", "time_limit", "ban_hubs", "allow_back", "allow_find",
                "allow_peek", "allow_tables", "show_positions", "handicaps", "peek",
                "turn_limit", "show_target",     # the rule, not the target itself
                "list", "scoring", "rabbit", "turns", "tally",
                "stop", "card_limit", "see_state")
DISPLAY_RESULT = ("name", "guest", "finished", "clicks", "elapsed", "score", "order")
DISPLAY_PLAYER = ("id", "name", "color", "ready", "clicks", "finished", "gave_up", "cp_done", "found_n",
                  "in_this_race", "out", "hits", "view", "coins", "hand")     # the last two only when the race shows them


def log(*a):
    print("[wikirace]", *a, flush=True)


def now():
    return time.time()


def norm_name(name):
    return " ".join((name or "").split()).lower()


def result_key(res):
    """Where a result sits in a race's results.

    A name is the player - Kody on a phone is the same Kody as on a laptop - so
    results are filed under the name, whatever device they came from."""
    return norm_name(res.get("name", ""))


# Games against the clock: everyone shares a start and nobody has a target. A
# result in one carries a `score`, and an `order` to rank it by, smallest first.
NO_TARGET = ("scavenger", "rabbit")


def no_target(race):
    return (race or {}).get("kind") in NO_TARGET


def scored(race, res):
    """Whether this finish counts for anything: running the clock down with
    nothing to show for it is neither paid nor a win."""
    return not no_target(race) or bool(res.get("score"))


def rabbit_scores(race):
    """What everyone has made of a rabbit game so far, by player id: a player
    can change their name halfway through."""
    out = {}

    def row(pid):
        return out.setdefault(pid, {"points": 0, "catches": 0, "articles": 0, "secs": 0.0, "home": False})

    # The turn going on now counts too; it has no `how` yet.
    for t in (race.get("turns") or []) + ([race["rabbit"]] if race.get("rabbit") else []):
        me, articles = row(t["id"]), min(t["articles"], RABBIT_ARTICLE_POINTS)
        me["articles"] += articles
        me["points"] += articles
        me["secs"] += t.get("secs", 0)
        me["home"] = me["home"] or t.get("how") == "home"
        if t.get("by"):
            row(t["by"])["catches"] += 1
            row(t["by"])["points"] += RABBIT_CATCH_POINTS
    return out


RABBIT_STATE = ("rv", "rabbit", "turns", "over")     # what changes as a rabbit game goes on


def result_of(p):
    """A player's run as the race's results keep it."""
    run = p.run
    return {"name": p.name, "peer_id": p.id, "finished": run["finished"], "clicks": run["clicks"],
            "elapsed": run["elapsed"], "path": run.get("path", []), "times": run.get("times", []),
            "at": now(), "guest": p.guest,
            # The steps that were somebody else's card, not a link.
            **({"jumps": run["jumps"]} if run.get("jumps") else {})}


def turn_line(turn):
    """How a rabbit's turn ended, as the log says it."""
    return {"caught": f"{turn['by_name']} caught {turn['name']}",
            "home": f"{turn['name']} got home to {turn['target']}",
            "time": f"{turn['name']} ran out of time",
            "left": f"{turn['name']}'s turn was cut short"}[turn["how"]]


def clean_titles(raw, avoid, most):
    """Titles from a request: once each, and never the one to avoid."""
    out = {}
    for t in raw or []:
        if isinstance(t, str) and t.strip() and norm_name(t) != norm_name(avoid):
            out.setdefault(norm_name(t), t.strip()[:200])
    return list(out.values())[:most]


def found_on_list(race, claimed):
    """What a player has found, from what their browser reports: only pages
    that are on the list, and only the first time each."""
    listed = {norm_name(t): t for t in race.get("list") or []}
    out = {}
    for f in claimed:
        key = norm_name(f["title"])
        if key in listed:
            out.setdefault(key, {"title": listed[key], "t": round(float(f.get("t") or 0), 1)})
    return list(out.values())


def result_line(res):
    """How a run ended, as the log says it."""
    if not res.get("finished"):
        return "gave up"
    if "found" in res:
        return f"found {res['score']} " + ("article" if res["score"] == 1 else "articles")
    return f"finished in {res['clicks']} clicks / {res['elapsed']:.1f}s"


def rank_finishers(race):
    """Finishers in winning order for this race's mode.

    Speed races rank on the clock, click races on the number of links, and
    each uses the other as the tie-break.
    """
    finishers = [r for r in (race.get("results") or {}).values() if r.get("finished")]
    if no_target(race):
        return sorted(finishers, key=lambda r: r.get("order") or [0])
    if race.get("mode") == "clicks":
        return sorted(finishers, key=lambda r: (r.get("clicks", 999), r.get("elapsed", 9e9)))
    return sorted(finishers, key=lambda r: (r.get("elapsed", 9e9), r.get("clicks", 999)))


def race_summary(race):
    """One line of a list of past races: enough to draw it, nothing more.

    The full record, with every path, is a second fetch from /api/race when
    somebody actually opens it."""
    fin = rank_finishers(race)
    results = (race.get("results") or {}).values()
    return {
        "race_id": race.get("race_id"), "created": race.get("created", 0),
        "kind": race.get("kind"), "lost": bool(race.get("lost")),
        "start": race.get("start"), "target": race.get("target"),
        "mode": race.get("mode", "time"), "lang": race.get("lang", "en"),
        "checkpoints": race.get("checkpoints") or [],
        "players": [r.get("name") for r in results],
        # Names only: enough for a podium and for "you came third".
        "order": [r.get("name") for r in fin],
        "quit": [r.get("name") for r in results if not r.get("finished")],
        "winner": {"name": fin[0].get("name"), "elapsed": fin[0].get("elapsed"),
                   "clicks": fin[0].get("clicks"), "score": fin[0].get("score")}
        if fin and scored(race, fin[0]) else None,
    }


def past_races(races, player="", kind="", find=""):
    """Races somebody has a result in, newest first, narrowed the way the
    Every race screen asks: by who played, which game, and a page that was
    the start, the target or a stop."""
    who, find = norm_name(player), norm_name(find)
    out = []
    for r in races:
        if not r.get("results"):
            continue
        if who and who not in r["results"]:
            continue
        # Races from before modes existed have no kind; work it out the way
        # the browser does for the two that matter here.
        if kind and (r.get("kind") or ("lost" if r.get("lost") else "advanced")) != kind:
            continue
        if find and not any(find in norm_name(t) for t in
                            [r.get("start"), r.get("target")] + list(r.get("checkpoints") or [])):
            continue
        out.append(r)
    out.sort(key=lambda r: r.get("created", 0), reverse=True)
    return out


def race_checkpoints(race):
    """Checkpoints as a list, tolerating the older single-checkpoint field."""
    if not race:
        return []
    many = race.get("checkpoints")
    if isinstance(many, list):
        return [c for c in many if c]
    one = race.get("checkpoint")
    return [one] if one else []


def missing_checkpoints(race, path):
    """Which required stops this route never made."""
    seen = {norm_name(p) for p in (path or [])}
    return [c for c in race_checkpoints(race) if norm_name(c) not in seen]


def checkpoint_slots(race):
    """Where each stop has to come in the order they're reached.

    0 is anywhere; 1..N means it has to be the first, second, ... stop made.
    A race can pin some and leave the rest free, so "3 must be last" and
    "everything in order" are the same rule with different numbers.
    """
    stops = race_checkpoints(race)
    raw = (race or {}).get("checkpoint_slots")
    raw = raw if isinstance(raw, list) else []
    out, taken = [], set()
    for i in range(len(stops)):
        try:
            want = int(raw[i]) if i < len(raw) else 0
        except (TypeError, ValueError):
            want = 0
        if not 1 <= want <= len(stops) or want in taken:
            want = 0
        else:
            taken.add(want)
        out.append(want)
    return out


def checkpoints_out_of_order(race, path):
    """Stops that were made, but not where the race asked for them."""
    stops, slots = race_checkpoints(race), checkpoint_slots(race)
    if not any(slots):
        return []
    rank, made = {}, 0
    for page in path or []:
        key = norm_name(page)
        for i, c in enumerate(stops):
            if i not in rank and norm_name(c) == key:
                made += 1
                rank[i] = made
    return [stops[i] for i, want in enumerate(slots) if want and rank.get(i) != want]


def rules_from(body):
    """The rules of a race, read from the request that sets one up.

    Starting a race and asking what one would pay both read them here, so the
    points race setup shows are the points the race will be scored on."""
    limit = body.get("time_limit")
    rules = {
        "lang": (body.get("lang") or "en").strip()[:12],
        "show_positions": bool(body.get("show_positions", True)),
        "allow_back": bool(body.get("allow_back", True)),
        # Intercepts the find shortcut. The browser's own menu can still
        # reach it, so this discourages rather than prevents.
        "allow_find": bool(body.get("allow_find", True)),
        "time_limit": int(limit) if limit else 0,
        "ban_hubs": bool(body.get("ban_hubs", False)),
        # The tables of related links at the foot of an article are hidden
        # unless the race allows them. They link half the encyclopedia to the
        # other half, so whether they are there decides what "one click away"
        # even means.
        "allow_tables": bool(body.get("allow_tables", False)),
        "checkpoints": [c.strip() for c in (body.get("checkpoints") or [])
                        if isinstance(c, str) and c.strip()][:6],
        # Which of those stops have to come at a particular point.
        "checkpoint_slots": [x if isinstance(x, int) else 0
                             for x in (body.get("checkpoint_slots") or [])][:6],
        # What decides the winner: the clock, or the number of links.
        "mode": "clicks" if body.get("mode") == "clicks" else "time",
        # How deep a contents list players may see: 0 none, 1 sections, 2
        # subsections, 3 everything. Off by default - being handed the shape
        # of an article is a real advantage.
        "toc": max(0, min(3, int(body.get("toc") or 0))),
        # Whether players may vote to put the target page on screen to read.
        # The vote has to be unanimous, so the rule is really just about
        # whether the option exists at all.
        "allow_peek": bool(body.get("allow_peek", True)),
    }
    if no_target(body):
        rules.update(checkpoints=[], checkpoint_slots=[], mode="time", allow_peek=True)
    if body.get("kind") == "rabbit":
        rules.update(show_positions=True, time_limit=max(0, rules["time_limit"]),
                     turn_limit=max(60, min(900, int(body.get("turn_limit") or 300))),
                     # Whether hunters are told where the rabbit is heading.
                     show_target=bool(body.get("show_target")))
    if body.get("kind") == "foul":
        rules.update(checkpoints=[], checkpoint_slots=[], mode="time",
                     # How many cards one player can have on them, 0 for any number.
                     card_limit=max(0, min(5, int(body.get("card_limit") or 0))),
                     # Whether everyone's hand and coins are on show.
                     see_state=bool(body.get("see_state")))
    if body.get("kind") == "scavenger":
        # Without a limit the game would never end.
        rules["time_limit"] = max(60, min(3600, rules["time_limit"] or 600))
    return rules


def race_difficulty(race):
    """What made this race harder than the easiest game, one entry per step.

    A missing field is read the way the rules list reads it, so an older race
    is paid for the rules it says it was played under. Each checkpoint is a
    step of its own. The handicap isn't here: it holds the leaders back
    rather than making the race harder for everyone.
    """
    race = race or {}
    try:
        toc = int(race.get("toc") or 0)
    except (TypeError, ValueError):
        toc = 0
    limit = race.get("time_limit") or 0
    stops = race_checkpoints(race)
    hard = [key for key, on in (
        ("no_back", race.get("allow_back") is False),
        ("no_find", race.get("allow_find") is False),
        ("no_tables", not race.get("allow_tables")),
        ("no_contents", toc <= 0),
        ("no_hubs", bool(race.get("ban_hubs"))),
        ("no_reveal", race.get("allow_peek") is False),
        ("hidden", race.get("show_positions") is False),
        ("time_limit", not no_target(race) and 0 < limit <= TIGHT_TIME_LIMIT),
        ("lost", bool(race.get("lost"))),
        ("foul", race.get("kind") == "foul"),
    ) if on]
    hard += ["checkpoint"] * len(stops)
    # Pinning a lone stop changes nothing: it is always the one in between.
    if len(stops) > 1 and any(checkpoint_slots(race)):
        hard.append("order")
    return hard


def race_scoring(race):
    """What each finisher was paid for this race, and why.

    Place points and the bonus are scaled by how hard the race was and rounded
    once, so the sum a player is shown is the sum the standings add up. The
    browser draws this; it never redoes it.

    A race only knows who has finished or given up, so while it is still going
    a finisher has beaten only those who are already out; the sum settles as
    the rest come in.
    """
    hard = race_difficulty(race)
    percent = 100 + HARD_RULE_PERCENT * len(hard)
    finishers = rank_finishers(race)
    # Whoever started and didn't finish was beaten by everyone who did.
    out = len(race.get("results") or {}) - len(finishers)
    # The bonus rewards whichever measure the race isn't scored on, so the
    # losing style of play is still worth something. It needs somebody to
    # beat: finishing alone isn't the fewest clicks of anything.
    best_of = "elapsed" if race.get("mode") == "clicks" else "clicks"
    best = min(r.get(best_of, 9e9) for r in finishers) if len(finishers) > 1 and not no_target(race) else None
    players = {}
    for i, r in enumerate(finishers):
        # Guests still take their place in the finishing order - beating a
        # guest is still beating somebody - they just don't collect points.
        if r.get("guest"):
            continue
        beaten = len(finishers) - 1 - i + out
        place = POINTS_FOR_FINISHING + POINTS_PER_PLAYER_BEATEN * beaten if scored(race, r) else 0
        bonus = POINTS_FEWEST_CLICKS if best is not None and r.get(best_of) == best else 0
        players[r.get("name", "?")] = {"place": i + 1, "place_points": place, "beaten": beaten,
                                       "bonus": bonus, "points": ((place + bonus) * percent + 50) // 100}
    return {"hard": hard, "step": HARD_RULE_PERCENT, "multiplier": percent / 100, "players": players}


def without_secrets(race, pid=None):
    """The race as this player may see it. Where a rabbit is heading is between
    the rabbit and the game, unless the race's rules say otherwise."""
    if race and race.get("plays"):
        # Robin Hood changing hands says who is poorest, which is for whoever
        # is watching the room screen at that moment and nobody else.
        race = dict(race, plays=[p for p in race["plays"] if p["how"] != "jump"])
    if not race or race.get("kind") != "rabbit":
        return race
    race = {k: v for k, v in race.items() if k != "targets"}
    rabbit = race.get("rabbit")
    if rabbit and rabbit["id"] != pid:
        race["rabbit"] = {k: v for k, v in rabbit.items()
                          if k != "choices" and (k != "target" or race.get("show_target"))}
    return race


def with_scoring(race, pid=None):
    """A copy of the race to hand a browser, with its points worked out.

    A copy, because the race itself is gossiped and stored, and the sums are
    derived from it rather than part of it. Every race a browser is sent goes
    through here or `without_secrets`."""
    if not race:
        return race
    out = dict(without_secrets(race, pid), scoring=race_scoring(race))
    if race.get("kind") == "rabbit":
        out["tally"] = rabbit_scores(race)
    return out


def race_line(race):
    """A race as the log names it."""
    if no_target(race):
        return f"a {race['kind']} race from {race['start']}"
    if race.get("lost"):
        return f"a lost race: everyone -> {race['target']}"
    return f"a race: {race['start']} -> {race['target']}"


# --------------------------------------------------------------------------
# Foul play: an ordinary race with cards for spoiling somebody else's
# --------------------------------------------------------------------------

class Refused(Exception):
    """A card that can't be played, with the reason a player is told."""


def foul_line(play):
    """A play as the log says it. A Decoy's victim isn't named: the attacker
    only hears that it missed."""
    who, card, how = play["by_name"], FOUL_NAMES[play["card"]], play["how"]
    if how == "told":
        return f"{who} was bluffing"
    if how == "paid":
        return f"{who} paid {play['on'][0]['name']} a ransom"
    if how == "wiped":
        return f"{who} took an Antidote"
    if how == "bounty":
        return f"{who} found a bounty: {play['page']}"
    if play["card"] == "stop":
        return f"{who} put a stop at {play['page']}"
    if play["card"] == "target":
        return f"{who} changed the target to {play['page']}"
    if play["card"] == "robin":
        return f"{who} played Robin Hood: {play['on'][0]['name']} lost {play['took']} coins"
    hit = [v["name"] for v in play["on"] if v["how"] == "hit"]
    said = []
    if hit:
        on = "everyone" if play["table"] and len(hit) == len(play["on"]) else ", ".join(hit)
        said.append(f"{who} pulled {on} to {play['page']}" if play["card"] == "pull" else f"{who} played {card} on {on}")
    said += [{"mirror": f"{v['name']}'s Mirror sent {who}'s {card} back",
              "pickpocket": f"{v['name']} pickpocketed {who}'s {card}",
              "decoy": f"{who}'s {card} missed {v['name']}"}[v["how"]] for v in play["on"] if v["how"] != "hit"]
    return "; ".join(said)


class Foul:
    """The cards of one race: who holds what, who has what on them, and coins.

    Traps, coins, one Extra stop and one New target all depend on the order
    things happen in, so the machine that started the race settles every play,
    as it does in Rabbit, and the others hold the copy it sends them.

    Kept beside the race rather than in it, because most of it is secret. What
    everyone may know - `plays`, `stop`, and `was`, the target before a New
    target - is in the race. Call everything here with the state's lock held.
    """

    def __init__(self, race, spare=(), bounties=()):
        self.race = race
        self.players = {}           # player id -> what they hold, and what is on them
        self.robin = None           # who holds Robin Hood
        self.robin_out = False      # it has been dealt, so nobody else gets one
        self.spare = list(spare)    # what a New target is picked from
        self.bounties = [dict(b, by=None) for b in bounties]
        self.version = 0
        self.told = 0               # the last play the log has heard of
        self.answers = {}           # question from another machine -> what came of it
        self.few = False            # nobody for a Decoy to send a card to

    # -- dealing ------------------------------------------------------------

    def seat(self, pid, name):
        """This player's cards, dealt the first time they are asked for."""
        f = self.players.get(pid)
        if f is None:
            hand = []
            for group, n in FOUL_DEAL.items():
                bag = [c for c in FOUL_CARDS[group]
                       if not (c == "robin" and self.robin_out) and not (c == "decoy" and self.few)]
                hand += random.sample(bag, n)
            f = self.players[pid] = {
                "coins": FOUL_COINS["start"], "hand": [], "had": [c for c in hand if FOUL_GROUP[c] == "defence"],
                "hits": [], "trap": None, "cloak": 0.0, "bluff": None, "bluffed": False, "pulled": None,
                "clicks": 0, "seen": [], "claims": [], "live": False, "made": False}
            if "robin" in hand:
                self.robin, self.robin_out = pid, True
                hand.remove("robin")
            f["hand"] = [self.held(c) for c in hand]
        f["name"] = name
        return f

    @staticmethod
    def held(card, **more):
        return dict({"id": uuid.uuid4().hex[:6], "card": card}, **more)

    # -- time passing -------------------------------------------------------

    def tick(self, field):
        """Look at where everyone is, and settle what that decides. `field` is
        everyone still racing: player id -> (name, their run or peer)."""
        self.version += 1
        for pid, (name, r) in field.items():
            f = self.seat(pid, name)
            f["live"] = True
            # Only following a link counts one up: going back doesn't, and
            # neither does being pulled somewhere.
            if r.get("clicks", 0) > f["clicks"]:
                f["hits"] = [h for h in f["hits"] if h["card"] not in FOUL_ON_PAGE]
                f["trap"] = f["bluff"] = None
            f["clicks"] = r.get("clicks", 0)
            for page in dict.fromkeys((r.get("seen") or []) + [norm_name(r["article"])]):
                if page in f["seen"]:
                    continue
                f["seen"].append(page)
                stop = self.race.get("stop")
                if stop and stop["by"] != pid and norm_name(stop["page"]) == page:
                    f["coins"] += FOUL_COINS["stop"]
                for b in self.bounties:
                    if b["by"] is None and norm_name(b["title"]) == page:
                        b["by"] = name
                        f["coins"] += FOUL_COINS["bounty"]
                        self.record(pid, "stop", "bounty", page=b["title"])
        for pid, f in self.players.items():
            stop = self.race.get("stop")
            f["made"] = bool(stop) and (stop["by"] == pid or norm_name(stop["page"]) in f["seen"])
            f["hits"] = [h for h in f["hits"] if not h["until"] or h["until"] > now()]
            if f["cloak"] < now():
                f["cloak"] = 0.0
            if f["live"] and pid not in field:
                f["live"], f["hits"], f["trap"], f["cloak"], f["bluff"] = False, [], None, 0.0, None
                if f["bluffed"]:
                    f["bluffed"] = False
                    self.record(pid, "bluff", "told")
        self.jump()

    def jump(self):
        """Robin Hood is always with the poorest player. A tie moves nothing."""
        live = [pid for pid, f in self.players.items() if f["live"]]
        if self.robin is None or not live:
            return
        least = min(self.players[pid]["coins"] for pid in live)
        if self.robin in live and self.players[self.robin]["coins"] <= least:
            return
        to = random.choice([pid for pid in live if self.players[pid]["coins"] == least])
        self.record(self.robin, "robin", "jump", on=[self.tag(to)])
        self.robin = to

    def record(self, pid, card, how, on=(), table=False, **more):
        """Write down what everyone may know about a play."""
        plays = self.race.setdefault("plays", [])
        plays.append(dict({
            "n": plays[-1]["n"] + 1 if plays else 1, "t": round(now() - self.race.get("created", now()), 1),
            "card": card, "how": how, "by": pid, "by_name": self.players[pid]["name"], "on": list(on),
            "table": table}, **more))
        if how != "jump":
            plays[-1]["line"] = foul_line(plays[-1])

    def tag(self, pid, how="hit", **more):
        return dict({"id": pid, "name": self.players[pid]["name"], "how": how}, **more)

    # -- prices -------------------------------------------------------------

    @staticmethod
    def price(card):
        return FOUL_PRICES.get(card) or FOUL_PRICES[FOUL_GROUP[card]]

    def table_price(self, card, hit):
        """What a card costs on the whole table: its price, and a part of it for
        each person hit, which gets smaller as the table gets bigger."""
        share = 2 if len(self.players) <= 4 else 5 if len(self.players) <= 6 else 8
        return self.price(card) - (-self.price(card) * hit // share)

    @staticmethod
    def for_table(card):
        return FOUL_GROUP[card] in ("easy", "fancy") and card not in ("ransom", "bluff", "close", "robin")

    # -- what may be done to whom -------------------------------------------

    def cant(self, field, pid, card, ask):
        """Why this card can't land on this player, or nothing if it can."""
        f = self.players.get(pid)
        if f is None or pid not in field:
            return f"{f['name'] if f else 'That player'} isn't racing right now"
        on = [h["card"] for h in f["hits"]]
        if card == "colours":
            theme = (field[pid][1].get("view") or {}).get("theme")
            return f"{f['name']} is on those colours already" if theme and theme == ask.get("scheme") else None
        if card == "pull":
            return f"{f['name']} is on that page already" if norm_name(field[pid][1]["article"]) == norm_name(ask["page"]) else None
        if card in on:
            return f"{f['name']} has one of those already"
        if card in FOUL_COVERS and any(c in FOUL_COVERS for c in on):
            return f"Something is covering {f['name']}'s page already"
        limit = self.race.get("card_limit") or 0
        # The newer of two opposites takes the older one's place.
        if limit and len([c for c in on if c not in ("colours", FOUL_OPPOSITES.get(card))]) >= limit:
            return f"{f['name']} has enough to deal with"
        return None

    def land(self, field, pid, card, by, ask):
        f = self.players[pid]
        f["coins"] += FOUL_COINS["hit"]
        if card == "pull":
            f["pulled"] = {"n": (f["pulled"] or {"n": 0})["n"] + 1, "page": ask["page"], "by": self.players[by]["name"]}
            return
        f["hits"] = [h for h in f["hits"] if h["card"] not in (card, FOUL_OPPOSITES.get(card))]
        secs = FOUL_SECONDS.get(card)
        hit = self.held(card, by=by, by_name=self.players[by]["name"], until=now() + secs if secs else 0)
        if card == "colours":
            hit["scheme"] = ask["scheme"]
        if card == "tomato":
            hit.update(x=ask["x"], y=ask["y"])
        f["hits"].append(hit)

    def attack(self, field, by, card, victims, table, ask):
        """Play a card on people, letting their traps have a say. Returns what
        became of each."""
        out = []
        # Decoys last, so that one never sends a card to somebody it is about
        # to hit anyway.
        for pid in sorted(victims, key=lambda v: self.players[v]["trap"] == "decoy"):
            f = self.players[pid]
            trap, f["trap"] = f["trap"], None
            if trap:
                f["coins"] += FOUL_COINS["aim"]
            if trap == "mirror":
                # Whatever they have on them already: they asked for it. Back
                # is back to where the owner of the mirror is.
                back = dict(ask, page=field[pid][1]["article"]) if card == "pull" else ask
                on = [h["card"] for h in self.players[by]["hits"]]
                clash = card in on or card in FOUL_COVERS and any(c in FOUL_COVERS for c in on)
                if not clash:
                    self.land(field, by, card, pid, back)
                out.append(self.tag(pid, "mirror", landed=not clash))
            elif trap == "pickpocket":
                f["hand"].append(self.held(card, table=table, stolen=True))
                out.append(self.tag(pid, "pickpocket"))
            elif trap == "decoy":
                others = [v for v in field if v not in (by, pid) and not self.cant(field, v, card, ask)]
                to = random.choice(others) if others else None
                if to:
                    self.land(field, to, card, by, ask)
                out.append(self.tag(pid, "decoy", to=to))
            else:
                self.land(field, pid, card, by, ask)
                out.append(self.tag(pid))
        return out

    # -- what a player can do -----------------------------------------------

    def act(self, field, pid, ask):
        """One thing a player asks for. Raises Refused with the reason."""
        f, do = self.players.get(pid), ask.get("do")
        if f is None or pid not in field:
            raise Refused("You can only do that while you're racing")
        # Whoever just clicked may have shaken a card off, or reached a page.
        self.tick(field)
        if do == "play":
            self.play(field, pid, f, ask)
        elif do == "buy":
            self.buy(field, pid, f, ask)
        elif do == "sell":
            held = self.find(f, ask)
            f["hand"].remove(held)
            f["coins"] += self.price(held["card"]) // 2
        elif do == "claim":
            what, key = ask.get("what"), f"{ask.get('what')}|{norm_name(ask.get('page'))}"
            if what not in ("golden", "hidden", "quiz") or key in f["claims"]:
                raise Refused("You've had that one")
            f["claims"].append(key)
            f["coins"] += FOUL_COINS[what]
        elif do in ("done", "pay"):
            hit = next((h for h in f["hits"] if h["id"] == ask.get("id")), None)
            if hit and do == "pay" and hit["card"] == "ransom":
                if f["coins"] < FOUL_RANSOM:
                    raise Refused(f"You only have {f['coins']}")
                f["coins"] -= FOUL_RANSOM
                self.players[hit["by"]]["coins"] += FOUL_RANSOM
                f["hits"].remove(hit)
                self.record(pid, "ransom", "paid", on=[self.tag(hit["by"])])
            elif hit and do == "done" and hit["card"] in ("cookie", "captcha", "colours"):
                f["hits"].remove(hit)
        else:
            raise Refused("There's no such card")
        self.jump()
        return {"ok": True, "coins": f["coins"]}

    def find(self, f, ask):
        held = next((h for h in f["hand"] if h["id"] == ask.get("id")), None)
        if held is None:
            raise Refused("You don't have that card any more")
        return held

    def spend(self, f, price):
        if f["coins"] < price:
            raise Refused(f"That costs {price} coins, and you have {f['coins']}")
        f["coins"] -= price

    def buy(self, field, pid, f, ask):
        card = ask.get("card")
        if FOUL_GROUP.get(card) == "defence":
            if card in f["had"]:
                raise Refused("You've had that one this race")
            if any(FOUL_GROUP[h["card"]] == "defence" for h in f["hand"]):
                raise Refused("Use the defence card you have first")
            self.spend(f, self.price(card))
            f["had"].append(card)
            f["hand"].append(self.held(card))
        elif FOUL_GROUP.get(card) == "powerful":
            # Played as it is bought. The price is taken last, so that a card
            # that turns out to be no use costs nothing.
            if f["coins"] < self.price(card):
                self.spend(f, self.price(card))
            getattr(self, "play_" + card)(field, pid, f, ask)
            self.spend(f, self.price(card))
        else:
            raise Refused("That one isn't for sale")

    def play(self, field, pid, f, ask):
        if ask.get("id") == "robin":
            self.play_robin(pid)
            return
        held = self.find(f, ask)
        card = held["card"]
        if FOUL_GROUP[card] == "powerful":          # a stolen one
            getattr(self, "play_" + card)(field, pid, f, ask)
        elif card in FOUL_TRAPS:
            if f["trap"]:
                raise Refused(f"You already have a {FOUL_NAMES[f['trap']]} set")
            f["trap"] = card
        elif card == "cloak":
            f["cloak"] = now() + FOUL_SECONDS["cloak"]
        elif card == "antidote":
            if not f["hits"]:
                raise Refused("There's nothing on you to clear")
            f["hits"] = []
            self.record(pid, card, "wiped")
        elif card == "bluff":
            page = (ask.get("page") or "").strip()[:200]
            if not page or norm_name(page) == norm_name(self.race["target"]):
                raise Refused("Couldn't find a page to bluff with")
            # One more click than they have, as if they had just got there.
            f["bluff"], f["bluffed"] = {"page": page, "clicks": f["clicks"] + 1}, True
        elif card != "close":                       # only their own browser knows the answer to that
            self.play_on(field, pid, f, held, ask)
        f["hand"].remove(held)

    def play_on(self, field, pid, f, held, ask):
        """Play an easy or a fancy card on one person, or on the whole table."""
        card, table = held["card"], bool(held.get("table")) or ask.get("on") == "all"
        if card == "colours" and ask.get("scheme") not in FOUL_THEMES:
            raise Refused("Pick a colour scheme")
        if card == "tomato":
            try:
                ask = dict(ask, **{k: min(1.0, max(0.0, float(ask[k]))) for k in ("x", "y")})
            except (KeyError, TypeError, ValueError):
                raise Refused("Pick where it should land")
        if table:
            if not self.for_table(card):
                raise Refused("That one is for one person")
            victims = [v for v in field if v != pid and not self.cant(field, v, card, ask)]
            if not victims:
                raise Refused("There's nobody to play it on")
            if not held.get("table"):               # stolen from somebody who had paid already
                self.spend(f, self.table_price(card, len(victims)))
        else:
            victims = [ask.get("on")]
            if victims[0] == pid:
                raise Refused("Pick somebody else")
            why = self.cant(field, victims[0], card, ask)
            if why or self.players[victims[0]]["cloak"]:
                raise Refused(why or "There's nobody by that name on your list")
        self.record(pid, card, "played", self.attack(field, pid, card, victims, table, ask), table)

    def play_pull(self, field, pid, f, ask):
        ask = dict(ask, page=field[pid][1]["article"])
        victims = [v for v in field if v != pid and not self.cant(field, v, "pull", ask)]
        if not victims:
            raise Refused("There's nobody to pull")
        self.record(pid, "pull", "played", self.attack(field, pid, "pull", victims, True, ask), True, page=ask["page"])

    def play_stop(self, field, pid, f, ask):
        page, old = field[pid][1]["article"], self.race.get("stop")
        if norm_name(page) == norm_name(self.race.get("start")):
            raise Refused("Everyone has been to the starting page")
        if norm_name(page) == norm_name(self.race["target"]):
            raise Refused("That's the target")
        if old and norm_name(old["page"]) == norm_name(page):
            raise Refused("That's the stop already")
        self.race["stop"] = {"page": page, "by": pid, "by_name": f["name"]}
        self.record(pid, "stop", "played", table=True, page=page)

    def play_target(self, field, pid, f, ask):
        if self.race.get("was"):
            raise Refused("The target has changed once already")
        if any(r.get("finished") for r in self.race["results"].values()):
            raise Refused("Somebody has reached the target already")
        taken = {norm_name(t) for t in [self.race["target"], self.race.get("start"), (self.race.get("stop") or {}).get("page"),
                                        *(b["title"] for b in self.bounties), *(r["article"] for _, r in field.values())]}
        free = [t for t in self.spare if norm_name(t) not in taken]
        if not free:
            raise Refused("Couldn't find a new target")
        self.race["was"], self.race["target"] = self.race["target"], random.choice(free)
        self.record(pid, "target", "played", table=True, page=self.race["target"])

    def play_robin(self, pid):
        """The richest drops to the average of everyone, themselves included,
        and what they lose is shared among the rest: they lose the lead but
        never end up last."""
        if self.robin != pid:
            raise Refused("Robin Hood has gone to somebody poorer")
        live = {p: f["coins"] for p, f in self.players.items() if f["live"]}
        rich = max(live, key=live.get)
        took = live[rich] + -sum(live.values()) // len(live)
        if took < 1:
            raise Refused("Nobody has more than their share")
        rest = sorted((p for p in live if p != rich), key=live.get)
        got = {p: took // len(rest) + (i < took % len(rest)) for i, p in enumerate(rest)}
        self.players[rich]["coins"] -= took
        for p, n in got.items():
            self.players[p]["coins"] += n
        self.robin = None
        self.record(pid, "robin", "played", [self.tag(rich)], took=took, got=got)

    # -- between machines ---------------------------------------------------

    def pack(self):
        """Everything another machine needs. Clocks differ, so times go as
        seconds left. Machines may know secrets; browsers may not."""
        left = lambda t: max(0.1, round(t - now(), 1)) if t else 0
        return {"v": self.version, "robin": self.robin, "answers": self.answers,
                "bounties": [{"hint": b["hint"], "by": b["by"]} for b in self.bounties],
                "players": {pid: dict(f, seen=[], claims=[], cloak=left(f["cloak"]),
                                      hits=[dict(h, until=left(h["until"])) for h in f["hits"]])
                            for pid, f in self.players.items()},
                "race": {k: self.race.get(k) for k in ("target", "was", "stop")},
                # The latest are enough: each machine keeps those it has heard of.
                "plays": (self.race.get("plays") or [])[-12:]}

    def unpack(self, msg):
        """Take the account of the machine that decides. Says what is new."""
        if msg["v"] <= self.version:
            return []
        at = lambda left: now() + left if left else 0
        self.version, self.robin, self.answers, self.bounties = msg["v"], msg["robin"], msg["answers"], msg["bounties"]
        self.players = {pid: dict(f, cloak=at(f["cloak"]), hits=[dict(h, until=at(h["until"])) for h in f["hits"]])
                        for pid, f in msg["players"].items()}
        self.race.update({k: v for k, v in msg["race"].items() if v is not None})
        plays = self.race.setdefault("plays", [])
        new = [p for p in msg["plays"] if not plays or p["n"] > plays[-1]["n"]]
        plays += new
        return new

    # -- what a browser is told ---------------------------------------------

    def disguise(self, p):
        """A player as the others see them: with what is on them, and without
        what they are hiding."""
        f = self.players.get(p["id"])
        if not f:
            return p
        left = lambda h: max(0.0, round(h["until"] - now(), 1)) if h["until"] else 0
        p = dict(p, cp_done=int(f["made"]), hits=[dict({k: h[k] for k in ("id", "card", "scheme", "x", "y") if k in h}, left=left(h)) for h in f["hits"]])
        if self.race.get("see_state"):
            p.update(coins=f["coins"], hand=self.hand_of(p["id"]))
        if f["cloak"] > now():
            p.update(cloaked=True, article=None, path=[], times=[], hits=[])
        elif f["bluff"]:
            page = f["bluff"]["page"]
            p.update(article=page, clicks=f["bluff"]["clicks"], path=p["path"] + [page],
                     times=p["times"] + p["times"][-1:], path_len=p["path_len"] + 1)
        return p

    def hand_of(self, pid):
        """A hand as the others may see it. A trap that is set, or a Bluff whose
        run isn't over, is still in it, or its going would give it away."""
        f = self.players[pid]
        return [h["card"] for h in f["hand"]] + [f["trap"]] * bool(f["trap"]) + ["bluff"] * f["bluffed"] +             ["robin"] * (self.robin == pid)

    def view(self, field, pid):
        """A player's own cards, as their browser is sent them."""
        f = self.players.get(pid)
        if f is None:
            return None
        left = lambda t: max(0.0, round(t - now(), 1)) if t else 0
        hand = []
        for h in f["hand"]:
            card, more = h["card"], {}
            if FOUL_GROUP[card] in ("easy", "fancy") and card not in ("bluff", "close"):
                # Why each of the others can't be hit, so the page needn't work
                # it out, and the price of hitting all who can.
                others = [v for v in self.players if v != pid]
                no = {v: why for v in others for why in [self.cant(field, v, card, {})] if why}
                more = {"no": no}
                if self.for_table(card) and len(others) > 1:
                    more["price"] = 0 if h.get("table") else self.table_price(card, max(1, len(others) - len(no)))
            hand.append(dict(h, group=FOUL_GROUP[card], sells=self.price(card) // 2, **more))
        if self.robin == pid:
            hand.append({"id": "robin", "card": "robin", "group": "fancy"})
        busy = any(FOUL_GROUP[h["card"]] == "defence" for h in f["hand"])
        shop = [{"card": c, "price": self.price(c)} for c in FOUL_CARDS["powerful"]] +                [{"card": c, "price": self.price(c), "no": "Use the one you have first" if busy else ""}
                for c in FOUL_CARDS["defence"] if c not in f["had"] and not (c == "decoy" and self.few)]
        return {"coins": f["coins"], "hand": hand, "shop": shop, "trap": f["trap"], "cloak": left(f["cloak"]),
                "bluff": bool(f["bluff"]), "pulled": f["pulled"],
                "hits": [dict(h, until=None, left=left(h["until"])) for h in f["hits"]],
                "bounties": [{"hint": b["hint"], "by": b["by"]} for b in self.bounties]}


# --------------------------------------------------------------------------
# Shared game state.  Guarded by one lock; every mutation bumps `version` so
# the HTTP layer can tell connected browsers that something changed.
# --------------------------------------------------------------------------

class Player:
    """One person playing through this process.

    Running the script yourself gives you exactly one of these. Hosting for
    friends who only have a browser gives you one per connected browser - and
    since each is gossiped under its own id, nobody else on the network can
    tell the two arrangements apart.
    """

    def __init__(self, pid, name, color=None):
        self.id = pid
        self.name = name
        # Hashing the id is fine in isolation but collides often enough that
        # two people in the same race end up the same colour, which makes the
        # replay unreadable. The caller hands out a free one instead.
        self.color = color or PALETTE[
            int(hashlib.md5(pid.encode()).hexdigest(), 16) % len(PALETTE)]
        self.run = None             # clicks, path, times, started_at, finished, elapsed
        self.ready = False
        self.peek_vote = None       # "yes", "no", or None on the reveal vote
        self.show_opponents = True  # personal preference; the race rule can override
        self.last_seen = now()
        self.streams = 0            # open browser connections
        self.guest = False          # playing without saving: in results, never in the standings
        self.named = False          # chose a name, rather than being handed "Player 3"
        self.phone = False
        self.out = False            # the others agreed this one isn't playing any more
        self.out_votes = set()      # ids of the players who said so

    def alive(self):
        # A browser that closed keeps its seat briefly, so a refresh mid-race
        # doesn't drop the player out of the game.
        grace = LOCAL_PLAYER_GRACE
        if self.run and not self.run.get("done") and not self.out:
            grace = QUIET_PHONE if self.phone else QUIET_RACER
        return self.streams > 0 or (now() - self.last_seen) < grace


class GameState:
    def __init__(self, seed_name, http_port, room="default"):
        self.lock = threading.RLock()
        self.version = 0
        self.http_port = http_port
        self.room = room
        self.seed_name = seed_name      # --name, for whoever is at this machine
        self.seed_used = False
        self.locals = {}                # session id -> Player
        self.known_names = {}           # session id -> name, survives a disconnect
        self.away = {}                  # session id -> Player whose browser went quiet
        self.lan_urls = []
        self.join_code = None           # required to get in when the game is
                                        # reachable beyond your own network
        self.show_invite = True         # the lobby's "send them this link" card

        # peer_id -> presence/live info
        self.peers = {}

        # race_id -> race record (the gossiped, mergeable history)
        self.races = {}

        # the race this process is currently in, if any
        self.active_race_id = None
        self.events = []            # short human-readable feed
        self.seq = 0

        # The rabbit game going on. Clocks differ between machines, so what is
        # sent is how long a turn has run, and each keeps its own start for it.
        self.turn_at = None         # when the turn's clock started, None until the rabbit has a page
        self.turn_set = 0.0         # when the rabbit was chosen
        self.host_heard = 0.0       # last word from whoever decides the game
        self.rabbit_page = None     # the page last counted for the rabbit
        self.rabbit_seen = {}       # player id -> pages already scored with

        self.foul = None            # the cards of the race going on, if it has any

    # -- local players ------------------------------------------------------

    def player(self, sid, create=True, at_console=False):
        """Look up (or seat) the player behind a browser session."""
        p = self.locals.get(sid)
        # Asked before they sit down: somebody who has just arrived would count
        # as about to start.
        late = p is None and create and self.race_over(self.active_race())
        if p is None and create and sid in self.away:
            # A phone that was locked for a minute, or whose browser threw the
            # tab away, is the same player with the same run - unless somebody
            # has started racing under the name in the meantime.
            p = self.locals[sid] = self.away.pop(sid)
            if self.name_in_race(p.name, p, self.active_race()):
                p.run = None
            self.add_event(f"{p.name} joined", "join")
            self.bump()
        if p is None and create:
            # Someone coming back after a dropped connection keeps the name
            # they chose, rather than reappearing as "Player 4".
            name = self.known_names.get(sid)
            if not name and at_console and not self.seed_used:
                # --name belongs to whoever is sitting at this machine, not to
                # the first stranger who happens to open the link.
                name = self.seed_name
                self.seed_used = True
            if not name:
                name = self.next_guest_name()
            p = Player(uuid.uuid4().hex[:12], name, self.free_color())
            self.locals[sid] = p
            self.add_event(f"{name} joined", "join")
            self.bump()
        if late and (p.run or {}).get("race_id") != self.active_race_id:
            # Everybody else is done, so there is nothing left to join: a run
            # that is already over sends their browser to the results.
            p.run = {"race_id": self.active_race_id, "late": True, "done": True,
                     "clicks": 0, "path": [], "times": []}
        if p:
            p.last_seen = now()
        return p

    def free_color(self):
        """The least-used palette entry, so players stay tellable apart."""
        used = {}
        for p in self.locals.values():
            used[p.color] = used.get(p.color, 0) + 1
        for p in self.peers.values():
            c = p.get("color")
            if c:
                used[c] = used.get(c, 0) + 1
        return min(PALETTE, key=lambda c: used.get(c, 0))

    def next_guest_name(self):
        taken = {norm_name(x.name) for x in self.locals.values()}
        taken |= {norm_name(n) for n in self.known_names.values()}
        for i in range(1, 100):
            candidate = f"Player {i}"
            if norm_name(candidate) not in taken:
                return candidate
        return "Player"

    def lost_start(self, race, me):
        """A starting page of this player's own, for a lost race.

        The browser that set the race up picked the candidates; this hands one
        out per player, skipping any somebody already started on, so the page
        is decided once and a reload lands on the same one. Peers hand out
        starts independently, so the pick among what's left is by name rather
        than first-free - two machines rarely choose the same one at once.
        Call with the lock held.
        """
        starts = [t for t in (race.get("starts") or []) if isinstance(t, str) and t.strip()]
        if not starts:
            return race.get("start") or ""
        rid, taken = race["race_id"], set()
        for p in self.locals.values():
            run = p.run or {}
            if p is not me and run.get("race_id") == rid and run.get("start"):
                taken.add(norm_name(run["start"]))
            if p is not me and run.get("race_id") == rid and run.get("path"):
                taken.add(norm_name(run["path"][0]))
        for peer in self.peers.values():
            if peer.get("race_id") == rid and peer.get("path"):
                taken.add(norm_name(peer["path"][0]))
        for res in (race.get("results") or {}).values():
            if res.get("path"):
                taken.add(norm_name(res["path"][0]))
        free = [t for t in starts if norm_name(t) not in taken] or starts
        seed = hashlib.sha1((rid + ":" + norm_name(me.name)).encode("utf-8")).digest()
        return free[int.from_bytes(seed[:4], "big") % len(free)]

    def name_in_race(self, name, me, race):
        """Whoever already races - or has finished - this race under this name.

        A name is a player, and a player only runs a race once: without this,
        Kody racing on a laptop and a phone at once would file two results under
        one name, and the second would silently replace the first.
        Call with the lock held.
        """
        if not race:
            return None
        key, rid = norm_name(name), race["race_id"]
        for p in self.locals.values():
            if p is not me and (p.run or {}).get("race_id") == rid and norm_name(p.name) == key:
                return p.name
        for peer in self.peers.values():
            if peer.get("race_id") == rid and peer.get("article") and norm_name(peer.get("name")) == key:
                return peer.get("name")
        for res in (race.get("results") or {}).values():
            if norm_name(res.get("name")) == key and res.get("peer_id") != me.id:
                return res.get("name")
        return None

    def race_live(self, race):
        """Whether anybody is still going in this race."""
        if not race:
            return False
        rid = race["race_id"]
        if any((p.run or {}).get("race_id") == rid and not p.run.get("done") and not p.out
               for p in self.locals.values()):
            return True
        return any(q.get("race_id") == rid and q.get("article") and not q.get("finished") and not q.get("gave_up")
                   for q in self.peers.values())

    def race_over(self, race):
        """Whether the last player is done, so the routes can be shown to a room.

        Stricter than race_live: somebody still in the countdown has no run yet
        and is about to start. A second browser under a racer's name has none
        either, and never will.

        A rabbit game says itself when it is over: nobody finishes before then,
        and somebody who opened the page too late to join would hold it open."""
        if race and race.get("kind") == "rabbit":
            return bool(race.get("over") and race.get("results"))
        return bool(race and race.get("results")) and not self.race_live(race) and not any(
            p.run is None and not p.out and p.alive() and not self.name_in_race(p.name, p, race)
            for p in self.locals.values())

    def standings_key(self, res):
        """Whose standings a result counts towards - the name, or None for a guest."""
        return None if res.get("guest") else norm_name(res.get("name", ""))

    def prune_locals(self):
        gone = [sid for sid, p in self.locals.items() if not p.alive()]
        for sid in gone:
            p = self.locals.pop(sid)
            self.known_names[sid] = p.name
            p.ready, p.peek_vote = False, None
            self.away[sid] = p
            self.add_event(f"{p.name} left", "leave")
        if gone:
            self.bump()
        return gone

    # -- helpers (call with lock held) --------------------------------------

    def bump(self):
        self.version += 1

    def add_event(self, text, kind="info"):
        self.events.append({"t": now(), "text": text, "kind": kind})
        del self.events[:-40]

    def next_seq(self):
        self.seq += 1
        return self.seq

    def active_race(self):
        return self.races.get(self.active_race_id) if self.active_race_id else None

    def prune_peers(self):
        cutoff = now() - PEER_TIMEOUT
        gone = [pid for pid, p in self.peers.items() if p.get("last_seen", 0) < cutoff]
        for pid in gone:
            p = self.peers.pop(pid)
            self.add_event(f"{p.get('name', 'someone')} left", "leave")
        if gone:
            self.bump()

    def trim_races(self):
        if len(self.races) <= MAX_RACES_KEPT:
            return
        ordered = sorted(self.races.values(), key=lambda r: r.get("created", 0))
        for r in ordered[:len(self.races) - MAX_RACES_KEPT]:
            if r["race_id"] != self.active_race_id:
                self.races.pop(r["race_id"], None)

    # -- rabbit: decided by the machine that started the race ---------------

    def field(self, race):
        """Everyone still racing, on any machine: player id -> (name, their run)."""
        runs = [(p.id, p.name, p.run or {}) for p in self.locals.values() if not p.out]
        runs += [(pid, q.get("name", "?"), q) for pid, q in self.peers.items()]
        return {pid: (name, r) for pid, name, r in runs
                if r.get("race_id") == race["race_id"] and r.get("article")
                and not r.get("gave_up") and not r.get("finished")}

    def hunting(self, race):
        """Everyone still in a rabbit game, and where they are: player id ->
        (name, page, the target their browser picked)."""
        return {pid: (name, r["article"], r.get("goal")) for pid, (name, r) in self.field(race).items()}

    def turn_secs(self):
        return now() - self.turn_at if self.turn_at else 0.0

    def catch_wait(self, race, pid):
        """Seconds until this player may catch the rabbit."""
        r = race["rabbit"]
        return (RABBIT_CATCH_BACK if pid == r["prev_id"] else RABBIT_SAFE) - self.turn_secs()

    def new_turn(self, race, pid, name, page=None, prev=None):
        seen = self.rabbit_seen.setdefault(pid, set()) | {norm_name(page)}
        bag = race["targets"]
        # Three, because only a browser can tell whether one is a click away.
        choices = [t for t in bag if norm_name(t) not in seen][:3] or bag[:3]
        # To the back of the line rather than gone, or a long game runs out.
        race["targets"] = [t for t in bag if t not in choices] + choices
        race["rabbit"] = {"turn": len(race["turns"]) + 1, "id": pid, "name": name, "choices": choices,
                          "target": "", "prev_id": prev, "articles": 0}
        race["rv"] += 1
        self.rabbit_page = page
        self.turn_set, self.turn_at = now(), (now() if page else None)

    def end_turn(self, race, how, by=None, final=False):
        """Close the turn, and either start the next one or end the game."""
        r, field = race["rabbit"], self.hunting(race)
        race["turns"].append({
            "id": r["id"], "name": r["name"], "target": r["target"], "articles": r["articles"],
            "secs": round(self.turn_secs(), 1), "how": how, "page": self.rabbit_page or "",
            "by": by, "by_name": field[by][0] if by else ""})
        self.add_event(turn_line(race["turns"][-1]), "race")
        rest = [pid for pid in field if pid != r["id"]]
        if final or how in ("home", "time") or not by and len(rest) < 2:
            race["rabbit"], race["over"] = None, True
            race["rv"] += 1
        else:
            nxt = by or random.choice(rest)
            self.new_turn(race, nxt, field[nxt][0], field[nxt][1], prev=r["id"] if by else None)
        self.bump()

    def rabbit_tick(self, race):
        """Look at where everyone is and settle whatever that decides. The order
        is the rule: a catch beats getting home, and both beat the clock.
        Call with the lock held."""
        r, field, limit = race["rabbit"], self.hunting(race), race.get("time_limit")
        late = now() - self.turn_set > RABBIT_SHOW_UP
        # Somebody whose copy lost touch has ended the game for themselves, and
        # a finished game stays finished.
        if any(x.get("finished") for x in race["results"].values()):
            self.end_turn(race, "left", final=True)
            return
        if r["id"] not in field:
            if self.turn_at or late:
                self.end_turn(race, "left")
            return
        if len(field) < 2 and now() - race["created"] > RABBIT_SHOW_UP:
            self.end_turn(race, "left")
            return
        _, page, goal = field[r["id"]]
        if self.turn_at is None:
            self.turn_at, self.rabbit_page = now(), page
        secs = self.turn_secs()
        if not r["target"]:
            if goal and goal.get("turn") == r["turn"] and goal.get("title") in r["choices"]:
                r["target"] = goal["title"]
            elif secs > RABBIT_CHOOSE:
                r["target"] = r["choices"][0]
            race["rv"] += bool(r["target"])
        key, seen = norm_name(page), self.rabbit_seen.setdefault(r["id"], set())
        if key != norm_name(self.rabbit_page):
            self.rabbit_page = page
            if key not in seen:
                seen.add(key)
                r["articles"] += 1
                race["rv"] += 1
        caught = [pid for pid, (_, at, _) in field.items() if pid != r["id"] and norm_name(at) == key
                  and self.catch_wait(race, pid) < 0]
        if caught:
            self.end_turn(race, "caught", random.choice(caught))
        elif r["target"] and key == norm_name(r["target"]):
            self.end_turn(race, "home")
        elif secs >= race["turn_limit"] or limit and sum(t["secs"] for t in race["turns"]) + secs >= limit:
            self.end_turn(race, "time")

    def merge_rabbit(self, race, incoming):
        """Take a newer account of a rabbit game. The end only goes one way, like
        the reveal: no late packet can start a finished game again."""
        if incoming.get("rv", 0) <= race.get("rv", 0) or race.get("over") and not incoming.get("over"):
            return False
        for t in incoming["turns"][len(race["turns"]):]:
            self.add_event(turn_line(t), "race")
        race.update({k: incoming.get(k) for k in RABBIT_STATE})
        return True

    def file_rabbit_results(self, race):
        """When the game is over, each machine files for the players it hosts."""
        scores, out = rabbit_scores(race), []
        for p in [*self.locals.values(), *self.away.values()]:
            run = p.run
            if not run or run.get("race_id") != race["race_id"] or run.get("done"):
                continue
            s = scores.get(p.id) or {"points": 0, "catches": 0, "articles": 0, "secs": 0.0, "home": False}
            run.update(finished=True, done=True, elapsed=round(sum(t["secs"] for t in race["turns"]), 1))
            out.append(dict(result_of(p), score=s["points"], catches=s["catches"], articles=s["articles"],
                            order=[0 if s["home"] else 1, -s["points"], -s["catches"], -s["secs"]]))
            race["results"][result_key(out[-1])] = out[-1]
        if out:
            self.bump()
        return out

    # -- derived data -------------------------------------------------------

    def leaderboard(self):
        """Recomputed from scratch out of the gossiped race history.

        Because every peer merges the same set of race results, every peer
        arrives at the same table without anyone owning the truth.
        """
        tally, newest = {}, {}

        def slot(res, created):
            key = self.standings_key(res)
            if key is None:
                return None
            if key not in tally:
                tally[key] = {
                    "key": key, "name": res.get("name", "?"), "points": 0, "wins": 0, "races": 0,
                    "finished": 0, "clicks": 0, "best_time": None, "best_clicks": None,
                }
            # Spelled the way it was most recently raced under.
            if created >= newest.get(key, -1):
                newest[key] = created
                tally[key]["name"] = res.get("name", "?")
            return tally[key]

        for race in self.races.values():
            results = race.get("results", {})
            if not results:
                continue
            finishers = rank_finishers(race)
            paid = race_scoring(race)["players"]

            created = race.get("created", 0)
            for r in results.values():
                e = slot(r, created)
                if e:
                    e["races"] += 1

            for i, r in enumerate(finishers):
                e = slot(r, created)
                if not e:
                    continue
                e["finished"] += 1
                e["clicks"] += r.get("clicks", 0)
                e["points"] += paid.get(r.get("name", "?"), {}).get("points", 0)
                if i == 0 and scored(race, r):
                    e["wins"] += 1
                if no_target(race):
                    continue        # the clock ran out: neither number is a best anything
                el = r.get("elapsed")
                if el is not None and (e["best_time"] is None or el < e["best_time"]):
                    e["best_time"] = el
                ck = r.get("clicks")
                if ck is not None and (e["best_clicks"] is None or ck < e["best_clicks"]):
                    e["best_clicks"] = ck

        rows = sorted(tally.values(), key=lambda e: (-e["points"], -e["wins"], e["name"]))
        for i, row in enumerate(rows):
            row["rank"] = i + 1
        return rows

    def compute_handicaps(self):
        """Start delays for whoever's running away with the session.

        A party game stops being fun once someone is untouchable, so the
        leaders give up a few seconds. Computed by the host from the shared
        standings and shipped with the race, so everyone agrees on it.
        """
        scored = [e for e in self.leaderboard() if e["points"] > 0]
        return {
            e["key"]: HANDICAP_SECONDS[i]
            for i, e in enumerate(scored[:len(HANDICAP_SECONDS)])
        }

    def history_digest(self):
        """Cheap fingerprint of what we know, so peers can spot a gap."""
        parts = []
        for rid in sorted(self.races):
            names = ",".join(sorted(self.races[rid].get("results", {})))
            parts.append(f"{rid}:{names}")
        return hashlib.md5("|".join(parts).encode()).hexdigest()[:12]

    def peek_participants(self, race):
        """Everyone whose agreement the reveal needs, with the vote they cast.

        Only people still racing get a say. Someone who has finished or given
        up has no stake in the target any more, and waiting on them would let a
        player who walked away hold the rest hostage.
        """
        if not race:
            return []
        rid = race["race_id"]
        out = []
        for p in self.locals.values():
            if not p.alive() or p.out:
                continue
            run = p.run or {}
            # No run yet means they have only just joined the race, same as the
            # racer list reckons it - not that they are sitting it out.
            if run and run.get("race_id") != rid:
                continue
            if run.get("done"):
                continue
            out.append((p.id, p.name, p.peek_vote))
        for pid, q in self.peers.items():
            if q.get("race_id") != rid:
                continue
            if q.get("finished") or q.get("gave_up"):
                continue
            out.append((pid, q.get("name", "?"), q.get("peek_vote")))
        return out

    def check_peek(self, race):
        """Open the target the moment everyone still racing has said yes.

        Each peer works this out for itself from the votes it holds, which is
        why the grant is sticky: a player finishing, or dropping off the
        network, must not take the page back off those still studying it.
        Call with the lock held.
        """
        if not race or race.get("peek") or not race.get("allow_peek", True):
            return False
        people = self.peek_participants(race)
        if not people or not all(v == "yes" for _, _, v in people):
            return False
        race["peek"] = True
        self.add_event("Everyone agreed - the target page is open to study", "race")
        return True

    def everyone(self, race, but=None):
        """Every player but the one asking, local or not, in one shape.

        Other people sharing this process look exactly like remote peers, so
        the whole UI is indifferent to how anyone happens to be connected.
        """
        live = []

        for sid, q in self.locals.items():
            if sid == but:
                continue
            run = q.run or {}
            live.append({
                "id": q.id, "name": q.name, "color": q.color,
                "article": run.get("article"), "clicks": run.get("clicks", 0),
                "finished": run.get("finished", False), "elapsed": run.get("elapsed"),
                "gave_up": run.get("gave_up", False), "ready": q.ready,
                "scroll": run.get("scroll", 0),
                "path": (run.get("path") or [])[-LIVE_PATH_STEPS:],
                "times": (run.get("times") or [])[-LIVE_PATH_STEPS:],
                "peek_vote": q.peek_vote, "view": run.get("view"),
                # Counted against the whole route, not the trimmed trail.
                "found_n": len(run.get("found") or []),
                "cp_done": (len(race_checkpoints(race)) -
                            len(missing_checkpoints(race, run.get("path") or []))
                            ) if race else 0,
                "race_id": run.get("race_id") or self.active_race_id,
                "path_len": len(run.get("path", [])),
                "in_this_race": bool(race) and not q.out and not run.get("late") and (
                    run.get("race_id") == race["race_id"] or not run),
                "out": q.out, "quiet": q.streams == 0, "out_votes": sorted(q.out_votes),
                "local": True,
                "guest": q.guest,
            })

        for pid, p in self.peers.items():
            live.append({
                "id": pid, "name": p.get("name", "?"), "color": p.get("color", "#888"),
                "guest": bool(p.get("guest")),
                "article": p.get("article"), "clicks": p.get("clicks", 0),
                "finished": p.get("finished", False), "elapsed": p.get("elapsed"),
                "gave_up": p.get("gave_up", False), "ready": p.get("ready", False),
                "scroll": p.get("scroll", 0),
                "path": p.get("path", []), "times": p.get("times", []),
                "cp_done": p.get("cp_done", 0), "found_n": p.get("found_n", 0),
                "peek_vote": p.get("peek_vote"), "view": p.get("view"),
                "race_id": p.get("race_id"), "path_len": p.get("path_len", 0),
                "in_this_race": bool(race) and p.get("race_id") == race["race_id"],
            })
        if self.foul and race and self.foul.race is race:
            live = [self.foul.disguise(p) for p in live]
        live.sort(key=lambda x: x["name"].lower())
        return live

    def snapshot(self, sid):
        """Everything one browser needs, in one JSON-able blob."""
        with self.lock:
            me = self.player(sid)
            race = self.active_race()
            shown = with_scoring(race, me.id)
            if shown and shown.get("plays") and not (me.run or {}).get("done"):
                shown["plays"] = shown["plays"][-12:]       # Results wants them all, a race only the news
            return {
                "version": self.version,
                "room": self.room,
                "me": {"id": me.id, "name": me.name, "color": me.color,
                       "guest": me.guest, "named": me.named, "out": me.out},
                "peers": self.everyone(race, but=sid),
                "race": shown,
                # How long the rabbit's turn has run, None until it has begun.
                "turn_secs": self.turn_secs() if self.turn_at and (race or {}).get("rabbit") else None,
                "safe_secs": max(0, self.catch_wait(race, me.id)) if (race or {}).get("rabbit") else 0,
                "foul": self.foul.view(self.field(race), me.id) if self.foul and race and self.foul.race is race else None,
                "my_run": me.run,
                "leaderboard": self.leaderboard(),
                "events": self.events[-14:],
                "show_opponents": me.show_opponents,
                "ready": me.ready,
                "peek_vote": me.peek_vote,
                # How the vote stands, so the browser doesn't have to work out
                # who counts - the rule about who gets a say lives here.
                "peek_tally": [{"name": n, "vote": v}
                               for _, n, v in self.peek_participants(race)],
                "join_urls": self.lan_urls,
                "show_invite": self.show_invite,
                "local_players": len(self.locals),
                "race_count": len(self.races),
                # Deliberately compact - this rides every snapshot, so full
                # paths are fetched on demand from /api/race instead.
                "races_list": [
                    {"race_id": r["race_id"], "start": r.get("start"), "lost": bool(r.get("lost")), "kind": r.get("kind"),
                     "target": r.get("target"), "created": r.get("created", 0),
                     "lang": r.get("lang", "en"),
                     "finishers": sum(1 for x in r.get("results", {}).values()
                                      if x.get("finished"))}
                    for r in sorted(self.races.values(),
                                    key=lambda x: x.get("created", 0), reverse=True)[:20]
                ],
            }

    def display_snapshot(self):
        """What the room screen shows. It has no seat, and sees no route until
        nobody is left to be helped by one."""
        with self.lock:
            race = self.active_race()
            over = self.race_over(race)
            fields = DISPLAY_PLAYER
            if race and race.get("show_positions", True):
                fields += ("article",)
            shown = with_scoring(race)      # as nobody in particular, so without a rabbit's target
            peers = [p for p in self.everyone(race) if not p.get("cloaked")]
            if race and not over:
                shown = {k: shown[k] for k in DISPLAY_RACE if k in shown}
                shown["results"] = {key: {k: r.get(k) for k in DISPLAY_RESULT}
                                    for key, r in race["results"].items()}
            rabbit = (race or {}).get("rabbit")
            return {
                "race": shown, "over": over,
                "turn_secs": self.turn_secs() if self.turn_at and rabbit else None,
                # For the hunters in general; whoever was just caught waits longer.
                "safe_secs": max(0, self.catch_wait(race, "")) if rabbit else 0,
                # Seconds, not a time of day: a TV's clock is rarely right.
                "age": now() - race["created"] if race else 0,
                "peers": [{k: p.get(k) for k in fields} for p in peers],
                # Robin Hood changing hands included: only this screen shows it.
                "plays": (race.get("plays") or [])[-12:] if race else [],
                "leaderboard": self.leaderboard(),
                "join_urls": self.lan_urls,
            }


# --------------------------------------------------------------------------
# UDP gossip layer
# --------------------------------------------------------------------------

MAX_MESSAGE = 60000         # what fits in one datagram; anything bigger is dropped


def encode(msg):
    # Titles go out as themselves: escaped, a Czech or Japanese one is several times longer.
    return json.dumps(msg, separators=(",", ":"), ensure_ascii=False).encode("utf-8", "replace")


class PeerNet:
    def __init__(self, state, extra_peers=None, discover=True):
        self.state = state
        self.process_id = uuid.uuid4().hex[:12]
        self.on_change = lambda: None
        self.extra_peers = list(extra_peers or [])
        self.seen = {}                    # (peer_id, seq) -> ts, for dedupe
        self.unicast_targets = {}         # peer_id -> (ip, port)
        self.running = True
        # A server has no neighbours to find, so it can skip the sockets and
        # the chatter entirely - the browsers connect to it, not the reverse.
        self.discover = discover
        if not discover:
            self.rx = None
            self.tx = None
            self.bcast_addrs = []
            return

        self.rx = self._make_rx_socket()
        self.tx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.tx.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        self.tx.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 2)
        try:
            self.tx.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
        except OSError:
            pass

        self.bcast_addrs = self._broadcast_addresses()
        log("broadcasting to", ", ".join(self.bcast_addrs), f"+ multicast {MCAST_GRP}")

    # -- sockets ------------------------------------------------------------

    def _make_rx_socket(self):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        if hasattr(socket, "SO_REUSEPORT"):
            try:
                s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
            except OSError:
                pass
        s.bind(("", DISCOVERY_PORT))
        # Join the multicast group on every local interface we can find, so
        # several copies on one machine (and odd multi-NIC laptops) all hear it.
        for ip in self._local_ips() + ["0.0.0.0"]:
            try:
                mreq = struct.pack("4s4s", socket.inet_aton(MCAST_GRP), socket.inet_aton(ip))
                s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, mreq)
            except OSError:
                pass
        s.settimeout(0.5)
        return s

    def _local_ips(self):
        # The first one is what the invite link and the QR code hand out, so it
        # is the address this machine reaches the world from: the others can be
        # a virtual machine's, which no phone can open. A dict keeps the order.
        ips = {}
        try:
            probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            probe.connect(("8.8.8.8", 80))
            ips[probe.getsockname()[0]] = True
            probe.close()
        except OSError:
            pass
        try:
            for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
                ips[info[4][0]] = True
        except OSError:
            pass
        return [ip for ip in ips if not ip.startswith("127.")]

    def _broadcast_addresses(self):
        addrs = {"255.255.255.255"}
        for ip in self._local_ips():
            parts = ip.split(".")
            if len(parts) == 4:
                addrs.add(".".join(parts[:3] + ["255"]))   # assume /24, true for home LANs
        return sorted(addrs)

    # -- send ---------------------------------------------------------------

    def send(self, msg, to=None):
        if not self.discover:
            return
        with self.state.lock:
            # Messages about a specific player carry that player's identity;
            # anything else speaks for the process as a whole.
            if "from" not in msg:
                any_player = next(iter(self.state.locals.values()), None)
                msg["from"] = any_player.id if any_player else self.process_id
                msg.setdefault("name", any_player.name if any_player else "host")
            msg.setdefault("room", self.state.room)
            msg.setdefault("seq", self.state.next_seq())
        data = encode(msg)
        if len(data) > MAX_MESSAGE:
            log("dropping oversized message", msg.get("type"))
            return

        if to:
            try:
                self.tx.sendto(data, to)
            except OSError:
                pass
            return

        targets = [(MCAST_GRP, DISCOVERY_PORT)]
        targets += [(a, DISCOVERY_PORT) for a in self.bcast_addrs]
        targets += [(ip, DISCOVERY_PORT) for ip in self.extra_peers]
        # Unicast to peers we already know: survives switches that eat broadcast.
        targets += list(self.unicast_targets.values())
        for t in dict.fromkeys(targets):
            try:
                self.tx.sendto(data, t)
            except OSError:
                pass

    # -- receive ------------------------------------------------------------

    def listen_loop(self):
        while self.running:
            try:
                data, addr = self.rx.recvfrom(65535)
            except socket.timeout:
                continue
            except OSError:
                if self.running:
                    time.sleep(0.2)
                continue
            try:
                msg = json.loads(data.decode())
            except (ValueError, UnicodeDecodeError):
                continue

            src = msg.get("from")
            # Our own multicast comes straight back to us; ignore anything we
            # said, including messages for every player we host.
            if not src or src == self.process_id:
                continue
            with self.state.lock:
                if any(p.id == src for p in self.state.locals.values()):
                    continue
            # Other groups may be playing on this same network. Without this,
            # their races would drag our players in and vice versa.
            if msg.get("room", "default") != self.state.room:
                continue
            key = (src, msg.get("seq"))
            if key in self.seen:
                continue                                  # same message via a second path
            self.seen[key] = now()
            if len(self.seen) > 4000:
                cutoff = now() - 30
                self.seen = {k: v for k, v in self.seen.items() if v > cutoff}

            self.unicast_targets[src] = (addr[0], DISCOVERY_PORT)
            try:
                self.handle(msg, addr)
            except Exception as e:                        # never let one bad packet kill the loop
                log("error handling", msg.get("type"), e)

    def handle(self, msg, addr):
        st = self.state
        kind = msg.get("type")
        src = msg["from"]
        changed = False

        with st.lock:
            # Only presence messages speak for a player. Digests and sync
            # traffic speak for a process, and seating those as players would
            # invent a phantom peer per machine.
            if kind in ("hello", "state"):
                peer = st.peers.get(src)
                if peer is None:
                    peer = {"id": src, "clicks": 0}
                    st.peers[src] = peer
                    st.add_event(f"{msg.get('name', 'someone')} joined", "join")
                    changed = True
                peer["last_seen"] = now()
                peer["name"] = msg.get("name", peer.get("name", "?"))
                peer["color"] = msg.get("color", peer.get("color", "#888"))
                peer["ip"] = addr[0]
                # A peer between races has no run to report, so its heartbeat
                # simply omits these. Without clearing them first, everyone
                # would keep showing where that player was in the last race.
                if msg.get("race_id") != peer.get("race_id"):
                    for k in ("article", "clicks", "finished", "gave_up", "elapsed",
                              "path", "times", "path_len", "scroll", "cp_done", "goal", "found_n",
                              "view", "asks"):
                        peer.pop(k, None)
                for k in ("article", "clicks", "finished", "elapsed", "race_id",
                          "gave_up", "path_len", "ready", "scroll", "path", "times",
                          "cp_done", "peek_vote", "guest", "goal", "found_n", "view", "asks"):
                    if k in msg:
                        peer[k] = msg[k]
                changed = True
                # That vote may have been the last one outstanding.
                if st.check_peek(st.active_race()):
                    changed = True
                if kind == "hello":
                    self.send_hello(to=(addr[0], DISCOVERY_PORT))

            elif kind == "race_start":
                changed |= self._merge_race(msg["race"], announce=True)
                race = st.races.get(msg["race"]["race_id"])
                if race and self._should_adopt(race):
                    st.active_race_id = race["race_id"]
                    st.turn_at, st.host_heard = None, now()
                    st.foul = Foul(race) if race.get("kind") == "foul" else None
                    for p in st.locals.values():
                        p.run = None
                        p.ready = False       # readiness is per-race, not sticky
                        p.peek_vote = None
                        p.out, p.out_votes = False, set()
                    st.add_event(
                        f"{msg.get('name')} started {race_line(race)}", "race",
                    )
                    changed = True

            elif kind == "result":
                rid = msg.get("race_id")
                race = st.races.get(rid)
                if race is None and msg.get("race"):
                    self._merge_race(msg["race"])
                    race = st.races.get(rid)
                if race is not None:
                    res = msg["result"]
                    key = result_key(res)
                    if key not in race.setdefault("results", {}):
                        race["results"][key] = res
                        st.add_event(f"{res.get('name')} {result_line(res)}", "finish")
                        changed = True

            elif kind == "rabbit":
                race = st.races.get(msg.get("race_id"))
                if race and race["race_id"] == st.active_race_id and "rv" in race:
                    st.host_heard = now()
                    changed = st.merge_rabbit(race, msg)
                    if msg["rv"] == race["rv"]:         # not a late packet about an earlier turn
                        st.turn_at = None if msg.get("secs") is None else now() - msg["secs"]

            elif kind == "foul":
                if st.foul and st.foul.race["race_id"] == msg.get("race_id") and \
                        st.foul.race["host"] != self.process_id:
                    st.host_heard = now()
                    for play in st.foul.unpack(msg):
                        if play["how"] != "jump":
                            st.add_event(play["line"], "race")
                    changed = True

            elif kind == "digest":
                if msg.get("digest") != st.history_digest():
                    self.send({"type": "sync_req"}, to=(addr[0], DISCOVERY_PORT))

            elif kind == "sync_req":
                self.send_history(to=(addr[0], DISCOVERY_PORT))

            elif kind == "sync_res":
                for race in msg.get("races", []):
                    changed |= self._merge_race(race)
            # Anything that changed a race record is worth keeping at once,
            # rather than only when somebody here next finishes.
            if changed and kind in ("race_start", "result", "sync_res"):
                threading.Thread(target=save_history, args=(st,), daemon=True).start()

            if changed:
                st.bump()

        if changed:
            self.on_change()

    def _should_adopt(self, race):
        """Decide whether an announced race becomes ours.

        Nobody gets yanked out of a race they're already running, but if two
        people hit 'New race' at the same moment every peer needs to land on
        the same one - hence the deterministic (created, race_id) tie-break
        rather than simply taking whichever packet arrived last.
        """
        st = self.state
        current = st.active_race()
        if current is None:
            return True
        if current["race_id"] == race["race_id"]:
            return False
        # Nobody sharing this process gets yanked out of a run in progress.
        if any(p.run and not p.run.get("done") and p.run.get("clicks", 0) > 0
               for p in st.locals.values()):
            return False
        return (race.get("created", 0), race["race_id"]) > \
               (current.get("created", 0), current["race_id"])

    def _merge_race(self, incoming, announce=False):
        """Union-merge a race record. First result per player wins, so the
        merge is order-independent and every peer converges."""
        st = self.state
        rid = incoming.get("race_id")
        if not rid:
            return False
        existing = st.races.get(rid)
        if existing is None:
            race = {
                "race_id": rid,
                "start": incoming.get("start"),
                "target": incoming.get("target"),
                "lost": bool(incoming.get("lost", False)),
                "kind": incoming.get("kind"),
                "starts": list(incoming.get("starts") or []),
                "list": list(incoming.get("list") or []),
                "initiator": incoming.get("initiator"),
                "created": incoming.get("created", now()),
                "results": dict(incoming.get("results", {})),
                # Rules default to the permissive classic game, so a race sent
                # by an older peer still behaves sensibly.
                "lang": incoming.get("lang", "en"),
                "show_positions": incoming.get("show_positions", True),
                "allow_back": incoming.get("allow_back", True),
                "allow_find": incoming.get("allow_find", True),
                "time_limit": incoming.get("time_limit", 0),
                "ban_hubs": incoming.get("ban_hubs", False),
                "allow_tables": incoming.get("allow_tables", False),
                "checkpoints": list(race_checkpoints(incoming)),
                "checkpoint_slots": list(checkpoint_slots(incoming)),
                "mode": incoming.get("mode", "time"),
                "toc": incoming.get("toc", 0),
                "allow_peek": incoming.get("allow_peek", True),
                "peek": bool(incoming.get("peek", False)),
                "handicaps": dict(incoming.get("handicaps", {})),
            }
            if race["kind"] == "rabbit":
                race.update({k: incoming.get(k) for k in
                             ("host", "turn_limit", "show_target", "targets") + RABBIT_STATE})
                race["turns"] = race["turns"] or []
            if race["kind"] == "foul":
                race.update({k: incoming.get(k) for k in ("host", "card_limit", "see_state", "stop", "was")})
                race["plays"] = list(incoming.get("plays") or [])
            st.races[rid] = race
            st.trim_races()
            return True
        touched = "rv" in incoming and st.merge_rabbit(existing, incoming)
        # The reveal only ever goes one way. Merging it as an OR means a peer
        # that was asleep for the vote still learns the target is open, and no
        # ordering of packets can close it again.
        if incoming.get("peek") and not existing.get("peek"):
            existing["peek"] = True
            touched = True
        for key, res in incoming.get("results", {}).items():
            if key not in existing.setdefault("results", {}):
                existing["results"][key] = res
                touched = True
        return touched

    # -- outbound message builders -----------------------------------------

    def send_hello(self, to=None):
        """One presence message per local player."""
        st = self.state
        with st.lock:
            msgs = []
            for p in st.locals.values():
                m = {"type": "hello", "from": p.id, "name": p.name, "color": p.color,
                     "http_port": st.http_port, "race_id": st.active_race_id,
                     "ready": p.ready, "peek_vote": p.peek_vote,
                     "guest": p.guest}
                if p.run:
                    m.update({
                        "article": p.run.get("article"),
                        "clicks": p.run.get("clicks", 0),
                        "finished": p.run.get("finished", False),
                        "gave_up": p.run.get("gave_up", False),
                        "elapsed": p.run.get("elapsed"),
                        "path_len": len(p.run.get("path", [])),
                        "goal": p.run.get("goal"),
                        "found_n": len(p.run.get("found") or []),
                    })
                msgs.append(m)
        for m in msgs:
            self.send(m, to=to)

    def send_state(self):
        st = self.state
        with st.lock:
            race = st.active_race()
            stops = len(race_checkpoints(race))
            msgs = []
            for p in st.locals.values():
                if not p.run:
                    continue
                run = p.run
                msgs.append({
                    "type": "state", "from": p.id, "name": p.name, "color": p.color,
                    "race_id": st.active_race_id,
                    "article": run.get("article"), "clicks": run.get("clicks", 0),
                    "finished": run.get("finished", False),
                    "gave_up": run.get("gave_up", False),
                    "elapsed": run.get("elapsed"), "path_len": len(run.get("path", [])),
                    "ready": p.ready, "peek_vote": p.peek_vote, "guest": p.guest,
                    "goal": run.get("goal"), "view": run.get("view"), "asks": run.get("asks") or [],
                    # How far down the article they are, 0..1, so spectators can
                    # mirror their view rather than just naming the page.
                    "scroll": run.get("scroll", 0),
                    # Recent trail, so others can narrate the race as it happens.
                    # Trimmed to keep the datagram inside a typical MTU.
                    "path": run.get("path", [])[-LIVE_PATH_STEPS:],
                    "times": run.get("times", [])[-LIVE_PATH_STEPS:],
                    # Counted here against the whole route: the trail above is
                    # trimmed, so a checkpoint reached early would otherwise
                    # drop off it and look unvisited.
                    "found_n": len(run.get("found") or []),
                    "cp_done": stops - len(missing_checkpoints(race, run.get("path", []))),
                })
        for m in msgs:
            self.send(m)

    def send_history(self, to=None):
        with self.state.lock:
            races = list(self.state.races.values())
        # Filled by size, so a long night of racing still fits in datagrams.
        # shortcut: one race too big by itself is still dropped, split its results if that is ever seen.
        batch, size = [], 0
        for race in races:
            n = len(encode(race)) + 1
            if batch and size + n > MAX_MESSAGE - 1000:     # room for the envelope
                self.send({"type": "sync_res", "races": batch}, to=to)
                batch, size = [], 0
            batch.append(race)
            size += n
        if batch:
            self.send({"type": "sync_res", "races": batch}, to=to)

    # -- periodic -----------------------------------------------------------

    def rabbit_step(self):
        """Move a rabbit game on: decide it if it's ours, or notice that whoever
        does has gone. Says whether one is still going.

        What the host knows is sent whole every time, and goes on being sent
        after the end, so a lost packet is made good by the next one."""
        st, msg = self.state, None
        with st.lock:
            race = st.active_race()
            if not race or race.get("kind") != "rabbit":
                return False
            if race["host"] == self.process_id:
                if not race["over"]:
                    st.rabbit_tick(race)
                msg = {"type": "rabbit", "from": self.process_id, "race_id": race["race_id"],
                       "secs": st.turn_secs() if st.turn_at else None, **{k: race[k] for k in RABBIT_STATE}}
            elif not race["over"] and now() - st.host_heard > PEER_TIMEOUT:
                # Scored as it stood.
                st.end_turn(race, "left", final=True)
            live = not race["over"]
            filed = [] if live else st.file_rabbit_results(race)
        if msg:
            self.send(msg)
        for res in filed:
            self.send({"type": "result", "race_id": race["race_id"], "result": res,
                       "race": {k: v for k, v in race.items() if k != "results"},
                       "from": res["peer_id"], "name": res["name"]})
        if filed:
            save_history(st)
        return live

    def foul_step(self):
        """Move a Foul play race on, if it's ours to decide: answer what the
        other machines' players have asked for, and send everyone how it stands.
        All of it every time, so a lost packet is made good by the next one."""
        st = self.state
        with st.lock:
            foul, race = st.foul, st.active_race()
            if not foul or foul.race is not race or race["host"] != self.process_id:
                return
            foul.tick(st.field(race))
            for pid, q in list(st.peers.items()):
                for ask in q.get("asks") or []:
                    if ask["n"] not in foul.answers:
                        foul.answers[ask["n"]] = self.settle(foul, pid, ask)
            # An answer is asked for until it has been heard, which takes no time at all.
            foul.answers = dict(list(foul.answers.items())[-60:])
            for play in race.get("plays") or []:
                if play["n"] > foul.told and play["how"] != "jump":
                    st.add_event(play["line"], "race")
            foul.told = (race.get("plays") or [{"n": 0}])[-1]["n"]
            msg = dict(foul.pack(), type="foul", race_id=race["race_id"], **{"from": self.process_id})
        self.send(msg)

    def settle(self, foul, pid, ask):
        try:
            return foul.act(self.state.field(foul.race), pid, ask)
        except Refused as why:
            return {"ok": False, "error": str(why)}

    def beacon_loop(self):
        last_digest = 0.0
        while self.running:
            st = self.state
            hunt = self.rabbit_step()
            self.foul_step()
            with st.lock:
                racing = hunt or any(p.run and not p.run.get("done") for p in st.locals.values())
            # Push to our own browsers on every tick, not just when a
            # remote packet happens to arrive. Everyone sharing this process
            # is a local player, so without this their positions and scrolling
            # only reached each other on the digest tick - once every few
            # seconds, which makes spectating look frozen.
            if racing:
                self.send_state()
                self.on_change()
                time.sleep(RACE_TICK_INTERVAL)
            else:
                self.send_hello()
                self.on_change()
                time.sleep(HEARTBEAT_INTERVAL)

            if now() - last_digest > DIGEST_INTERVAL:
                last_digest = now()
                with st.lock:
                    digest = st.history_digest()
                self.send({"type": "digest", "digest": digest})
                with st.lock:
                    st.prune_peers()
                    st.prune_locals()      # browsers that closed their tab
                self.on_change()

    def start(self):
        if not self.discover:
            # Still tick, so browsers on this machine keep getting updates.
            threading.Thread(target=self.local_loop, daemon=True).start()
            return
        threading.Thread(target=self.listen_loop, daemon=True).start()
        threading.Thread(target=self.beacon_loop, daemon=True).start()
        self.send_hello()
        self.send({"type": "sync_req"})

    def local_loop(self):
        """The beacon's job minus the network: keep the browsers fed."""
        while self.running:
            st = self.state
            hunt = self.rabbit_step()
            self.foul_step()
            with st.lock:
                racing = hunt or any(p.run and not p.run.get("done") for p in st.locals.values())
                st.prune_locals()
            self.on_change()
            time.sleep(RACE_TICK_INTERVAL if racing else HEARTBEAT_INTERVAL)

    def stop(self):
        self.running = False


# --------------------------------------------------------------------------
# Persistence - local only; the network is the real source of truth.
# --------------------------------------------------------------------------

DATA_DIR = HERE          # replaced at startup by --data-dir


def legacy_json_path():
    return os.path.join(DATA_DIR, "wikirace_history.json")


def db_path():
    return os.path.join(DATA_DIR, "wikirace.db")


class Store:
    """Every race ever played, in SQLite.

    A single JSON file was fine for a handful of races but did two things badly
    as history grew: it rewrote the whole file each time anyone finished, and it
    kept only the newest MAX_RACES_KEPT races, silently dropping the rest.
    SQLite ships with Python, writes one row per changed race inside a proper
    transaction, and keeps everything.

    A race is stored as the same JSON document the game passes around, keyed by
    its id. Race rules gain fields often, and a document column means a new rule
    needs no migration - only the id and creation time are real columns, because
    those are what gets looked up and sorted by.

    One connection is shared by every thread behind its own lock. WAL mode lets
    a reader through while a write is in progress.
    """

    def __init__(self, path):
        self.path = path
        self.lock = threading.Lock()
        self.written = {}          # race_id -> the document last written, to skip no-op writes
        self.db = sqlite3.connect(path, check_same_thread=False, timeout=15)
        with self.lock:
            self.db.execute("PRAGMA journal_mode=WAL")
            self.db.execute("PRAGMA synchronous=NORMAL")
            self.db.execute("""CREATE TABLE IF NOT EXISTS races (
                                   race_id TEXT PRIMARY KEY,
                                   created REAL NOT NULL DEFAULT 0,
                                   data    TEXT NOT NULL)""")
            self.db.execute("CREATE INDEX IF NOT EXISTS races_by_created ON races(created)")
            self.db.execute("PRAGMA user_version = 1")
            self.db.commit()

    @staticmethod
    def row(race):
        return (race["race_id"], float(race.get("created") or 0), json.dumps(race, sort_keys=True, ensure_ascii=False))

    def save(self, rows):
        """Write the (race_id, created, document) rows that changed since they were last written."""
        rows = [r for r in rows if self.written.get(r[0]) != r[2]]
        if not rows:
            return 0
        with self.lock:
            with self.db:
                self.db.executemany(
                    """INSERT INTO races (race_id, created, data) VALUES (?, ?, ?)
                       ON CONFLICT(race_id) DO UPDATE SET created = excluded.created, data = excluded.data""",
                    rows)
            for rid, _, doc in rows:
                self.written[rid] = doc
        return len(rows)

    def add_if_missing(self, races):
        """Bring in races from elsewhere without overwriting anything we hold."""
        rows = [Store.row(r) for r in races if isinstance(r, dict) and r.get("race_id")]
        with self.lock:
            with self.db:
                before = self.db.total_changes
                self.db.executemany(
                    "INSERT INTO races (race_id, created, data) VALUES (?, ?, ?) ON CONFLICT(race_id) DO NOTHING", rows)
                return self.db.total_changes - before

    def recent(self, limit):
        with self.lock:
            rows = self.db.execute("SELECT data FROM races ORDER BY created DESC LIMIT ?", (limit,)).fetchall()
        races = []
        for (doc,) in rows:
            try:
                race = json.loads(doc)
            except ValueError:
                continue
            self.written[race.get("race_id")] = doc
            races.append(race)
        return races

    def get(self, race_id):
        with self.lock:
            row = self.db.execute("SELECT data FROM races WHERE race_id = ?", (race_id,)).fetchone()
        try:
            return json.loads(row[0]) if row else None
        except ValueError:
            return None

    def everything(self):
        with self.lock:
            rows = self.db.execute("SELECT data FROM races ORDER BY created").fetchall()
        out = []
        for (doc,) in rows:
            try:
                out.append(json.loads(doc))
            except ValueError:
                pass
        return out

    def count(self):
        with self.lock:
            return self.db.execute("SELECT COUNT(*) FROM races").fetchone()[0]

    def forget_all_but(self, keep_id):
        with self.lock:
            with self.db:
                self.db.execute("DELETE FROM races WHERE race_id IS NOT ?", (keep_id,))
            self.written = {k: v for k, v in self.written.items() if k == keep_id}

    def close(self):
        with self.lock:
            try:
                self.db.close()
            except sqlite3.Error:
                pass


STORE = None             # opened at startup, once DATA_DIR is known


def load_history(state):
    """Open the database, bring in an old JSON history once, and load the
    newest races into the game."""
    global STORE
    STORE = Store(db_path())
    legacy = legacy_json_path()
    if os.path.exists(legacy):
        try:
            with open(legacy, "r", encoding="utf-8") as f:
                old = json.load(f).get("races", [])
            added = STORE.add_if_missing(old)
            # Keep the old file as a backup rather than deleting anybody's history.
            os.replace(legacy, legacy + ".imported")
            log(f"imported {added} races from {os.path.basename(legacy)} (kept as .imported)")
        except (OSError, ValueError, AttributeError) as e:
            log(f"could not import {legacy}: {e}")
    races = STORE.recent(MAX_RACES_KEPT)
    with state.lock:
        for race in races:
            state.races[race["race_id"]] = race
        state.trim_races()
        state.bump()
    log(f"loaded {len(state.races)} recent races ({STORE.count()} in the archive)")


def save_history(state):
    if STORE is None:
        return
    # Serialised under the lock, so a result landing mid-save can't change a
    # race while it's being written out.
    with state.lock:
        rows = [Store.row(r) for r in state.races.values() if r.get("race_id")]
    try:
        STORE.save(rows)
    except sqlite3.Error as e:
        log("could not save history:", e)


# --------------------------------------------------------------------------
# Local HTTP server: serves the UI and bridges the browser to the peer net.
# --------------------------------------------------------------------------

class Subscriber:
    """One connected browser tab. Hashable by identity, unlike a bare tuple."""

    __slots__ = ("sid", "dirty", "cv")

    def __init__(self, sid):
        self.sid = sid
        self.dirty = False
        self.cv = threading.Condition()

    def wait_for_change(self, timeout):
        """True when something moved, False if we merely timed out."""
        with self.cv:
            if not self.dirty:
                self.cv.wait(timeout=timeout)
            was = self.dirty
            self.dirty = False
            return was

    def poke(self):
        with self.cv:
            self.dirty = True
            self.cv.notify()


class Hub:
    """Fan-out for server-sent events to any browser tabs we have open.

    Each tab renders its own snapshot, because with several people sharing one
    process 'me' differs per connection - so this signals rather than ships.
    """

    def __init__(self):
        self.lock = threading.Lock()
        self.subs = set()

    def subscribe(self, sid):
        sub = Subscriber(sid)
        with self.lock:
            self.subs.add(sub)
        return sub

    def unsubscribe(self, sub):
        with self.lock:
            self.subs.discard(sub)

    def publish(self):
        with self.lock:
            subs = list(self.subs)
        for sub in subs:
            sub.poke()


QUIET_ACTIONS = {"/api/scroll", "/api/view", "/api/clock", "/api/score_rules"}

GATE_PAGE = """<!DOCTYPE html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>WikiRace — join</title><style>
body{margin:0;height:100vh;display:flex;align-items:center;justify-content:center;
background:#0d1117;color:#e6edf3;font:15px/1.5 system-ui,-apple-system,"Segoe UI",sans-serif}
.b{background:#141b24;border:1px solid #26303d;border-radius:14px;padding:30px;max-width:340px;width:90%%;text-align:center}
h1{font-size:22px;margin:0 0 6px}p{color:#9aa7b4;font-size:14px;margin:0 0 18px}
input{font:inherit;font-size:16px;width:100%%;padding:10px;border-radius:7px;border:1px solid #26303d;
background:#0d1117;color:#e6edf3;text-align:center;letter-spacing:2px;margin-bottom:12px}
input:focus{outline:none;border-color:#58a6ff}
button{font:inherit;width:100%%;padding:10px;border-radius:7px;border:1px solid #2f7ff5;
background:#1f6feb;color:#fff;font-weight:600;cursor:pointer}
.e{color:#f85149;font-size:13px;margin-bottom:10px}
</style></head><body><div class="b">
<div style="font-size:38px">&#127937;</div><h1>WikiRace</h1>
<p>Enter the code you were given.</p>
%(error)s
<form method="get">
<input name="code" autofocus autocomplete="off" placeholder="code" aria-label="join code">
<button type="submit">Join</button></form>
</div></body></html>"""


# ---------------------------------------------------------------------------
# Articles for the Wii
#
# Every other player's browser asks Wikipedia itself. The Wii app has no
# encryption of its own and no use for most of a page, so this server fetches
# it and keeps the words and the links that count.
# ---------------------------------------------------------------------------

# The same list as HUB_ARTICLES in ui.html, or a race would ban different pages
# on a Wii than on a phone.
HUB_ARTICLES = (
    "United States", "World War II", "World War I", "England", "France", "Germany",
    "United Kingdom", "India", "China", "Russia", "Japan", "Canada", "Australia",
    "Italy", "Spain", "Europe", "Latin", "Animal", "Species", "London",
    "New York City", "Association football", "Christianity", "Catholic Church",
    "Soviet Union",
)


def ask_wikipedia(lang, **params):
    # The language becomes part of the address, so it has to look like one.
    if not re.fullmatch(r"[a-z][a-z-]{1,11}", lang):
        raise ValueError("no such Wikipedia")
    query = urllib.parse.urlencode(dict(params, format="json", formatversion="2"))
    req = urllib.request.Request(
        "https://%s.wikipedia.org/w/api.php?%s" % (lang, query),
        headers={"User-Agent": "WikiRace/1.0 (LAN game; Python urllib)", "Accept-Encoding": "gzip"})
    with urllib.request.urlopen(req, timeout=12) as r:
        body = r.read()
        if r.headers.get("Content-Encoding") == "gzip":
            body = gzip.decompress(body)
    return json.loads(body.decode("utf-8"))


@lru_cache(maxsize=8)
def hub_titles(lang):
    names = {norm_name(t) for t in HUB_ARTICLES}
    if lang != "en":
        found = ask_wikipedia("en", action="query", titles="|".join(HUB_ARTICLES),
                              prop="langlinks", lllang=lang, lllimit="500")
        for page in found.get("query", {}).get("pages", []):
            names |= {norm_name(link["title"]) for link in page.get("langlinks", [])}
    return names


class WiiText(HTMLParser):
    """An article as a flat run of paragraphs, headings, list items, pictures and
    the rows of its infobox, with nothing inside them but text, bold, italics and
    playable links."""

    VOID = {"area", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr"}
    BLOCKS = {"p", "div", "li", "tr", "dt", "dd", "table", "caption", "ul", "ol", "dl", "blockquote",
              "pre", "figure", "figcaption", "h1", "h2", "h3", "h4", "h5", "h6"}
    # What ui.html hides as clutter, and what means nothing as plain text.
    CLUTTER = {"mw-editsection", "metadata", "ambox", "sistersitebox", "mbox-small", "noprint",
               "mw-jump-link", "catlinks", "toc", "reference", "mw-cite-backlink", "mwe-math-element"}
    SEP = (None, " \u00b7 ", "")

    def __init__(self, playable, tables, pictures=False):
        super().__init__(convert_charrefs=True)
        self.playable, self.pictures = playable, pictures
        self.hide = self.CLUTTER if tables else self.CLUTTER | {"navbox", "vertical-navbox"}
        self.blocks, self.kind, self.runs = [], "p", []
        self.link, self.links = None, 0
        self.bold = self.italic = 0
        self.lists = 0              # how deep in lists
        self.skip = 0               # how deep inside something hidden
        # An infobox comes first and is several screens tall here, so it goes
        # after the introduction, as it does on a phone.
        self.box, self.later = 0, []
        self.cells, self.cell = [], ""

    def handle_starttag(self, tag, attrs):
        if tag in self.VOID:
            if tag == "br" and not self.skip:
                self.runs.append((None, " ", ""))
            elif tag == "img" and self.pictures and not self.skip:
                self.picture(dict(attrs))
            return
        attrs = dict(attrs)
        about = set((attrs.get("class") or "").split())
        if self.skip or tag in ("style", "script") or self.hide & about or \
                re.search(r"display:\s*none", attrs.get("style") or ""):
            self.skip += 1
            return
        if tag == "table" and (self.box or {"infobox", "sidebar"} & about):
            if not self.box:
                self.flush()
                self.later.append("<box>")
            self.box += 1
        elif self.box:
            if self.box == 1 and tag == "tr":
                self.cells = []
            elif self.box == 1 and tag in ("td", "th"):
                self.runs = []
                self.cell = " ".join(about)
            elif tag == "li" and any(r[1].strip() for r in self.runs):
                self.runs.append(self.SEP)
            elif tag in self.BLOCKS or tag in ("td", "th"):
                self.runs.append((None, " ", ""))
        elif tag in self.BLOCKS:
            self.flush()
            if tag in ("ul", "ol"):
                self.lists += 1
            self.kind = {"li": "li%d" % min(3, max(1, self.lists)), "tr": "tr", "figcaption": "cap", "caption": "cap", "blockquote": "bq",
                         "h2": "h2", "h3": "h3", "h4": "h4", "h5": "h4", "h6": "h4"}.get(tag, "hat" if "hatnote" in about else self.kind)
        elif tag in ("td", "th"):
            if self.runs and self.runs[-1] != self.SEP:
                self.runs.append(self.SEP)
        if tag in ("b", "strong", "dt") or tag == "th" and not self.box:
            self.bold += 1
        elif tag in ("i", "em", "cite", "dfn"):
            self.italic += 1
        elif tag == "a":
            href = attrs.get("href") or ""
            page = urllib.parse.unquote(href[6:].split("#")[0]).replace("_", " ")
            if href.startswith("/wiki/") and page in self.playable:
                self.links += 1     # so that two links side by side stay two
                self.link = (self.links, page)

    def handle_endtag(self, tag):
        if tag in self.VOID:
            return
        if self.skip:
            self.skip -= 1
            return
        if tag in ("b", "strong", "dt") or tag == "th" and not self.box:
            self.bold = max(0, self.bold - 1)
        elif tag in ("i", "em", "cite", "dfn"):
            self.italic = max(0, self.italic - 1)
        elif tag == "a":
            self.link = None
        if self.box:
            if tag == "table":
                self.box -= 1
                if not self.box:
                    self.later.append("</box>")
                    self.runs = []
            elif self.box == 1 and tag in ("td", "th"):
                text = self.inline()
                if text:
                    self.cells.append((self.cell, text))
                self.runs = []
            elif self.box == 1 and tag == "tr" and self.cells:
                if len(self.cells) > 1:
                    self.later.append("<row><k>%s</k><v>%s</v></row>" % (
                        re.sub("</?b>", "", self.cells[0][1]), " \u00b7 ".join(c for _, c in self.cells[1:])))
                else:
                    about, text = self.cells[0]
                    top = "above" in about or "header" in about or "title" in about
                    self.later.append('<p class="%s">%s</p>' % ("top" if top else "cap", re.sub("</?b>", "", text) if top else text))
                self.cells = []
        elif tag in self.BLOCKS:
            self.flush()
            if tag in ("ul", "ol"):
                self.lists = max(0, self.lists - 1)

    def handle_data(self, data):
        if not self.skip:
            self.runs.append((self.link, data, "b" * bool(self.bold) + "i" * bool(self.italic)))

    def picture(self, attrs):
        """A picture on a line of its own. Flags and icons are left out: they are
        too small to see and there are hundreds of them. So is a GIF, which is
        nearly always one that should move."""
        src = attrs.get("src") or ""
        try:
            wide, high = int(attrs.get("width") or 0), int(attrs.get("height") or 0)
        except ValueError:
            return
        if src.startswith(("//upload.wikimedia.org/", "//thumb.wikimedia.org/")) and wide >= 60 and high >= 40 and \
                not src.partition("?")[0].lower().endswith(".gif"):
            if not self.box:
                kind = self.kind
                self.flush()
                self.kind = kind
            (self.later if self.box else self.blocks).append('<img rel="%s" w="%d" h="%d">' % (html.escape(src), wide, high))

    def inline(self):
        """What has been read since the last block, as text with links in it."""
        while self.runs and (self.runs[-1] == self.SEP or not self.runs[-1][1].strip()):
            self.runs.pop()
        out = ""
        for link, run in itertools.groupby(self.runs, key=lambda r: r[0]):
            text = ""
            for style, bit in itertools.groupby(run, key=lambda r: r[2]):
                words = html.escape(re.sub(r"\s+", " ", "".join(r[1] for r in bit)))
                if words.strip():
                    words = "".join("<%s>" % c for c in style) + words + "".join("</%s>" % c for c in reversed(style))
                text += words
            out += '<a rel="%s">%s</a>' % (html.escape(link[1]), text) if link and text.strip() else text
        return out.strip()

    def flush(self):
        text = self.inline()
        if text:
            head = self.kind if self.kind[0] == "h" and self.kind != "hat" else ""
            if head:
                text = re.sub("</?[bi]>", "", text)
            if head == "h2" and self.later:
                self.blocks += self.later
                self.later = []
            # A list item is a paragraph too: with no nesting, the Wii can lay
            # the page out by walking through it once.
            self.blocks.append("<%s>%s</%s>" % (head, text, head) if head else
                               "<p>%s</p>" % text if self.kind == "p" else '<p class="%s">%s</p>' % (self.kind, text))
        self.runs, self.kind = [], "p"


def wii_text(source, playable, tables, pictures=False):
    parser = WiiText(playable, tables, pictures)
    parser.feed(source)
    parser.close()
    parser.flush()
    return "".join(parser.blocks + parser.later)


@lru_cache(maxsize=24)
def wii_source(title, lang):
    """A page as Wikipedia has it. Kept, because four players on one sofa start
    in the same place, and the page somebody is on is asked about again."""
    page = ask_wikipedia(lang, action="parse", page=title, prop="text|links", redirects="1",
                         disableeditsection="1", disabletoc="1")
    if "error" in page:
        raise ValueError(page["error"].get("info") or "could not load that article")
    return page["parse"]


@lru_cache(maxsize=32)
def wii_article(title, lang, tables, ban_hubs, pictures=False):
    """An article's real title and its text, under a race's rules."""
    page = wii_source(title, lang)
    banned = hub_titles(lang) if ban_hubs else set()
    # Wikipedia says which links are articles, whatever a wiki calls its
    # other namespaces.
    playable = {x["title"] for x in page["links"] if x["ns"] == 0 and norm_name(x["title"]) not in banned}
    return page["title"], wii_text(page["text"], playable, tables, pictures)


WII_LINK = re.compile(r'<a rel="([^"]*)"(?: gold)?>(.*?)</a>')


def wii_links(title, rules):
    """Where the links a player can see on a page lead, each once, in order."""
    return list(dict.fromkeys(html.unescape(m[1]) for m in WII_LINK.finditer(wii_article(title, *rules)[1])))


_near = {}                  # (page, target, rules) -> whether it links there, None while being looked up


def wii_near(title, target, rules):
    """Whether a page links to another, or None until that is known: finding out
    can take Wikipedia a second, and nobody waits for it."""
    key = (norm_name(title), norm_name(target), rules)
    if key not in _near:
        if len(_near) > 500:
            _near.clear()
        _near[key] = None

        def look():
            try:
                _near[key] = key[1] in map(norm_name, wii_links(title, rules))
            except (OSError, ValueError, KeyError):
                _near.pop(key, None)
        threading.Thread(target=look, daemon=True).start()
    return _near.get(key)


@lru_cache(maxsize=24)
def wii_picture(path):
    """A picture out of an article. The address can only lead to where
    Wikipedia keeps them, whatever is asked for."""
    if not re.fullmatch(r"//(upload|thumb)\.wikimedia\.org/[\x21-\x7e]+", path) or "@" in path or ".." in path:
        raise ValueError("not one of Wikipedia's pictures")
    req = urllib.request.Request("https:" + path, headers={"User-Agent": "WikiRace/1.0 (LAN game; Python urllib)"})
    with urllib.request.urlopen(req, timeout=12) as r:
        body = r.read(2_000_001)
    if len(body) > 2_000_000:
        raise ValueError("too big a picture")
    return body


def page_seed(race_id, title, salt):
    """The number ui.html's pageSeed gives, so that a coin is on the same pages
    for a Wii as for a phone."""
    h = 2166136261
    for unit in struct.iter_unpack("<H", f"{race_id}|{norm_name(title)}|{salt}".encode("utf-16-le")):
        h = (h ^ unit[0]) * 16777619 & 0xffffffff
    h = (h ^ h >> 15) * 2246822507 & 0xffffffff
    return h ^ h >> 13


# What a card's victim is told somebody did, and what each one says it does:
# the words are ui.html's, but for those about a mouse or a finger.
WII_DID = {
    "colours": "changed your colours", "invert": "inverted your text", "font": "found you some new fonts",
    "hide": "hid your links", "cookie": "sent you a cookie banner", "captcha": "wants to know if you're a person",
    "blur": "blurred your page", "redact": "redacted your page", "flip": "turned your page upside down",
    "all": "made everything look like a link", "torch": "turned your lights out", "tomato": "threw a tomato at you",
    "ransom": "is holding your article to ransom",
}
WII_CARDS = {
    "colours": "Switch somebody to another colour scheme. They can switch it back at once.",
    "invert": "Every line looks selected.", "font": "Ten terrible fonts, changing every few words.",
    "hide": "Links look like the text around them, but still work.",
    "cookie": "Six switches. Every one left on costs them time.", "captcha": "Pick the right things. Twice.",
    "blur": "Their page goes a bit blurry.", "redact": "A black bar over one word in three.",
    "flip": "Their article is turned on its head.", "all": "Every word looks like a link. Most of them aren't.",
    "torch": "Pitch black, except around where they point.", "tomato": "Aim it, throw it. It melts away over 40 seconds.",
    "ransom": "They pay you 3 coins for their article, or wait 40 seconds.",
    "bluff": "Until you click on, everyone else sees you one click from the target.",
    "close": "Find out whether this page links to the target. Only you are told.",
    "robin": "Whoever is richest drops to the average, and the others share the rest. Always held by the poorest player.",
    "mirror": "The next card aimed at you bounces back. Lasts until you click on.",
    "pickpocket": "The next card aimed at you lands in your hand instead. Lasts until you click on.",
    "decoy": "The next card aimed at you hits somebody else. Lasts until you click on.",
    "cloak": "For a minute you aren't on anybody's list, so nobody can pick you.",
    "antidote": "Clears every card that is on you.",
    "pull": "Everyone lands on the page you're on, with no way back.",
    "stop": "Everyone else has to visit the page you're on before the target counts.",
    "target": "The target changes for everyone. Once per race.",
}
# What a card looks like it belongs to.
WII_TONES = {"easy": "easy", "fancy": "fancy", "defence": "defence", "powerful": "powerful"}
WII_SCHEMES = {"light": "Light", "wiki": "Wikipedia", "dark": "Dark"}
WII_COOKIES = ("Strictly necessary cookies", "Cookies that count the other cookies", "Sharing with our 1,482 partners",
               "Remembering that you said no", "Cookies for looking at articles", "Biscuits")
# The pictures of ui.html's Captcha, by the names the app knows them under.
WII_THINGS = {
    "boat": ("sailing boat", "speedboat", "ship", "canoe", "ferry"), "bird": ("duck", "owl", "eagle", "penguin", "parrot"),
    "fruit": ("apple", "banana", "grapes", "strawberry", "pear"),
    "instrument": ("guitar", "trumpet", "violin", "drum", "saxophone"),
    "ball": ("football", "basketball", "tennis ball", "volleyball", "American football"),
    "hat": ("top hat", "sun hat", "cap", "graduation cap", "helmet"),
}
# The games, as race setup on the Wii offers them. The words are ui.html's.
WII_MODES = {
    "classic": ("Classic", "One start, one target, fastest time. Pick two articles and go.", "flag", "easy"),
    "advanced": ("Advanced", "Checkpoints, banned hubs, fewest clicks: every rule the game has.", "map", "easy"),
    "lost": ("Lost", "No start to pick: everyone wakes up somewhere different and races to the same target.", "globe", "defence"),
    "scavenger": ("Scavenger", "Twenty articles, ten minutes. Visit as many as you can, in any order.", "book", "defence"),
    "rabbit": ("Rabbit", "One of you runs, the rest hunt. Catch the rabbit and it's your turn to run.", "rabbit", "powerful"),
    "foul": ("Foul play", "A plain race, except that everyone holds cards for ruining somebody else's.", "tomato", "fancy"),
}
WII_PRESETS = {
    "easy": dict(show_positions=True, allow_back=True, allow_find=True, allow_peek=True, ban_hubs=False, handicap=False,
                 allow_tables=True, toc=3, time_limit=0),
    "normal": dict(show_positions=True, allow_back=False, allow_find=False, allow_peek=True, ban_hubs=False, handicap=False,
                   allow_tables=False, toc=1, time_limit=0),
    "hard": dict(show_positions=False, allow_back=False, allow_find=False, allow_peek=False, ban_hubs=True, handicap=False,
                 allow_tables=False, toc=0, time_limit=600),
}
WII_SWITCHES = {
    "allow_back": ("Going back", "B goes back a page", "back"), "allow_find": ("Finding words", "Search on a page", "search"),
    "show_positions": ("Positions", "Everyone sees where the others are", "eye"),
    "allow_peek": ("The vote", "The target page can be opened if all agree", "vote"),
    "ban_hubs": ("No hub pages", "United States, World War II and the like are off-limits", "hidden"),
    "allow_tables": ("Tables of links", "The ones at the foot of an article", "list"),
    "handicap": ("Handicap", "The leaders of the standings start a little later", "timer"),
    "see_state": ("Open hands", "Everyone sees everyone's cards and coins", "eye"),
    "show_target": ("The rabbit's target", "Hunters see where it is heading", "place"),
}
# Pressed again, each goes on to the next.
WII_CYCLES = {"toc": (0, 1, 2, 3), "time_limit": (0, 180, 300, 600, 900, 1200, 1800), "hunt_limit": (300, 600, 900, 1200),
              "turn_limit": (120, 180, 300, 480), "card_limit": (0, 1, 2, 3, 5)}
# Languages whose letters the app has.
WII_LANGS = {"en": "English", "cs": "Čeština", "sk": "Slovenčina", "de": "Deutsch", "fr": "Français", "es": "Español", "it": "Italiano",
             "pt": "Português", "nl": "Nederlands", "pl": "Polski", "sv": "Svenska", "fi": "Suomi", "da": "Dansk", "no": "Norsk",
             "hu": "Magyar", "ro": "Română", "tr": "Türkçe", "id": "Bahasa Indonesia"}
WII_HUNT = 20               # articles on a scavenger's list, as in ui.html
WII_STOPS = 6


@lru_cache(maxsize=1)
def wii_pool():
    """Well-linked articles to pick from: ui.html's own, which was chosen by hand,
    so that there is one list of them and not two."""
    with open(ui_path(), encoding="utf-8") as f:
        listed = re.search(r"const POOL = \[(.*?)\];", f.read(), re.S)
    return tuple(re.findall(r'"([^"]+)"', listed.group(1)))


def wii_canonical(title, lang):
    """What Wikipedia calls an article, or None if it hasn't got it."""
    page = ask_wikipedia(lang, action="query", titles=title, redirects="1").get("query", {}).get("pages", [{"missing": True}])[0]
    return None if page.get("missing") or page.get("invalid") else page["title"]


def wii_articles(lang, avoid, ban_hubs, n):
    """Some of the pool, as this language calls them: a redirect is a page nobody
    can be on. Fewer than asked for if a small Wikipedia runs out."""
    skip = {norm_name(t) for t in avoid} | (hub_titles(lang) if ban_hubs else set())
    bag, out = random.sample(wii_pool(), len(wii_pool())), {}
    while len(out) < n and bag:
        some, bag = bag[:50], bag[50:]              # the most one question may be about
        if lang != "en":
            d = ask_wikipedia("en", action="query", titles="|".join(some), redirects="1", prop="langlinks", lllang=lang, lllimit="500")
            some = [x["title"] for page in d.get("query", {}).get("pages", []) for x in page.get("langlinks", [])]
            if not some:
                continue
        pages = ask_wikipedia(lang, action="query", titles="|".join(some), redirects="1").get("query", {}).get("pages", [])
        random.shuffle(pages)
        out.update((norm_name(p["title"]), p["title"]) for p in pages if not p.get("missing") and norm_name(p["title"]) not in skip)
    return list(out.values())[:n]


def make_handler(state, net, hub):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *a):
            pass

        # -- who is this request from? -------------------------------------

        def at_console(self):
            """True only for a browser on the machine actually running this.

            The peer address alone can't tell you: an ssh tunnel terminates
            locally, so somebody on the other side of the world also arrives
            from 127.0.0.1. The Host header still says which door they used.
            """
            if self.client_address[0] not in ("127.0.0.1", "::1"):
                return False
            host = (self.headers.get("Host") or "").split(":")[0].strip("[]").lower()
            return host in ("localhost", "127.0.0.1", "::1")

        def session_id(self):
            """Identify the browser behind this request.

            A cookie keeps each browser to one seat, and it rides along on
            EventSource too, which cannot send custom headers. An explicit
            ?sid= wins, so two people can share one machine if they want.
            """
            from urllib.parse import parse_qs, urlparse
            q = parse_qs(urlparse(self.path).query)
            if q.get("sid"):
                return q["sid"][0][:64]
            for part in (self.headers.get("Cookie") or "").split(";"):
                name, _, value = part.strip().partition("=")
                if name == "wr_sid" and value:
                    return value[:64]
            # No cookie yet (curl, or the very first page load). Everyone
            # unidentified shares one seat rather than spawning new players.
            return "local"

        def new_session_cookie(self):
            if self.session_id() != "local":
                return None
            return uuid.uuid4().hex[:24]

        # -- join code, when the game asks for one --------------------------

        def code_ok(self):
            if not state.join_code:
                return True
            from urllib.parse import parse_qs, urlparse
            given = (parse_qs(urlparse(self.path).query).get("code") or [""])[0]
            if given == state.join_code:
                return True
            for part in (self.headers.get("Cookie") or "").split(";"):
                name, _, value = part.strip().partition("=")
                if name == "wr_code" and value == state.join_code:
                    return True
            return False

        def send_gate(self, tried):
            err = '<div class="e">That code didn\'t work.</div>' if tried else ""
            body = (GATE_PAGE % {"error": err}).encode("utf-8")
            self._send(200, body, "text/html; charset=utf-8")

        # -- plumbing -------------------------------------------------------

        def _cors(self):
            # Wide open on purpose: the front-end may be served from GitHub
            # Pages while the game runs on someone's laptop. There are no
            # credentials to leak - the session id travels in the query string
            # precisely so no cookie has to cross origins.
            self.send_header("Access-Control-Allow-Origin", "*")
            self.send_header("Access-Control-Allow-Headers", "Content-Type")
            self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")

        def gzip_ok(self):
            return "gzip" in (self.headers.get("Accept-Encoding") or "")

        def _send(self, code, body=b"", ctype="application/json", cookies=(), headers=None):
            headers = dict(headers or {})
            # A packet's worth gains nothing from being squeezed.
            if len(body) > 1400 and self.gzip_ok() and "Content-Encoding" not in headers:
                body = gzip.compress(body, 5)
                headers["Content-Encoding"] = "gzip"
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            if code != 304:             # which has no body, and so no length
                self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", headers.pop("Cache-Control", "no-store"))
            self.send_header("Vary", "Accept-Encoding")
            for name, value in headers.items():
                self.send_header(name, value)
            self._cors()
            for name, value in cookies:
                self.send_header(
                    "Set-Cookie",
                    f"{name}={value}; Path=/; Max-Age=86400; SameSite=Lax")
            self.end_headers()
            try:
                self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError):
                pass

        def _json(self, obj, code=200):
            self._send(code, json.dumps(obj).encode())

        def _read_json(self):
            n = int(self.headers.get("Content-Length") or 0)
            if not n:
                return {}
            try:
                return json.loads(self.rfile.read(n).decode())
            except ValueError:
                return {}

        # -- routes ---------------------------------------------------------

        def do_GET(self):
            path = self.path.split("?")[0]
            # Deliberately outside the join code: a container platform has to
            # be able to tell whether this is alive without being let in, and
            # it reveals nothing but that.
            if path == "/healthz":
                with state.lock:
                    body = json.dumps({
                        "ok": True,
                        "players": len(state.locals),
                        "races": len(state.races),
                    }).encode()
                self._send(200, body)
                return
            if not self.code_ok():
                if path in ("/", "/index.html", "/display"):
                    self.send_gate(tried="code=" in self.path)
                else:
                    self._send(403, b"join code required", "text/plain")
                return
            # The room screen is the same page: it reads its own address and
            # listens to /api/display instead of taking a seat.
            if path in ("/", "/index.html", "/display"):
                try:
                    body, squeezed, etag = ui_page()
                except OSError:
                    self._send(500, b"docs/index.html is missing next to wikirace.py",
                               "text/plain")
                    return
                # Hand a fresh browser its own seat at the table, and remember
                # the join code so the link only has to carry it once.
                jar = []
                sid = self.new_session_cookie()
                if sid and path != "/display":
                    jar.append(("wr_sid", sid))
                if state.join_code:
                    jar.append(("wr_code", state.join_code))
                # Kept, but asked about every time, so an edit still shows on
                # the next refresh.
                headers = {"Cache-Control": "no-cache", "ETag": etag}
                if etag in (self.headers.get("If-None-Match") or ""):
                    self._send(304, ctype="text/html; charset=utf-8", cookies=jar, headers=headers)
                    return
                if self.gzip_ok():
                    body = squeezed
                    headers["Content-Encoding"] = "gzip"
                self._send(200, body, "text/html; charset=utf-8", cookies=jar, headers=headers)
            elif path == "/api/wii":
                self._send(200, self.wii_state().encode("utf-8"), "text/plain; charset=utf-8")
            elif path == "/api/wii/picture":
                try:
                    self._send(200, wii_picture(self.query().get("src", "")), "application/octet-stream")
                except (OSError, ValueError) as e:
                    log("picture for a Wii failed", e)
                    self._send(404, b"no such picture", "text/plain")
            elif path == "/foul-fonts.css":
                # Fetched only for a race with cards in it, and kept.
                with open(os.path.join(HERE, "foul-fonts.css"), "rb") as f:
                    self._send(200, f.read(), "text/css; charset=utf-8", headers={"Cache-Control": "max-age=604800"})
            elif path == "/api/state":
                # Seat the player here too - this and the event stream race to
                # be first, and only one of them knowing the origin is enough
                # to hand out the wrong name.
                sid = self.session_id()
                with state.lock:
                    state.player(sid, at_console=self.at_console())
                self._json(state.snapshot(sid))
            elif path == "/api/race":
                # Full record including every path, for replays.
                from urllib.parse import parse_qs, urlparse
                rid = (parse_qs(urlparse(self.path).query).get("id") or [""])[0]
                with state.lock:
                    race = state.races.get(rid)
                    race = dict(race) if race else None
                # Older than the working set: it's still in the archive.
                if race is None and STORE is not None and rid:
                    race = STORE.get(rid)
                self._json(with_scoring(race) if race else {"error": "no such race"})
            elif path == "/api/races":
                # Past races for the lobby and the Every race screen. The
                # archive has every race; the working set has the newest, and
                # wins for any race in both, because it may have moved on.
                from urllib.parse import parse_qs, urlparse
                q = {k: v[0] for k, v in parse_qs(urlparse(self.path).query).items()}
                try:
                    limit = max(1, min(500, int(q.get("limit") or 20)))
                except ValueError:
                    limit = 20
                races = {r["race_id"]: r for r in (STORE.everything() if STORE is not None else [])}
                # Summarised under the lock: a live race's results change as
                # people finish.
                with state.lock:
                    races.update(state.races)
                    rows = past_races(races.values(), q.get("player", ""), q.get("kind", ""), q.get("find", ""))
                    page = [race_summary(r) for r in rows[:limit]]
                self._json({"races": page, "total": len(rows)})
            elif path == "/api/history":
                # Every race ever played, for backups and for drawing old races elsewhere.
                self._json({"races": [without_secrets(r) for r in STORE.everything()] if STORE is not None else []})
            elif path == "/api/stream":
                self.stream()
            elif path == "/api/display":
                self.stream(seated=False)
            else:
                self._send(404, b"not found", "text/plain")

        # -- the Wii app ----------------------------------------------------
        # It is written in C, so it is told things a line at a time with tabs
        # between, and the server keeps its players' routes for it. Its menus,
        # its cards and what covers a page are written here too, as pages whose
        # links ask for the next thing: a "*do:" link goes to wii_do.

        def query(self):
            return {k: v[0] for k, v in urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query).items()}

        @staticmethod
        def wii_line(*fields):
            return "\t".join(re.sub(r"\s+", " ", str(f)) for f in fields) + "\n"

        @staticmethod
        def wii_tile(kind, title, sub="", rel="", pills=(), lit=False, off=False, look=(), **ask):
            """Something to press or to look at that isn't words in a line: a card, a
            row, a player, a toggle, a button or a pick. `look` is its art, icon,
            tone, note or color, `lit` that it is switched on; the rest is what
            pressing it asks wii_do."""
            tell = dict(look, k=kind, t=title, s=sub, pills="|".join(pills), on=int(bool(lit)), off=int(bool(off)))
            if ask or rel:
                tell["rel"] = rel or "*do:" + urllib.parse.urlencode(ask)
            return "<tile%s>" % "".join(' %s="%s"' % (k, html.escape(re.sub(r"\s+", " ", str(v)))) for k, v in tell.items() if v not in ("", 0))

        @staticmethod
        def wii_rules(race, pictures=False):
            return (race.get("lang") or "en", bool(race.get("allow_tables")), bool(race.get("ban_hubs")), pictures)

        @staticmethod
        def wii_run(race, me):
            return me.run if race and me and me.run and me.run.get("race_id") == race["race_id"] else {}

        @staticmethod
        def wii_memory(race, me):
            """What this player has been told and is in the middle of, this race."""
            kept = me.__dict__.get("wii")
            if not kept or kept["race"] != race["race_id"]:
                kept = me.wii = {"race": race["race_id"], "play": (race.get("plays") or [{"n": 0}])[-1]["n"],
                                 "turns": len(race.get("turns") or []), "results": set(race["results"]),
                                 "asked": False, "peek": bool(race.get("peek")), "target": race.get("target"),
                                 "trail": [], "quiz": set(), "cover": {}}
            return kept

        def wii_foul(self, race, me):
            """This player's side of the cards, if the race has any."""
            f = state.foul
            return f.players.get(me.id) if f and race and f.race is race and me else None

        def wii_clock(self, race):
            """How long a rabbit game has gone on, and when this turn ends."""
            ran = sum(t["secs"] for t in race["turns"])
            ends = ran + race["turn_limit"]
            if race.get("time_limit"):
                ends = min(ends, race["time_limit"])
            return ran + state.turn_secs(), ends

        def wii_goal(self, race, me, run):
            """What this player is after."""
            if race.get("list"):
                return "%d of %d found" % (len(run.get("found") or []), len(race["list"]))
            if race["kind"] == "rabbit":
                r = race.get("rabbit")
                if not r:
                    return "The game is over"
                if r["id"] == me.id:
                    return "You're the rabbit! Get to " + (r["target"] or "...")
                wait = state.catch_wait(race, me.id)
                at = next((p for p in state.everyone(race) if p["id"] == r["id"]), {}).get("article")
                return "Catch %s%s%s%s" % (r["name"], ", on " + at if at else "",
                                           ", heading for " + r["target"] if race.get("show_target") and r["target"] else "",
                                           " (safe for %ds)" % (wait + 1) if wait > 0 else "")
            left = missing_checkpoints(race, run.get("path"))
            stops = ["%d. %s" % (slot, c) if slot else c
                     for c, slot in zip(race_checkpoints(race), checkpoint_slots(race)) if c in left]
            stop, f = race.get("stop"), self.wii_foul(race, me)
            if stop and f and not f["made"]:
                stops.append(stop["page"])
            return "Get to " + " \u2192 ".join(stops + [race.get("target") or ""])

        def wii_score(self, race, me, run):
            clicks = run.get("clicks") or 0
            if race["kind"] == "rabbit":
                n = (rabbit_scores(race).get(me.id) or {"points": 0})["points"]
                return "%d point%s" % (n, "" if n == 1 else "s")
            f = self.wii_foul(race, me)
            return ("%d coin%s, " % (f["coins"], "" if f["coins"] == 1 else "s") if f else "") + \
                "%d click%s" % (clicks, "" if clicks == 1 else "s")

        def wii_back(self, race, me, run):
            """What B does right now, or nothing if it does nothing."""
            trail = self.wii_memory(race, me)["trail"] if race["kind"] == "rabbit" else run.get("path") or []
            if race.get("allow_back") is False or len(trail) < 2 or run.get("done"):
                return ""
            if race["kind"] == "rabbit" and (race.get("rabbit") or {}).get("id") == me.id:
                return ""
            if race["kind"] == "foul":
                if len(trail) - (run.get("jumps") or [0])[-1] < 2:
                    return ""
                return "B: back (%ds)" % (5 * 2 ** (run.get("backs") or 0))
            return "B: back"

        def wii_brief(self, race, me):
            """What the countdown says."""
            r = race.get("rabbit")
            if r:
                return "You're the rabbit. Run!" if r["id"] == me.id else r["name"] + " is the rabbit. Catch them!"
            back = "No going back in this race" if race.get("allow_back") is False else \
                "Going back costs you seconds" if race["kind"] == "foul" else "B goes back a page"
            if race.get("list"):
                return "%d articles to find, in any order. %s" % (len(race["list"]), back)
            return ("Everyone starts somewhere different. " if race.get("lost") else "") + back

        def wii_results(self, race, me):
            """How everyone did, a tile each."""
            paid, out = race_scoring(race)["players"], ""
            count = lambda n, what: "%d %s%s" % (n, what, "" if n == 1 else "s")
            for i, r in enumerate(rank_finishers(race)):
                name = r.get("name", "?")
                did = [count(r.get("score", 0), "article")] if race.get("list") else \
                    [count(r.get("score", 0), "point"), "%d caught" % r.get("catches", 0)] if race["kind"] == "rabbit" else \
                    ["%d:%02d" % divmod(int(r.get("elapsed") or 0), 60)]
                if race["kind"] != "rabbit":
                    did.append(count(r.get("clicks", 0), "click"))
                look = {"art": ("first", "second", "third")[i]} if i < 3 else {"icon": "flag"}
                if name in paid:
                    look["n"] = "+%d" % paid[name]["points"]
                out += self.wii_tile("row", "%d. %s" % (i + 1, name), " \u00b7 ".join(did),
                                     look=dict(look, tone="defence" if r.get("peer_id") == me.id else "powerful" if i == 0 else ""))
            for r in race["results"].values():
                if not r.get("finished"):
                    out += self.wii_tile("row", r.get("name", "?"), "Gave up", look={"art": "white"})
            return out

        def wii_lobby(self, race, me, phase, live, sid):
            """What a player sees who isn't racing: how the last one went, who is
            here, and what to do next."""
            t, score = self.wii_tile, next((r for r in state.leaderboard() if r["key"] == norm_name(me.name)), None)
            mine = race["results"].get(result_key(result_of(me))) if race and phase == "done" else None
            out = "<h1>%s</h1>" % (
                "You made it!" if mine and mine.get("finished") and not no_target(race) else "Still racing\u2026" if live and phase == "done" else
                "Results" if phase == "done" else "You're in, " + html.escape(me.name))
            if phase == "done":
                out += self.wii_results(race, me)
            out += t("button", "Ready!" if me.ready else "I'm ready", lit=me.ready, look={"tone": "good" if me.ready else "main", "icon": "ready"},
                     what="ready", value=int(not me.ready))
            if not live:
                out += t("button", "Create a game", rel="*make", look={"icon": "edit"}) + \
                    t("button", "Random race", look={"icon": "random"}, what="random")
            out += t("player", me.name, "A guest: nothing is kept" if me.guest else "%d points so far" % (score or {"points": 0})["points"],
                     rel="*names", look={"color": me.color.lstrip("#"), "n": "Change"})
            others = [p for p in state.everyone(race, but=sid) if not p["out"]]
            # Whoever has race setup open on a Wii, and which game it is.
            making = {p.id: (p.__dict__.get("wii_draft") or {}).get("kind") for p in state.locals.values()
                      if now() - p.__dict__.get("wii_making", 0) < 6}
            if others:
                out += "<h3>Also here</h3>" + "".join(t(
                    "player", p["name"], "Racing" if live and p["article"] and not p["finished"] and not p["gave_up"] else "",
                    pills=["+Ready"] * bool(p["ready"]) + (["$Setting up " + (WII_MODES[making[p["id"]]][0] if making[p["id"]] else "a game")] if p["id"] in making else []),
                    look={"color": p["color"].lstrip("#")}) for p in others)
            return out + "<p>%s</p>" % ("You're in for the next race." if live else
                                        "Get ready and wait, or create a game yourself. One started on a phone or a computer begins here too.")

        def wii_news(self, race, me, run):
            """What has happened since this player was last told: (sound, words)."""
            kept, out = self.wii_memory(race, me), []
            coins = lambda n: "%d coin%s" % (n, "" if n == 1 else "s")
            for play in race.get("plays") or []:
                if play["n"] <= kept["play"]:
                    continue
                kept["play"] = play["n"]
                how, card, by, mine = play["how"], play["card"], play["by"] == me.id, \
                    next((v for v in play["on"] if v["id"] == me.id), None)
                what = FOUL_NAMES.get(card, card)
                if how == "told":
                    out.append(("", play["by_name"] + " was bluffing"))
                elif how == "bounty":
                    out.append(("coin", "You found a bounty: 5 coins") if by else ("", play["by_name"] + " found a bounty"))
                elif how == "paid" and mine:
                    out.append(("coin", play["by_name"] + " paid you 3 coins"))
                elif how != "played":
                    continue
                elif card == "stop":
                    if not by:
                        out.append(("alarm", f"{play['by_name']} put a stop at {play['page']}. You have to go there too"))
                elif card == "target":
                    out.append(("alarm", "New target: " + play["page"]))
                elif card == "robin":
                    if mine:
                        out.append(("hit", "Robin Hood took %s from you" % coins(play["took"])))
                    elif play["got"].get(me.id):
                        out.append(("coin", "%s from Robin Hood" % coins(play["got"][me.id])))
                elif any(v.get("to") == me.id for v in play["on"]):
                    out.append(("", "A stray %s hit you" % what))         # what lands makes its own sound
                elif mine:
                    out.append({"hit": ("yank" if card == "pull" else "", play["by_name"] + " " + (
                                    "pulled you to " + play["page"] if card == "pull" else WII_DID.get(card, "hit you"))),
                                "mirror": ("glass", f"Your Mirror sent {play['by_name']}'s {what} back"),
                                "pickpocket": ("coin", f"You pickpocketed {play['by_name']}'s {what}"),
                                "decoy": ("whoosh", f"Your Decoy sent {play['by_name']}'s {what} to somebody else")}[mine["how"]])
                elif by:
                    said = [{"mirror": v["name"] + " had a Mirror, so it came back", "pickpocket": v["name"] + " pickpocketed it",
                             "decoy": "It missed " + v["name"]}[v["how"]] for v in play["on"] if v["how"] != "hit"]
                    if said:
                        out.append(("glass", ". ".join(said)))
            for turn in (race.get("turns") or [])[kept["turns"]:]:
                r = race.get("rabbit")
                out.append(("alarm", turn_line(turn) + ("" if not r else ". You're the rabbit now. Run!" if r["id"] == me.id
                                                        else f". {r['name']} is the rabbit")))
            kept["turns"] = len(race.get("turns") or [])
            for key, r in race["results"].items():
                if key not in kept["results"] and r.get("peer_id") != me.id and race["kind"] != "rabbit":
                    out.append(("", f"{r['name']} {result_line(r)}"))
            kept["results"] = set(race["results"])
            asked = any(v == "yes" for _, _, v in state.peek_participants(race)) and not race.get("peek")
            if asked and not kept["asked"] and me.peek_vote != "yes":
                out.append(("alarm", "Somebody wants to read the target page. Press + to vote"))
            kept["asked"] = asked
            if race.get("peek") and not kept["peek"]:
                out.append(("coin", "Everyone agreed. Press + to read the target page"))
            kept["peek"] = bool(race.get("peek"))
            return out if run and not run.get("done") else []

        def wii_state(self):
            """The race, and how each of a Wii's players stands in it."""
            seats = [s[:64] for s in self.query().get("seats", "").split(",") if s][:4]
            with state.lock:
                race = state.active_race()
                out = self.wii_line("room", state.room)
                players = [state.player(s) for s in seats]
                out += self.wii_line("here", ", ".join(p["name"] for p in state.everyone(race)))
                if race is None:
                    return out + "".join(self.wii_line("seat", sid, "none", 0, -1, 0, "", "", "", me.name, int(me.guest)) +
                                         self.wii_line("page", self.wii_lobby(None, me, "none", False, sid))
                                         for sid, me in zip(seats, players))
                rabbit = race["kind"] == "rabbit"
                out += self.wii_line("now", race_line(race).replace("a race: ", "", 1).replace("->", "\u2192"))
                out += self.wii_line("race", race["race_id"], int(state.race_live(race)), race.get("kind") or "",
                                     race.get("toc") or 0, int(race.get("allow_find", True)))
                out += self.wii_line("start", "Lost" if race.get("lost") else race.get("start") or "")
                live = state.race_live(race)
                clock, ends = self.wii_clock(race) if rabbit and not race.get("over") else (-1, 0 if rabbit else race.get("time_limit") or 0)
                for sid, me in zip(seats, players):
                    run = self.wii_run(race, me)
                    phase = "late" if run.get("late") else "done" if run.get("done") else \
                        "racing" if run.get("path") else "new"
                    if rabbit and race.get("over") and phase == "new":
                        phase = "late"
                    out += self.wii_line("seat", sid, phase, run.get("elapsed") or 0, round(clock, 1), ends,
                                         self.wii_score(race, me, run), self.wii_back(race, me, run),
                                         self.wii_goal(race, me, run), me.name, int(me.guest))
                    if phase in ("late", "done"):
                        out += self.wii_line("page", self.wii_lobby(race, me, phase, live, sid))
                        continue
                    out += self.wii_line("brief", self.wii_brief(race, me))
                    for sound, words in self.wii_news(race, me, run):
                        out += self.wii_line("news", sound, words)
                    f = self.wii_foul(race, me)
                    if f and phase == "racing":
                        for h in f["hits"]:
                            out += self.wii_line("hit", h["id"], h["card"], round(h["until"] - now(), 1) if h["until"] else 0,
                                                 h.get("scheme", ""), h.get("x", 0), h.get("y", 0))
                        # Found out after they got there, which is most of the time.
                        gold = state.__dict__.get("wii_gold", {}).get((race["race_id"], norm_name(run.get("article"))))
                        if gold and "golden|" + norm_name(run["article"]) not in f["claims"]:
                            out += self.wii_line("gold", gold)
                        if f["pulled"] and f["pulled"]["n"] > (run.get("pulled") or 0):
                            out += self.wii_line("pull", f["pulled"]["n"])
                    if rabbit and phase == "racing":
                        self.wii_pick_goal(race, me, run)
                return out

        def wii_pick_goal(self, race, me, run):
            """The first of the rabbit's three that isn't a click away, or it would
            be no run at all. Left to the server's clock while nobody knows."""
            r = race.get("rabbit")
            if not r or r["id"] != me.id or r["target"] or not run.get("article"):
                return
            near = [wii_near(run["article"], t, self.wii_rules(race)) for t in r["choices"]]
            known = near.index(False) if False in near else 0 if None not in near else -1
            if known >= 0 and None not in near[:known]:
                run["goal"] = {"turn": r["turn"], "title": r["choices"][known]}

        # -- moving ---------------------------------------------------------

        def wii_go(self):
            """Take a player to a page and hand it back, all in one question: the
            start, a link, back a page, where somebody pulled them, or the same
            page again.

            The answer is a line saying how it went, a line with the title, and
            the article. The move only counts once the page is here."""
            q = self.query()
            how, fine, wait = q.get("how", ""), 0, 0
            with state.lock:
                me, race = state.player(self.session_id()), state.active_race()
                if not race or race["race_id"] != q.get("race"):
                    return self.wii_line("error", "That race is over")
                run, kept = self.wii_run(race, me), self.wii_memory(race, me)
                route, times, clicks = list(run.get("path") or []), list(run.get("times") or []), run.get("clicks") or 0
                backs, jumps, pulled = run.get("backs") or 0, list(run.get("jumps") or []), run.get("pulled") or 0
                rules, f, rabbit = self.wii_rules(race, q.get("pictures") == "1"), self.wii_foul(race, me), race["kind"] == "rabbit"
                trail = kept["trail"] if rabbit else route
                may_back = self.wii_back(race, me, run)
                if run.get("done"):
                    return self.wii_line("error", "You are out of this race")
                if route and how in ("start", "again"):
                    how, title = "again", run.get("article") or route[-1]
                elif how == "start":
                    title = None
                elif how == "click" and route and q.get("title"):
                    title = q["title"]
                elif how == "back" and may_back:
                    title = trail[-2]
                elif how == "pull" and f and f["pulled"] and f["pulled"]["n"] > pulled:
                    title, pulled = f["pulled"]["page"], f["pulled"]["n"]
                else:
                    return self.wii_line("error", "That can't be done now")
            if title is None:
                begin = self.act_start_page({}, me)
                if not begin["ok"]:
                    return self.wii_line("error", "%s is already racing" % begin.get("name", me.name))
                title = begin["start"]
            try:
                elapsed = round(max(0.0, float(q.get("elapsed") or 0)), 1)
                title, text = wii_article(title, *rules)
            except (OSError, ValueError, KeyError) as e:
                log("article for a Wii failed", ascii(title), e)
                return self.wii_line("error", "Wikipedia didn't give us that page")
            if rabbit:
                with state.lock:
                    # One clock for everybody, or a catch would fall at two times.
                    elapsed = round(self.wii_clock(race)[0], 1) if not race.get("over") else elapsed
            if how == "back" and f:
                fine = 5 * 2 ** backs
                backs, elapsed = backs + 1, elapsed + fine
            if how == "start":
                route, times, clicks = [title], [elapsed], 0
                wait = (race.get("handicaps") or {}).get(norm_name(me.name), 0)
            elif how in ("click", "pull") or how == "back" and rabbit:
                # A rabbit game keeps every page, or the one somebody was caught
                # on could be taken back out of the replay.
                route, times = route + [title], times + [elapsed]
                clicks += how == "click"
                if how == "pull":
                    jumps.append(len(route) - 1)
            elif how == "back":         # free, and it leaves the route, as in the browser
                route, times = route[:-1], times[:-2] + [elapsed]
            if rabbit:
                kept["trail"] = kept["trail"][:-1] if how == "back" else kept["trail"] + [title] if how != "again" else kept["trail"] or [title]
            found, listed = [], {norm_name(t) for t in race.get("list") or []}
            if how == "click" and norm_name(title) in listed:
                found = [{"title": title, "t": elapsed}]
            before = len(run.get("found") or [])
            report = {"race_id": race["race_id"], "article": title, "path": route, "times": times, "clicks": clicks,
                      "elapsed": elapsed, "found": found, "goal": run.get("goal"), "seen": (run.get("seen") or []) + [title],
                      "backs": backs, "jumps": jumps, "pulled": pulled}
            said = self.act_progress(report, me) or {}
            if said.get("ok") is False:
                return self.wii_line("error", "%s is already racing" % said["name"] if said.get("name") else said["error"])
            word, note = "ok", "Going back cost you %d seconds" % fine if fine else ""
            with state.lock:
                run = self.wii_run(race, me)
            have, sound = len(run.get("found") or []), "page"
            if have > before:
                note, sound = "%d of %d: %s" % (have, len(race["list"]), title), "coin"
            if f and how == "click":
                left = route[-2]
                if state.__dict__.get("wii_gold", {}).get((race["race_id"], norm_name(left))) == q["title"] and \
                        self.act_foul({"do": "claim", "what": "golden", "page": left}, me)["ok"]:
                    note, sound = "The golden link: 3 coins", "coin"
            if have and have == len(race["list"]) or not no_target(race) and norm_name(title) == norm_name(race.get("target")):
                said = self.act_finish(report, me)
                if said["ok"]:
                    word, sound = "won", "win"
                else:
                    note = "Still to visit: " + ", ".join(said["missing"]) if said.get("missing") else \
                        "Out of order: " + ", ".join(said["wrong"]) if said.get("wrong") else said["error"]
                    sound = "no"
            with state.lock:
                if f and word == "ok":
                    text = self.wii_treasure(race, me, title, text, rules)
                head = self.wii_line(word, note, fine, wait, self.wii_score(race, me, run), self.wii_back(race, me, run),
                                     self.wii_goal(race, me, run), sound)
            return head + self.wii_line(title) + "<h1>%s</h1>" % html.escape(title) + text

        def wii_treasure(self, race, me, title, text, rules):
            """The coins of Foul play on a page: a golden link, a word with a coin
            under it, and a question. Which pages have one is the same for
            everybody; where the hidden coin is can differ from a phone, because
            the words are cut up differently."""
            rid, f, kept = race["race_id"], self.wii_foul(race, me), self.wii_memory(race, me)
            fresh = lambda what: f"{what}|{norm_name(title)}" not in f["claims"]
            seed = lambda salt: page_seed(rid, title, salt)
            if seed("golden") % 3 == 0 and fresh("golden"):
                gold = self.wii_golden(race, title, rules)
                if gold:
                    text = text.replace('<a rel="%s">' % html.escape(gold), '<a rel="%s" gold>' % html.escape(gold), 1)
            if seed("hidden") % 4 == 0 and fresh("hidden"):
                spots = [m for block in re.finditer(r"<p[^>]*>(.*?)</p>", text)
                         for m in re.finditer(r"(?<![\w&#;])[^\W\d_]{4,}(?![\w;])", WII_LINK.sub(lambda a: " " * len(a[0]), block[1]))
                         for m in [(block.start(1) + m.start(), block.start(1) + m.end())]]
                if spots:
                    a, b = spots[seed("where") % len(spots)]
                    text = text[:a] + '<a rel="*coin">' + text[a:b] + "</a>" + text[b:]
            if seed("quiz") % 4 == 0 and fresh("quiz") and norm_name(title) not in kept["quiz"]:
                text = self.wii_quiz(title, text, seed) + text
            return text

        def wii_golden(self, race, title, rules):
            """The shortest, dullest article the page links to, but one with a way
            out, or it would be a trap and not a gamble."""
            key = (race["race_id"], norm_name(title))
            cache = state.__dict__.setdefault("wii_gold", {})
            if key in cache:
                return cache[key]
            links = [t for t in wii_links(title, rules) if norm_name(t) not in (norm_name(race["target"]), norm_name(title))]
            some = sorted(links, key=lambda t: page_seed(race["race_id"], t, title))[:40]
            if len(some) < 3:
                return None
            if len(cache) > 300:
                cache.clear()
            cache[key] = None

            def look():
                try:
                    d = ask_wikipedia(rules[0], action="query", titles="|".join(some), prop="info", redirects="1")["query"]
                    real = {r["to"]: r["from"] for r in d.get("normalized", []) + d.get("redirects", [])}
                    pages = sorted((p for p in d["pages"] if not p.get("missing") and
                                    norm_name(p["title"]) != norm_name(race["target"])), key=lambda p: p.get("length", 0))
                    for page in pages[:4]:
                        name = page["title"] if page["title"] in some else real.get(page["title"])
                        if name in some and len(wii_links(page["title"], rules)) >= 5:
                            cache[key] = name
                            return
                except (OSError, ValueError, KeyError):
                    cache.pop(key, None)
            # Asked while the lock is held, so not waited for: wii_state tells
            # whoever is on the page when it is known.
            threading.Thread(target=look, daemon=True).start()
            return None

        def wii_quiz(self, title, text, seed):
            """A sentence of the article with its year taken out."""
            year = r"\b(1\d{3}|20[0-2]\d)\b"
            lines = []
            for block in re.findall(r"<p>(.*?)</p>", text):
                plain = html.unescape(re.sub(r"<[^>]+>", "", block))
                lines += [t.strip() for t in re.findall(r".+?[.!?](?=\s|$)", plain)]
            lines = [t for t in lines if 45 < len(t) < 190 and len(re.findall(year, t)) == 1]
            if not lines:
                return ""
            line = lines[seed("line") % len(lines)]
            right, years, i = int(re.search(year, line)[0]), set(), 1
            years.add(right)
            while len(years) < 4:
                y = right + seed("y%d" % i) % (81 if right < 1800 else 31) - (40 if right < 1800 else 15)
                if y <= time.localtime().tm_year:
                    years.add(y)
                i += 1
            return self.wii_tile("row", "Pop quiz, for 2 coins", line.replace(str(right), "____"), look={"art": "quiz", "tone": "powerful"}) + "".join(
                self.wii_tile("button", str(y), what="quiz", page=title, year=y, right=page_seed(right, title, "q")) for y in sorted(years))

        # -- menus and cards --------------------------------------------------

        def wii_do(self):
            """One press in a menu. The answer is a line - how it went, what to
            say, seconds it cost and a sound - and the page to show next; without
            one the menu closes."""
            q = self.query()
            with state.lock:
                me, race = state.player(self.session_id()), state.active_race()
            page = getattr(self, "wii_do_" + re.sub(r"\W", "", q.get("what", "")), None)
            if page is None:
                return self.wii_line("error", "There's no such thing", 0, "no")
            said = page(q, me, race)
            word, note, fine, sound, text = (list(said) + ["", "", 0, "", ""][len(said):]) if isinstance(said, tuple) else ("ok", "", 0, "", said)
            return self.wii_line(word, note, fine, sound) + text

        def wii_do_names(self, q, me, race):
            """Who is holding this remote: anybody who has raced here before."""
            t = self.wii_tile
            with state.lock:
                taken = {norm_name(p.name) for p in state.locals.values() if p is not me and p.alive()}
                rows = [r for r in state.leaderboard() if norm_name(r["name"]) not in taken]
                # And whoever chose a name today but hasn't raced yet.
                known = taken | {norm_name(r["name"]) for r in rows}
                for p in state.away.values():
                    if p.named and not p.guest and norm_name(p.name) not in known:
                        known.add(norm_name(p.name))
                        rows.append({"name": p.name, "points": 0, "wins": 0, "races": 0})
            return "<h1>Who is this?</h1>" + t("button", "Type a name", rel="*keys name", look={"icon": "keys", "tone": "main"}) + \
                t("button", "A guest", look={"icon": "person"}, what="name", guest=1, name=q.get("as", "Wii")) + \
                "".join(t("player", r["name"], "%d races, %d won" % (r["races"], r["wins"]) if r["races"] else "No races yet",
                          lit=not me.guest and norm_name(r["name"]) == norm_name(me.name), look={
                              "n": "%d points" % r["points"], "color": PALETTE[page_seed("", r["name"], "") % len(PALETTE)].lstrip("#")},
                          what="name", name=r["name"]) for r in rows)

        def wii_do_name(self, q, me, race):
            guest = q.get("guest") == "1"
            said = self.act_name({"name": q.get("name"), "guest": guest}, me)
            if said["ok"]:
                return "named", "", 0, "yes"
            if q.get("join"):
                # Somebody else is racing under it. They still get to play.
                self.act_name({"name": q["join"], "guest": True}, me)
            return "error", "%s is racing right now, somewhere else" % said.get("name", "That name"), 0, "no"

        def wii_do_ready(self, q, me, race):
            self.act_ready({"value": q.get("value") == "1"}, me)
            return "ok", "", 0, "yes" if me.ready else "click"

        def wii_do_random(self, q, me, race):
            if state.race_live(race):
                return "error", "A race is on already", 0, "no"
            lang = (race or {}).get("lang") if (race or {}).get("lang") in WII_LANGS else "en"
            try:
                start, target = wii_articles(lang, (), False, 2)
            except (OSError, ValueError, KeyError):
                return "error", "Wikipedia isn't answering", 0, "no"
            self.act_start_race({"kind": "classic", "start": start, "target": target, "lang": lang}, me)
            return "ok", "", 0, "yes"

        # -- setting up a game ----------------------------------------------
        # One player's half-made game is theirs, on the server, so the others on
        # the same Wii can get ready, look around or make one of their own.

        def wii_do_make(self, q, me, race):
            """Where Create a game goes: on with the one that was being made."""
            me.wii_making = now()
            return self.wii_setup(me) if me.__dict__.get("wii_draft") else self.wii_do_modes(q, me, race)

        def wii_do_modes(self, q, me, race):
            me.wii_making = now()
            return "<h1>Which game?</h1>" + "".join(
                self.wii_tile("card", name, blurb, look={"art": art, "tone": tone}, what="kind", game=kind)
                for kind, (name, blurb, art, tone) in WII_MODES.items())

        def wii_do_kind(self, q, me, race):
            kind, old = q.get("game"), me.__dict__.get("wii_draft") or {}
            if kind not in WII_MODES:
                return "error", "There's no such game", 0, "no"
            lang = old.get("lang") or ((race or {}).get("lang") if (race or {}).get("lang") in WII_LANGS else "en")
            draft = dict({"start": "", "target": "", "stops": [], "in_order": False, "mode": "time", "list": [], "spare": [], "hunt_limit": 600,
                          "turn_limit": 300, "card_limit": 0, "see_state": False, "show_target": False}, **WII_PRESETS["easy"])
            draft.update(old, kind=kind, lang=lang)
            me.wii_draft = draft
            return self.wii_rolled(me, fresh=False)

        def wii_rolled(self, me, fresh=True, word="ok"):
            """Fills in what the game needs and hasn't got, or all of it anew."""
            d = me.wii_draft
            try:
                if fresh or len(d["spare"]) < 6:
                    d["spare"] = wii_articles(d["lang"], (), d["ban_hubs"], 45)
                if fresh:
                    d["start"] = d["target"] = ""
                    d["list"] = []
                for end in ("start", "target"):
                    if not d[end] and d["spare"]:
                        d[end] = d["spare"].pop()
                if d["kind"] == "scavenger" and len(d["list"]) < WII_HUNT:
                    more = [t for t in d["spare"] if norm_name(t) not in {norm_name(x) for x in d["list"] + [d["start"]]}]
                    d["list"] = (d["list"] + more)[:WII_HUNT]
                    d["spare"] = [t for t in d["spare"] if t not in d["list"]]
            except (OSError, ValueError, KeyError):
                return word, "Wikipedia isn't answering. Try to roll again", 0, "no", self.wii_setup(me)
            return word, "", 0, "whoosh" if fresh else "yes", self.wii_setup(me)

        def wii_setup(self, me):
            """The game as it stands, and everything about it that can be changed."""
            t, d = self.wii_tile, me.wii_draft
            name, _, art, tone = WII_MODES[d["kind"]]
            kind, minutes = d["kind"], lambda n: "%d minutes" % (n // 60) if n else "No limit"
            out = "<h1>%s</h1>" % name + t("button", "Start the game", look={"icon": "play", "tone": "good"}, what="launch")
            with state.lock:
                here = [p for p in state.locals.values() if p.alive() and p is not me]
                ready = sum(p.ready for p in here)
            if here:
                out += t("row", "%d of %d ready" % (ready, len(here)), pills=[("+" if p.ready else "") + p.name for p in here], look={"icon": "ready"})
            if kind != "lost":
                out += t("row", d["start"] or "Pick a start", "Where everyone starts", look={"icon": "run", "tone": "easy", "n": "Change"}, what="pick", **{"for": "start"})
            if kind == "advanced":
                for i, stop in enumerate(d["stops"]):
                    out += t("row", stop, "Stop %d" % (i + 1) + ("" if d["in_order"] else ", whenever they like"),
                             look={"icon": "place", "tone": "powerful", "n": "Remove"}, what="unstop", i=i)
            if kind not in NO_TARGET:
                out += t("row", d["target"] or "Pick a target", "Where they have to get to", look={"art": "target", "tone": "easy", "n": "Change"},
                         what="pick", **{"for": "target"})
            if kind == "scavenger":
                out += t("row", "%d articles to find" % len(d["list"]), pills=d["list"], look={"icon": "list"})
            out += t("button", "Roll the dice", look={"icon": "random"}, what="roll")
            if kind == "advanced":
                if len(d["stops"]) < WII_STOPS:
                    out += t("button", "Add a stop", look={"icon": "place"}, what="pick", **{"for": "stop"})
                if len(d["stops"]) > 1:
                    out += t("toggle", "Stops in this order", lit=d["in_order"], look={"icon": "list"}, what="rule", k="in_order")
                out += "<h3>Who wins?</h3>" + t("button", "Fastest", lit=d["mode"] == "time", look={"icon": "timer"}, what="wins", mode="time") + \
                    t("button", "Fewest clicks", lit=d["mode"] == "clicks", look={"icon": "star"}, what="wins", mode="clicks")
            step = lambda k, title, value, icon: t("row", title, value, look={"icon": icon, "n": "Change"}, what="cycle", k=k)
            switch = lambda k: t("toggle", *WII_SWITCHES[k][:2], lit=d[k], look={"icon": WII_SWITCHES[k][2]}, what="rule", k=k)
            if kind == "rabbit":
                out += "<h3>The hunt</h3>" + step("turn_limit", "For each rabbit", minutes(d["turn_limit"]), "wait") + switch("show_target")
            if kind == "foul":
                out += "<h3>The cards</h3>" + step("card_limit", "On one player at once", "At most %d cards" % d["card_limit"] if d["card_limit"] else "Any number of cards", "hidden") + \
                    switch("see_state")
            out += "<h3>How hard?</h3>" + "".join(t("button", k.capitalize(), lit=all(d[x] == v for x, v in rules.items()), look={"icon": icon}, what="preset", k=k)
                                                  for (k, rules), icon in zip(WII_PRESETS.items(), ("down", "people", "up")))
            limit = "hunt_limit" if kind == "scavenger" else "time_limit"
            out += step(limit, "Time limit", minutes(d[limit]), "wait")
            out += "".join(switch(k) for k in ("allow_back", "allow_find", "show_positions", "allow_peek", "ban_hubs", "allow_tables", "handicap")
                           # Neither has a target to open, and a rabbit has to be seen.
                           if not (k == "allow_peek" and kind in NO_TARGET) and not (kind == "rabbit" and k in ("show_positions", "handicap")))
            out += step("toc", "Contents", ("Off", "Main sections", "Sections and subsections", "Everything")[d["toc"]], "list")
            out += t("row", "Language", WII_LANGS[d["lang"]], look={"icon": "info", "n": "Change"}, what="langs")
            return out + t("button", "Another game", look={"icon": "back"}, what="modes")

        def wii_do_setup(self, q, me, race):
            """The same again, for the menu to be up to date."""
            return self.wii_do_make(q, me, race)

        def wii_made(self, me, sound="click", note=""):
            me.wii_making = now()
            return "stay", note, 0, sound, self.wii_setup(me)

        def wii_drafted(self, me):
            return me.__dict__.get("wii_draft")

        def wii_do_roll(self, q, me, race):
            return self.wii_rolled(me, word="stay") if self.wii_drafted(me) else self.wii_do_modes(q, me, race)

        def wii_do_rule(self, q, me, race):
            d, k = self.wii_drafted(me), q.get("k")
            if not d or k != "in_order" and k not in WII_SWITCHES:
                return "error", "There's no such rule", 0, "no"
            d[k] = not d[k]
            return self.wii_made(me)

        def wii_do_cycle(self, q, me, race):
            d, k = self.wii_drafted(me), q.get("k")
            if not d or k not in WII_CYCLES:
                return "error", "There's no such rule", 0, "no"
            steps = WII_CYCLES[k]
            d[k] = steps[(steps.index(d[k]) + 1) % len(steps)] if d[k] in steps else steps[0]
            return self.wii_made(me)

        def wii_do_preset(self, q, me, race):
            d = self.wii_drafted(me)
            if not d or q.get("k") not in WII_PRESETS:
                return "error", "There's no such rule", 0, "no"
            d.update(WII_PRESETS[q["k"]])
            return self.wii_made(me)

        def wii_do_wins(self, q, me, race):
            d = self.wii_drafted(me)
            if not d:
                return self.wii_do_modes(q, me, race)
            d["mode"] = "clicks" if q.get("mode") == "clicks" else "time"
            return self.wii_made(me)

        def wii_do_unstop(self, q, me, race):
            d, i = self.wii_drafted(me), q.get("i", "")
            if d and i.isdigit() and int(i) < len(d["stops"]):
                del d["stops"][int(i)]
            return self.wii_made(me) if d else self.wii_do_modes(q, me, race)

        def wii_do_langs(self, q, me, race):
            d = self.wii_drafted(me)
            if not d:
                return self.wii_do_modes(q, me, race)
            me.wii_making = now()
            return "<h1>Which Wikipedia?</h1>" + "".join(self.wii_tile("button", name, lit=k == d["lang"], what="lang", k=k) for k, name in WII_LANGS.items())

        def wii_do_lang(self, q, me, race):
            d = self.wii_drafted(me)
            if not d or q.get("k") not in WII_LANGS:
                return "error", "There's no such language", 0, "no"
            if q["k"] != d["lang"]:
                d.update(lang=q["k"], stops=[], spare=[])       # their articles have other names there
                return self.wii_rolled(me)
            return self.wii_made(me)

        def wii_do_pick(self, q, me, race, found=None):
            """Choosing an article: some to pick from, what was searched for, or a die."""
            d, end = self.wii_drafted(me), q.get("for")
            if not d or end not in ("start", "target", "stop"):
                return self.wii_do_modes(q, me, race)
            me.wii_making = now()
            t = self.wii_tile
            out = "<h1>%s</h1>" % {"start": "Where from?", "target": "Where to?", "stop": "By way of?"}[end]
            out += t("button", "Search", rel="*keys title " + end, look={"icon": "search", "tone": "main"}) + \
                t("button", "Surprise me", look={"icon": "random"}, what="set", page=random.choice(d["spare"]) if d["spare"] else "", **{"for": end})
            if found is None:
                out += "<h3>Some ideas</h3>" if d["spare"] else ""
                found = d["spare"][:10]
            elif found:
                out += "<h3>Found for \u201c%s\u201d</h3>" % html.escape(q.get("q", ""))
            else:
                out += t("row", "Nothing found", "for \u201c%s\u201d" % q.get("q", ""), look={"icon": "info"})
            return out + "".join(t("row", title, look={"icon": "place"}, what="set", page=title, **{"for": end}) for title in found)

        def wii_do_search(self, q, me, race):
            d = self.wii_drafted(me)
            if not d:
                return self.wii_do_modes(q, me, race)
            try:
                found = ask_wikipedia(d["lang"], action="opensearch", search=q.get("q", ""), limit="12", namespace="0")[1] if q.get("q", "").strip() else []
            except (OSError, ValueError, KeyError, IndexError):
                return "error", "Wikipedia isn't answering. Try that again", 0, "no", self.wii_do_pick(q, me, race)
            return self.wii_do_pick(q, me, race, found)

        def wii_do_set(self, q, me, race):
            d, end = self.wii_drafted(me), q.get("for")
            if not d or end not in ("start", "target", "stop"):
                return self.wii_do_modes(q, me, race)
            try:
                title = wii_canonical(q["page"], d["lang"]) if q.get("page") else None
            except (OSError, ValueError, KeyError):
                return "error", "Wikipedia isn't answering. Try that again", 0, "no", self.wii_do_pick(q, me, race)
            if not title:
                return "error", "Wikipedia has no such article", 0, "no", self.wii_do_pick(q, me, race)
            others = [d[x] for x in ("start", "target") if x != end and not (d["kind"] == "lost" and x == "start")] + d["stops"] * (d["kind"] == "advanced")
            if norm_name(title) in map(norm_name, others):
                return "error", title + " is on the way already", 0, "no", self.wii_do_pick(q, me, race)
            if end == "stop":
                d["stops"] = (d["stops"] + [title])[:WII_STOPS]
            else:
                d[end] = title
            d["list"] = [x for x in d["list"] if norm_name(x) != norm_name(d["start"])]
            d["spare"] = [x for x in d["spare"] if norm_name(x) != norm_name(title)]
            me.wii_making = now()
            return self.wii_rolled(me, fresh=False)

        def wii_do_launch(self, q, me, race):
            """Starts it, for everybody on the server."""
            d = self.wii_drafted(me)
            if not d:
                return self.wii_do_modes(q, me, race)
            no = lambda why: ("stay", why, 0, "no", self.wii_setup(me))
            with state.lock:
                if state.race_live(state.active_race()):
                    return no("A race is still on. Wait for the last one to finish")
                alone = len([p for p in state.locals.values() if p.alive()]) + len(state.peers) < 2
            kind, lang = d["kind"], d["lang"]
            if kind == "rabbit" and alone:
                return no("A rabbit needs somebody to run from")
            if kind != "lost" and not d["start"] or kind not in NO_TARGET and not d["target"]:
                return no("Pick where it starts and where it ends")
            stops = d["stops"] if kind == "advanced" else []
            if kind not in NO_TARGET + ("lost",) and norm_name(d["start"]) == norm_name(d["target"]):
                return no("The start and the target are the same article")
            body = {k: d[k] for k in WII_PRESETS["easy"]}
            body.update(kind=kind, lang=lang, start="" if kind == "lost" else d["start"], target="" if kind in NO_TARGET else d["target"], lost=kind == "lost",
                        checkpoints=stops, checkpoint_slots=[i + 1 if d["in_order"] else 0 for i in range(len(stops))],
                        mode=d["mode"] if kind == "advanced" else "time", turn_limit=d["turn_limit"], show_target=d["show_target"],
                        card_limit=d["card_limit"], see_state=d["see_state"])
            if kind == "scavenger":
                body.update(time_limit=d["hunt_limit"], list=d["list"])
                if d["ban_hubs"]:
                    try:
                        # The rule may be newer than the list: topped up, as in a browser.
                        body["list"] = [x for x in d["list"] + d["spare"] if norm_name(x) not in hub_titles(lang) | {norm_name(d["start"])}][:WII_HUNT]
                    except (OSError, ValueError, KeyError):
                        pass
                if len(body["list"]) < 10:
                    return no("Too few articles on the list. Roll the dice")
            try:
                if kind == "lost":
                    body["starts"] = wii_articles(lang, [d["target"]], d["ban_hubs"], 12)
                    if len(body["starts"]) < 2:
                        return no("Couldn't find starting pages. Try again")
                elif kind == "rabbit":
                    body["targets"] = wii_articles(lang, [d["start"]], d["ban_hubs"], 40)
                    if len(body["targets"]) < 10:
                        return no("Too few articles in that language for a rabbit")
            except (OSError, ValueError, KeyError):
                return no("Wikipedia isn't answering. Try again")
            if kind == "foul":
                # For a New target, and for the bounties. The race goes ahead
                # without them, as it does from a browser.
                try:
                    some = wii_articles(lang, [d["start"], d["target"]], d["ban_hubs"], 40)
                    about = ask_wikipedia(lang, action="query", titles="|".join(some[20:]), prop="description").get("query", {}).get("pages", [])
                    body.update(targets=some[:20], bounties=[{"title": x["title"], "hint": x["description"]} for x in about if x.get("description")])
                except (OSError, ValueError, KeyError):
                    pass
            try:
                said = self.act_start_race(body, me)
            except ValueError as e:
                return no(str(e).capitalize())
            if not said["ok"]:
                return no(said["error"])
            me.wii_making = 0
            # The next one starts from this one's rules, but not its route.
            d.update(start="", target="", list=[])
            return "ok", "", 0, "yes"

        def wii_do_timeup(self, q, me, race):
            """The clock ran out: that is how a scavenger hunt is meant to end, and
            how any other race is lost."""
            body = {"race_id": q.get("race"), "elapsed": float(q.get("elapsed") or 0)}
            if race and race.get("list"):
                self.act_finish(dict(body, elapsed=max(body["elapsed"], race["time_limit"])), me)
            else:
                self.act_give_up(body, me)
            return "ok", "Time's up", 0, "alarm"

        def wii_do_quit(self, q, me, race):
            self.act_give_up({"race_id": q.get("race"), "elapsed": float(q.get("elapsed") or 0)}, me)
            return "ok", ""

        def wii_do_view(self, q, me, race):
            self.act_view({"race_id": q.get("race"), "theme": q.get("theme"), "w": int(q.get("w") or 0), "h": int(q.get("h") or 0)}, me)
            f = self.wii_foul(race, me)
            for h in list(f["hits"]) if f else []:
                if h["card"] == "colours" and h.get("scheme") != q.get("theme"):
                    self.act_foul({"do": "done", "id": h["id"]}, me)        # switched back
            return "ok", ""

        def wii_do_who(self, q, me, race):
            """Everyone else: where they are and what is on them."""
            with state.lock:
                if not race:
                    return "<h1>Players</h1><p>No race yet.</p>"
                scores, out = rabbit_scores(race) if race["kind"] == "rabbit" else {}, "<h1>Players</h1>"
                people = [p for p in state.everyone(race, but=self.session_id()) if p["in_this_race"] or p["out"]]
                shown, near = race.get("show_positions") is not False, None
                for p in people:
                    done = p["finished"] or p["gave_up"]
                    r = race.get("rabbit") or {}
                    rabbit, look = r.get("id") == p["id"], {"color": p["color"].lstrip("#")}
                    if p["finished"]:
                        line = "Finished" if no_target(race) else "Got there in %d:%02d" % divmod(int(p["elapsed"] or 0), 60)
                        look.update(art="flag", tone="defence")
                    elif p["gave_up"]:
                        line = "Gave up"
                        look["art"] = "white"
                    elif p.get("cloaked"):
                        line = "Out of sight"
                        look["art"] = "cloak"
                    elif not p["article"]:
                        line = "About to start"
                    else:
                        line = "On " + p["article"] if shown or rabbit else "Racing"
                        if rabbit:
                            look.update(art="rabbit", tone="powerful")
                        near = not no_target(race) and (shown or race["kind"] == "foul") and \
                            wii_near(p["article"], race["target"], self.wii_rules(race))
                    pills = ["+One click away!"] if near and not done else []
                    near = None
                    look["n"] = "%d of %d" % (p["found_n"], len(race["list"])) if race.get("list") else \
                        "%d points" % scores.get(p["id"], {}).get("points", 0) if race["kind"] == "rabbit" else \
                        "%d click%s" % (p["clicks"], "" if p["clicks"] == 1 else "s")
                    stops = race_checkpoints(race)
                    if stops and race["kind"] != "foul":
                        pills.append("%d of %d stops" % (p["cp_done"], len(stops)))
                    pills += ["-" + FOUL_NAMES[h["card"]] for h in p.get("hits") or []]
                    if p.get("coins") is not None:
                        pills.append("$%d coins" % p["coins"])
                    pills += ["Holds " + FOUL_NAMES[c] for c in p.get("hand") or []]
                    out += self.wii_tile("player", p["name"], line, pills=pills, look=look)
                    if not done and not p["out"] and self.wii_gone(p["id"]):
                        mine = me.id in (p.get("out_votes") or [])
                        out += self.wii_tile("button", "They are still here after all" if mine else "They have left, don't wait",
                                             look={"icon": "wait"}, what="out", id=p["id"])
                return out if people else out + self.wii_tile("row", "Nobody else", "is in this race. Start one with a friend!", look={"icon": "people"})

        @staticmethod
        def wii_gone(pid):
            """Quiet for a while, and not just a Wii, which never keeps a line open."""
            p = next((q for q in state.locals.values() if q.id == pid), None)
            return bool(p) and now() - p.last_seen > 20

        def wii_do_out(self, q, me, race):
            said = self.act_vote_out({"id": q.get("id")}, me)
            return self.wii_do_who(q, me, race) if said["ok"] else ("error", "They aren't racing", 0, "no")

        def wii_do_race(self, q, me, race):
            """The goal, what there is to find, the rules, and the vote on the target."""
            t = self.wii_tile
            with state.lock:
                if not race:
                    return "<h1>This race</h1>" + t("row", "No race yet", look={"icon": "flag"})
                run, f, kind = self.wii_run(race, me), self.wii_foul(race, me), race["kind"]
                out = "<h1>This race</h1>" + t("row", self.wii_goal(race, me, run), "From " + race["start"] if race.get("start") else "",
                                               look={"art": "rabbit" if kind == "rabbit" else "map" if race.get("list") else "target", "tone": "easy"})
                if race.get("list"):
                    have = {norm_name(x["title"]) for x in run.get("found") or []}
                    todo = [x for x in race["list"] if norm_name(x) not in have]
                    out += t("row", "Still to find", pills=todo, look={"icon": "search"})
                    if have:
                        out += t("row", "Found", pills=["+" + x for x in race["list"] if x not in todo], look={"icon": "ready", "tone": "defence"})
                if f:
                    for x in state.foul.bounties:
                        out += t("row", x["hint"], x["by"] + " found it" if x["by"] else "A bounty: 5 coins for the first to land on it",
                                 off=x["by"], look={"icon": "coin", "tone": "powerful"})
                if not no_target(race) and race.get("allow_peek", True):
                    if race.get("peek"):
                        out += t("row", "Read the target page", "Everybody agreed to open it", look={"art": "book", "tone": "good"}, what="target")
                    else:
                        people = state.peek_participants(race)
                        yes = sum(v == "yes" for _, _, v in people)
                        out += t("row", "Open the target page?", "Everyone may read it if everyone agrees", look={"icon": "vote", "n": "%d of %d" % (yes, len(people))}) + \
                            (t("button", "Take my yes back", look={"icon": "back"}, what="vote", value="") if me.peek_vote == "yes" else
                             t("button", "Yes, open it", look={"icon": "yes", "tone": "good"}, what="vote", value="yes") +
                             t("button", "No", look={"icon": "close"}, what="vote", value="no"))
                stops, limit = race_checkpoints(race), race.get("time_limit")
                rules = [
                    "Everyone started somewhere different" if race.get("lost") else "",
                    "Most found wins" if race.get("list") else "Most points wins" if kind == "rabbit" else
                    "Fewest clicks wins" if race.get("mode") == "clicks" else "Fastest time wins",
                    "%d minutes at most" % round(limit / 60) if limit else "",
                    "%d minutes for each rabbit" % round(race["turn_limit"] / 60) if kind == "rabbit" else "",
                    *(["Via " + x for x in stops] + ["Stops in order"] * any(checkpoint_slots(race)) if stops and kind != "foul" else []),
                    "At most %d cards on one player" % race["card_limit"] if race.get("card_limit") else "",
                    "The target was %s to begin with" % race["was"] if race.get("was") else "",
                    "-Hub pages are off-limits" if race.get("ban_hubs") else "",
                    "-Positions are hidden" if race.get("show_positions") is False else "",
                    "-No going back" if race.get("allow_back") is False else "-Going back costs seconds" if kind == "foul" else "+Going back is free",
                    "-No finding words" if race.get("allow_find") is False else "+Finding words is allowed",
                    "+Tables of links are in" if race.get("allow_tables") else ""]
                return out + t("row", "The rules", pills=[r for r in rules if r], look={"icon": "info"})

        def wii_do_vote(self, q, me, race):
            self.act_peek_vote({"value": q.get("value") or None}, me)
            return self.wii_do_race(q, me, race)

        def wii_do_target(self, q, me, race):
            if not race or not race.get("peek"):
                return "error", "It isn't open", 0, "no"
            try:
                title, text = wii_article(race["target"], *self.wii_rules(race))
            except (OSError, ValueError, KeyError):
                return "error", "Wikipedia didn't give us that page", 0, "no"
            # To be read, not to be clicked.
            return "article", "", 0, "", "<h1>%s</h1>" % html.escape(title) + WII_LINK.sub(lambda m: m[2], text)

        def wii_hand(self, race, me):
            """This player's cards as a browser gets them, or nothing."""
            f = state.foul
            return f.view(state.field(race), me.id) if f and race and f.race is race else None

        def wii_do_cards(self, q, me, race):
            t = self.wii_tile
            with state.lock:
                hand = self.wii_hand(race, me)
            if not hand:
                return "error", "There are no cards in this race", 0, "no"
            coins = lambda n: "%d coin%s" % (n, "" if n == 1 else "s")
            out = "<h1>Your cards \u00b7 %s</h1>" % coins(hand["coins"])
            if hand["trap"]:
                out += t("row", FOUL_NAMES[hand["trap"]] + " is set", "Until you click on", look={"art": hand["trap"], "tone": "defence"})
            if hand["cloak"]:
                out += t("row", "Nobody can see you", "For another %d seconds" % (hand["cloak"] + 1), look={"art": "cloak", "tone": "defence"})
            out += "".join(t("card", FOUL_NAMES[h["card"]], WII_CARDS[h["card"]], look={
                "art": h["card"], "tone": "defence" if h["card"] == "robin" else h["group"],
                "n": "Stolen, for everyone" if h.get("table") else "Stolen" if h.get("stolen") else h["group"].capitalize()},
                what="card", id=h["id"]) for h in hand["hand"])
            out += "" if hand["hand"] else t("row", "You have played them all", look={"icon": "ready"})
            sold = lambda group: "".join(t("card", FOUL_NAMES[x["card"]], WII_CARDS[x["card"]], off=x.get("no") or x["price"] > hand["coins"],
                look={"art": x["card"], "tone": group, "n": "Locked" if x.get("no") else coins(x["price"])},
                what="card", buy=x["card"]) for x in hand["shop"] if FOUL_GROUP[x["card"]] == group)
            out += "<h2>The shop</h2>" + sold("powerful")
            safe = sold("defence")
            # A card has no room to say why it can't be bought.
            has = next((h["card"] for h in hand["hand"] if FOUL_GROUP[h["card"]] == "defence"), None)
            if safe:
                out += "<h3>To defend yourself</h3>" + (t("row", "One defence card at a time", "Play or sell your %s, and you can buy another" % FOUL_NAMES[has],
                                                          look={"icon": "info", "tone": "defence"}) if has else "")
            return out + safe

        def wii_do_card(self, q, me, race):
            """One card: what it does, and whom it can be played on."""
            t = self.wii_tile
            with state.lock:
                hand = self.wii_hand(race, me)
                people = [p for p in state.everyone(race, but=self.session_id()) if p["in_this_race"] and p["article"] and
                          not p["finished"] and not p["gave_up"] and not p.get("cloaked")] if hand else []
            held = next((h for h in hand["hand"] if h["id"] == q.get("id")), None) if hand else None
            offer = next((x for x in hand["shop"] if x["card"] == q.get("buy")), None) if hand else None
            if not held and not offer:
                return self.wii_do_cards(q, me, race)
            card = (held or offer)["card"]
            out = t("row", FOUL_NAMES[card], WII_CARDS[card], look={"art": card, "tone": FOUL_GROUP[card], "n": FOUL_GROUP[card].capitalize()})
            if q.get("on") and card == "colours":
                on = next((p for p in people if p["id"] == q["on"]), {})
                out += "<h3>Which colours?</h3>" + "".join(t("button", name, look={"icon": "palette"}, what="play", id=held["id"], on=q["on"], scheme=k)
                               for k, name in WII_SCHEMES.items() if k != (on.get("view") or {}).get("theme"))
            elif offer:
                out += t("button", "Buy it for %d coins" % offer["price"], look={"icon": "coin", "tone": "main"}, what="play", buy=card)
            elif FOUL_GROUP[card] in ("defence", "powerful") or card in ("bluff", "close", "robin"):
                out += t("button", "Play it", look={"icon": "play", "tone": "main"}, what="play", id=held["id"])
            else:
                # A tomato is aimed with the pointer first, and a scheme picked.
                ask = lambda on: dict(what="card" if card == "colours" else "play", id=held["id"], on=on, **({"aim": 1} if card == "tomato" else {}))
                out += "<h3>On whom?</h3>"
                for p in people if not held.get("table") else []:
                    no = (held.get("no") or {}).get(p["id"])
                    out += t("player", p["name"], no or "On " + p["article"], off=no, look={"color": p["color"].lstrip("#")}, **ask(p["id"]))
                if held.get("price") is not None:
                    out += t("row", "Everyone", "The whole table at once", off=held["price"] > hand["coins"],
                             look={"icon": "people", "tone": "powerful", "n": "%d coins" % held["price"] if held["price"] else "Free"}, **ask("all"))
                out += "" if people or held.get("table") else t("row", "Nobody to play it on right now", look={"icon": "people"})
            if held and held.get("sells") is not None:
                out += t("button", "Sell it for %d" % held["sells"], look={"icon": "coin"}, what="sell", id=held["id"])
            return out + t("button", "Back", look={"icon": "back"}, what="cards")

        def wii_do_sell(self, q, me, race):
            said = self.act_foul({"do": "sell", "id": q.get("id")}, me)
            return self.wii_do_cards(q, me, race) if said["ok"] else ("error", said["error"], 0, "no")

        def wii_do_play(self, q, me, race):
            with state.lock:
                hand, run = self.wii_hand(race, me), self.wii_run(race, me)
            if not hand:
                return "error", "There are no cards in this race", 0, "no"
            card = q.get("buy") or next((h["card"] for h in hand["hand"] if h["id"] == q.get("id")), "")
            ask = {k: q[k] for k in ("id", "on", "scheme", "x", "y") if k in q}
            ask.update({"do": "buy", "card": card} if q.get("buy") else {"do": "play"})
            near, rules = None, self.wii_rules(race)
            try:
                if card == "close":
                    near = norm_name(race["target"]) in map(norm_name, wii_links(run["article"], rules))
                if card == "bluff":
                    ask["page"] = self.wii_bluff(race, rules)
            except (OSError, ValueError, KeyError):
                return "error", "Wikipedia isn't answering, so you still have the card", 0, "no"
            said = self.act_foul(ask, me)
            if not said["ok"]:
                return "error", said["error"], 0, "no"
            name = FOUL_NAMES.get(card, "It")
            note = name + " is in your hand" if q.get("buy") and FOUL_GROUP[card] == "defence" else \
                ("Yes: this page links to " if near else "No: this page doesn't link to ") + race["target"] if card == "close" else \
                f"Everyone thinks you're on {ask['page']}, until you click on" if card == "bluff" else \
                name + " is set until you click on" if card in FOUL_TRAPS else \
                name + ": nobody can see you for a minute" if card == "cloak" else "All clear" if card == "antidote" else ""
            return "ok", note, 0, "throw" if card in WII_DID else "yes"

        def wii_bluff(self, race, rules):
            """An article that really does link to the target, checked the way "one
            click away" is, so the others' screens agree."""
            d = ask_wikipedia(rules[0], action="query", titles=race["target"], prop="linkshere", lhnamespace="0",
                              lhshow="!redirect", lhlimit="100")
            some = [x["title"] for p in d["query"]["pages"] for x in p.get("linkshere", [])]
            random.shuffle(some)
            for title in some[:6]:
                if norm_name(race["target"]) in map(norm_name, wii_links(title, rules)):
                    return title
            raise ValueError("no page to bluff with")

        def wii_do_coin(self, q, me, race):
            """The coin under a word."""
            said = self.act_foul({"do": "claim", "what": "hidden", "page": self.wii_run(race, me).get("article")}, me)
            return ("ok", "A hidden coin: 2 coins", 0, "coin") if said["ok"] else ("error", said["error"], 0, "")

        def wii_do_quiz(self, q, me, race):
            if not race:
                return "error", "That race is over", 0, "no"
            kept, key = self.wii_memory(race, me), norm_name(q.get("page"))
            if key in kept["quiz"]:
                return "error", "You've had that one", 0, "no"
            kept["quiz"].add(key)
            if str(page_seed(q.get("year"), q.get("page") or "", "q")) != q.get("right"):
                return "ok", "No, that wasn't it", 0, "no"
            said = self.act_foul({"do": "claim", "what": "quiz", "page": q.get("page")}, me)
            return ("ok", "Right: 2 coins", 0, "coin") if said["ok"] else ("error", said["error"], 0, "no")

        def wii_do_cover(self, q, me, race, note="", sound=""):
            """What is lying over this player's article, and how to be rid of it."""
            t = self.wii_tile
            with state.lock:
                f = self.wii_foul(race, me)
                hit = next((h for h in f["hits"] if h["card"] in FOUL_COVERS), None) if f else None
                if not hit:
                    return "ok", note, 0, sound
                kept = self.wii_memory(race, me)
                if kept["cover"].get("id") != hit["id"]:
                    kept["cover"] = {"id": hit["id"], "on": set(range(6)), "left": 2, "picked": set(), "want": ""}
                c, card = kept["cover"], hit["card"]
                if card == "captcha" and not c["want"]:
                    c["want"] = random.choice(list(WII_THINGS))
                    right = random.sample(WII_THINGS[c["want"]], random.randint(2, 4))
                    rest = [x for k, v in WII_THINGS.items() if k != c["want"] for x in v]
                    c["tiles"], c["right"], c["picked"] = right + random.sample(rest, 9 - len(right)), set(right), set()
                    random.shuffle(c["tiles"])
                coins = f["coins"]
            if card == "cookie":
                text = "<h1>We value your privacy</h1><p>That is why there are six of these.</p>" + "".join(
                    t("toggle", name, lit=i in c["on"], look={"art": "cookie"} if i == 5 else {}, what="cookie", i=i) for i, name in enumerate(WII_COOKIES)) + \
                    t("button", "Save my choices", what="cookies") + t("button", "Accept all", look={"tone": "main"}, what="cookies", all=1)
            elif card == "captcha":
                text = "<h1>Pick every %s</h1><p>%s</p>" % (c["want"], "Just checking you're a person." if c["left"] == 2 else "One more to be sure.") + \
                    "".join(t("pick", x, lit=x in c["picked"], look={"art": x}, what="tile", t=x) for x in c["tiles"]) + \
                    t("button", "Check", look={"icon": "yes", "tone": "main"}, what="check")
            else:
                text = "<h1>%s has your article</h1>" % html.escape(hit["by_name"]) + \
                    t("row", "Pay up", "Or get it back for free in %d seconds" % (max(0, hit["until"] - now()) + 1), look={"art": "ransom", "tone": "bad"}) + \
                    t("button", "Pay %d of your %d coins" % (FOUL_RANSOM, coins) if coins >= FOUL_RANSOM else "You only have %d coins" % coins,
                      off=coins < FOUL_RANSOM, look={"icon": "coin", "tone": "main"}, what="pay")
            return "ok", note, 0, sound, text

        def wii_covered(self, race, me, card):
            """What the player has picked so far on the cover that is on them."""
            f = self.wii_foul(race, me)
            hit = next((h for h in f["hits"] if h["card"] == card), None) if f else None
            c = self.wii_memory(race, me)["cover"] if hit else {}
            return c if c.get("id") == (hit or {}).get("id", "") else None

        def wii_do_cookie(self, q, me, race):
            c = self.wii_covered(race, me, "cookie")
            if c and q.get("i", "").isdigit():
                c["on"] ^= {int(q["i"])}
            return self.wii_do_cover(q, me, race, sound="click")

        def wii_do_cookies(self, q, me, race):
            c = self.wii_covered(race, me, "cookie")
            if not c:
                return "ok", ""
            n = 6 if q.get("all") else len(c["on"])
            secs = round(n * 20 / 6)
            self.act_foul({"do": "done", "id": c["id"]}, me)
            return "ok", f"{n} cookies left on: that cost you {secs} seconds" if secs else "No cookies, no charge", secs, "no" if secs else "yes"

        def wii_do_tile(self, q, me, race):
            c = self.wii_covered(race, me, "captcha")
            if c and q.get("t") in c.get("tiles", ()):
                c["picked"] ^= {q["t"]}
            return self.wii_do_cover(q, me, race, sound="click")

        def wii_do_check(self, q, me, race):
            c = self.wii_covered(race, me, "captcha")
            if not c or not c["want"]:
                return self.wii_do_cover(q, me, race)
            right = c["picked"] == c["right"]
            c["left"] -= right
            c["want"] = ""
            if c["left"] <= 0:
                self.act_foul({"do": "done", "id": c["id"]}, me)
                return "ok", "You're a person", 0, "yes"
            return self.wii_do_cover(q, me, race, "" if right else "Not quite. Try this one.", "yes" if right else "no")

        def wii_do_pay(self, q, me, race):
            c = self.wii_covered(race, me, "ransom")
            said = self.act_foul({"do": "pay", "id": c["id"]}, me) if c else {"ok": True}
            return ("ok", "", 0, "coin") if said["ok"] else ("error", said["error"], 0, "no")

        def do_OPTIONS(self):
            # Preflight for cross-origin POSTs from a Pages-hosted front-end.
            self.send_response(204)
            self._cors()
            self.send_header("Content-Length", "0")
            self.send_header("Access-Control-Max-Age", "86400")
            self.end_headers()

        def do_POST(self):
            if not self.code_ok():
                self._send(403, b"join code required", "text/plain")
                return
            path = self.path.split("?")[0]
            if path == "/api/wii/go":
                self._send(200, self.wii_go().encode("utf-8"), "text/plain; charset=utf-8")
                hub.publish()
                return
            if path == "/api/wii/do":
                self._send(200, self.wii_do().encode("utf-8"), "text/plain; charset=utf-8")
                hub.publish()
                return
            body = self._read_json()
            handlers = {
                "/api/name": self.act_name,
                "/api/start_race": self.act_start_race,
                "/api/progress": self.act_progress,
                "/api/start_page": self.act_start_page,
                "/api/finish": self.act_finish,
                "/api/give_up": self.act_give_up,
                "/api/toggle_opponents": self.act_toggle,
                "/api/ready": self.act_ready,
                "/api/peek_vote": self.act_peek_vote,
                "/api/vote_out": self.act_vote_out,
                "/api/scroll": self.act_scroll,
                "/api/clock": self.act_clock,
                "/api/reset_scores": self.act_reset,
                "/api/score_rules": self.act_score_rules,
                "/api/foul": self.act_foul,
                "/api/view": self.act_view,
            }
            fn = handlers.get(path)
            if not fn:
                self._send(404, b"not found", "text/plain")
                return
            sid = self.session_id()
            with state.lock:
                me = state.player(sid, at_console=self.at_console())
            try:
                result = fn(body, me) or {"ok": True}
            except Exception as e:
                log("action error", path, e)
                self._json({"ok": False, "error": str(e)}, 500)
                return
            # Scroll arrives several times a second and only matters to other
            # peers, so it skips the local fan-out that redraws the whole UI.
            if path not in QUIET_ACTIONS:
                hub.publish()
            self._json(result)

        def stream(self, seated=True):
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Connection", "keep-alive")
            # An HTTP/1.1 body needs explicit framing, and a stream has no
            # length up front - so chunk it, or the browser drops the socket.
            self.send_header("Transfer-Encoding", "chunked")
            # nginx buffers proxied responses by default, which for a stream
            # means the updates arrive in lumps or not at all. It honours this
            # header without needing anything in its config, so the game works
            # behind a reverse proxy as shipped. Others don't buffer anyway.
            self.send_header("X-Accel-Buffering", "no")
            self._cors()
            self.end_headers()
            sid = self.session_id() if seated else None
            snap = (lambda: state.snapshot(sid)) if seated else state.display_snapshot
            sub = hub.subscribe(sid)
            if seated:
                with state.lock:
                    me = state.player(sid, at_console=self.at_console())
                    me.streams += 1
                    me.phone = "Mobi" in (self.headers.get("User-Agent") or "")
            try:
                self._emit(snap())
                while True:
                    changed = sub.wait_for_change(timeout=10.0)
                    with state.lock:
                        p = state.locals.get(sid)
                        if p:
                            p.last_seen = now()
                    if changed:
                        self._emit(snap())
                    else:
                        self._chunk(b": ping\n\n")          # keep the socket warm
            except (BrokenPipeError, ConnectionResetError, OSError):
                pass
            finally:
                hub.unsubscribe(sub)
                with state.lock:
                    p = state.locals.get(sid)
                    if p:
                        p.streams = max(0, p.streams - 1)
                        p.last_seen = now()
                try:
                    self.wfile.write(b"0\r\n\r\n")
                except OSError:
                    pass

        def _chunk(self, data):
            self.wfile.write(b"%x\r\n" % len(data) + data + b"\r\n")
            self.wfile.flush()

        def _emit(self, payload):
            self._chunk(b"data: " + json.dumps(payload).encode() + b"\n\n")

        # -- actions --------------------------------------------------------
        # Every one of these acts on `me`, the player behind this browser.

        def act_name(self, body, me):
            """Take a name. The name is the player, so taking one that has raced
            before means carrying on as that player; a guest's races don't count."""
            name = " ".join((body.get("name") or "").split())[:24]
            guest = bool(body.get("guest"))
            if not name:
                return {"ok": False, "error": "empty"}
            with state.lock:
                # While a race is on, a name already in it can't be taken - you
                # could race under it, or rename into it halfway through.
                race = state.active_race()
                if state.race_live(race):
                    clash = state.name_in_race(name, me, race)
                    if clash:
                        return {"ok": False, "error": "name_in_race", "name": clash}
                me.name = name
                me.guest = guest
                me.named = True
                state.known_names[self.session_id()] = name
                state.bump()
            net.send_hello()
            return {"ok": True, "name": name, "guest": guest}

        @staticmethod
        def for_another_race(body, race, me):
            """A report that names a race is only good for that one. A phone that
            lost its connection sends what it had when it gets back, and by then
            the next race may be on. Nor can anyone report who arrived when this
            one was over."""
            return bool(body.get("race_id")) and body["race_id"] != race["race_id"] or \
                bool((me.run or {}).get("late"))

        def act_start_race(self, body, me):
            start = (body.get("start") or "").strip()
            target = (body.get("target") or "").strip()
            # Lost: nobody shares a start. The browser setting the race up sends
            # a handful of pages, and each player is handed one of their own.
            lost = bool(body.get("lost")) and not no_target(body)
            if no_target(body):
                target = ""
            starts = clean_titles(body.get("starts"), target, 16)
            hunt = clean_titles(body.get("list"), start, 20) if body.get("kind") == "scavenger" else []
            if lost:
                if not target or len(starts) < 2:
                    raise ValueError("a lost race needs a target and some starting pages")
                start = ""
            elif not start:
                raise ValueError("need a start article")
            elif body.get("kind") == "scavenger" and not hunt:
                raise ValueError("a scavenger race needs a list of articles")
            elif not target and not no_target(body):
                raise ValueError("need both a start and a target article")
            targets = [t.strip()[:200] for t in body.get("targets") or [] if isinstance(t, str) and t.strip()][:40]
            if body.get("kind") == "rabbit" and len(targets) < 3:
                raise ValueError("a rabbit needs somewhere to go")
            bounties = [{"title": b["title"].strip()[:200], "hint": b["hint"].strip()[:200]} for b in body.get("bounties") or []
                        if isinstance(b, dict) and isinstance(b.get("title"), str) and isinstance(b.get("hint"), str)
                        and norm_name(b["title"]) not in (norm_name(start), norm_name(target))]
            race = {
                "race_id": uuid.uuid4().hex[:12],
                "start": start,
                "target": target,
                "lost": lost,
                "starts": starts if lost else [],
                # What there is to find, in Scavenger.
                "list": hunt,
                # Which of the games this is, so results and history can
                # say so without re-deriving it from the rules.
                "kind": (body.get("kind") if body.get("kind") in ("classic", "advanced", "lost", "foul") + NO_TARGET
                         else ("lost" if lost else "advanced")),
                "initiator": me.name,
                "created": now(),
                "results": {},
                # Rules travel with the race so everyone plays the same game,
                # rather than each client applying its own local preferences.
                **rules_from(body),
                # Set once everyone still racing has agreed, and never unset.
                "peek": False,
                "handicaps": {},
            }
            with state.lock:
                if race["kind"] == "rabbit":
                    here = [(p.id, p.name) for p in state.locals.values()]
                    here += [(pid, p.get("name", "?")) for pid, p in state.peers.items()]
                    if len(here) < 2:
                        return {"ok": False, "error": "A rabbit needs somebody to run from"}
                    random.shuffle(targets)
                    race.update(host=net.process_id, targets=targets, turns=[], over=False, rv=0)
                    state.rabbit_seen = {}
                    state.new_turn(race, *random.choice(here))
                elif body.get("handicap"):
                    race["handicaps"] = state.compute_handicaps()
                state.foul = None
                if race["kind"] == "foul":
                    race.update(host=net.process_id, plays=[], stop=None, was=None)
                    # Picked here, so whoever set the race up doesn't know which.
                    random.shuffle(bounties)
                    state.foul = Foul(race, targets, bounties[:FOUL_BOUNTIES])
                    here = [(p.id, p.name) for p in state.locals.values()]
                    here += [(pid, p.get("name", "?")) for pid, p in state.peers.items()]
                    state.foul.few = len(here) < 3
                    for pid, name in here:
                        state.foul.seat(pid, name)
                state.races[race["race_id"]] = race
                state.active_race_id = race["race_id"]
                for p in state.locals.values():
                    p.run = None
                    p.ready = False
                    p.peek_vote = None
                    p.out, p.out_votes = False, set()
                state.add_event(f"{me.name} started {race_line(race)}", "race")
                state.bump()
            net.send({"type": "race_start", "race": race,
                      "from": me.id, "name": me.name, "color": me.color})
            return {"ok": True, "race": without_secrets(race, me.id)}

        def act_progress(self, body, me):
            """Browser reports where it is; we relay it to the LAN."""
            with state.lock:
                race = state.active_race()
                if not race:
                    return {"ok": False, "error": "no active race"}
                if self.for_another_race(body, race, me):
                    return {"ok": False, "error": "that race is over"}
                if race.get("over"):
                    return {"ok": False, "error": "that game is over"}
                run = me.run
                if run is None or run.get("race_id") != race["race_id"]:
                    # Joining the race: only one player per name gets to.
                    clash = state.name_in_race(me.name, me, race)
                    if clash:
                        return {"ok": False, "error": "name_in_race", "name": clash}
                    run = {"race_id": race["race_id"], "clicks": 0, "path": [],
                           "times": [], "started_at": now(), "finished": False,
                           "gave_up": False, "done": False, "elapsed": None}
                    me.run = run
                me.out, me.out_votes = False, set()     # a click says they are still here
                run["article"] = body.get("article")
                run["clicks"] = int(body.get("clicks") or 0)
                path = body.get("path")
                if isinstance(path, list):
                    run["path"] = path[-ROUTE_STEPS:]
                # When each step happened, on the same fair clock as `elapsed`.
                # Without this a race can be drawn but never replayed.
                times = body.get("times")
                if isinstance(times, list):
                    run["times"] = [round(float(t or 0), 1) for t in times][-ROUTE_STEPS:]
                run["elapsed"] = float(body.get("elapsed") or 0.0)
                goal = body.get("goal")
                run["goal"] = goal if isinstance(goal, dict) else None
                if race.get("kind") == "foul":
                    self.note_seen(run, body)
                    for k in ("backs", "pulled"):       # so that a reload picks up where it was
                        run[k] = max(run.get(k) or 0, int(body.get(k) or 0))
                    run["jumps"] = [i for i in body.get("jumps") or [] if isinstance(i, int)][:ROUTE_STEPS]
                if race.get("list"):
                    # Apart from the route, which Back takes pages out of, and
                    # added to, so one lost report can't lose a find.
                    run["found"] = found_on_list(race, run.get("found", []) + (body.get("found") or []))
                state.bump()
            net.send_state()
            net.rabbit_step()       # a catch shouldn't wait for the next tick
            net.foul_step()

        @staticmethod
        def note_seen(run, body):
            """Every page somebody has been to, apart from the route, which Back
            takes pages out of: an Extra stop stays made. All of it is sent each
            time, so a lost report loses nothing."""
            told = [norm_name(t) for t in body.get("seen") or [] if isinstance(t, str)]
            run["seen"] = list(dict.fromkeys((run.get("seen") or []) + told + [norm_name(run.get("article"))]))[:ROUTE_STEPS * 2]

        def act_start_page(self, body, me):
            """Where this player begins. In a lost race that's a page of their
            own, handed out the first time they ask and kept on their run, so
            asking again after a reload gives the same answer."""
            with state.lock:
                race = state.active_race()
                if not race:
                    return {"ok": False, "error": "no active race"}
                if not race.get("lost"):
                    return {"ok": True, "start": race.get("start")}
                run = me.run
                if run is None or run.get("race_id") != race["race_id"]:
                    clash = state.name_in_race(me.name, me, race)
                    if clash:
                        return {"ok": False, "error": "name_in_race", "name": clash}
                    run = {"race_id": race["race_id"], "clicks": 0, "path": [],
                           "times": [], "started_at": now(), "finished": False,
                           "gave_up": False, "done": False, "elapsed": None}
                    me.run = run
                if not run.get("start"):
                    run["start"] = state.lost_start(race, me)
                start = run["start"]
                state.bump()
            return {"ok": True, "start": start}

        def act_score_rules(self, body, me):
            # Race setup asks as the rules change, so it can mark what makes
            # the race harder before anyone starts it. Nothing is changed.
            draft = dict(rules_from(body), lost=bool(body.get("lost")), kind=body.get("kind"))
            return {"ok": True, "hard": race_difficulty(draft), "step": HARD_RULE_PERCENT}

        def act_finish(self, body, me):
            return self._record_result(body, me, finished=True)

        def act_give_up(self, body, me):
            return self._record_result(body, me, finished=False)

        def _record_result(self, body, me, finished):
            with state.lock:
                race = state.active_race()
                if not race:
                    return {"ok": False, "error": "no active race"}
                if self.for_another_race(body, race, me):
                    return {"ok": False, "error": "that race is over"}
                mine = me.run if me.run and me.run.get("race_id") == race["race_id"] else {}
                found = found_on_list(race, mine.get("found", []) + (body.get("found") or []))
                # A win has to be earned here, not just claimed. The browser
                # checks too, for a quicker message, but that check is only a
                # courtesy - this one is the rule.
                if race.get("over"):
                    return {"ok": False, "error": "that game is over"}
                if finished and race.get("list") and len(found) < len(race["list"]) and \
                        float(body.get("elapsed") or 0.0) < race["time_limit"] - 1:
                    return {"ok": False, "error": "there's still time on the clock"}
                if finished and race.get("kind") == "rabbit":
                    # With no target an empty route would pass for reaching it.
                    return {"ok": False, "error": "this game ends when the time does"}
                if finished and not no_target(race):
                    claimed = body.get("path")
                    route = claimed if isinstance(claimed, list) else \
                        ((me.run or {}).get("path") or [])
                    skipped = missing_checkpoints(race, route)
                    stop = race.get("stop")
                    if stop and me.run:
                        self.note_seen(me.run, body)
                    if stop and stop["by"] != me.id and norm_name(stop["page"]) not in \
                            {norm_name(t) for t in route} | set((me.run or {}).get("seen") or []):
                        skipped.append(stop["page"])
                    if skipped:
                        return {"ok": False, "error": "checkpoints missed",
                                "missing": skipped}
                    wrong = checkpoints_out_of_order(race, route)
                    if wrong:
                        return {"ok": False, "error": "checkpoints out of order",
                                "wrong": wrong}
                    if norm_name(route[-1] if route else "") != norm_name(race.get("target")):
                        return {"ok": False, "error": "not at the target"}

                # Somebody who never joined can't finish or give up under a name
                # that's already in the race - a give-up would overwrite a win.
                if not (me.run and me.run.get("race_id") == race["race_id"]):
                    clash = state.name_in_race(me.name, me, race)
                    if clash:
                        return {"ok": False, "error": "name_in_race", "name": clash}
                run = me.run or {"clicks": 0, "path": [], "times": [],
                                 "race_id": race["race_id"]}
                run["finished"] = finished
                run["gave_up"] = not finished
                run["done"] = True
                run["elapsed"] = float(body.get("elapsed") or run.get("elapsed") or 0.0)
                run["clicks"] = int(body.get("clicks") or run.get("clicks") or 0)
                if isinstance(body.get("path"), list):
                    run["path"] = body["path"][-ROUTE_STEPS:]
                if isinstance(body.get("times"), list):
                    run["times"] = [round(float(t or 0), 1) for t in body["times"]][-ROUTE_STEPS:]
                me.run = run

                result = result_of(me)
                if race.get("list"):
                    run["found"] = found
                    if finished:      # giving up counts for nothing
                        result.update(found=found, score=len(found),
                                      order=[-len(found), found[-1]["t"] if found else 0, run["clicks"]])
                race.setdefault("results", {})[result_key(result)] = result
                state.add_event(f"{me.name} {result_line(result)}", "finish")
                # Bowing out shrinks the electorate, which can leave the people
                # still going unanimous without anyone casting another vote.
                state.check_peek(race)
                state.bump()

            net.send({"type": "result", "race_id": race["race_id"],
                      "result": result, "race": {k: v for k, v in race.items() if k != "results"},
                      "from": me.id, "name": me.name})
            net.send_state()
            net.rabbit_step()
            net.foul_step()
            save_history(state)
            return {"ok": True, "result": result}

        def act_toggle(self, body, me):
            with state.lock:
                me.show_opponents = bool(body.get("value"))
                state.bump()

        def act_scroll(self, body, me):
            try:
                value = float(body.get("value") or 0.0)
            except (TypeError, ValueError):
                return {"ok": False}
            with state.lock:
                if me.run:
                    me.run["scroll"] = min(1.0, max(0.0, value))
            return {"ok": True}

        def act_view(self, body, me):
            """What the others need to know of a player's screen in Foul play:
            its shape, to aim a tomato at, its colours, and where along it
            their light is."""
            with state.lock:
                run = me.run
                if not run or run.get("race_id") != body.get("race_id"):
                    return {"ok": False}
                view = run.setdefault("view", {})
                if body.get("theme") in FOUL_THEMES:
                    view["theme"] = body["theme"]
                for k, most in (("w", 9999), ("h", 9999), ("x", 1)):
                    if isinstance(body.get(k), (int, float)):
                        view[k] = min(most, max(0, round(body[k], 2)))

        def act_foul(self, body, me):
            """Play, buy, sell or deal with a card."""
            with state.lock:
                race, foul = state.active_race(), state.foul
                if not race or race.get("kind") != "foul" or not foul or foul.race is not race:
                    return {"ok": False, "error": "There are no cards in this race"}
                if self.for_another_race(body, race, me) or (me.run or {}).get("race_id") != race["race_id"]:
                    return {"ok": False, "error": "You can only do that while you're racing"}
                ask = {k: body[k] for k in ("do", "id", "card", "on", "scheme", "x", "y", "page", "what") if k in body}
                if race["host"] == net.process_id:
                    answer = net.settle(foul, me.id, ask)
                    state.bump()
                else:
                    ask["n"] = uuid.uuid4().hex[:8]
                    me.run.setdefault("asks", []).append(ask)
            if race["host"] == net.process_id:
                net.foul_step()
                return answer
            # Asked with everything this player's machine sends, again and again
            # until the machine that decides has said what came of it.
            net.send_state()
            for _ in range(60):
                with state.lock:
                    answer = foul.answers.get(ask["n"])
                if answer:
                    break
                time.sleep(0.05)
            with state.lock:
                me.run["asks"] = [a for a in me.run.get("asks") or [] if a["n"] != ask["n"]]
            return answer or {"ok": False, "error": "The computer that started this race isn't answering"}

        def act_clock(self, body, me):
            """Time spent on a page, reported while it is spent: otherwise a
            reload would hand back everything since the last click."""
            with state.lock:
                run = me.run
                if run and not run.get("done") and run.get("race_id") == body.get("race_id"):
                    run["elapsed"] = max(run.get("elapsed") or 0.0, float(body.get("elapsed") or 0.0))

        def act_ready(self, body, me):
            with state.lock:
                me.ready = bool(body.get("value"))
                state.bump()
            net.send_hello()      # tell the lobby straight away, don't wait a tick

        def act_vote_out(self, body, me):
            """Say that somebody has left, or take it back. Once more than half
            of the others agree, nobody waits for them; their next click puts
            them straight back in, so it cannot take a race off anyone.

            shortcut: only players on this server, gossip the votes when several
            copies of the game share a race again."""
            with state.lock:
                race = state.active_race()
                p = next((q for q in state.locals.values() if q.id == body.get("id")), None)
                if not race or p is None or p is me or p.out or (p.run or {}).get("done"):
                    return {"ok": False, "error": "not racing"}
                p.out_votes ^= {me.id}
                others = [q for q in state.locals.values() if q is not p and not q.out and q.alive()]
                if len(p.out_votes) * 2 > len(others):
                    p.out = True
                    state.add_event(f"{p.name} is not playing any more", "leave")
                    state.check_peek(race)      # one fewer to wait for there too
                state.bump()
            return {"ok": True}

        def act_peek_vote(self, body, me):
            """Cast, change or withdraw a vote on revealing the target.

            There is no separate motion to open: the first yes is the asking,
            which is one less thing to keep in step between machines.
            """
            value = body.get("value")
            if value not in ("yes", "no", None):
                raise ValueError("a vote is yes, no, or nothing")
            with state.lock:
                race = state.active_race()
                if not race:
                    return {"ok": False, "error": "no active race"}
                if not race.get("allow_peek", True):
                    return {"ok": False, "error": "this race keeps the target hidden"}
                if me.peek_vote == value:
                    return {"ok": True}
                asked = any(v == "yes" for _, _, v in state.peek_participants(race))
                me.peek_vote = value
                if value == "yes" and not asked and not race.get("peek"):
                    state.add_event(f"{me.name} asked to reveal the target", "info")
                state.check_peek(race)
                state.bump()
            net.send_hello()          # so the others see the tally move at once
            return {"ok": True}

        def act_reset(self, body, me):
            """Local wipe only - peers keep their copies unless they wipe too."""
            with state.lock:
                state.races = {rid: r for rid, r in state.races.items()
                               if rid == state.active_race_id}
                keep = state.active_race_id
                state.add_event("Local scoreboard cleared", "info")
                state.bump()
            # A wipe has to reach the archive too, or it all comes back on restart.
            if STORE is not None:
                STORE.forget_all_but(keep)
            save_history(state)

    return Handler


# --------------------------------------------------------------------------

def pick_http_port(preferred):
    # Deliberately no SO_REUSEADDR: on Windows it lets you bind a port another
    # process is already serving, so a second instance would silently steal
    # requests from the first instead of moving to the next port.
    # Probe the same address the real server binds. Testing 127.0.0.1 while
    # serving on 0.0.0.0 can pass here and then fail at bind time.
    for port in range(preferred, preferred + 20):
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
            try:
                s.bind(("0.0.0.0", port))
                return port
            except OSError:
                continue
    raise SystemExit("no free port for the local UI")


class GameServer(ThreadingHTTPServer):
    # Same reason as above - HTTPServer sets this to 1 by default.
    allow_reuse_address = False
    daemon_threads = True

    # Errors that just mean "the browser went away".
    BENIGN = (ConnectionResetError, ConnectionAbortedError,
              BrokenPipeError, TimeoutError)

    def handle_error(self, request, client_address):
        """Closing a tab is not an incident worth a stack trace.

        Every player holds an open event stream, and each refresh, tab close
        or sleeping laptop ends one. The default handler prints a full
        traceback for each, which makes a working game look like it's falling
        over - the host sees a wall of red exactly when a friend joins.
        """
        if isinstance(sys.exc_info()[1], self.BENIGN):
            return
        super().handle_error(request, client_address)


def env_default(name, fallback=None):
    """A NAS app is configured with environment variables, not a command
    line, so every useful flag can also arrive as WIKIRACE_SOMETHING."""
    value = os.environ.get("WIKIRACE_" + name.upper())
    return value if value not in (None, "") else fallback


def env_flag(name):
    return str(env_default(name, "")).strip().lower() in ("1", "true", "yes", "on")


def main():
    ap = argparse.ArgumentParser(description="WikiRace LAN - serverless multiplayer Wikipedia racing")
    ap.add_argument("--name", default=env_default("name"), help="your display name")
    ap.add_argument("--port", type=int, default=int(env_default("port", DEFAULT_HTTP_PORT)),
                    help="which port to listen on. Also read from WIKIRACE_PORT.")
    ap.add_argument("--room", default=env_default("room", "default"),
                    help="only play with people using the same room name, "
                         "so separate groups on one network don't collide")
    ap.add_argument("--peer", action="append", default=[],
                    help="manually add a peer IP (repeatable) if broadcast is blocked")
    ap.add_argument("--host", action="store_true", default=env_flag("host"),
                    help="host for people who haven't installed anything: they just "
                         "open the printed link in a browser and each becomes a player")
    ap.add_argument("--code", default=env_default("code"), metavar="CODE",
                    help="require this code to join. Worth setting whenever the game "
                         "is reachable from outside your own network. "
                         "Also read from WIKIRACE_CODE.")
    ap.add_argument("--data-dir", default=env_default("data", HERE), metavar="DIR",
                    help="where to keep the standings (default: next to this script). "
                         "Point it at a mounted volume when running in a container. "
                         "Also read from WIKIRACE_DATA.")
    ap.add_argument("--no-invite", action="store_true", default=env_flag("no_invite"),
                    help="hide the lobby's invite link. Worth it when people reach the "
                         "game by an address the server can't know - through a reverse "
                         "proxy, say. Also read from WIKIRACE_NO_INVITE.")
    ap.add_argument("--no-discovery", action="store_true", default=env_flag("no_discovery"),
                    help="skip the peer-to-peer discovery entirely. Worth it on a "
                         "server, where there are no other copies to find.")
    ap.add_argument("--no-browser", action="store_true", default=env_flag("no_browser"),
                    help="don't open a browser window. Implied when there's no display.")
    args = ap.parse_args()

    # USERNAME on Windows, USER on Linux/macOS. Without both, everyone on the
    # non-matching platform would fall back to the same name and pool scores.
    account = os.environ.get("USERNAME") or os.environ.get("USER")
    name = args.name or account or socket.gethostname() or "Player"
    name = name.strip()[:24]

    global DATA_DIR
    DATA_DIR = os.path.abspath(args.data_dir or HERE)
    try:
        os.makedirs(DATA_DIR, exist_ok=True)
        probe = os.path.join(DATA_DIR, ".write-test")
        with open(probe, "w") as f:
            f.write("")
        os.remove(probe)
    except OSError as e:
        # Better to say so now than to lose the standings at shutdown.
        log(f"cannot write to {DATA_DIR}: {e}")
        log("pass --data-dir somewhere writable (or fix the volume's ownership)")
        raise SystemExit(1)

    port = pick_http_port(args.port)
    state = GameState(name, port, room=args.room.strip() or "default")

    if args.code:
        state.join_code = args.code.strip()
    state.show_invite = not args.no_invite

    load_history(state)

    hub = Hub()
    net = PeerNet(state, extra_peers=args.peer, discover=not args.no_discovery)
    net.on_change = hub.publish
    with state.lock:
        state.lan_urls = [f"http://{ip}:{port}/" for ip in net._local_ips()]
    net.start()

    server = GameServer(("0.0.0.0", port), make_handler(state, net, hub))

    url = f"http://localhost:{port}/"
    log(f"you are '{name}' in room '{state.room}'")
    log(f"UI ready at {url}")

    if args.host:
        log("")
        log("  HOSTING - open a browser at any of these and you're a player:")
        for u in state.lan_urls:
            log(f"      {u}")
        log("  Nothing to install. Each browser that connects becomes its own")
        log("  player, and friends running the script themselves join the same game.")
        if state.join_code:
            log("")
            log(f"  Join code: {state.join_code}"
                f"   (append ?code={state.join_code} to the link to skip typing it)")
        else:
            log("  If this machine is reachable from outside your network, give it")
            log("  a --code so passers-by can't wander in.")
        log("")
    else:
        if state.lan_urls:
            log("this machine on the LAN:", ", ".join(net._local_ips()))
        log("waiting for peers... (everyone just runs this script)")
        log("tip: --host lets people play from a browser without installing anything")

    if not args.no_browser:
        local = url + ("?code=" + state.join_code if state.join_code else "")
        threading.Timer(0.6, lambda: webbrowser.open(local)).start()

    # Docker and systemd both stop a service with SIGTERM. Without this the
    # standings since the last finish would be lost on every restart.
    def bow_out(signum, frame):
        log("shutting down")
        threading.Thread(target=server.shutdown, daemon=True).start()

    for sig in (signal.SIGTERM, signal.SIGINT):
        try:
            signal.signal(sig, bow_out)
        except (ValueError, AttributeError, OSError):
            pass      # not the main thread, or a platform without it

    try:
        server.serve_forever()
    except KeyboardInterrupt:
        log("shutting down")
    finally:
        net.stop()
        save_history(state)
        if STORE is not None:
            STORE.close()
        log("history saved to", db_path())


if __name__ == "__main__":
    main()
