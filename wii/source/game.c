/* The game: who is playing, what the server says about the race, and what each
   player is looking at. The server keeps the routes, holds the cards, writes the
   menus and decides who has won. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sounds.h"
#include "ui.h"

/* The screens before the game are always the dark ones. */
#define BG 0x0d1117ff
#define HEAD 0x141b24ff
#define FG 0xe6edf3ff
#define DIM 0x9aa7b4ff
#define LINK 0x58a6ffff

static const uint32_t COLORS[4] = {0x79c0ffff, 0x7ee787ff, 0xffa657ff, 0xd2a8ffff};
/* Well-linked articles, for a race started from the sofa. */
static const char *POOL[] = {"Japan", "Egypt", "Iceland", "Antarctica", "Sahara", "Mount Everest", "Paris", "Istanbul",
	"Physics", "Evolution", "DNA", "Black hole", "Periodic table", "Gold", "Volcano", "Moon", "Mars", "Albert Einstein",
	"Leonardo da Vinci", "William Shakespeare", "Napoleon", "Cleopatra", "Charles Darwin", "Marie Curie", "Genghis Khan",
	"Ludwig van Beethoven", "Vincent van Gogh", "Aristotle", "Pablo Picasso", "Pacific Ocean", "Photosynthesis", "Mathematics"};
#define POOLED (int)(sizeof POOL / sizeof *POOL)

/* ---- asking the server, away from the drawing ---- */

enum { IDLE, ASKED, ANSWERED };
enum { POLL, GO, DO, GET_PICTURE };

/* Drawing never waits: a thread of its own does each job and says when it is
   done. Whoever does not own the state leaves the rest of the job alone. */
typedef struct {
	int state, what, server;               /* server: which one was being asked */
	char host[64], path[1600], head[900];
	int port, width, high, length, number, which;     /* number and which: a picture's page and place */
	uint32_t asked_at;
	float size;
	char *reply;
	Page *page;
	void *picture;
} Job;

static int state_of(Job *j) { return __atomic_load_n(&j->state, __ATOMIC_ACQUIRE); }
static void set_state(Job *j, int s) { __atomic_store_n(&j->state, s, __ATOMIC_RELEASE); }
static int idle(Job *j) { return state_of(j) == IDLE; }

static void *work(void *with) {
	Job *j = with;
	for (;;) {
		if (state_of(j) != ASKED || online() < 1) { nap(5); continue; }
		j->page = NULL; j->picture = NULL; *j->head = 0;
		j->reply = http(j->host, j->port, j->what == POLL || j->what == GET_PICTURE ? "GET" : "POST", j->path, "", &j->length);
		if (j->what == GET_PICTURE && j->reply) {
			j->picture = picture_open(j->reply, j->length, j->width, j->high);
			free(j->reply); j->reply = NULL;
		} else if ((j->what == GO || j->what == DO) && j->reply) {
			/* A line on how it went, for a move the title on one, then the page.
			   Laid out here, because a long one takes longer than a frame. */
			char *page = strchr(j->reply, '\n');
			snprintf(j->head, sizeof j->head, "%.*s", (int)strcspn(j->reply, "\n"), j->reply);
			if (j->what == GO && page) page = strchr(page + 1, '\n');
			if (page && page[1]) { j->page = page_new(j->reply, page + 1, j->width, j->size); j->reply = NULL; }
		}
		set_state(j, ANSWERED);
	}
	return NULL;
}

/* ---- the state of things ---- */

enum { OFF, LOBBY, COUNT, RACE, DONE };
enum { NO_MENU, CONTENTS, WHO, THIS_RACE, SETTINGS, CARDS, COVER, QUIT, NAMES };

/* The cards that aren't a view's to draw. */
enum { OTHER_CARD = 1 << 10, TORCH = 1 << 11, TOMATO = 1 << 12, COLOURS = 1 << 13, COVERS = 1 << 14 };
#define ON_PAGE (FX_INVERT | FX_FONT | FX_HIDE | FX_BLUR | FX_REDACT | FX_FLIP | FX_ALL | TORCH)

static const struct { const char *name; unsigned bit; } CARD_BITS[] = {
	{"invert", FX_INVERT}, {"font", FX_FONT}, {"hide", FX_HIDE}, {"blur", FX_BLUR}, {"redact", FX_REDACT}, {"flip", FX_FLIP},
	{"all", FX_ALL}, {"torch", TORCH}, {"tomato", TOMATO}, {"colours", COLOURS}, {"cookie", COVERS}, {"captcha", COVERS}, {"ransom", COVERS}};
static const char *THEMES[3] = {"dark", "light", "wiki"};

typedef struct {
	char id[12];
	unsigned card;
	int theme;
	float x, y;
	uint32_t until, landed;
} Hit;

#define HITS 14
#define NEWS 6

typedef struct {
	int number;
	View v;
	Job job, menu_job, picture_job;
	int stage, loading, how, won, theme;
	char id[40], race[20];
	char name[64], shown[64];              /* who they asked to be, and who the server says they are */
	int guest, renamed;
	char goal[700], score[60], back[40], brief[300];
	char *doc;                             /* what is shown, when it isn't an article */
	int clocked;                           /* the server runs the clock, in Rabbit */
	float ends;
	uint32_t started, load_at, count_until, hold_until, retry_at, moved_at, flash_until;
	int counted;
	char news[NEWS][260];
	int news_n;
	uint32_t news_from;
	Hit hits[HITS], coming[HITS];
	int hit_n, coming_n, pull;
	char rid[12];                          /* the cover they have just got rid of */

	int menu, menu_turn, menu_waits;       /* turn: which opening an answer is for */
	View m;
	char asked[600], queued[600];          /* what the menu shows, and what to ask when it can be */
	int queued_from, job_from, job_turn;
	uint32_t opened, refresh_at;
	char aim[600];                         /* a tomato in the hand */
} Player;

static Player players[4];
static Job poll_job;
static uint32_t poll_at, quit_until;
static int W, H, reached, tried;
static int seated;                         /* how many are playing on this Wii */
static float edge_x, edge_y;               /* how much of the picture the television hides */
static int pictures = 1, sounds = 1;

enum { MENU, ADDRESS, SIZE, CONTROLS, PLAYERS, GAME };
static int screen;
static int no_back;                        /* for the races started here */

static struct {
	char host[64], code[64], room[80];
	int port, number;
} server;

static struct {
	char id[20], kind[16], start[300], now[300], here[300], *results;
	int live, contents;
} race;

static int later(uint32_t t) { return (int32_t)(t - now_ms()) > 0; }
static void copy(char *to, int room, const char *from) { snprintf(to, room, "%s", from); }

