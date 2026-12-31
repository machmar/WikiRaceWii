/* The game: who is playing, what the server says about the race, and what each
   player is looking at. The server keeps the routes and decides who has won. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ui.h"

static const uint32_t COLORS[4] = {0x79c0ffff, 0x7ee787ff, 0xffa657ff, 0xd2a8ffff};
/* Well-linked articles, for a race started from the sofa. */
static const char *POOL[] = {"Japan", "Egypt", "Iceland", "Antarctica", "Sahara", "Mount Everest", "Paris", "Istanbul",
	"Physics", "Evolution", "DNA", "Black hole", "Periodic table", "Gold", "Volcano", "Moon", "Mars", "Albert Einstein",
	"Leonardo da Vinci", "William Shakespeare", "Napoleon", "Cleopatra", "Charles Darwin", "Marie Curie", "Genghis Khan",
	"Ludwig van Beethoven", "Vincent van Gogh", "Aristotle", "Pablo Picasso", "Pacific Ocean", "Photosynthesis", "Mathematics"};
#define POOLED (int)(sizeof POOL / sizeof *POOL)

/* ---- asking the server, away from the drawing ---- */

enum { IDLE, ASKED, ANSWERED };
enum { POLL, JOIN, RANDOM, GO, GIVE_UP };

/* Drawing never waits: a thread of its own does each job and says when it is
   done. Whoever does not own the state leaves the rest of the job alone. */
typedef struct {
	int state, what, server;               /* server: which one was being asked */
	char host[64], path[1500], body[200], head[700];
	int port, width;
	float size;
	char *reply;
	Page *page;
} Job;

static int state_of(Job *j) { return __atomic_load_n(&j->state, __ATOMIC_ACQUIRE); }
static void set_state(Job *j, int s) { __atomic_store_n(&j->state, s, __ATOMIC_RELEASE); }

static void *work(void *with) {
	Job *j = with;
	for (;;) {
		if (state_of(j) != ASKED || online() < 1) { nap(10); continue; }
		j->reply = http(j->host, j->port, j->what == POLL ? "GET" : "POST", j->path, j->body);
		j->page = NULL;
		if (j->what == GO && j->reply) {
			/* A line on how it went, the title on one, then the page. Laid out
			   here, because a long one takes longer than a frame. */
			char *title = strchr(j->reply, '\n'), *page = title ? strchr(title + 1, '\n') : NULL;
			snprintf(j->head, sizeof j->head, "%.*s", (int)strcspn(j->reply, "\n"), j->reply);
			if (page) { j->page = page_new(j->reply, page + 1, j->width, j->size); j->reply = NULL; }
		}
		set_state(j, ANSWERED);
	}
	return NULL;
}

/* ---- the state of things ---- */

enum { OFF, LOBBY, COUNT, RACE, DONE };

typedef struct {
	View v;
	Job job;
	int stage, clicks, depth, loading, how;
	char id[40], name[16], race[20], goal[600], note[200];
	char *doc;                             /* what is shown, when it isn't an article */
	uint32_t started, load_at, count_until, note_until, sure_until, retry_at;
} Player;

static Player players[4];
static Job poll_job;
static uint32_t poll_at, quit_until;
static int W, H, reached, tried;

static struct {
	char host[64], code[64], room[80];
	int port, number;
} server;

static struct {
	char id[20], start[300], *results;
	int playable, live, back, limit;
} race;

static int later(uint32_t t) { return (int32_t)(t - now_ms()) > 0; }

static void copy(char *to, int room, const char *from) { snprintf(to, room, "%s", from); }

