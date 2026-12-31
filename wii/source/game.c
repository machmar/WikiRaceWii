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
static int seated;                         /* how many are playing on this Wii */
static float edge_x, edge_y;               /* how much of the picture the television hides */

enum { MENU, ADDRESS, SIZE, CONTROLS, PLAYERS, GAME };
static int screen;
static int no_back;                        /* for the races started here */

static struct {
	char host[64], code[64], room[80];
	int port, number;
} server;

static struct {
	char id[20], start[300], now[300], here[300], *results;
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
	snprintf(body, sizeof body, "{\"kind\":\"classic\",\"start\":\"%s\",\"target\":\"%s\",\"lang\":\"en\",\"allow_back\":%s}",
		POOL[a], POOL[b], no_back ? "false" : "true");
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
		} else if (!strcmp(word, "now")) copy(race.now, sizeof race.now, field(&line));
		else if (!strcmp(word, "here")) copy(race.here, sizeof race.here, field(&line));
		else if (!strcmp(word, "start")) copy(race.start, sizeof race.start, field(&line));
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

static int spot;
static char digits[18];                    /* 010 000 000 005 08420 */

static void set_up(void) {
	int a = 192, b = 168, c = 0, d = 2;
	sscanf(server.host, "%d.%d.%d.%d", &a, &b, &c, &d);
	snprintf(digits, sizeof digits, "%03d%03d%03d%03d%05d", a & 255, b & 255, c & 255, d & 255, server.port & 65535);
	screen = ADDRESS; spot = 0;
}