static void play(Player *p, const char *name) {
	for (int i = 0; sounds && i < (int)(sizeof SOUNDS / sizeof *SOUNDS); i++)
		if (!strcmp(SOUNDS[i].name, name)) sound(p->number, i);
}

static void escape(char *out, int room, const char *s) {
	for (; *s && room > 4; s++) {
		int plain = (*s >= '0' && *s <= '9') || (*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z');
		int n = sprintf(out, plain ? "%c" : "%%%02X", (unsigned char)*s);
		out += n; room -= n;
	}
	*out = 0;
}

/* Cuts the next field off a line. */
static char *field(char **line) {
	char *s = *line ? *line : "", *tab = strchr(s, '\t');
	if (tab) *tab++ = 0;
	*line = tab;
	return s;
}

/* The path comes ready but for the join code. */
static void ask(Job *j, int what, const char *path, ...) {
	va_list ap;
	va_start(ap, path);
	int n = vsnprintf(j->path, sizeof j->path, path, ap);
	va_end(ap);
	if (*server.code && n < (int)sizeof j->path) {
		char code[200];
		escape(code, sizeof code, server.code);
		snprintf(j->path + n, sizeof j->path - n, "&code=%s", code);
	}
	copy(j->host, sizeof j->host, server.host);
	j->port = server.port; j->server = server.number; j->what = what; j->asked_at = now_ms();
	set_state(j, ASKED);
}

/* Something to read over the foot of the pane. They wait for each other. */
static void say(Player *p, const char *s) {
	if (!*s) return;
	if (p->news_n && !strcmp(p->news[p->news_n - 1], s)) return;
	if (p->news_n == NEWS) { memmove(p->news[1], p->news[2], sizeof p->news[0] * (NEWS - 2)); p->news_n--; }
	copy(p->news[p->news_n], sizeof p->news[0], s);
	if (!p->news_n++) p->news_from = now_ms();
}

/* The answer to something they just did, which goes before anything else. */
static void tell(Player *p, const char *s) {
	if (!*s) return;
	p->news_n = 0;
	say(p, s);
}

/* Shows something of our own, unless it is what is there already. */
static void show(Player *p, const char *html) {
	if (p->doc && !strcmp(p->doc, html)) return;
	float at = p->doc ? p->v.at : 0;
	free(p->doc);
	p->doc = strdup(html);
	char *mem = strdup(html);
	if (mem) view_show(&p->v, page_new(mem, mem, p->v.w, p->v.size));
	p->v.at = at;
}

static float elapsed(Player *p) {
	/* Waiting for a page costs nothing, but where the server runs the clock. */
	int32_t ms = (p->loading && !p->clocked ? p->load_at : now_ms()) - p->started;
	return ms > 0 ? ms / 1000.0f : 0;
}

static int foul(void) { return !strcmp(race.kind, "foul"); }

static Hit *has(Player *p, unsigned card) {
	for (int i = 0; i < p->hit_n; i++)
		if (p->hits[i].card & card && (!p->hits[i].until || later(p->hits[i].until))) return &p->hits[i];
	return NULL;
}

static unsigned effects(Player *p) {
	unsigned all = 0;
	for (int i = 0; i < p->hit_n; i++) all |= p->hits[i].card;
	return all;
}

/* ---- moving ---- */

enum { START, CLICK, BACK, AGAIN, PULL };

static void go(Player *p, int how, const char *title) {
	static const char *hows[] = {"start", "click", "back", "again", "pull"};
	char to[900];
	escape(to, sizeof to, title);
	if (!p->loading) p->load_at = now_ms();
	p->job.width = p->v.w; p->job.size = p->v.size;
	p->loading = 1; p->how = how;
	ask(&p->job, GO, "/api/wii/go?sid=%s&race=%s&how=%s&elapsed=%.1f&pictures=%d&title=%s", p->id, p->race, hows[how],
		p->stage == RACE ? elapsed(p) : 0.0f, pictures, to);
}

/* The way out of a race, by giving up or by the clock. */
static void leave(Player *p, const char *what) {
	float t = p->ends && !p->clocked && !strcmp(what, "timeup") ? p->ends : elapsed(p);
	p->stage = DONE; p->won = 0; p->hit_n = p->news_n = 0; *p->aim = 0;
	p->job.width = p->v.w; p->job.size = p->v.size;
	ask(&p->job, DO, "/api/wii/do?sid=%s&race=%s&what=%s&elapsed=%.1f", p->id, p->race, what, t);
}

static void default_name(Player *p) { snprintf(p->name, sizeof p->name, "Wii %d", p->number + 1); p->guest = 1; }

static void join(Player *p) {
	char name[200];
	escape(name, sizeof name, p->name);
	p->stage = LOBBY; *p->race = 0; *p->shown = 0;
	p->job.width = 200; p->job.size = 1;
	ask(&p->job, DO, "/api/wii/do?sid=%s&what=name&guest=%d&join=Wii%%20%d&name=%s", p->id, p->guest, p->number + 1, name);
}

static void save_names(void) {
	char line[320] = "";
	for (int i = 0; i < 4; i++) {
		if (i) strcat(line, "\t");
		if (!players[i].guest) strcat(line, players[i].name);
	}
	save("players.txt", line);
}

/* ---- menus ---- */

static void place_menu(Player *p) {
	View *v = &p->v, *m = &p->m;
	int side = p->menu == CONTENTS || p->menu == WHO, wide = v->w * 3 / 4;
	if (wide > 420) wide = 420;
	m->bare = 1; m->size = v->size;
	if (side) {
		m->w = wide; m->h = v->h - HEAD_H - 2; m->y = v->y + HEAD_H;
		m->x = p->menu == CONTENTS ? v->x + 2 : v->x + v->w - wide - 2;
	} else {
		int high = p->menu == QUIT ? 118 : v->h - HEAD_H - 16;
		if (high > v->h - HEAD_H - 16) high = v->h - HEAD_H - 16;
		m->w = v->w - 28 > 520 ? 520 : v->w - 28; m->h = high;
		m->x = v->x + (v->w - m->w) / 2; m->y = v->y + HEAD_H + (v->h - HEAD_H - high) / 2;
	}
}

/* from: 0 for something pressed on the page, 1 in the menu, 2 to keep the menu
   up to date. */
static void menu_ask(Player *p, const char *what, int from) {
	if (!idle(&p->menu_job)) {
		if (from < 2) { copy(p->queued, sizeof p->queued, what); p->queued_from = from; }
		return;
	}
	if (from) { copy(p->asked, sizeof p->asked, what); p->refresh_at = now_ms() + 1500; }
	if (from == 1) p->menu_waits = 1;
	p->job_from = from; p->job_turn = p->menu_turn;
	p->menu_job.width = p->m.w; p->menu_job.size = p->v.size;
	ask(&p->menu_job, DO, "/api/wii/do?sid=%s&race=%s&%s", p->id, p->race, what);
}

static void menu_page(Player *p, char *html) {
	float at = p->m.page ? p->m.at : 0;
	if (html) view_show(&p->m, page_new(html, html, p->m.w, p->v.size));
	p->m.at = at;
}

static void menu_ours(Player *p) {
	static char html[3000];
	int n = 0;
	if (p->menu == QUIT)
		n = snprintf(html, sizeof html, "<h1>Do you want to give up?</h1><p><a rel=\"*yes\">Yes, give up</a> \xc2\xb7 <a rel=\"*no\">No, keep racing</a></p>"
			"<p>1 again is yes, B is no.</p>");
	else {
		n = snprintf(html, sizeof html, "<h1>Settings</h1><h3>Size of the text</h3><p><a rel=\"*size -\">Smaller</a> \xc2\xb7 <a rel=\"*size +\">Bigger</a></p><h3>Colours</h3><p>");
		for (int i = 0; i < 3; i++) {
			static const char *names[] = {"Dark", "Light", "Wikipedia"};
			const char *dot = i ? " \xc2\xb7 " : "";
			if (i == p->theme) n += snprintf(html + n, sizeof html - n, "%s%s, now", dot, names[i]);
			else n += snprintf(html + n, sizeof html - n, "%s<a rel=\"*theme %d\">%s</a>", dot, i, names[i]);
		}
		n += snprintf(html + n, sizeof html - n, "</p><h3>For everybody on this Wii</h3><p>Sounds: <a rel=\"*sounds\">%s</a></p><p>Pictures, from the next page on: <a rel=\"*pictures\">%s</a></p>"
			"<h3>Buttons</h3><p class=\"li\">Up, Down: scroll</p><p class=\"li\">Left: contents</p><p class=\"li\">Right: players</p><p class=\"li\">+: this race</p>"
			"<p class=\"li\">2: your cards</p><p class=\"li\">1: give up</p><p class=\"li\">B: back, or close</p>", sounds ? "on" : "off", pictures ? "on" : "off");
	}
	menu_page(p, strdup(html));
}

static void shut(Player *p, int quiet) {
	if (p->menu == NO_MENU) return;
	p->menu = NO_MENU; p->menu_turn++; p->menu_waits = 0; *p->queued = 0;
	view_show(&p->m, NULL);
	if (!quiet) play(p, "close");
}

static void open_menu(Player *p, int which) {
	if (which == CONTENTS && !race.contents) { tell(p, "There is no contents list in this race"); play(p, "no"); return; }
	if (which == CARDS && !foul()) { tell(p, "There are no cards in this race"); play(p, "no"); return; }
	shut(p, 1);
	p->menu = which; p->opened = now_ms(); *p->asked = 0;
	place_menu(p);
	play(p, which == QUIT ? "ask" : which == COVER ? "pop" : "open");
	if (which == CONTENTS) menu_page(p, p->v.page ? page_contents(p->v.page, race.contents) : NULL);
	else if (which == QUIT || which == SETTINGS) menu_ours(p);
	else if (which == NAMES) {
		char what[60];
		snprintf(what, sizeof what, "what=names&as=Wii%%20%d", p->number + 1);
		menu_ask(p, what, 1);
	} else menu_ask(p, which == WHO ? "what=who" : which == THIS_RACE ? "what=race" : which == CARDS ? "what=cards" : "what=cover", 1);
}

static void menu_answered(Player *p) {
	Job *j = &p->menu_job;
	char *line = j->head, *reply = j->reply;
	Page *page = j->page;
	int from = p->job_from, ours = j->server == server.number && p->stage != OFF, here = p->job_turn == p->menu_turn && p->menu;
	set_state(j, IDLE);
	free(reply);
	if (!ours) { page_free(page); return; }
	const char *word = field(&line), *said = field(&line), *fine = field(&line), *noise = field(&line);
	if (from && here && from == 1) p->menu_waits = 0;
	if (!*word) {
		if (from < 2) { tell(p, "No answer from the server. Try that again."); play(p, "no"); }
		if (from == 1 && here && !p->m.page && p->menu != COVER) shut(p, 1);
		page_free(page);
		return;
	}
	if (from < 2) { tell(p, said); play(p, noise); }
	p->started -= atoi(fine) * 1000;
	if (!strcmp(word, "named")) p->renamed = 1;
	if (from && here) {
		if (page) {
			float at = p->m.at;
			/* A page that only came to be kept up to date stays where it was. */
			int same = from == 2 || p->menu == COVER;
			view_show(&p->m, page);
			if (same) p->m.at = at;
			page = NULL;
		} else if (strcmp(word, "error") || !p->m.page) {
			Hit *cover = has(p, COVERS);
			if (p->menu == COVER && cover) copy(p->rid, sizeof p->rid, cover->id);
			shut(p, 1);
		} else if (p->menu == CARDS || p->menu == COVER || p->menu == THIS_RACE)
			menu_ask(p, p->menu == CARDS ? "what=cards" : p->menu == COVER ? "what=cover" : "what=race", 2);
	}
	page_free(page);
	poll_at = now_ms();
}

/* Asks again for what changes by itself while it is being looked at. */
static void keep_menu(Player *p) {
	const char *what = p->menu == WHO ? "what=who" : p->menu == THIS_RACE ? "what=race" : p->menu == CARDS ? "what=cards" :
		p->menu == COVER ? "what=cover" : NULL;
	if (*p->queued && idle(&p->menu_job)) {
		char s[600];
		copy(s, sizeof s, p->queued);
		*p->queued = 0;
		menu_ask(p, s, p->queued_from);
	}
	if (!what || later(p->refresh_at) || !idle(&p->menu_job) || p->menu_waits) return;
	/* One card being looked at, or the target being read, isn't the list. */
	if ((p->menu == CARDS || p->menu == THIS_RACE) && strcmp(p->asked, what) && strncmp(p->asked, "what=vote", 9)) return;
	menu_ask(p, what, 2);
}

static void random_race(Player *p) {
	char start[60], target[60];
	int a = now_ms() % POOLED, b = (a + 1 + rand() % (POOLED - 1)) % POOLED;
	escape(start, sizeof start, POOL[a]); escape(target, sizeof target, POOL[b]);
	tell(p, "Starting...");
	p->job.width = 200; p->job.size = 1;
	ask(&p->job, DO, "/api/wii/do?sid=%s&what=random&start=%s&target=%s&back=%d", p->id, start, target, !no_back);
}

static void save_options(void) {
	char line[20];
	snprintf(line, sizeof line, "%d %d", pictures, sounds);
	save("options.txt", line);
}

static void tell_view(Player *p) {
	char what[90];
	if (p->stage != RACE || !foul()) return;
	snprintf(what, sizeof what, "what=view&theme=%s&w=%d&h=%d", THEMES[p->theme], p->v.w, p->v.h);
	menu_ask(p, what, 0);
}

/* A link pressed, on the page or in the menu. */
static void follow(Player *p, const char *to, int menu) {
	if (!strncmp(to, "*do:", 4)) {
		if (strstr(to, "&aim=1")) {
			copy(p->aim, sizeof p->aim, to + 4);
			shut(p, 1);
			play(p, "ask");
		} else { play(p, "click"); menu_ask(p, to + 4, menu); }
	} else if (!strncmp(to, "*heading ", 9)) { view_heading(&p->v, atoi(to + 9)); shut(p, 0); }
	else if (!strncmp(to, "*size ", 6)) {
		float size = p->v.size + (to[6] == '+' ? 0.06f : -0.06f);
		if (size > 0.45f && size < 1.4f) p->v.size = size;
		play(p, "click"); place_menu(p); menu_ours(p);
	} else if (!strncmp(to, "*theme ", 7)) {
		p->theme = atoi(to + 7) % 3;
		play(p, "click"); menu_ours(p); tell_view(p);
	} else if (!strcmp(to, "*sounds")) { sounds = !sounds; play(p, "yes"); save_options(); menu_ours(p); }
	else if (!strcmp(to, "*pictures")) { pictures = !pictures; play(p, "click"); save_options(); menu_ours(p); }
	else if (!strcmp(to, "*yes")) { shut(p, 1); play(p, "quit"); if (idle(&p->job)) leave(p, "quit"); }
	else if (!strcmp(to, "*no")) shut(p, 0);
	else if (!strcmp(to, "*names")) open_menu(p, NAMES);
	else if (!strcmp(to, "*back")) { no_back = !no_back; play(p, "click"); }
	else if (!strcmp(to, "*random") && !race.live) { play(p, "click"); random_race(p); }
	else if (!strcmp(to, "*coin")) menu_ask(p, "what=coin", 0);
}

/* ---- what the server said ---- */

static void land(Player *p, Hit *h) {
	h->landed = now_ms();
	if (h->card == COLOURS) {
		if (p->theme == h->theme) return;
		p->theme = h->theme;
		p->flash_until = now_ms() + 500;
		play(p, "flash");
		tell_view(p);
	} else play(p, h->card == TOMATO ? "splat" : h->card == COVERS ? "pop" : "hit");
}

/* What is on a player now, against what was. */
static void take_hits(Player *p) {
	for (int i = 0; i < p->coming_n; i++) {
		Hit *h = &p->coming[i], *was = NULL;
		for (int k = 0; k < p->hit_n; k++) if (!strcmp(p->hits[k].id, h->id)) was = &p->hits[k];
		if (was) h->landed = was->landed; else land(p, h);
	}
	memcpy(p->hits, p->coming, sizeof p->hits);
	p->hit_n = p->coming_n;
}

typedef struct {
	const char *phase, *score, *back, *goal, *name;
	float secs, clock, ends;
	int guest;
} Seat;

static void stands(Player *p, const Seat *s, uint32_t asked_at) {
	int fresh = strcmp(p->race, race.id);
	if (p->stage == OFF || !idle(&p->job) || p->retry_at) return;      /* next time, when it has settled */
	/* Asked before the last move was answered, so it is behind the times. */
	if ((int32_t)(asked_at - p->moved_at) < 0) return;
	copy(p->shown, sizeof p->shown, s->name);
	if (p->renamed) {
		p->renamed = 0;
		copy(p->name, sizeof p->name, s->name);
		p->guest = s->guest;
		if (s->guest) default_name(p);
		save_names();
	}
	if (!strcmp(s->phase, "none")) { p->stage = LOBBY; *p->race = 0; return; }
	if (!strcmp(s->phase, "late") || !strcmp(s->phase, "done")) {
		int late = *s->phase == 'l';
		if (p->stage == RACE || p->stage == COUNT) { shut(p, 1); play(p, "alarm"); }
		if (fresh) p->won = 0;
		copy(p->race, sizeof p->race, race.id);
		p->stage = late ? LOBBY : DONE;
		p->loading = 0; p->hit_n = 0;
		if (fresh) p->news_n = 0;
		return;
	}
	copy(p->goal, sizeof p->goal, s->goal);
	copy(p->score, sizeof p->score, s->score);
	copy(p->back, sizeof p->back, s->back);
	p->clocked = s->clock >= 0;
	p->ends = s->ends;
	if (fresh) {
		int resume = !strcmp(s->phase, "racing");
		copy(p->race, sizeof p->race, race.id);
		shut(p, 1);
		p->loading = p->won = p->hit_n = p->pull = p->counted = 0;
		*p->aim = *p->rid = 0;
		p->news_n = 0;
		p->stage = resume ? RACE : COUNT;
		p->started = now_ms() - (uint32_t)(s->secs * 1000);
		p->count_until = now_ms() + 3000;
		p->hold_until = now_ms();
		go(p, resume ? AGAIN : START, "");
	} else if (p->stage == RACE) take_hits(p);
	if (p->clocked && p->stage == RACE) p->started = now_ms() - (uint32_t)(s->clock * 1000);
}

static void hear(char *reply, uint32_t asked_at) {
	static Seat seats[4];
	int any = 0, seen[4] = {0};
	Player *p = NULL;
	for (char *line = reply, *end; line && *line; line = end) {
		if ((end = strchr(line, '\n'))) *end++ = 0;
		char *word = field(&line);
		if (!strcmp(word, "room")) copy(server.room, sizeof server.room, field(&line));
		else if (!strcmp(word, "here")) copy(race.here, sizeof race.here, field(&line));
		else if (!strcmp(word, "now")) copy(race.now, sizeof race.now, field(&line));
		else if (!strcmp(word, "start")) copy(race.start, sizeof race.start, field(&line));
		else if (!strcmp(word, "results")) { free(race.results); race.results = strdup(field(&line)); }
		else if (!strcmp(word, "race")) {
			any = 1;
			copy(race.id, sizeof race.id, field(&line));
			race.live = atoi(field(&line));
			copy(race.kind, sizeof race.kind, field(&line));
			race.contents = atoi(field(&line));
		} else if (!strcmp(word, "seat")) {
			char *id = field(&line);
			p = NULL;
			for (int i = 0; i < 4; i++) if (!strcmp(players[i].id, id)) p = &players[i];
			if (!p) continue;
			Seat *s = &seats[p->number];
			seen[p->number] = 1;
			p->coming_n = 0;
			s->phase = field(&line); s->secs = atof(field(&line)); s->clock = atof(field(&line)); s->ends = atof(field(&line));
			s->score = field(&line); s->back = field(&line); s->goal = field(&line); s->name = field(&line);
			s->guest = atoi(field(&line));
		} else if (!p || p->stage == OFF) continue;
		else if (!strcmp(word, "brief")) copy(p->brief, sizeof p->brief, field(&line));
		else if (!strcmp(word, "news")) { play(p, field(&line)); say(p, field(&line)); }
		else if (!strcmp(word, "pull")) p->pull = 1;
		else if (!strcmp(word, "hit") && p->coming_n < HITS) {
			Hit h = {.card = OTHER_CARD};
			copy(h.id, sizeof h.id, field(&line));
			const char *card = field(&line);
			for (int i = 0; i < (int)(sizeof CARD_BITS / sizeof *CARD_BITS); i++) if (!strcmp(CARD_BITS[i].name, card)) h.card = CARD_BITS[i].bit;
			float left = atof(field(&line));
			h.until = left > 0 ? now_ms() + (uint32_t)(left * 1000) : 0;
			const char *scheme = field(&line);
			for (int i = 0; i < 3; i++) if (!strcmp(THEMES[i], scheme)) h.theme = i;
			h.x = atof(field(&line)); h.y = atof(field(&line));
			p->coming[p->coming_n++] = h;
		}
	}
	if (!any) { *race.id = 0; *race.kind = 0; race.live = 0; }
	for (int i = 0; i < 4; i++) if (seen[i]) stands(&players[i], &seats[i], asked_at);
}

static void answered(Player *p) {
	Job *j = &p->job;
	char *line = j->head, *reply = j->reply;
	Page *page = j->page;
	int what = j->what, ours = j->server == server.number && p->stage != OFF;
	set_state(j, IDLE);
	free(reply);
	if (!ours) { page_free(page); p->loading = 0; return; }
	const char *word = field(&line), *said = field(&line), *fine = field(&line);
	p->moved_at = poll_at = now_ms();
	if (what == DO) {
		/* Taking a seat, or the end of a race: said until it is heard. */
		if (!*word) p->retry_at = now_ms() + 2000;
		else { say(p, said); play(p, field(&line)); }
		page_free(page);
		return;
	}
	if (!strcmp(word, "ok") || !strcmp(word, "won")) {
		float wait = atof(field(&line));
		copy(p->score, sizeof p->score, field(&line));
		copy(p->back, sizeof p->back, field(&line));
		copy(p->goal, sizeof p->goal, field(&line));
		say(p, said);
		if (p->how == PULL) p->pull = 0;
		if (p->how == CLICK) {
			/* Everything that was only on that page stays behind with it. */
			int n = 0;
			for (int i = 0; i < p->hit_n; i++) if (!(p->hits[i].card & ON_PAGE)) p->hits[n++] = p->hits[i];
			p->hit_n = n;
		}
		if (p->how != START) play(p, field(&line));
		if (page) {
			free(p->doc); p->doc = NULL;
			view_show(&p->v, page);
			if (p->menu == CONTENTS) shut(p, 1);
			page = NULL;
		}
		p->started += (p->clocked ? 0 : now_ms() - p->load_at) - atoi(fine) * 1000;
		p->loading = 0;
		if (p->how == START && wait > 0) p->hold_until = p->count_until + (uint32_t)(wait * 1000);
		if (!strcmp(word, "won")) { p->stage = DONE; p->won = 1; p->hit_n = p->news_n = 0; shut(p, 1); }
	} else {
		say(p, *word ? said : "No answer from the server, trying again");
		play(p, "no");
		/* Wikipedia was slow or the Wi-Fi dropped. Without an answer nobody
		   knows whether the click counted, so ask where we are; a start has
		   nowhere else to be, and is asked for until it comes. */
		if (!*word || p->how == START || p->how == AGAIN) p->retry_at = now_ms() + 2000;
		else { p->started += p->clocked ? 0 : now_ms() - p->load_at; p->loading = 0; p->pull = 0; }
	}
	page_free(page);
}

/* Asks again for what never got an answer. */
static void retry(Player *p) {
	if (!p->retry_at || later(p->retry_at) || !idle(&p->job)) return;
	p->retry_at = 0;
	if (p->stage == OFF) return;
	if (p->job.what == DO) { p->job.server = server.number; set_state(&p->job, ASKED); }
	else if ((p->stage != RACE && p->stage != COUNT) || strcmp(p->race, race.id)) p->loading = 0;
	else go(p, p->how == START ? START : AGAIN, "");
}

static void picture_step(Player *p) {
	Job *j = &p->picture_job;
	char src[600], to[1400];
	if (state_of(j) == ANSWERED) {
		void *got = j->picture;
		int same = page_number(p->v.page) == j->number, which = j->which;
		set_state(j, IDLE);
		if (same) picture_set(p->v.page, which, got); else picture_free(got);
	}
	if (!idle(j) || p->stage != RACE || p->doc) return;
	j->which = picture_wanted(&p->v, src, sizeof src, &j->width, &j->high);
	if (j->which < 0) return;
	j->number = page_number(p->v.page);
	escape(to, sizeof to, src);
	ask(j, GET_PICTURE, "/api/wii/picture?src=%s", to);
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
	*server.room = *race.id = *race.kind = *race.now = *race.here = 0; race.live = 0;
	server.number++;
	reached = tried = 0;
	poll_at = now_ms();
	for (int i = 0; i < 4; i++) { shut(&players[i], 1); players[i].stage = OFF; players[i].retry_at = 0; *players[i].race = 0; }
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
	static char html[16384];
	char start[260] = "", who[200];
	/* The name can have a & or a < in it, and this is a page. */
	int n = 0;
	for (const char *s = *p->shown ? p->shown : p->name; *s && n < (int)sizeof who - 8; s++)
		n += sprintf(who + n, *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : "%c", *s);
	who[n] = 0;
	if (!race.live)
		snprintf(start, sizeof start, "<p><a rel=\"*random\">Start a random race</a></p><p><a rel=\"*back\">Going back: %s</a></p>", no_back ? "not allowed" : "allowed");
	if (p->stage == OFF) snprintf(html, sizeof html, "<h1>%s</h1><p>Taking a seat...</p>", who);
	else if (p->stage == LOBBY)
		snprintf(html, sizeof html, "<h1>%s, you're in</h1><p><a rel=\"*names\">Play as somebody else</a></p>%s<p>%s at %s.</p>", who, start,
			race.live ? "A race is on. You're in for the next one. Others play" : "Any game can be started on a phone or a computer,", place());
	else
		snprintf(html, sizeof html, "<h1>%s</h1>%s%s<p><a rel=\"*names\">This is %s. Play as somebody else</a></p>",
			p->won ? "You made it!" : race.live ? "Still racing..." : "Results", start, race.results ? race.results : "", who);
	show(p, html);
}

static void centered(const char *s, float y, float size, uint32_t color) {
	text(s, (W - measure(s, size)) / 2, y, size, color);
}

static void arrow(float x, float y, float size, uint32_t color) { tri(x, y, x + size, y, x, y + size, color); }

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
	char said[7][260], line[700];
	float at[7][4], wide = 460;
	snprintf(said[0], sizeof *said, "Join the race");
	snprintf(said[1], sizeof *said, "Pictures in articles: %s", pictures ? "on" : "off");
	snprintf(said[2], sizeof *said, "Sounds: %s", sounds ? "on" : "off");
	snprintf(said[3], sizeof *said, "Controls");
	snprintf(said[4], sizeof *said, "Server: %s", *server.host ? place() : "not set");
	snprintf(said[5], sizeof *said, "Screen size");
	snprintf(said[6], sizeof *said, "Leave");

	centered("WikiRace", 34, 1.6f, FG);
	if (!*server.host) copy(line, sizeof line, "Set the server's address to begin");
	else if (online() < 0) copy(line, sizeof line, "This Wii isn't connected to the internet");
	else if (reached) snprintf(line, sizeof line, "Connected to %s", place());
	else snprintf(line, sizeof line, tried ? "No answer from %s" : "Connecting to %s...", place());
	centered(line, 80, 0.72f, reached ? GOOD : tried || online() < 0 ? BAD : DIM);
	if (reached) {
		clip(edge_x + 10, 0, W - 2 * edge_x - 20, H);
		if (*race.now && race.live) snprintf(line, sizeof line, "On now: %s", race.now);
		else copy(line, sizeof line, "No race on right now");
		centered(line, 101, 0.72f, DIM);
		snprintf(line, sizeof line, *race.here ? "Here: %s" : "Nobody else is here yet", race.here);
		centered(line, 122, 0.72f, DIM);
		clip(0, 0, W, H);
	}
	for (int i = 0; i < 7; i++) {
		at[i][0] = (W - wide) / 2; at[i][1] = 156 + i * 39; at[i][2] = wide; at[i][3] = 34;
	}
	int go = choose(pads, &on, 7, at, 0);
	for (int i = 0; i < 7; i++)
		centered(said[i], at[i][1] + 3, 0.92f, i == on ? BG : i == 0 && !reached ? DIM : FG);
	if (go == 0 && reached) screen = PLAYERS;
	if (go == 1) { pictures = !pictures; save_options(); }
	if (go == 2) { sounds = !sounds; save_options(); play(&players[0], "yes"); }
	if (go == 3) screen = CONTROLS;
	if (go == 4) set_up();
	if (go == 5) screen = SIZE;
	return go == 6;
}