static void escape(char *out, int room, const char *s) {
	for (; *s && room > 4; s++) {
		int plain = (*s >= '0' && *s <= '9') || (*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z');
		int n = sprintf(out, plain ? "%c" : "%%%02X", (unsigned char)*s);
		out += n; room -= n;
	}
	*out = 0;
}

/* The path comes ready but for the join code. */
static void ask(Job *j, int what, const char *body, const char *path, ...) {
	va_list ap;
	va_start(ap, path);
	int n = vsnprintf(j->path, sizeof j->path, path, ap);
	va_end(ap);
	if (*server.code && n < (int)sizeof j->path) {
		char code[200];
		escape(code, sizeof code, server.code);
		snprintf(j->path + n, sizeof j->path - n, "&code=%s", code);
	}
	copy(j->body, sizeof j->body, body);
	copy(j->host, sizeof j->host, server.host);
	j->port = server.port; j->server = server.number; j->what = what;
	set_state(j, ASKED);
}

static void note(Player *p, const char *s) { copy(p->note, sizeof p->note, s); p->note_until = now_ms() + 5000; }

/* Shows something of our own, unless it is what is there already. */
static void show(Player *p, const char *html) {
	if (p->doc && !strcmp(p->doc, html)) return;
	free(p->doc);
	p->doc = strdup(html);
	char *mem = strdup(html);
	if (mem) view_show(&p->v, page_new(mem, mem, p->v.w, p->v.size));
}

static float elapsed(Player *p) {
	/* Waiting for a page costs nothing, as everywhere else in the game. */
	int32_t ms = (p->loading ? p->load_at : now_ms()) - p->started;
	return ms > 0 ? ms / 1000.0f : 0;
}

enum { START, CLICK, BACK, AGAIN };

static void go(Player *p, int how, const char *title) {
	static const char *hows[] = {"start", "click", "back", "again"};
	char to[900];
	escape(to, sizeof to, title);
	if (!p->loading) p->load_at = now_ms();
	p->job.width = p->v.w; p->job.size = p->v.size;
	p->loading = 1; p->how = how;
	ask(&p->job, GO, "", "/api/wii/go?sid=%s&race=%s&how=%s&elapsed=%.1f&title=%s", p->id, p->race, hows[how],
		p->stage == RACE ? elapsed(p) : 0.0f, to);
}

static void give_up(Player *p) {
	char body[100];
	snprintf(body, sizeof body, "{\"race_id\":\"%s\",\"elapsed\":%.1f}", p->race, elapsed(p));
	p->stage = DONE;
	p->note_until = now_ms();
	ask(&p->job, GIVE_UP, body, "/api/give_up?sid=%s", p->id);
}

static void join(Player *p) {
	char body[60];
	/* A guest, because "Wii 1" is whoever is holding it tonight, and the
	   standings are about people. */
	snprintf(body, sizeof body, "{\"name\":\"%s\",\"guest\":true}", p->name);
	p->stage = LOBBY; *p->race = 0;
	ask(&p->job, JOIN, body, "/api/name?sid=%s", p->id);
}

static void random_race(Player *p) {
	char body[200];
	int a = now_ms() % POOLED, b = (a + 1 + rand() % (POOLED - 1)) % POOLED;
	snprintf(body, sizeof body, "{\"kind\":\"classic\",\"start\":\"%s\",\"target\":\"%s\",\"lang\":\"en\"}", POOL[a], POOL[b]);
	note(p, "Starting...");
	ask(&p->job, RANDOM, body, "/api/start_race?sid=%s", p->id);
}

/* ---- what the server said ---- */

/* Cuts the next field off a line. */
static char *field(char **line) {
	char *s = *line ? *line : "", *tab = strchr(s, '\t');
	if (tab) *tab++ = 0;
	*line = tab;
	return s;
}

static void stands(Player *p, const char *phase, float secs, const char *goal) {
	int fresh = strcmp(p->race, race.id);
	if (p->stage == OFF || state_of(&p->job) != IDLE) return;      /* next time, when it has settled */
	if (!race.playable || !strcmp(phase, "late")) {
		copy(p->race, sizeof p->race, race.id);
		p->stage = LOBBY;
	} else if (!strcmp(phase, "done")) {
		copy(p->race, sizeof p->race, race.id);
		p->stage = DONE;
		p->loading = 0;
	} else if (fresh) {
		int resume = !strcmp(phase, "racing");
		copy(p->race, sizeof p->race, race.id);
		copy(p->goal, sizeof p->goal, goal);
		p->clicks = p->depth = p->loading = 0;
		p->retry_at = 0;
		p->note_until = p->sure_until = now_ms();
		p->stage = resume ? RACE : COUNT;
		p->started = now_ms() - (uint32_t)(secs * 1000);
		p->count_until = now_ms() + 3000;
		go(p, resume ? AGAIN : START, "");
	}
}

static void hear(char *reply) {
	int any = 0;
	for (char *line = reply, *end; line && *line; line = end) {
		if ((end = strchr(line, '\n'))) *end++ = 0;
		char *word = field(&line);
		if (!strcmp(word, "room")) copy(server.room, sizeof server.room, field(&line));
		else if (!strcmp(word, "race")) {
			any = 1;
			copy(race.id, sizeof race.id, field(&line));
			race.playable = atoi(field(&line)); race.live = atoi(field(&line));
			race.back = atoi(field(&line)); race.limit = atoi(field(&line));
		} else if (!strcmp(word, "start")) copy(race.start, sizeof race.start, field(&line));
		else if (!strcmp(word, "results")) { free(race.results); race.results = strdup(field(&line)); }
		else if (!strcmp(word, "seat")) {
			char *id = field(&line), *phase = field(&line);
			float secs = atof(field(&line));
			char *goal = field(&line);
			for (int i = 0; i < 4; i++) if (!strcmp(players[i].id, id)) stands(&players[i], phase, secs, goal);
		}
	}
	if (any) return;
	*race.id = 0; race.live = 0; race.playable = 1;
	for (int i = 0; i < 4; i++) if (players[i].stage != OFF && state_of(&players[i].job) == IDLE) {
		players[i].stage = LOBBY; *players[i].race = 0;
	}
}

static void answered(Player *p) {
	Job *j = &p->job;
	char *line = j->head, *reply = j->reply;
	Page *page = j->page;
	int what = j->what, ours = j->server == server.number && p->stage != OFF;
	set_state(j, IDLE);
	if (!ours) { page_free(page); free(reply); p->loading = 0; return; }
	if (what == GO && page) {
		const char *word = field(&line), *said = field(&line);
		if (strcmp(word, "error")) {
			if (*said) note(p, said);
			p->clicks = atoi(field(&line)); p->depth = atoi(field(&line));
			copy(p->goal, sizeof p->goal, field(&line));
			free(p->doc); p->doc = NULL;
			view_show(&p->v, page);
			page = NULL;
			p->started += now_ms() - p->load_at;
			p->loading = 0;
			if (!strcmp(word, "won")) p->stage = DONE;
		} else page = NULL;
	} else if (what == GO) {
		const char *word = reply ? field(&line) : "", *said = field(&line);
		note(p, *word ? said : "No answer from the server, trying again");
		/* Wikipedia was slow or the Wi-Fi dropped. Without an answer nobody
		   knows whether the click counted, so ask where we are; a start has
		   nowhere else to be, and is asked for until it comes. */
		if (!*word || p->how == START || p->how == AGAIN) p->retry_at = now_ms() + 2000;
		else { p->started += now_ms() - p->load_at; p->loading = 0; }
	} else if (!reply) {
		if (what == RANDOM) note(p, "That didn't start. Try again.");
		else p->retry_at = now_ms() + 2000;
	} else if (what == JOIN && strstr(reply, "\"ok\": false")) {
		note(p, "That name is already racing");
	}
	page_free(page);
	free(reply);
	poll_at = now_ms();                    /* and hear how things stand now */
}

/* Asks again for what never got an answer. */
static void retry(Player *p) {
	if (!p->retry_at || later(p->retry_at) || state_of(&p->job) != IDLE) return;
	p->retry_at = 0;
	if (p->job.what == JOIN) join(p);
	else if (p->job.what == GIVE_UP) give_up(p);
	else if ((p->stage != RACE && p->stage != COUNT) || strcmp(p->race, race.id)) p->loading = 0;
	else go(p, p->how == START ? START : AGAIN, "");
}

/* ---- the server's address, typed with a remote ---- */

static int setting, spot;
static char digits[18];                    /* 010 000 000 005 08420 */

static void set_up(void) {
	int a = 192, b = 168, c = 0, d = 2;
	sscanf(server.host, "%d.%d.%d.%d", &a, &b, &c, &d);
	snprintf(digits, sizeof digits, "%03d%03d%03d%03d%05d", a & 255, b & 255, c & 255, d & 255, server.port & 65535);
	setting = 1; spot = 0;
}

static void use_server(const char *line) {
	char where[64] = "";
	*server.code = 0;
	sscanf(line, "%63s %63s", where, server.code);
	char *colon = strchr(where, ':');
	server.port = colon ? atoi(colon + 1) : 8420;
	if (colon) *colon = 0;
	copy(server.host, sizeof server.host, where);
	*server.room = 0; *race.id = 0; race.playable = 1; race.live = 0;
	server.number++;
	reached = tried = 0;
	poll_at = now_ms();
	for (int i = 0; i < 4; i++) { players[i].stage = OFF; players[i].retry_at = 0; *players[i].race = 0; }
}

static void setup_frame(const Pad pads[4]) {
	unsigned hit = 0;
	char s[2] = "", line[160];
	for (int i = 0; i < 4; i++) hit |= pads[i].pressed;
	if (hit & B_RIGHT && spot < 16) spot++;
	if (hit & B_LEFT && spot > 0) spot--;
	if (hit & B_UP) digits[spot] = digits[spot] == '9' ? '0' : digits[spot] + 1;
	if (hit & B_DOWN) digits[spot] = digits[spot] == '0' ? '9' : digits[spot] - 1;
	if (hit & B_B && *server.host) setting = 0;
	if (hit & B_A) {
		int n[5];
		sscanf(digits, "%3d%3d%3d%3d%5d", n, n + 1, n + 2, n + 3, n + 4);
		int good = n[4] > 0 && n[4] < 65536;
		for (int i = 0; i < 4; i++) if (n[i] > 255) good = 0;
		if (good) {
			snprintf(line, sizeof line, "%d.%d.%d.%d:%d %s", n[0], n[1], n[2], n[3], n[4], server.code);
			use_server(line);
			save_server(line);
			setting = 0;
		}
	}
	static const char *said[] = {"Where is the game?", "The address people type on their phones, in numbers.",
		"Left and right to move, up and down to change, A when it's right."};
	for (int i = 0; i < 3; i++) {
		float size = i ? 0.75f : 1.2f;
		text(said[i], (W - measure(said[i], size)) / 2, i == 2 ? H - 130 : 90 + i * 45, size, i ? DIM : FG);
	}
	float wide = 24, x = (W - wide * 17 - 14 * 4) / 2;
	for (int i = 0; i < 17; i++) {
		if (i && i % 3 == 0 && i < 15) { text(i == 12 ? ":" : ".", x + 3, 215, 1.5f, DIM); x += 14; }
		if (i == spot) box(x - 2, 216, wide - 1, 40, LINK);
		*s = digits[i];
		text(s, x + 2, 215, 1.5f, i == spot ? BG : FG);
		x += wide;
	}
}

/* ---- a frame ---- */

static int racing(void) {
	for (int i = 0; i < 4; i++) if (players[i].stage == RACE || players[i].stage == COUNT) return 1;
	return 0;
}

#define BAR 20
/* While a race is on only those playing get a pane, so fewer get bigger ones.
   Otherwise there are four, so that everybody sees where to join. */
static void arrange(void) {
	int shown[4], n = 0, all = !racing(), mx = W / 80, my = 6;
	for (int i = 0; i < 4; i++) {
		players[i].v.w = 0;
		if (all || players[i].stage != OFF) shown[n++] = i;
	}
	int across = n > 1 ? 2 : 1, down = n > 2 ? 2 : 1;
	int w = (W - 2 * mx - 4 * (across - 1)) / across, h = (H - 2 * my - BAR - 4 * (down - 1)) / down;
	for (int k = 0; k < n; k++) {
		View *v = &players[shown[k]].v;
		v->x = mx + k % across * (w + 4); v->y = my + BAR + k / across * (h + 4);
		v->w = w; v->h = h;
	}
}

static const char *place(void) {
	static char s[180];
	int plain = !*server.room || !strcmp(server.room, "default");
	snprintf(s, sizeof s, server.port == 80 ? "%s%s%s" : "%s%s%s:%d", plain ? "" : server.room, plain ? "" : " \xc2\xb7 ", server.host, server.port);
	return s;
}

/* What a player sees who isn't reading an article. */
static void between(Player *p) {
	static char html[8192];
	const char *start = race.live ? "" : "<p><a rel=\"*random\">Start a random race</a></p>";
	if (p->stage == OFF)
		snprintf(html, sizeof html, "<h1>%s</h1><p>Press A to play.</p>", p->name);
	else if (p->stage == LOBBY && !race.playable)
		snprintf(html, sizeof html, "<h1>%s</h1><p>The game going on needs a phone or a computer. You're in for the next race.</p>", p->name);
	else if (p->stage == LOBBY)
		snprintf(html, sizeof html, "<h1>%s, you're in</h1>%s<p>Or start one on a phone or a computer, at %s.</p>"
			"<p>In a race: A follows a link, B goes back, 1 gives up. Up and down scroll, left and right jump, + and - size the text.</p>",
			p->name, start, place());
	else
		snprintf(html, sizeof html, "<h1>%s</h1>%s%s", race.live ? "Still racing..." : "Results", start, race.results ? race.results : "");
	show(p, html);
}

static void act(Player *p, const Pad *pad, int link) {
	char to[300];
	if (p->stage == OFF) {
		if (pad->pressed & B_A && reached && state_of(&p->job) == IDLE) join(p);
		return;
	}
	if (state_of(&p->job) != IDLE || p->retry_at) return;
	if (link >= 0) {
		link_name(p->v.page, link, to, sizeof to);
		if (!strcmp(to, "*random") && p->doc) { if (!race.live && !racing()) random_race(p); }
		else if (p->stage == RACE && !p->doc) go(p, CLICK, to);
	} else if (p->stage != RACE) return;
	else if (race.limit && elapsed(p) >= race.limit) give_up(p);
	else if (pad->pressed & B_B && p->depth > 1) {
		if (race.back) go(p, BACK, ""); else note(p, "No going back in this race");
	} else if (pad->pressed & B_1) {
		if (later(p->sure_until)) give_up(p);
		else { p->sure_until = now_ms() + 3000; note(p, "Press 1 again to give up"); }
	}
}

static void heading(Player *p, uint32_t color, int connected) {
	View *v = &p->v;
	char right[48] = "";
	float y = v->y + 3, x = v->x + 6, edge = v->x + v->w - 6;
	if (p->stage == RACE) {
		float s = elapsed(p);
		if (race.limit) s = race.limit > s ? race.limit - s : 0;
		snprintf(right, sizeof right, "%d %s  %d:%02d%s", p->clicks, p->clicks == 1 ? "click" : "clicks", (int)s / 60, (int)s % 60, race.limit ? " left" : "");
		edge -= measure(right, FINE);
		text(right, edge, y, FINE, DIM);
	}
	clip(v->x, v->y, edge - v->x - 4, HEAD_H);
	if (later(p->note_until)) text(p->note, x, y, FINE, BAD);
	else if (p->loading && p->stage == RACE && now_ms() - p->load_at > 300) text("Loading...", x, y, FINE, DIM);
	else if (p->stage == RACE || p->stage == COUNT) text(p->goal, text("Get to ", x, y, FINE, DIM), y, FINE, color);
	else text(connected ? "Remote connected" : "Press a button on a remote", x, y, FINE, connected ? GOOD : DIM);
	clip(0, 0, W, H);
}

void game_init(const char *line, const char *console, int width, int height) {
	W = width; H = height;
	srand(now_ms());
	use_server(line);
	for (int i = 0; i < 4; i++) {
		Player *p = &players[i];
		snprintf(p->id, sizeof p->id, "wii-%.24s-%d", console, i + 1);
		snprintf(p->name, sizeof p->name, "Wii %d", i + 1);
		p->v.size = 0.72f;
		spawn(work, &p->job);
	}
	spawn(work, &poll_job);
	if (!*server.host) set_up();
}

int game_frame(const Pad pads[4]) {
	char seats[200] = "", line[260];
	int busy = racing(), quit = 0;

	for (int i = 0; i < 4; i++) {
		if (pads[i].pressed & B_HOME) {
			if (!busy || later(quit_until)) quit = 1;
			quit_until = now_ms() + 3000;
		}
		if (pads[i].pressed & B_2 && !busy && !setting) set_up();
	}
	clip(0, 0, W, H);
	if (setting) { setup_frame(pads); return quit; }

	if (state_of(&poll_job) == ANSWERED) {
		if (poll_job.server == server.number) {
			tried = 1; reached = poll_job.reply != NULL;
			if (reached) hear(poll_job.reply);
			poll_at = now_ms() + 1000;
		}
		free(poll_job.reply); poll_job.reply = NULL;
		set_state(&poll_job, IDLE);
	}
	for (int i = 0; i < 4; i++) {
		if (state_of(&players[i].job) == ANSWERED) answered(&players[i]);
		retry(&players[i]);
		if (players[i].stage != OFF) { strcat(seats, *seats ? "," : ""); strcat(seats, players[i].id); }
	}
	if (state_of(&poll_job) == IDLE && !later(poll_at)) ask(&poll_job, POLL, "", "/api/wii?seats=%s", seats);

	arrange();
	if (later(quit_until) && busy) copy(line, sizeof line, "Press HOME again to leave the race");
	else if (online() < 0) copy(line, sizeof line, "This Wii isn't connected to the internet");
	else if (reached) copy(line, sizeof line, place());
	else snprintf(line, sizeof line, tried ? "No answer from %s" : "Connecting to %s...", place());
	text("WikiRace", W / 80 + 2, 6, FINE, LINK);
	text(line, (W - measure(line, FINE)) / 2, 6, FINE, reached ? FG : BAD);
	if (!busy) text("2: change server", W - W / 80 - 2 - measure("2: change server", FINE), 6, FINE, DIM);

	for (int i = 0; i < 4; i++) {
		Player *p = &players[i];
		if (!p->v.w) { act(p, &pads[i], -1); continue; }       /* no pane yet, but A still joins */
		if (p->stage == COUNT && !later(p->count_until) && !p->loading) { p->stage = RACE; p->started = now_ms(); }
		if (p->stage == OFF || p->stage == LOBBY || p->stage == DONE) between(p);
		int hold = p->stage == COUNT || p->loading;
		int link = view_frame(&p->v, &pads[i], COLORS[i], hold);
		clip(0, 0, W, H);
		if (p->stage == COUNT) {
			View *v = &p->v;
			int left = later(p->count_until) ? (p->count_until - now_ms() + 999) / 1000 : 0;
			box(v->x + 2, v->y + HEAD_H, v->w - 4, v->h - HEAD_H - 2, BG);
			if (left) snprintf(line, sizeof line, "%d", left); else copy(line, sizeof line, "...");
			text(line, v->x + (v->w - measure(line, 2.4f)) / 2, v->y + v->h / 2 - 45, 2.4f, COLORS[i]);
			text(race.start, v->x + (v->w - measure(race.start, 0.72f)) / 2, v->y + v->h / 2 + 24, 0.72f, DIM);
		}
		heading(p, COLORS[i], pads[i].connected);
		act(p, &pads[i], hold ? -1 : link);
	}
	/* Last, so that everybody's arrow is on top of everything. */
	for (int i = 0; i < 4; i++) if (pads[i].aims) {
		arrow(pads[i].x - 1, pads[i].y - 2, 21, BG);
		arrow(pads[i].x, pads[i].y, 17, COLORS[i]);
	}
	return quit;
}