static void use_server(const char *line) {
	char where[64] = "";
	*server.code = 0;
	sscanf(line, "%63s %63s", where, server.code);
	char *colon = strchr(where, ':');
	server.port = colon ? atoi(colon + 1) : 8420;
	if (colon) *colon = 0;
	copy(server.host, sizeof server.host, where);
	*server.room = *race.id = *race.now = *race.here = 0; race.playable = 1; race.live = 0;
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
	if (hit & B_B) screen = MENU;
	if (hit & B_A) {
		int n[5];
		sscanf(digits, "%3d%3d%3d%3d%5d", n, n + 1, n + 2, n + 3, n + 4);
		int good = n[4] > 0 && n[4] < 65536;
		for (int i = 0; i < 4; i++) if (n[i] > 255) good = 0;
		if (good) {
			snprintf(line, sizeof line, "%d.%d.%d.%d:%d %s", n[0], n[1], n[2], n[3], n[4], server.code);
			use_server(line);
			save("server.txt", line);
			screen = MENU;
		}
	}
	static const char *said[] = {"Where is the game?", "The address people type on their phones, in numbers.",
		"The arrows change it, A keeps it, B leaves it."};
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

/* Where each of n panes goes in this space. */
static void split(int n, int k, float x, float y, float w, float h, float gap, float at[4]) {
	int across = n > 1 ? 2 : 1, down = n > 2 ? 2 : 1;
	at[2] = (w - gap * (across - 1)) / across; at[3] = (h - gap * (down - 1)) / down;
	at[0] = x + k % across * (at[2] + gap); at[1] = y + k / across * (at[3] + gap);
}

static void arrange(void) {
	for (int i = 0; i < seated; i++) {
		View *v = &players[i].v;
		float at[4];
		split(seated, i, edge_x, edge_y + BAR, W - 2 * edge_x, H - 2 * edge_y - BAR, 4, at);
		v->x = at[0]; v->y = at[1]; v->w = at[2]; v->h = at[3];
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
	const char *start = race.live ? "" : no_back ?
		"<p><a rel=\"*random\">Start a random race</a></p><p><a rel=\"*back\">Going back: not allowed</a></p>" :
		"<p><a rel=\"*random\">Start a random race</a></p><p><a rel=\"*back\">Going back: allowed</a></p>";
	if (p->stage == OFF)
		snprintf(html, sizeof html, "<h1>%s</h1><p>Taking a seat...</p>", p->name);
	else if (p->stage == LOBBY && !race.playable)
		snprintf(html, sizeof html, "<h1>%s</h1><p>The game going on needs a phone or a computer. You're in for the next race.</p>", p->name);
	else if (p->stage == LOBBY)
		snprintf(html, sizeof html, "<h1>%s, you're in</h1>%s<p>Or start one on a phone or a computer, at %s.</p>",
			p->name, start, place());
	else
		snprintf(html, sizeof html, "<h1>%s</h1>%s%s", race.live ? "Still racing..." : "Results", start, race.results ? race.results : "");
	show(p, html);
}

static void act(Player *p, const Pad *pad, int link) {
	char to[300];
	if (p->stage == OFF || state_of(&p->job) != IDLE || p->retry_at) return;
	if (link >= 0) {
		link_name(p->v.page, link, to, sizeof to);
		if (!strcmp(to, "*back") && p->doc) no_back = !no_back;
		else if (!strcmp(to, "*random") && p->doc) { if (!race.live && !racing()) random_race(p); }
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

static void centered(const char *s, float y, float size, uint32_t color) {
	text(s, (W - measure(s, size)) / 2, y, size, color);
}

static void arrows(const Pad pads[4]) {
	/* Last, so that everybody's arrow is on top of everything. */
	for (int i = 0; i < 4; i++) if (pads[i].aims) {
		arrow(pads[i].x - 1, pads[i].y - 2, 21, BG);
		arrow(pads[i].x, pads[i].y, 17, COLORS[i]);
	}
}

/* ---- the screens before the game ---- */

/* Boxes to choose from, by pointing or with the arrows. The one A was pressed
   on, or -1. Anybody's remote will do. */
static int choose(const Pad pads[4], int *on, int n, float (*at)[4], int sideways) {
	unsigned hit = 0;
	int pressed = -1;
	for (int i = 0; i < 4; i++) hit |= pads[i].pressed;
	if (hit & (sideways ? B_RIGHT : B_DOWN)) *on = (*on + 1) % n;
	if (hit & (sideways ? B_LEFT : B_UP)) *on = (*on + n - 1) % n;
	for (int i = 0; i < 4; i++) {
		static float was_x[4], was_y[4];
		/* A pointer lying still doesn't take the choice back from the arrows. */
		int moved = pads[i].aims && (was_x[i] - pads[i].x) * (was_x[i] - pads[i].x) + (was_y[i] - pads[i].y) * (was_y[i] - pads[i].y) > 1;
		was_x[i] = pads[i].x; was_y[i] = pads[i].y;
		for (int k = 0; k < n; k++) {
			float *b = at[k];
			if (moved && pads[i].x >= b[0] && pads[i].x < b[0] + b[2] && pads[i].y >= b[1] && pads[i].y < b[1] + b[3]) *on = k;
		}
	}
	if (hit & B_A) pressed = *on;
	for (int k = 0; k < n; k++) box(at[k][0], at[k][1], at[k][2], at[k][3], k == *on ? LINK : HEAD);
	return pressed;
}

static int menu_frame(const Pad pads[4]) {
	static int on;
	char said[5][260], line[700];
	float at[5][4], wide = 460;
	snprintf(said[0], sizeof *said, "Join the race");
	snprintf(said[1], sizeof *said, "Controls");
	snprintf(said[2], sizeof *said, "Server: %s", *server.host ? place() : "not set");
	snprintf(said[3], sizeof *said, "Screen size");
	snprintf(said[4], sizeof *said, "Leave");

	centered("WikiRace", 48, 1.9f, FG);
	if (!*server.host) copy(line, sizeof line, "Set the server's address to begin");
	else if (online() < 0) copy(line, sizeof line, "This Wii isn't connected to the internet");
	else if (reached) snprintf(line, sizeof line, "Connected to %s", place());
	else snprintf(line, sizeof line, tried ? "No answer from %s" : "Connecting to %s...", place());
	centered(line, 104, 0.75f, reached ? GOOD : tried || online() < 0 ? BAD : DIM);
	if (reached) {
		clip(edge_x + 10, 0, W - 2 * edge_x - 20, H);
		if (*race.now && race.live) snprintf(line, sizeof line, "On now: %s", race.now);
		else copy(line, sizeof line, "No race on right now");
		centered(line, 126, 0.75f, DIM);
		snprintf(line, sizeof line, *race.here ? "Here: %s" : "Nobody else is here yet", race.here);
		centered(line, 148, 0.75f, DIM);
		clip(0, 0, W, H);
	}
	for (int i = 0; i < 5; i++) {
		at[i][0] = (W - wide) / 2; at[i][1] = 184 + i * 46; at[i][2] = wide; at[i][3] = 40;
	}
	int go = choose(pads, &on, 5, at, 0);
	for (int i = 0; i < 5; i++)
		centered(said[i], at[i][1] + 5, 1, i == on ? BG : i == 0 && !reached ? DIM : FG);
	if (go == 0 && reached) screen = PLAYERS;
	if (go == 1) screen = CONTROLS;
	if (go == 2) set_up();
	if (go == 3) screen = SIZE;
	return go == 4;
}

static void controls_frame(const Pad pads[4]) {
	static const char *said[][2] = {{"Point and A", "follow a link"}, {"B", "back a page, if the race allows it"},
		{"Up and Down", "scroll"}, {"Left and Right", "jump a screenful"}, {"+ and -", "size of the text"},
		{"1, twice", "give up"}, {"HOME", "to the menu"}};
	unsigned hit = 0;
	centered("Controls", 60, 1.4f, FG);
	for (int i = 0; i < 7; i++) {
		text(said[i][0], W / 2 - 20 - measure(said[i][0], 0.9f), 125 + i * 36, 0.9f, LINK);
		text(said[i][1], W / 2 + 4, 125 + i * 36, 0.9f, FG);
	}
	centered("A or B: back to the menu", 395, 0.75f, DIM);
	for (int i = 0; i < 4; i++) hit |= pads[i].pressed;
	if (hit & (B_A | B_B)) screen = MENU;
}

static void size_frame(const Pad pads[4]) {
	unsigned hit = 0, held = 0;
	char line[60];
	for (int i = 0; i < 4; i++) { hit |= pads[i].pressed; held |= pads[i].held; }
	edge_x += (!!(held & B_LEFT) - !!(held & B_RIGHT)) * 0.3f;
	edge_y += (!!(held & B_DOWN) - !!(held & B_UP)) * 0.3f;
	edge_x = edge_x < 0 ? 0 : edge_x > W / 8 ? W / 8 : edge_x;
	edge_y = edge_y < 0 ? 0 : edge_y > H / 8 ? H / 8 : edge_y;
	box(edge_x, edge_y, W - 2 * edge_x, H - 2 * edge_y, GOOD);
	box(edge_x + 4, edge_y + 4, W - 2 * edge_x - 8, H - 2 * edge_y - 8, BG);
	centered("Screen size", 130, 1.4f, FG);
	centered("Make the green frame just fit on your television.", 186, 0.8f, FG);
	centered("Hold right for wider, left for narrower.", 224, 0.8f, DIM);
	centered("Hold up for taller, down for shorter.", 250, 0.8f, DIM);
	centered("You should see all four of its sides. A when it's right.", 288, 0.8f, DIM);
	if (hit & (B_A | B_B)) {
		snprintf(line, sizeof line, "%.1f %.1f", edge_x, edge_y);
		save("screen.txt", line);
		if (*server.host) screen = MENU; else set_up();
	}
}

static void players_frame(const Pad pads[4]) {
	static int on;
	float at[4][4], wide = 130, gap = 16, x = (W - 4 * wide - 3 * gap) / 2;
	char digit[2] = "1";
	unsigned hit = 0;
	centered("How many are playing here?", 90, 1.3f, FG);
	centered("Player 1 has the remote with the first light on, and so on.", 140, 0.75f, DIM);
	for (int i = 0; i < 4; i++) {
		hit |= pads[i].pressed;
		at[i][0] = x + i * (wide + gap); at[i][1] = 190; at[i][2] = wide; at[i][3] = 160;
	}
	int go = choose(pads, &on, 4, at, 1);
	for (int n = 1; n <= 4; n++) {
		float *b = at[n - 1], in[4];
		*digit = '0' + n;
		text(digit, b[0] + (wide - measure(digit, 1.8f)) / 2, b[1] + 6, 1.8f, n - 1 == on ? BG : FG);
		/* How the screen will be shared, in small. */
		for (int k = 0; k < n; k++) {
			split(n, k, b[0] + 20, b[1] + 84, wide - 40, 60, 3, in);
			box(in[0], in[1], in[2], in[3], n - 1 == on ? BG : COLORS[k]);
		}
	}
	centered("B: back", 380, 0.75f, DIM);
	if (hit & B_B) screen = MENU;
	if (go >= 0) { seated = go + 1; screen = GAME; }
}

static void leave_game(void) {
	for (int i = 0; i < 4; i++) {
		Player *p = &players[i];
		/* Or everybody else would be waiting for somebody who has gone. */
		if ((p->stage == RACE || p->stage == COUNT) && state_of(&p->job) == IDLE) give_up(p);
		p->stage = OFF; p->retry_at = 0; p->loading = 0; *p->race = 0;
	}
	seated = 0;
	screen = MENU;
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
	else if (p->stage == RACE || p->stage == COUNT) {
		/* Only offered when there is a page to go back to and the race lets you. */
		if (p->stage == RACE && race.back && p->depth > 1) x = text("B: back   ", x, y, FINE, GOOD);
		text(p->goal, text("Get to ", x, y, FINE, DIM), y, FINE, color);
	}
	else text(connected ? "Remote connected" : "Press a button on this player's remote", x, y, FINE, connected ? GOOD : DIM);
	clip(0, 0, W, H);
}

static void game_screen(const Pad pads[4]) {
	char line[260];
	arrange();
	if (later(quit_until)) copy(line, sizeof line, "Press HOME again to give up and leave");
	else if (reached) copy(line, sizeof line, place());
	else snprintf(line, sizeof line, "No answer from %s", place());
	text("WikiRace", edge_x + 4, edge_y, FINE, LINK);
	centered(line, edge_y, FINE, reached && !later(quit_until) ? FG : BAD);
	text("HOME: menu", W - edge_x - 4 - measure("HOME: menu", FINE), edge_y, FINE, DIM);

	for (int i = 0; i < seated; i++) {
		Player *p = &players[i];
		if (p->stage == OFF && reached && state_of(&p->job) == IDLE) join(p);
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
			copy(line, sizeof line, race.back ? "B goes back a page" : "No going back in this race");
			text(line, v->x + (v->w - measure(line, 0.72f)) / 2, v->y + v->h / 2 + 46, 0.72f, race.back ? DIM : BAD);
		}
		heading(p, COLORS[i], pads[i].connected);
		act(p, &pads[i], hold ? -1 : link);
	}
}

void game_init(const char *line, const char *edges, const char *console, int width, int height) {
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
	/* Every television hides a different amount, so the first start asks. */
	screen = MENU;
	if (sscanf(edges, "%f %f", &edge_x, &edge_y) != 2) {
		edge_x = W * 0.06f; edge_y = H * 0.05f;
		screen = SIZE;
	} else if (!*server.host) set_up();
}

int game_frame(const Pad pads[4]) {
	char seats[200] = "";
	int home = 0, quit = 0;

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
		home |= pads[i].pressed & B_HOME;
	}
	if (*server.host && state_of(&poll_job) == IDLE && !later(poll_at)) ask(&poll_job, POLL, "", "/api/wii?seats=%s", seats);

	if (home && screen == GAME) {
		if (!racing() || later(quit_until)) { leave_game(); quit_until = now_ms(); }
		else quit_until = now_ms() + 3000;
	} else if (home) quit = 1;

	clip(0, 0, W, H);
	if (screen != GAME) box(0, 0, W, H, BG);
	switch (screen) {
	case MENU: quit |= menu_frame(pads); break;
	case ADDRESS: setup_frame(pads); break;
	case SIZE: size_frame(pads); break;
	case CONTROLS: controls_frame(pads); break;
	case PLAYERS: players_frame(pads); break;
	default: game_screen(pads);
	}
	arrows(pads);
	return quit;
}