static void controls_frame(const Pad pads[4]) {
	static const char *said[][2] = {{"Point and A", "follow a link"}, {"B", "back a page, if the race allows it"},
		{"Up and Down", "scroll the page, or the menu that is open"}, {"Left", "contents, if the race allows them"}, {"Right", "where the others are"},
		{"+", "this race: what to find, the rules, the vote"}, {"-", "settings: text size, colours, sounds"},
		{"2", "your cards, in Foul play"}, {"1", "give up"}, {"HOME", "to the menu"}};
	unsigned hit = 0;
	centered("Controls", 42, 1.3f, FG);
	for (int i = 0; i < 10; i++) {
		text(said[i][0], W / 2 - 120 - measure(said[i][0], 0.8f), 92 + i * 29, 0.8f, LINK);
		text(said[i][1], W / 2 - 104, 92 + i * 29, 0.8f, FG);
	}
	centered("The same button, Left, Right or B closes a menu again.", 386, 0.72f, DIM);
	centered("A or B: back", 408, 0.72f, DIM);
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
		shut(p, 1);
		/* Or everybody else would be waiting for somebody who has gone. */
		if ((p->stage == RACE || p->stage == COUNT) && idle(&p->job)) leave(p, "quit");
		p->stage = OFF; p->retry_at = 0; p->loading = 0; p->hit_n = p->news_n = 0; *p->race = *p->aim = 0;
	}
	seated = 0;
	screen = MENU;
}

/* ---- what lies over a page ---- */

/* Everything black but around where they point. */
static void darkness(Player *p, const Pad *pad) {
	View *v = &p->v;
	float r = v->h * 0.3f, x = v->x + v->w / 2, y = v->y + v->h * 0.45f;
	if (r > 100) r = 100;
	if (pad->aims) { x = pad->x; y = pad->y; }
	for (int i = 0; i < 28; i++) {
		float a = i * 0.224399f, b = (i + 1) * 0.224399f;
		float c = cosf(a), s = sinf(a), d = cosf(b), t = sinf(b);
		tri(x + c * r, y + s * r, x + c * 1800, y + s * 1800, x + d * 1800, y + t * 1800, 0x000000ff);
		tri(x + c * r, y + s * r, x + d * 1800, y + t * 1800, x + d * r, y + t * r, 0x000000ff);
	}
}

static float splat_size(const View *v) { return 0.95f * sqrtf((float)v->w * v->h) / 2; }

static void splat(float x, float y, float size, float turn, uint32_t color) {
	static const float R[20] = {84, 72, 98, 70, 80, 90, 72, 100, 74, 84, 94, 70, 82, 98, 72, 88, 76, 96, 70, 86};
	for (int i = 0; i < 100; i++) {
		/* Five steps between one bulge and the next, eased, so that it is round. */
		float a = i * 0.0628319f + turn, b = a + 0.0628319f, r, s, t = (i % 5) / 5.0f, q = t + 0.2f;
		r = (R[i / 5] + (R[(i / 5 + 1) % 20] - R[i / 5]) * t * t * (3 - 2 * t)) * size / 100;
		s = (R[i / 5] + (R[(i / 5 + 1) % 20] - R[i / 5]) * q * q * (3 - 2 * q)) * size / 100;
		tri(x, y, x + cosf(a) * r, y + sinf(a) * r, x + cosf(b) * s, y + sinf(b) * s, color);
	}
}

static void tomato(Player *p, const Hit *h) {
	View *v = &p->v;
	float left = h->until ? (int32_t)(h->until - now_ms()) / 1000.0f : 40, new = (now_ms() - h->landed) / 180.0f;
	float size = splat_size(v) * (0.6f + 0.4f * left / 40) * (new < 1 ? 2.2f - 1.2f * new : 1);
	float x = v->x + h->x * v->w, y = v->y + HEAD_H + h->y * (v->h - HEAD_H) + (1 - left / 40) * v->h * 0.12f;
	uint32_t see = left < 4 ? left < 0 ? 0 : (uint32_t)(left / 4 * 255) : 255;
	/* It runs down the glass as it goes. */
	for (int i = -1; i < 2; i++) {
		float d = size * (0.7f + (40 - left) / 40 * (0.5f + 0.2f * i));
		box(x + i * size * 0.35f - 4, y, 9, d, 0xb3201a00 | see);
	}
	splat(x, y, size, 0, 0xb3201a00 | see);
	splat(x, y, size * 0.76f, 0.1f, 0xdc3a2c00 | see);
	splat(x, y, size * 0.46f, 0.45f, 0xef6a4c00 | see);
	for (int i = 0; i < 6; i++) splat(x + cosf(i * 1.05f) * size * 0.26f, y + sinf(i * 1.05f) * size * 0.2f, size * 0.05f, i, 0xf6d98a00 | see);
}

static int under_tomato(Player *p, const Pad *pad) {
	Hit *h = has(p, TOMATO);
	if (!h) return 0;
	float left = (int32_t)(h->until - now_ms()) / 1000.0f, r = splat_size(&p->v) * 0.72f * (0.6f + 0.4f * left / 40);
	float x = pad->x - p->v.x - h->x * p->v.w, y = pad->y - p->v.y - HEAD_H - h->y * (p->v.h - HEAD_H);
	return x * x + y * y < r * r;
}

/* ---- one player ---- */

static void heading(Player *p, int connected) {
	View *v = &p->v;
	const Look *look = &LOOKS[p->theme];
	char right[90] = "";
	float y = v->y + 3, x = v->x + 6, edge = v->x + v->w - 6;
	if (p->stage == RACE) {
		float s = elapsed(p);
		if (p->ends > 0) s = p->ends > s ? p->ends - s : 0;
		snprintf(right, sizeof right, "%s  %d:%02d%s", p->score, (int)s / 60, (int)s % 60, p->ends > 0 ? " left" : "");
		edge -= measure(right, FINE);
		text(right, edge, y, FINE, look->dim);
	}
	clip(v->x, v->y, edge - v->x - 4, HEAD_H);
	if (p->loading && p->stage == RACE && now_ms() - p->load_at > 300) text("Loading...", x, y, FINE, look->dim);
	else if (p->stage == RACE || p->stage == COUNT) {
		if (p->stage == RACE && *p->back) { x = text(p->back, x, y, FINE, look->link); x += 8; }
		text(p->goal, x, y, FINE, look->fg);
	} else text(connected ? *p->shown ? p->shown : p->name : "Press a button on this player's remote", x, y, FINE, connected ? look->fg : look->dim);
	clip(0, 0, W, H);
}

/* The buttons that are the same whatever is being pointed at. */
static void buttons(Player *p, unsigned hit) {
	static const struct { unsigned button; int menu; } opens[] = {{B_LEFT, CONTENTS}, {B_RIGHT, WHO}, {B_PLUS, THIS_RACE}, {B_MINUS, SETTINGS}, {B_2, CARDS}, {B_1, QUIT}};
	int which = NO_MENU, racing = p->stage == RACE;
	for (int i = 0; i < 6; i++) if (hit & opens[i].button) which = opens[i].menu;
	if (*p->aim) {
		if (hit & B_B) { *p->aim = 0; play(p, "close"); tell(p, "You still have it"); }
		return;
	}
	/* What covers a page can't be closed, only dealt with or looked past. */
	if (p->menu != NO_MENU && p->menu != COVER) {
		if (p->menu == QUIT && hit & B_1) { follow(p, "*yes", 1); return; }
		if (p->menu == CARDS && hit & B_B && *p->asked && strcmp(p->asked, "what=cards")) { play(p, "click"); menu_ask(p, "what=cards", 1); return; }
		if (hit & (B_LEFT | B_RIGHT | B_B) || which == p->menu) { shut(p, 0); return; }
		if (which == NO_MENU) return;
	}
	if (which == SETTINGS || which == WHO || which == THIS_RACE || (which && racing)) {
		if (which == SETTINGS || *race.id) open_menu(p, which);
	} else if (hit & B_B && racing && p->menu == NO_MENU) {
		if (*p->back && idle(&p->job) && !p->loading) { play(p, "click"); go(p, BACK, ""); }
		else if (!*p->back) { play(p, "no"); tell(p, "There is no going back from here"); }
	}
}

static void aiming(Player *p, const Pad *pad) {
	View *v = &p->v;
	float x = pad->aims ? pad->x : v->x + v->w / 2, y = pad->aims ? pad->y : v->y + v->h / 2;
	int inside = x > v->x && x < v->x + v->w && y > v->y + HEAD_H && y < v->y + v->h;
	clip(v->x + 2, v->y + HEAD_H, v->w - 4, v->h - HEAD_H - 2);
	box(v->x, v->y, v->w, v->h, 0x000000a0);
	if (inside) splat(x, y, splat_size(v), 0, 0xdc3a2c90);
	clip(0, 0, W, H);
	toast(v, "Their screen. Point at where it should land and press A. B: keep it.", BAD);
	if (!(pad->pressed & B_A) || !inside) return;
	char what[700];
	/* Without the mark that it had to be aimed. */
	char *mark = strstr(p->aim, "&aim=1");
	if (mark) memmove(mark, mark + 6, strlen(mark + 6) + 1);
	snprintf(what, sizeof what, "%s&x=%.3f&y=%.3f", p->aim, (x - v->x) / v->w, (y - v->y - HEAD_H) / (v->h - HEAD_H));
	*p->aim = 0;
	play(p, "throw");
	menu_ask(p, what, 0);
}

static void act(Player *p, const Pad *pad, int link) {
	char to[600];
	if (p->stage == OFF) return;
	if (link == NOT_A_LINK) { tell(p, "That isn't really a link"); play(p, "no"); return; }
	if (link >= 0 && !p->retry_at) {
		link_name(p->v.page, link, to, sizeof to);
		if (*to == '*') { if (p->stage != RACE || !under_tomato(p, pad)) follow(p, to, 0); }
		else if (p->stage != RACE || p->doc || !idle(&p->job)) return;
		else if (under_tomato(p, pad)) { tell(p, "There's a tomato on that link"); play(p, "splat"); }
		else { play(p, "click"); go(p, CLICK, to); }
	} else if (p->stage == RACE && idle(&p->job) && !p->retry_at && !p->loading) {
		if (p->ends > 0 && !p->clocked && elapsed(p) >= p->ends) { shut(p, 1); leave(p, "timeup"); }
		else if (p->pull) go(p, PULL, "");
	}
}

static void player_frame(Player *p, const Pad *pad) {
	View *v = &p->v;
	uint32_t color = COLORS[p->number];
	char line[320];
	if (p->stage == OFF && reached && idle(&p->job)) join(p);
	if (p->stage == COUNT && !later(p->count_until) && !p->loading) {
		p->stage = RACE;
		if (!p->clocked) p->started = now_ms();
		if (later(p->hold_until)) p->hold_until = now_ms() + (p->hold_until - p->count_until);
		play(p, "go");
		tell_view(p);
	}
	if (p->stage == OFF || p->stage == LOBBY || p->stage == DONE) between(p);

	int racing = p->stage == RACE, waits = racing && later(p->hold_until), counting = p->stage == COUNT || waits;
	Hit *cover = racing ? has(p, COVERS) : NULL;
	if (cover && p->menu == NO_MENU && strcmp(cover->id, p->rid) && !*p->aim) open_menu(p, COVER);
	if (p->menu == COVER && !cover) shut(p, 0);
	if (pad->pressed && !counting) buttons(p, pad->pressed);
	int free = p->menu == NO_MENU && !*p->aim;

	Pad still = *pad;
	if (!free) { still.held = still.pressed = 0; still.aims = 0; }
	int busy = counting || p->loading;
	unsigned fx = racing ? effects(p) : 0;
	int link = view_frame(v, &still, color, &LOOKS[p->theme], fx & 0x3ff, busy);

	clip(v->x + 2, v->y + HEAD_H, v->w - 4, v->h - HEAD_H - 2);
	Hit *t = racing ? has(p, TOMATO) : NULL;
	if (t) tomato(p, t);
	if (fx & TORCH && !counting) darkness(p, pad);
	if (later(p->flash_until)) box(v->x, v->y, v->w, v->h, 0xffffff00 | (uint32_t)((p->flash_until - now_ms()) * 255 / 500));
	clip(0, 0, W, H);

	if (counting) {
		uint32_t until = waits ? p->hold_until : p->count_until;
		int left = later(until) ? (until - now_ms() + 999) / 1000 : 0;
		box(v->x + 2, v->y + HEAD_H, v->w - 4, v->h - HEAD_H - 2, LOOKS[p->theme].bg);
		if (left) snprintf(line, sizeof line, "%d", left); else copy(line, sizeof line, "...");
		text(line, v->x + (v->w - measure(line, 2.4f)) / 2, v->y + v->h / 2 - 58, 2.4f, color);
		text(race.start, v->x + (v->w - measure(race.start, 0.72f)) / 2, v->y + v->h / 2 + 8, 0.72f, LOOKS[p->theme].dim);
		toast(v, waits ? "You're in the lead, so you start a little later" : p->brief, color);
		if (left != p->counted && left) play(p, "tick");
		p->counted = left;
	}
	heading(p, pad->connected);

	if (*p->aim) aiming(p, pad);
	else if (p->menu) {
		place_menu(p);
		View *m = &p->m;
		float in = (now_ms() - p->opened) / 130.0f;
		if (p->menu != CONTENTS && p->menu != WHO) box(v->x + 2, v->y + HEAD_H, v->w - 4, v->h - HEAD_H - 2, 0x00000080);
		if (in < 1) {
			/* It slides in from the side it belongs to. */
			float w = m->w * in;
			box(p->menu == WHO ? m->x + m->w - w : p->menu == CONTENTS ? m->x : m->x + (m->w - w) / 2, m->y, w, m->h, color);
		} else {
			int press = view_frame(m, pad, color, &LOOKS[p->theme], 0, p->menu_waits);
			clip(0, 0, W, H);
			if (!m->page) text("...", m->x + 12, m->y + 8, 0.8f, LOOKS[p->theme].dim);
			else if (press >= 0) {
				char to[600];
				link_name(m->page, press, to, sizeof to);
				follow(p, to, 1);
			}
		}
	}
	if (p->news_n) {
		/* Long enough to read, but not when there is more to come. */
		if (now_ms() - p->news_from > (p->news_n > 1 ? 1500 : 3500)) {
			memmove(p->news[0], p->news[1], sizeof p->news[0] * (NEWS - 1));
			p->news_n--;
			p->news_from = now_ms();
		}
		if (p->news_n && !*p->aim) toast(v, p->news[0], color);
	}
	act(p, &still, busy ? -1 : link);
	keep_menu(p);
	if (pictures) picture_step(p);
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
	for (int i = 0; i < seated; i++) player_frame(&players[i], &pads[i]);
}

void game_init(const Saved *saved, int width, int height) {
	W = width; H = height;
	srand(now_ms());
	sscanf(saved->options, "%d %d", &pictures, &sounds);
	const char *name = saved->names;
	for (int i = 0; i < 4; i++) {
		Player *p = &players[i];
		p->number = i;
		snprintf(p->id, sizeof p->id, "wii-%.24s-%d", saved->console, i + 1);
		default_name(p);
		int n = strcspn(name, "\t\r\n");
		if (n) { snprintf(p->name, sizeof p->name, "%.*s", n, name); p->guest = 0; }
		name += n + (name[n] == '\t');
		p->v.size = 0.72f;
		spawn(work, &p->job);
		spawn(work, &p->menu_job);
		spawn(work, &p->picture_job);
	}
	spawn(work, &poll_job);
	use_server(saved->server);
	/* Every television hides a different amount, so the first start asks. */
	screen = MENU;
	if (sscanf(saved->edges, "%f %f", &edge_x, &edge_y) != 2) {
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
			if (reached) hear(poll_job.reply, poll_job.asked_at);
			poll_at = now_ms() + 700;
		}
		free(poll_job.reply); poll_job.reply = NULL;
		set_state(&poll_job, IDLE);
	}
	for (int i = 0; i < 4; i++) {
		if (state_of(&players[i].job) == ANSWERED) answered(&players[i]);
		if (state_of(&players[i].menu_job) == ANSWERED) menu_answered(&players[i]);
		retry(&players[i]);
		if (players[i].stage != OFF) { strcat(seats, *seats ? "," : ""); strcat(seats, players[i].id); }
		home |= pads[i].pressed & B_HOME;
	}
	if (*server.host && state_of(&poll_job) == IDLE && !later(poll_at)) ask(&poll_job, POLL, "/api/wii?seats=%s", seats);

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
