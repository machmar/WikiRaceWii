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
#define DARK (&LOOKS[0])

static const uint32_t COLORS[4] = {0x79c0ffff, 0x7ee787ff, 0xffa657ff, 0xd2a8ffff};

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
			if (page && page[1]) { 
				/* The target can be read in a menu, and is an article there too. */
				j->page = page_new(j->reply, page + 1, j->width, j->size, j->what == GO || !strncmp(j->head, "article", 7));
				j->reply = NULL;
			}
		}
		set_state(j, ANSWERED);
	}
	return NULL;
}

/* ---- the state of things ---- */

enum { OFF, LOBBY, COUNT, RACE, DONE };
enum { NO_MENU, CONTENTS, WHO, THIS_RACE, SETTINGS, CARDS, COVER, QUIT, NAMES, MAKE };
enum { NO_KEYS, FIND, NAME, TITLE };

/* The cards that aren't a view's to draw. */
enum { OTHER_CARD = 1 << 10, TORCH = 1 << 11, TOMATO = 1 << 12, COLOURS = 1 << 13, COVERS = 1 << 14 };
#define ON_PAGE (FX_INVERT | FX_FONT | FX_HIDE | FX_BLUR | FX_REDACT | FX_FLIP | FX_ALL | TORCH)

static const struct { const char *name; unsigned bit; } CARD_BITS[] = {
	{"invert", FX_INVERT}, {"font", FX_FONT}, {"hide", FX_HIDE}, {"blur", FX_BLUR}, {"redact", FX_REDACT}, {"flip", FX_FLIP},
	{"all", FX_ALL}, {"torch", TORCH}, {"tomato", TOMATO}, {"colours", COLOURS}, {"cookie", COVERS}, {"captcha", COVERS}, {"ransom", COVERS}};
static const char *THEMES[3] = {"dark", "light", "wiki"};

typedef struct {
	char id[12], name[14];
	unsigned card;
	int theme;
	float x, y;
	uint32_t until, landed;
} Hit;

#define HITS 14
#define NEWS 6

typedef struct {
	int number;
	float x, y, w, h;                      /* the whole pane; v is the page in it */
	View v;
	Job job, menu_job, picture_job;
	int stage, loading, how, won, theme;
	char id[40], race[20];
	char name[64], shown[64];              /* who they asked to be, and who the server says they are */
	int guest, renamed;
	char goal[700], score[60], back[40], brief[300];
	char *doc;                             /* what is shown, when it isn't an article */
	char *lobby;                           /* what the server has for them between races */
	int clocked;                           /* the server runs the clock, in Rabbit */
	float ends;
	uint32_t started, load_at, count_until, hold_until, retry_at, moved_at, flash_until;
	int counted, ticked;
	uint32_t count_at, won_at, shaken, splash_at;
	int splash;                            /* a card that has just landed: its picture, */
	char splashed[40];                     /* and its name */
	int queue[4], queued_n;                /* sounds waiting for the one before them */
	uint32_t loud_until;
	int keys, found, found_at;             /* the keyboard: what for, and where in the page */
	char typed[40], typed_for[12];         /* for: which end of a race a title is */
	uint32_t keys_at;
	char gold[300];
	int gold_page;
	char news[NEWS][260];
	int news_n;
	uint32_t news_from, news_new;
	Hit hits[HITS], coming[HITS];
	int hit_n, coming_n, pull;
	char rid[12];                          /* the cover they have just got rid of */

	int menu, menu_turn, menu_waits;       /* turn: which opening an answer is for */
	View m;
	char asked[600], queued[600];          /* what the menu shows, and what to ask when it can be */
	int queued_from, job_from, job_turn;
	char first[260];                       /* what race setup opens with, if not its first page */
	uint32_t opened, refresh_at, said_sum;
	char aim[600];                         /* a tomato in the hand */
} Player;

static Player players[4];
static Job poll_job;
static uint32_t poll_at, quit_until;
static int W, H, reached, tried;
static int seated;                         /* how many are playing on this Wii */
static float edge_x, edge_y;               /* how much of the picture the television hides */
static int pictures = 1, sounds = 1, speaker;    /* speaker: which way of the two */

enum { MENU, ADDRESS, SIZE, CONTROLS, PLAYERS, GAME };
static int screen;

static struct {
	char host[64], code[64], room[80];
	int port, number;
} server;

static struct {
	char id[20], kind[16], start[300], now[300], here[300];
	int live, contents, find;
} race;

#define HEAD 27                            /* the line along the top of a pane */

static int later(uint32_t t) { return (int32_t)(t - now_ms()) > 0; }
static void copy(char *to, int room, const char *from) { snprintf(to, room, "%s", from); }

/* A remote can only play one thing at a time: started over another, both are lost
   and sometimes everything after them. So they wait their turn, the newest few. */
static void play(Player *p, const char *name) {
	if (!sounds || !*name) return;
	for (int i = 0; i < (int)(sizeof SOUNDS / sizeof *SOUNDS); i++) {
		if (strcmp(SOUNDS[i].name, name)) continue;
		/* A click is only worth hearing at once. */
		if (p->queued_n && !strcmp(name, "click")) return;
		if (p->queued_n == 3) { memmove(p->queue, p->queue + 1, 2 * sizeof(int)); p->queued_n--; }
		p->queue[p->queued_n++] = i;
	}
}

static void sound_step(Player *p) {
	if (!p->queued_n || later(p->loud_until)) return;
	int which = p->queue[0];
	memmove(p->queue, p->queue + 1, 3 * sizeof(int));
	p->queued_n--;
	sound(p->number, which);
	p->loud_until = now_ms() + SOUNDS[which].length / 6 + 45;       /* 6 samples to a millisecond */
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
	if (!p->news_n++) p->news_from = p->news_new = now_ms();
}

/* The answer to something they just did, which goes before anything else. */
static void tell(Player *p, const char *s) {
	if (!*s) return;
	p->news_n = 0;
	say(p, s);
}

/* Shows something that isn't an article, unless it is what is there already. */
static void show(Player *p, const char *html) {
	if (p->doc && !strcmp(p->doc, html)) return;
	float at = p->doc ? p->v.at : 0;
	uint32_t born = p->v.born;
	int had = p->doc != NULL;
	free(p->doc);
	p->doc = strdup(html);
	char *mem = strdup(html);
	if (mem) view_show(&p->v, page_new(mem, mem, p->v.w, p->v.size, 0));
	p->v.at = at;
	/* Only comes in tile by tile the first time. */
	if (had) p->v.born = born;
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

static float menu_size(Player *p) { return p->v.size > 17 ? 17 : p->v.size < 13 ? 13 : p->v.size; }

static void place_menu(Player *p) {
	View *m = &p->m;
	float top = p->y + HEAD + 3, room = p->h - HEAD - 6, in = ease((now_ms() - p->opened) / 220.0f), wide = p->w * 0.78f;
	m->size = menu_size(p);
	m->cut_x = p->x + 2; m->cut_y = p->y + HEAD; m->cut_w = p->w - 4; m->cut_h = p->h - HEAD - 2;
	if (p->menu == CONTENTS || p->menu == WHO) {
		/* Slides in from the side it belongs to. */
		if (wide > 400) wide = 400;
		m->w = wide; m->h = room; m->y = top;
		m->x = p->menu == CONTENTS ? p->x + 3 - (1 - in) * wide : p->x + p->w - 3 - wide * in;
	} else {
		float high = p->menu == QUIT ? 132 : room - 4;
		if (high > room - 4) high = room - 4;
		m->w = p->w - 20 > 620 ? 620 : p->w - 20; m->h = high;
		m->x = p->x + (p->w - m->w) / 2; m->y = top + (room - high) / 2 + (1 - in) * room;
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
	p->menu_job.width = p->m.w; p->menu_job.size = menu_size(p);
	ask(&p->menu_job, DO, "/api/wii/do?sid=%s&race=%s&%s", p->id, p->race, what);
}

static void menu_page(Player *p, char *html) {
	float at = p->m.page ? p->m.at : 0;
	uint32_t born = p->m.born;
	int had = p->m.page != NULL;
	if (html) view_show(&p->m, page_new(html, html, p->m.w, menu_size(p), 0));
	p->m.at = at;
	if (had) p->m.born = born;
}

static void menu_ours(Player *p) {
	static char html[3000];
	if (p->menu == QUIT)
		snprintf(html, sizeof html, "<h1>Do you want to give up?</h1><tile k=\"button\" t=\"Yes, give up\" tone=\"bad\" icon=\"flag\" rel=\"*yes\">"
			"<tile k=\"button\" t=\"Keep racing\" tone=\"main\" icon=\"run\" rel=\"*no\"><p>1 again is yes, B is no.</p>");
	else
		snprintf(html, sizeof html, "<h1>Settings</h1><h3>Size of the text</h3><tile k=\"button\" t=\"Smaller\" icon=\"down\" rel=\"*size -\"><tile k=\"button\" t=\"Bigger\" icon=\"up\" rel=\"*size +\">"
			"<h3>Colours</h3><tile k=\"button\" t=\"Dark\" icon=\"palette\" on=\"%d\" rel=\"*theme 0\"><tile k=\"button\" t=\"Light\" icon=\"palette\" on=\"%d\" rel=\"*theme 1\">"
			"<tile k=\"button\" t=\"Wikipedia\" icon=\"palette\" on=\"%d\" rel=\"*theme 2\"><h3>For everybody on this Wii</h3>"
			"<tile k=\"toggle\" t=\"Sounds\" s=\"Out of your remotes\" icon=\"%s\" on=\"%d\" rel=\"*sounds\"><tile k=\"toggle\" t=\"Pictures\" s=\"From the next page on\" icon=\"picture\" on=\"%d\" rel=\"*pictures\">"
			"<tile k=\"button\" t=\"Play a sound\" icon=\"play\" tone=\"main\" rel=\"*hear\"><tile k=\"button\" t=\"Try the other way\" icon=\"random\" rel=\"*speaker\">"
			"<tile k=\"row\" t=\"Way %d of 2\" s=\"%s\" icon=\"info\">",
			p->theme == 0, p->theme == 1, p->theme == 2, sounds ? "sound" : "silent", sounds, pictures, speaker + 1, speaker_says(p->number));
	/* Only when it says something new, or what is pointed at would twitch. */
	uint32_t sum = p->menu_turn;
	for (const char *s = html; *s; s++) sum = sum * 31 + (unsigned char)*s;
	if (sum == p->said_sum && p->m.page) return;
	p->said_sum = sum;
	menu_page(p, strdup(html));
}

/* What Left opens: finding words, and the contents, as far as the race has them. */
static void menu_contents(Player *p) {
	static const char FIND_IT[] = "<tile k=\"button\" t=\"Find words on this page\" icon=\"search\" tone=\"main\" rel=\"*keys 1\">";
	char *list = race.contents && p->v.page ? page_contents(p->v.page, race.contents) : NULL;
	char *html = malloc((list ? strlen(list) : 0) + 300);
	if (html) sprintf(html, "<h1>%s</h1>%s%s", race.contents ? "Contents" : "This page", race.find ? FIND_IT : "", list ? list : "");
	free(list);
	menu_page(p, html);
}

static void shut(Player *p, int quiet) {
	if (p->menu == NO_MENU) return;
	p->menu = NO_MENU; p->menu_turn++; p->menu_waits = 0; *p->queued = 0;
	view_show(&p->m, NULL);
	if (!quiet) play(p, "close");
}

static void open_menu(Player *p, int which) {
	if (which == CONTENTS && !race.contents && !race.find) { tell(p, "No contents and no finding words in this race"); play(p, "no"); return; }
	if (which == CARDS && !foul()) { tell(p, "There are no cards in this race"); play(p, "no"); return; }
	shut(p, 1);
	p->keys = NO_KEYS;
	p->menu = which; p->opened = now_ms(); *p->asked = 0;
	place_menu(p);
	play(p, which == QUIT ? "ask" : which == COVER ? "pop" : "open");
	if (which == CONTENTS) menu_contents(p);
	else if (which == QUIT || which == SETTINGS) menu_ours(p);
	else if (which == NAMES) {
		char what[60];
		snprintf(what, sizeof what, "what=names&as=Wii%%20%d", p->number + 1);
		menu_ask(p, what, 1);
	} else menu_ask(p, which == WHO ? "what=who" : which == THIS_RACE ? "what=race" : which == CARDS ? "what=cards" : which == MAKE ? *p->first ? p->first : "what=make" : "what=cover", 1);
	*p->first = 0;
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
			uint32_t born = p->m.born;
			/* A page that only came to be kept up to date stays where it was. */
			int same = (from == 2 || p->menu == COVER || !strcmp(word, "stay")) && p->m.page;
			view_show(&p->m, page);
			if (same) { p->m.at = at; p->m.born = born; }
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

/* In a corner of race setup, and not on its first page: B goes back there. */
static int picking(Player *p) {
	static const char *CORNERS[] = {"what=pick", "what=search", "what=langs", "what=modes"};
	for (int i = 0; i < 4; i++) if (!strncmp(p->asked, CORNERS[i], strlen(CORNERS[i]))) return 1;
	return 0;
}

/* Asks again for what changes by itself while it is being looked at. */
static void keep_menu(Player *p) {
	/* So that the numbers under Play a sound go up as it plays. */
	if (p->menu == SETTINGS && !later(p->refresh_at)) { p->refresh_at = now_ms() + 300; menu_ours(p); }
	const char *what = p->menu == WHO ? "what=who" : p->menu == THIS_RACE ? "what=race" : p->menu == CARDS ? "what=cards" :
		p->menu == COVER ? "what=cover" : p->menu == MAKE ? "what=setup" : NULL;
	if (*p->queued && idle(&p->menu_job)) {
		char s[600];
		copy(s, sizeof s, p->queued);
		*p->queued = 0;
		menu_ask(p, s, p->queued_from);
	}
	if (!what || later(p->refresh_at) || !idle(&p->menu_job) || p->menu_waits) return;
	if (p->menu == MAKE && picking(p)) return;
	/* One card being looked at, or the target being read, isn't the list. */
	if ((p->menu == CARDS || p->menu == THIS_RACE) && strcmp(p->asked, what) && strncmp(p->asked, "what=vote", 9)) return;
	menu_ask(p, what, 2);
}

static void save_options(void) {
	char line[30];
	snprintf(line, sizeof line, "%d %d %d", pictures, sounds, speaker);
	save("options.txt", line);
}

static void tell_view(Player *p) {
	char what[90];
	if (p->stage != RACE || !foul()) return;
	snprintf(what, sizeof what, "what=view&theme=%s&w=%d&h=%d", THEMES[p->theme], (int)p->v.w, (int)p->v.h);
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
		float size = p->v.size + (to[6] == '+' ? 1 : -1);
		if (size > 9 && size < 31) p->v.size = size;
		play(p, "click"); place_menu(p); menu_ours(p);
	} else if (!strncmp(to, "*theme ", 7)) {
		p->theme = atoi(to + 7) % 3;
		play(p, "click"); menu_ours(p); tell_view(p);
	} else if (!strcmp(to, "*sounds")) { sounds = !sounds; play(p, "yes"); save_options(); menu_ours(p); }
	else if (!strcmp(to, "*pictures")) { pictures = !pictures; play(p, "click"); save_options(); menu_ours(p); }
	else if (!strcmp(to, "*yes")) { shut(p, 1); play(p, "quit"); if (idle(&p->job)) leave(p, "quit"); }
	else if (!strcmp(to, "*no")) shut(p, 0);
	else if (!strcmp(to, "*names")) open_menu(p, NAMES);
	else if (!strcmp(to, "*make")) open_menu(p, MAKE);
	else if (!strcmp(to, "*hear")) { sounds = 1; p->queued_n = 0; play(p, "win"); }
	else if (!strcmp(to, "*speaker")) {
		sounds = 1; speaker = !speaker;
		speaker_way(speaker);
		save_options();
		/* It takes a moment to come on again. */
		p->queued_n = 0; p->loud_until = now_ms() + 2500;
		play(p, "win");
		menu_ours(p);
	}
	else if (!strncmp(to, "*keys", 5)) {
		play(p, "open");
		shut(p, 1);
		p->keys = !strncmp(to, "*keys title ", 12) ? TITLE : strcmp(to, "*keys name") ? FIND : NAME;
		if (p->keys == TITLE) copy(p->typed_for, sizeof p->typed_for, to + 12);
		p->keys_at = now_ms(); p->found = p->found_at = 0; *p->typed = 0;
	}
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
	} else {
		play(p, h->card == TOMATO ? "splat" : h->card == COVERS ? "pop" : "hit");
		p->shaken = now_ms();
	}
	/* It is held up for a moment, so that they know what hit them. */
	if (h->card != COVERS && h->card != TOMATO) {
		p->splash = art_named(h->name, strlen(h->name));
		p->splash_at = now_ms();
	}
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
		p->loading = p->won = p->hit_n = p->pull = p->counted = p->keys = 0;
		p->splash_at = p->won_at = 0;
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
		else if (!strcmp(word, "race")) {
			any = 1;
			copy(race.id, sizeof race.id, field(&line));
			race.live = atoi(field(&line));
			copy(race.kind, sizeof race.kind, field(&line));
			race.contents = atoi(field(&line));
			race.find = atoi(field(&line));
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
		else if (!strcmp(word, "page")) { free(p->lobby); p->lobby = strdup(field(&line)); }
		else if (!strcmp(word, "gold")) copy(p->gold, sizeof p->gold, field(&line));
		else if (!strcmp(word, "brief")) copy(p->brief, sizeof p->brief, field(&line));
		else if (!strcmp(word, "news")) { play(p, field(&line)); say(p, field(&line)); }
		else if (!strcmp(word, "pull")) p->pull = 1;
		else if (!strcmp(word, "hit") && p->coming_n < HITS) {
			Hit h = {.card = OTHER_CARD};
			copy(h.id, sizeof h.id, field(&line));
			const char *card = field(&line);
			copy(h.name, sizeof h.name, card);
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
			p->keys = NO_KEYS; *p->gold = 0;
			page = NULL;
		}
		p->started += (p->clocked ? 0 : now_ms() - p->load_at) - atoi(fine) * 1000;
		p->loading = 0;
		if (p->how == START && wait > 0) p->hold_until = p->count_until + (uint32_t)(wait * 1000);
		if (!strcmp(word, "won")) { p->stage = DONE; p->won = 1; p->won_at = now_ms(); p->hit_n = p->news_n = 0; shut(p, 1); }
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

/* ---- a frame ---- */

static int racing(void) {
	for (int i = 0; i < 4; i++) if (players[i].stage == RACE || players[i].stage == COUNT) return 1;
	return 0;
}

#define BAR 24

/* Where each of n panes goes in this space. */
static void split(int n, int k, float x, float y, float w, float h, float gap, float at[4]) {
	int across = n > 1 ? 2 : 1, down = n > 2 ? 2 : 1;
	at[2] = (w - gap * (across - 1)) / across; at[3] = (h - gap * (down - 1)) / down;
	at[0] = x + k % across * (at[2] + gap); at[1] = y + k / across * (at[3] + gap);
}

static float keys_high(Player *p) { return p->keys ? (p->h - HEAD) * (p->h > 300 ? 0.46f : 0.80f) : 0; }

static void arrange(void) {
	for (int i = 0; i < seated; i++) {
		Player *p = &players[i];
		float at[4];
		split(seated, i, edge_x, edge_y + BAR, W - 2 * edge_x, H - 2 * edge_y - BAR, 6, at);
		p->x = at[0]; p->y = at[1]; p->w = at[2]; p->h = at[3];
		/* Knocked about a little when something has hit it. */
		float t = (now_ms() - p->shaken) / 380.0f;
		if (p->shaken && t < 1) p->x += sinf(t * 30) * 5 * (1 - t);
		p->v.x = p->x + 3; p->v.y = p->y + HEAD; p->v.w = p->w - 6;
		p->v.h = p->h - HEAD - 5 - keys_high(p) * ease((now_ms() - p->keys_at) / 200.0f);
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
	static const char WAIT[] = "<h1>Taking a seat</h1><tile k=\"row\" t=\"Just a moment\" icon=\"wait\">";
	show(p, p->stage == OFF || !p->lobby ? WAIT : p->lobby);
}

/* ---- behind and in front of everything ---- */

static void stroke(float x0, float y0, float x1, float y1, float w, uint32_t c) {
	float dx = x1 - x0, dy = y1 - y0, n = sqrtf(dx * dx + dy * dy);
	if (n < 0.01f) return;
	dx *= w / 2 / n; dy *= w / 2 / n;
	tri(x0 - dy, y0 + dx, x0 + dy, y0 - dx, x1 + dy, y1 - dx, c);
	tri(x0 - dy, y0 + dx, x1 + dy, y1 - dx, x1 - dy, y1 + dx, c);
}

/* Articles and the links between them, drifting about in the dark. */
static void backdrop(void) {
	enum { DOTS = 26 };
	static float at[DOTS][2];
	float t = now_ms() / 1000.0f;
	shade(0, 0, W, H, 0x111a26ff, 0x080b10ff);
	for (int i = 0; i < DOTS; i++) {
		float a = i * 2.399f, b = i * 1.618f;
		at[i][0] = (0.5f + 0.56f * sinf(a * 3 + t * (0.021f + i % 5 * 0.006f))) * W;
		at[i][1] = (0.5f + 0.56f * cosf(b * 5 + t * (0.027f + i % 7 * 0.005f))) * H;
	}
	for (int i = 0; i < DOTS; i++) for (int j = 0; j < i; j++) {
		float dx = at[i][0] - at[j][0], dy = at[i][1] - at[j][1], far = sqrtf(dx * dx + dy * dy);
		if (far < 170) stroke(at[i][0], at[i][1], at[j][0], at[j][1], 1.2f, fade(0x58a6ffff, 0.20f * (1 - far / 170)));
	}
	for (int i = 0; i < DOTS; i++) icon(S_ROUND, at[i][0] - 3, at[i][1] - 3, 6, fade(i % 6 ? 0x58a6ffff : GOLD, 0.30f));
}

static void arrows(const Pad pads[4]) {
	/* Last, so that everybody's arrow is on top of everything. */
	for (int i = 0; i < 4; i++) if (pads[i].aims) {
		float x = pads[i].x - 2, y = pads[i].y - 2, size = pads[i].held & B_A ? 27 : 30;
		icon(S_POINTER_EDGE, x + 1.5f, y + 2, size, 0x00000070);
		icon(S_POINTER_EDGE, x, y, size, 0x0b0f14ff);
		icon(S_POINTER, x, y, size, COLORS[i]);
	}
}

static void centred(int face, const char *s, float y, float px, uint32_t color) { text_mid(face, s, W / 2.0f, y, px, color); }

/* ---- the screens before the game ---- */

/* A box that can be chosen: it comes up and lights up when it is. */
static void slab(const float b[4], float lift, int tone, int on) {
	Tone t = tone_of(tone, DARK);
	float y = b[1] - lift * 4;
	shadow(b[0], y, b[2], b[3], 0.3f + lift * 0.3f);
	if (lift > 0.02f) icon(S_GLOW, b[0] + b[2] / 2 - b[2] * 0.7f, y + b[3] / 2 - b[2] * 0.7f, b[2] * 1.4f, fade(t.accent, 0.10f * lift));
	panel(b[0], y, b[2], b[3], 11, blend(t.top, WHITE, lift * 0.10f), t.bottom, on ? GOOD : blend(t.line, WHITE, lift * 0.75f));
}

#define MOST 10
/* Chosen by pointing or with the arrows, which go to the nearest box that way.
   The one A was pressed on, or -1. Anybody's remote will do, and each presses what
   it is pointing at itself: `on` is only where the arrows are, or whoever pointed
   last, and somebody else moving about must not turn one player's A into another's. */
static int choose(const Pad pads[4], int *on, int n, float (*at)[4], float *lift) {
	static float was_x[4], was_y[4];
	static int by_arrows[4];
	int press = -1, was = *on, mover = 0, lit[MOST] = {0};
	for (int i = 0; i < 4; i++) {
		const Pad *p = &pads[i];
		int dx = !!(p->pressed & B_RIGHT) - !!(p->pressed & B_LEFT), dy = !!(p->pressed & B_DOWN) - !!(p->pressed & B_UP), under = -1;
		if (dx || dy) {
			float best = 1e9f, x = at[*on][0] + at[*on][2] / 2, y = at[*on][1] + at[*on][3] / 2;
			int from = *on;
			for (int k = 0; k < n; k++) {
				float ax = at[k][0] + at[k][2] / 2 - x, ay = at[k][1] + at[k][3] / 2 - y;
				float along = dx ? ax * dx : ay * dy, off = fabsf(dx ? ay : ax);
				if (k != from && along > 4 && along + off * 2 < best) { best = along + off * 2; *on = k; mover = i; }
			}
			by_arrows[i] = 1;
		}
		/* A pointer lying still doesn't take the choice back from the arrows. */
		float mx = p->x - was_x[i], my = p->y - was_y[i];
		int moved = p->aims && mx * mx + my * my > 1;
		was_x[i] = p->x; was_y[i] = p->y;
		if (moved) by_arrows[i] = 0;
		for (int k = 0; p->aims && k < n; k++) {
			const float *b = at[k];
			if (p->x >= b[0] && p->x < b[0] + b[2] && p->y >= b[1] && p->y < b[1] + b[3]) under = k;
		}
		if (moved && under >= 0 && under != *on) { *on = under; mover = i; }
		int arrows = by_arrows[i] || !p->aims;
		if (!arrows && under >= 0) lit[under] = 1;
		if (p->pressed & B_A && press < 0) {
			press = arrows ? *on : under;
			if (press >= 0) play(&players[i], "yes");
		}
	}
	if (*on != was) play(&players[mover], "click");
	/* What every pointer is on lights up, and where the arrows are if nobody points. */
	int any = 0;
	for (int k = 0; k < n; k++) any |= lit[k];
	for (int k = 0; k < n; k++) lift[k] += ((lit[k] || (k == *on && !any)) - lift[k]) * 0.28f;
	return press;
}

static void title(const char *s, const char *under) {
	centred(F_BIG, s, 44, 34, WHITE);
	if (under) centred(F_UI, under, 88, 16, DARK->dim);
}

static int menu_frame(const Pad pads[4]) {
	static const struct { const char *name; int shape; } SMALL[] = {{"Pictures", I_PICTURE}, {"Sounds", I_SOUND}, {"Controls", I_HELP}, {"Server", I_SERVER}, {"Screen size", I_TV}, {"Leave", I_LEAVE}};
	static int on;
	static float lift[MOST];
	char line[700];
	float at[7][4], wide = 540, left = (W - wide) / 2, bob = sinf(now_ms() / 900.0f) * 2.5f;

	float w = measure(F_BIG, "WikiRace", 50);
	icon(S_GLOW, W / 2.0f - 190, -50, 380, fade(DARK->link, 0.10f));
	art(art_named("globe", 5), W / 2.0f - w / 2 - 36, 40 + bob, 56, 1);
	text(F_BIG, "WikiRace", W / 2.0f - w / 2 + 32, 36, 50, WHITE);

	uint32_t state_of_it = reached ? GOOD : tried || online() < 0 ? BAD : GOLD;
	if (!*server.host) copy(line, sizeof line, "Set the server's address to begin");
	else if (online() < 0) copy(line, sizeof line, "This Wii isn't connected to the internet");
	else if (reached) snprintf(line, sizeof line, "Connected to %s", place());
	else snprintf(line, sizeof line, tried ? "No answer from %s" : "Connecting to %s...", place());
	w = measure(F_BOLD, line, 15) + 42;
	panel(W / 2.0f - w / 2, 108, w, 26, 13, 0x141b24e0, 0x141b24e0, fade(state_of_it, 0.6f));
	icon(S_ROUND, W / 2.0f - w / 2 + 11, 117, 8, fade(state_of_it, reached ? 1 : 0.5f + 0.5f * sinf(now_ms() / 200.0f)));
	text(F_BOLD, line, W / 2.0f - w / 2 + 27, 111, 15, DARK->fg);
	if (reached) {
		if (*race.now && race.live) snprintf(line, sizeof line, "On now: %s", race.now);
		else snprintf(line, sizeof line, *race.here ? "Here: %s" : "Nobody else is here yet", race.here);
		int n = strlen(line);
		w = measure(F_UI, line, 15);
		paragraph(F_UI, line, n, w > wide ? left : (W - w) / 2, 140, wide + 2, 15, 1, DARK->dim);
	}

	at[0][0] = left; at[0][1] = 168; at[0][2] = wide; at[0][3] = 66;
	for (int i = 0; i < 6; i++) {
		at[i + 1][2] = (wide - 24) / 3; at[i + 1][3] = 78;
		at[i + 1][0] = left + i % 3 * (at[i + 1][2] + 12); at[i + 1][1] = 246 + i / 3 * 88;
	}
	int go = choose(pads, &on, 7, at, lift);
	slab(at[0], lift[0], reached ? T_MAIN : T_NONE, 0);
	float y = at[0][1] - lift[0] * 4;
	art(art_named("flag", 4), at[0][0] + 24, y + 13, 40, reached ? 1 : 0.4f);
	text(F_BOLD, race.live ? "Join in" : "Join the race", at[0][0] + 82, y + 9, 25, reached ? WHITE : DARK->faint);
	text(F_UI, race.live ? "A race is on right now" : "One to four players on this Wii", at[0][0] + 83, y + 38, 14.5f, reached ? 0xd3e4fdff : DARK->faint);
	icon(I_PLAY, at[0][0] + wide - 52, y + 17, 32, reached ? WHITE : DARK->faint);
	for (int i = 0; i < 6; i++) {
		float *b = at[i + 1];
		int lit = i == 0 ? pictures : i == 1 ? sounds : 0;
		slab(b, lift[i + 1], i == 5 ? T_BAD : i == 3 && !*server.host ? T_POWERFUL : T_NONE, 0);
		y = b[1] - lift[i + 1] * 4;
		icon(i == 1 && !sounds ? I_SILENT : SMALL[i].shape, b[0] + 16, y + 14, 28, i < 2 && !lit ? DARK->faint : i == 5 ? 0xff9b95ff : DARK->link);
		text(F_BOLD, SMALL[i].name, b[0] + 16, y + 46, 17, DARK->fg);
		if (i < 2) {
			float x = b[0] + b[2] - 52;
			rounded(x, y + 18, 38, 20, 10, lit ? GOOD : DARK->sunken, lit ? GOOD : DARK->sunken);
			icon(S_ROUND, x + (lit ? 20 : 2), y + 20, 16, lit ? WHITE : DARK->dim);
		} else if (i == 3 && *server.host) paragraph(F_UI, server.host, strlen(server.host), b[0] + 54, y + 18, b[2] - 62, 13.5f, 1, DARK->dim);
	}
	if (go == 0 && reached) screen = PLAYERS;
	if (go == 1) { pictures = !pictures; save_options(); }
	if (go == 2) { sounds = !sounds; save_options(); }
	if (go == 3) screen = CONTROLS;
	if (go == 4) set_up();
	if (go == 5) screen = SIZE;
	return go == 6;
}

static void setup_frame(const Pad pads[4]) {
	unsigned hit = 0;
	char s[2] = "", line[160];
	for (int i = 0; i < 4; i++) hit |= pads[i].pressed;
	if (hit) play(&players[0], hit & B_A ? "yes" : hit & B_B ? "close" : "click");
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
	title("Where is the game?", "The address people type on their phones, in numbers");
	float wide = 27, x = (W - wide * 17 - 13 * 4) / 2;
	for (int i = 0; i < 17; i++) {
		if (i && i % 3 == 0 && i < 15) { text(F_BOLD, i == 12 ? ":" : ".", x + 3, 206, 28, DARK->dim); x += 13; }
		Tone t = tone_of(i == spot ? T_MAIN : T_NONE, DARK);
		shadow(x, 200, wide - 3, 46, 0.3f);
		panel(x, 200, wide - 3, 46, 6, t.top, t.bottom, t.line);
		if (i == spot) { icon(I_UP, x + 1, 176, 22, DARK->link); icon(I_DOWN, x + 1, 250, 22, DARK->link); }
		*s = digits[i];
		text_mid(F_BOLD, s, x + (wide - 3) / 2, 204, 28, i == spot ? WHITE : DARK->fg);
		x += wide;
	}
	centred(F_UI, "The arrows change it, A keeps it, B leaves it.", 330, 16, DARK->dim);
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
	shade(edge_x + 4, edge_y + 4, W - 2 * edge_x - 8, H - 2 * edge_y - 8, 0x141c28ff, 0x0b1017ff);
	float mid = W / 2.0f;
	icon(I_TV, mid - 24, 84, 48, DARK->link);
	centred(F_BIG, "Screen size", 136, 32, WHITE);
	centred(F_BOLD, "Make the green frame just fit on your television", 186, 17, DARK->fg);
	centred(F_UI, "Left and Right: narrower and wider", 226, 16, DARK->dim);
	centred(F_UI, "Down and Up: shorter and taller", 250, 16, DARK->dim);
	centred(F_UI, "You should see all four of its sides. A when it's right.", 290, 16, DARK->dim);
	if (hit & (B_A | B_B)) {
		snprintf(line, sizeof line, "%.1f %.1f", edge_x, edge_y);
		save("screen.txt", line);
		play(&players[0], "yes");
		if (*server.host) screen = MENU; else set_up();
	}
}

static void controls_frame(const Pad pads[4]) {
	static const char *said[][2] = {{"A", "Follow a link, press a button"}, {"B", "Back a page, or close a menu"},
		{"Up  Down", "Scroll the page or the menu"}, {"Left", "Contents, and find words"}, {"Right", "Where the others are"},
		{"+", "This race: goal, rules, the vote"}, {"-", "Settings: text, colours, sounds"},
		{"2", "Your cards, in Foul play"}, {"1", "Give up"}, {"HOME", "Back to the main menu"}};
	unsigned hit = 0;
	title("Controls", NULL);
	float wide = 350, left = (W - wide * 2 - 14) / 2;
	if (left < 30) { left = 30; wide = (W - 74) / 2.0f; }
	for (int i = 0; i < 10; i++) {
		float b[4] = {left + i % 2 * (wide + 14), 104 + i / 2 * 54, wide, 46}, w = measure(F_BOLD, said[i][0], 15) + 20;
		if (w < 34) w = 34;
		slab(b, 0, T_NONE, 0);
		panel(b[0] + 9, b[1] + 9, w, 28, 7, 0xf2f5f8ff, 0xc5ced8ff, 0x8f9baaff);
		text_mid(F_BOLD, said[i][0], b[0] + 9 + w / 2, b[1] + 12, 15, 0x1b232eff);
		paragraph(F_UI, said[i][1], strlen(said[i][1]), b[0] + 20 + w, b[1] + 12, wide - w - 26, 15.5f, 1, DARK->fg);
	}
	centred(F_UI, "A or B: back", 386, 15, DARK->dim);
	for (int i = 0; i < 4; i++) hit |= pads[i].pressed;
	if (hit & (B_A | B_B)) { play(&players[0], "close"); screen = MENU; }
}

static void players_frame(const Pad pads[4]) {
	static int on;
	static float lift[MOST];
	float at[4][4], wide = 134, gap = 16, x = (W - 4 * wide - 3 * gap) / 2;
	char digit[2] = "1";
	unsigned hit = 0;
	title("How many are playing here?", "Player 1 has the remote with the first light on, and so on");
	for (int i = 0; i < 4; i++) {
		hit |= pads[i].pressed;
		at[i][0] = x + i * (wide + gap); at[i][1] = 142; at[i][2] = wide; at[i][3] = 190;
	}
	int go = choose(pads, &on, 4, at, lift);
	for (int n = 1; n <= 4; n++) {
		float *b = at[n - 1], in[4], y = b[1] - lift[n - 1] * 4;
		slab(b, lift[n - 1], n - 1 == on ? T_EASY : T_NONE, 0);
		*digit = '0' + n;
		text_mid(F_BIG, digit, b[0] + wide / 2, y + 6, 52, WHITE);
		/* How the screen will be shared, in small. */
		for (int k = 0; k < n; k++) {
			split(n, k, b[0] + 20, y + 80, wide - 40, 58, 4, in);
			rounded(in[0], in[1], in[2], in[3], 4, COLORS[k], blend(COLORS[k], 0x000000ff, 0.35f));
		}
		for (int k = 0; k < n; k++) icon(I_PERSON, b[0] + wide / 2 - n * 11 + k * 22, y + 154, 22, pads[k].connected ? COLORS[k] : DARK->faint);
	}
	centred(F_UI, "A: go   B: back", 356, 15, DARK->dim);
	if (hit & B_B) { play(&players[0], "close"); screen = MENU; }
	if (go >= 0) { seated = go + 1; screen = GAME; }
}

static void leave_game(void) {
	for (int i = 0; i < 4; i++) {
		Player *p = &players[i];
		shut(p, 1);
		/* Or everybody else would be waiting for somebody who has gone. */
		if ((p->stage == RACE || p->stage == COUNT) && idle(&p->job)) leave(p, "quit");
		p->stage = OFF; p->retry_at = 0; p->loading = 0; p->hit_n = p->news_n = p->keys = 0; *p->race = *p->aim = 0;
		free(p->lobby); p->lobby = NULL;
	}
	seated = 0;
	screen = MENU;
}

/* ---- what lies over a page ---- */

/* Everything black but around where they point, and softer towards the edge. */
static void darkness(Player *p, const Pad *pad) {
	View *v = &p->v;
	float r = v->h * 0.34f, x = v->x + v->w / 2, y = v->y + v->h * 0.45f;
	if (r > 105) r = 105;
	if (pad->aims) { x = pad->x; y = pad->y; }
	for (int ring = 0; ring < 5; ring++) {
		float a = r * (0.72f + ring * 0.07f), b = ring == 4 ? 1800 : r * (0.72f + (ring + 1) * 0.07f);
		uint32_t dark = fade(0x000000ff, (ring + 1) / 5.0f);
		for (int i = 0; i < 28; i++) {
			float c = cosf(i * 0.224399f), s = sinf(i * 0.224399f), d = cosf((i + 1) * 0.224399f), t = sinf((i + 1) * 0.224399f);
			tri(x + c * a, y + s * a, x + c * b, y + s * b, x + d * b, y + t * b, dark);
			tri(x + c * a, y + s * a, x + d * b, y + t * b, x + d * a, y + t * a, dark);
		}
	}
}

static float splat_size(const View *v) { return 0.95f * sqrtf(v->w * v->h) / 2; }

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
	float x = v->x + h->x * v->w, y = v->y + h->y * v->h + (1 - left / 40) * v->h * 0.12f;
	uint32_t see = left < 4 ? left < 0 ? 0 : (uint32_t)(left / 4 * 255) : 255;
	/* It runs down the glass as it goes. */
	for (int i = -1; i < 2; i++) {
		float d = size * (0.7f + (40 - left) / 40 * (0.5f + 0.2f * i));
		rounded(x + i * size * 0.35f - 5, y, 10, d, 5, 0xb3201a00 | see, 0xb3201a00 | see);
	}
	splat(x + 3, y + 4, size, 0, see / 3);
	splat(x, y, size, 0, 0xb3201a00 | see);
	splat(x, y, size * 0.76f, 0.1f, 0xdc3a2c00 | see);
	splat(x, y, size * 0.46f, 0.45f, 0xef6a4c00 | see);
	for (int i = 0; i < 6; i++) splat(x + cosf(i * 1.05f) * size * 0.26f, y + sinf(i * 1.05f) * size * 0.2f, size * 0.05f, i, 0xf6d98a00 | see);
	stroke(x - size * 0.42f, y - size * 0.25f, x - size * 0.2f, y - size * 0.47f, 4, 0xff9d8600 | see);
}

static int under_tomato(Player *p, const Pad *pad) {
	Hit *h = has(p, TOMATO);
	if (!h) return 0;
	float left = (int32_t)(h->until - now_ms()) / 1000.0f, r = splat_size(&p->v) * 0.72f * (0.6f + 0.4f * left / 40);
	float x = pad->x - p->v.x - h->x * p->v.w, y = pad->y - p->v.y - h->y * p->v.h;
	return x * x + y * y < r * r;
}

/* A card held up in front of whoever it hit. */
static void splash(Player *p) {
	float t = (now_ms() - p->splash_at) / 1100.0f;
	if (!p->splash_at || t >= 1 || p->splash < 0) return;
	float come = ease(t * 4), go = t > 0.75f ? (t - 0.75f) * 4 : 0, size = 74 * (1.9f - 0.9f * come), see = come * (1 - go);
	float x = p->v.x + p->v.w / 2, y = p->v.y + p->v.h / 2 - go * 40;
	icon(S_GLOW, x - size * 1.4f, y - size * 1.4f, size * 2.8f, fade(0xffffffff, 0.22f * see));
	panel(x - size * 0.72f, y - size * 0.8f, size * 1.44f, size * 1.6f, 12, fade(0x47306bff, see), fade(0x251b3aff, see), fade(0xd2a8ffff, see));
	art(p->splash, x - size / 2, y - size / 2, size, see);
}

static void confetti(Player *p) {
	static const uint32_t PAPER[6] = {0xf97583ff, 0x79c0ffff, 0x7ee787ff, 0xffa657ff, 0xd2a8ffff, 0xf2cc60ff};
	float t = (now_ms() - p->won_at) / 1000.0f;
	if (!p->won_at || t > 5) return;
	for (int i = 0; i < 70; i++) {
		float a = i * 2.399f, speed = 60 + i * 37 % 90, x = p->v.x + p->v.w * (0.5f + 0.5f * sinf(a * 7)) + sinf(t * 2 + i) * 14;
		float y = p->v.y - 30 - i * 13 % 160 + t * speed + t * t * 14, turn = t * (3 + i % 5) + i, c = cosf(turn) * 5, s = sinf(turn) * 5;
		uint32_t color = fade(PAPER[i % 6], t > 4 ? 5 - t : 1);
		tri(x - c, y - s, x + c, y + s, x + s * 0.5f + c, y - c * 0.5f + s, color);
		tri(x - c, y - s, x + s * 0.5f + c, y - c * 0.5f + s, x + s * 0.5f - c, y - c * 0.5f - s, color);
	}
}

static void toast(Player *p, const char *s, float in, uint32_t color) {
	float px = 14, room = p->w - 46, wide = measure(F_BOLD, s, px);
	int lines = 1, n = strlen(s);
	if (wide > room) { wide = room; lines = paragraph(F_BOLD, s, n, 0, 0, room, px, 4, 0); }
	float high = lines * LINE(px) + 12, x = p->x + (p->w - wide) / 2, y = p->y + p->h - high - 9 + (1 - in) * 30;
	/* Out of the way of a menu, and of the keyboard. */
	if (p->menu || p->keys) y = p->y + HEAD + 5 - (1 - in) * 30;
	shadow(x - 13, y, wide + 26, high, 0.5f * in);
	panel(x - 13, y, wide + 26, high, lines > 1 ? 10 : high / 2, fade(0x24303eff, in), fade(0x18212cff, in), fade(color, in));
	paragraph(F_BOLD, s, n, x, y + 5, wide + 1, px, 4, fade(DARK->fg, in));
}

/* ---- the keyboard ---- */

static const char *ROWS[4] = {"1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm'.,"};

static void look_for(Player *p) {
	p->found = page_find(p->v.page, p->typed);
	p->found_at = 0;
	if (p->found) view_found(&p->v, 0);
}

/* Back to race setup, with what was found if anything was looked for. */
static void search(Player *p) {
	char words[130];
	escape(words, sizeof words, p->typed);
	snprintf(p->first, sizeof p->first, *words ? "what=search&for=%s&q=%s" : "what=pick&for=%s", p->typed_for, words);
	open_menu(p, MAKE);
}

static void close_keys(Player *p) {
	int was = p->keys;
	if (was == FIND && p->v.page) page_find(p->v.page, "");
	p->keys = NO_KEYS;
	play(p, "close");
	if (was == TITLE) search(p);
}

static void found_step(Player *p, int by) {
	if (!p->found) { play(p, "no"); return; }
	p->found_at = (p->found_at + by + p->found) % p->found;
	view_found(&p->v, p->found_at);
	play(p, "tick");
}

/* `key`: a character, or one of the wide ones underneath. */
enum { K_SPACE = 1000, K_DELETE, K_BACK, K_ON, K_DONE };

static void type(Player *p, int key) {
	int n = strlen(p->typed);
	if (key < 1000 || key == K_SPACE) {
		if (n >= (p->keys == NAME ? 23 : 38) || (key == K_SPACE && !n)) { play(p, "no"); return; }
		/* A name starts with a big letter, and so does each part of it. */
		if (p->keys == NAME && key >= 'a' && key <= 'z' && (!n || p->typed[n - 1] == ' ')) key -= 32;
		p->typed[n] = key == K_SPACE ? ' ' : key; p->typed[n + 1] = 0;
	} else if (key == K_DELETE) { if (n) p->typed[n - 1] = 0; }
	else if (key == K_BACK || key == K_ON) { found_step(p, key == K_ON ? 1 : -1); return; }
	else if (p->keys == NAME && n) {
		char what[200] = "what=name&name=";
		escape(what + 15, sizeof what - 15, p->typed);
		menu_ask(p, what, 0);
		p->keys = NO_KEYS;
		return;
	} else if (p->keys == TITLE) {
		p->keys = NO_KEYS;
		play(p, "yes");
		search(p);
		return;
	} else { close_keys(p); return; }
	play(p, "click");
	if (p->keys == FIND) look_for(p);
}

static void keyboard(Player *p, const Pad *pad, uint32_t color) {
	const Look *look = &LOOKS[p->theme == 1];
	float in = ease((now_ms() - p->keys_at) / 200.0f), high = keys_high(p), x = p->x + 4, wide = p->w - 8;
	float y = p->y + p->h - 3 - high * in, gap = 3, key_h = (high - 30 - 6 * gap) / 5, key_w = (wide - 12 - 9 * gap) / 10, px = key_h * 0.62f;
	if (px > 18) px = 18;
	clip(p->x + 2, p->y + HEAD, p->w - 4, p->h - HEAD - 2);
	panel(p->x + 2, y, p->w - 4, high + 4, 9, look->panel, look->bg, fade(color, 0.6f));
	/* What has been typed, with a line that blinks after it. */
	panel(x + 6, y + 5, wide - 12, 22, 6, look->sunken, look->sunken, look->line);
	icon(p->keys == NAME ? I_PERSON : I_SEARCH, x + 11, y + 8, 16, look->dim);
	float end = text(F_BOLD, *p->typed ? p->typed : "", x + 33, y + 6, 14.5f, look->fg);
	if (!*p->typed) text(F_UI, p->keys == FIND ? "Words to find on this page" : p->keys == TITLE ? "An article to look for" : "Your name", x + 36, y + 6, 14.5f, look->faint);
	if (now_ms() / 450 % 2) box(end + 1, y + 9, 1.5f, 14, color);
	if (p->keys == FIND && *p->typed) {
		char s[40];
		snprintf(s, sizeof s, p->found ? "%d of %d" : "nowhere", p->found_at + 1, p->found);
		text(F_BOLD, s, x + wide - 14 - measure(F_BOLD, s, 13), y + 7, 13, p->found ? look->dim : BAD);
	}
	int press = 0;
	for (int row = 0; row < 5; row++) {
		static const struct { int key, shape; const char *name; float part; } WIDE[2][5] = {
			{{K_SPACE, -1, "Space", 0.34f}, {K_DELETE, I_DELETE, "", 0.14f}, {K_BACK, I_UP, "", 0.14f}, {K_ON, I_DOWN, "", 0.14f}, {K_DONE, -1, "Close", 0.24f}},
			{{K_SPACE, -1, "Space", 0.46f}, {K_DELETE, I_DELETE, "", 0.20f}, {K_DONE, -1, "OK", 0.34f}, {0}, {0}}};
		float at = x + 6, top = y + 31 + row * (key_h + gap);
		for (int i = 0; i < (row < 4 ? 10 : 5); i++) {
			int key = row < 4 ? ROWS[row][i] : WIDE[p->keys != FIND][i].key;
			if (!key) break;
			float w = row < 4 ? key_w : (wide - 12 + gap) * WIDE[p->keys != FIND][i].part - gap;
			int hot = pad->aims && pad->x >= at && pad->x < at + w + gap && pad->y >= top && pad->y < top + key_h + gap;
			Tone t = tone_of(key == K_DONE ? T_MAIN : hot ? T_EASY : T_NONE, look);
			panel(at, top - hot, w, key_h, 5, t.top, t.bottom, hot ? t.accent : t.line);
			char s[8] = {key < 1000 ? key : 0};
			const char *name = row < 4 ? s : key == K_DONE && p->keys == TITLE ? "Search" : WIDE[p->keys != FIND][i].name;
			if (row == 4 && WIDE[p->keys != FIND][i].shape >= 0) icon(WIDE[p->keys != FIND][i].shape, at + w / 2 - px * 0.6f, top + key_h / 2 - px * 0.6f - hot, px * 1.2f, t.fg);
			else text_mid(F_BOLD, name, at + w / 2, top + key_h / 2 - px * 0.67f - hot, px, t.fg);
			if (hot && pad->pressed & B_A) press = key;
			at += w + gap;
		}
	}
	clip(0, 0, W, H);
	if (press) type(p, press);
}

/* ---- one player ---- */

static void heading(Player *p, int connected) {
	const Look *look = &LOOKS[p->theme == 1];
	char right[90] = "";
	float y = p->y + 5, x = p->x + 9, edge = p->x + p->w - 9, px = 14;
	if (p->stage == RACE) {
		float s = elapsed(p);
		if (p->ends > 0) s = p->ends > s ? p->ends - s : 0;
		int late = p->ends > 0 && s < 30;
		snprintf(right, sizeof right, "%d:%02d", (int)s / 60, (int)s % 60);
		edge -= measure(F_BOLD, right, px);
		text(F_BOLD, right, edge, y, px, late ? BAD : look->fg);
		edge -= 17;
		icon(p->ends > 0 ? I_WAIT : I_TIMER, edge, y + 2, 14, late ? BAD : look->dim);
		edge -= measure(F_UI, p->score, px) + 9;
		text(F_UI, p->score, edge, y, px, look->dim);
	}
	clip(p->x, p->y, edge - p->x - 6, HEAD);
	if (p->loading && p->stage == RACE && now_ms() - p->load_at > 250) {
		/* A ring of dots going round, because a shape can't be turned. */
		for (int i = 0; i < 8; i++) {
			float a = i * 0.7854f, on = (now_ms() / 90 + 8 - i) % 8 / 8.0f;
			icon(S_ROUND, x + 6 + cosf(a) * 6, y + 7 + sinf(a) * 6, 3.4f, fade(look->link, 1 - on));
		}
		text(F_UI, "Loading...", x + 22, y, px, look->dim);
	} else if (p->stage == RACE || p->stage == COUNT) {
		if (p->stage == RACE && *p->back) x = pill(p->back, x - 3, y - 0.5f, 12, look->sunken, look->line, look->link) + 7;
		int rabbit = !strcmp(race.kind, "rabbit"), hunt = !strcmp(race.kind, "scavenger");
		art(rabbit ? art_named("rabbit", 6) : hunt ? art_named("map", 3) : art_named("target", 6), x, y + 1, 16, 1);
		paragraph(F_BOLD, p->goal, strlen(p->goal), x + 21, y, edge - x - 32, px, 1, look->fg);
	} else {
		icon(I_PERSON, x - 1, y + 1, 17, connected ? COLORS[p->number] : look->faint);
		text(F_BOLD, connected ? *p->shown ? p->shown : p->name : "Press a button on this player's remote", x + 21, y, px, connected ? look->fg : look->dim);
	}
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
	if (p->keys) {
		if (hit & B_B) { if (p->keys == TITLE) *p->typed = 0; close_keys(p); }
		else if (p->keys == FIND && hit & (B_LEFT | B_RIGHT)) found_step(p, hit & B_RIGHT ? 1 : -1);
		return;
	}
	if (p->menu == MAKE && hit & B_B && picking(p) && *p->queued == 0) { play(p, "click"); menu_ask(p, "what=setup", 1); return; }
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
	int inside = x > v->x && x < v->x + v->w && y > v->y && y < v->y + v->h;
	/* Their screen: a page with lines on it. */
	clip(v->x, v->y, v->w, v->h);
	box(v->x, v->y, v->w, v->h, DARK->bg);
	for (int i = 0; i < 40; i++) rounded(v->x + 14, v->y + 14 + i * 17, (v->w - 28) * (0.72f + (i * 37 % 28) / 100.0f), 8, 4, DARK->sunken, DARK->sunken);
	if (inside) splat(x, y, splat_size(v), 0, 0xdc3a2ca0);
	art(art_named("tomato", 6), x - 17, y - 17 + sinf(now_ms() / 150.0f) * 2, 34, 1);
	clip(0, 0, W, H);
	toast(p, "This is their screen. Where should it land? A throws it, B keeps it.", 1, BAD);
	if (!(pad->pressed & B_A) || !inside) return;
	char what[700];
	/* Without the mark that it had to be aimed. */
	char *mark = strstr(p->aim, "&aim=1");
	if (mark) memmove(mark, mark + 6, strlen(mark + 6) + 1);
	snprintf(what, sizeof what, "%s&x=%.3f&y=%.3f", p->aim, (x - v->x) / v->w, (y - v->y) / v->h);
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

static void counting_down(Player *p, int waits, uint32_t color) {
	View *v = &p->v;
	const Look *look = &LOOKS[p->theme == 1];
	char line[20];
	uint32_t until = waits ? p->hold_until : p->count_until;
	int left = later(until) ? (until - now_ms() + 999) / 1000 : 0;
	float mid = v->x + v->w / 2, y = v->y + v->h / 2 - 66, pop = 1;
	box(v->x, v->y, v->w, v->h, look->bg);
	if (left != p->counted) { p->counted = left; p->count_at = now_ms(); if (left) play(p, "tick"); }
	pop = 1 + 0.5f * (1 - ease((now_ms() - p->count_at) / 260.0f));
	icon(S_GLOW, mid - 110, y - 72, 220, fade(color, 0.16f));
	if (left) snprintf(line, sizeof line, "%d", left); else copy(line, sizeof line, "...");
	text_mid(F_BIG, line, mid, y - 8 - 30 * (pop - 1), 74 * pop, color);
	text_mid(F_BOLD, race.start, mid, y + 82, 17, look->fg);
	toast(p, waits ? "You're in the lead, so you start a little later" : p->brief, 1, color);
}

static void player_frame(Player *p, const Pad *pad) {
	View *v = &p->v;
	uint32_t color = COLORS[p->number];
	const Look *page = &LOOKS[p->theme], *around = &LOOKS[p->theme == 1];
	if (p->stage == OFF && reached && idle(&p->job)) join(p);
	if (p->stage == COUNT && !later(p->count_until) && !p->loading) {
		p->stage = RACE;
		v->born = now_ms();
		if (!p->clocked) p->started = now_ms();
		if (later(p->hold_until)) p->hold_until = now_ms() + (p->hold_until - p->count_until);
		play(p, "go");
		tell_view(p);
	}
	int racing = p->stage == RACE, waits = racing && later(p->hold_until), counting = p->stage == COUNT || waits;
	if (!racing && !counting) between(p);

	Hit *cover = racing ? has(p, COVERS) : NULL;
	if (cover && p->menu == NO_MENU && strcmp(cover->id, p->rid) && !*p->aim) { p->keys = NO_KEYS; open_menu(p, COVER); }
	if (p->menu == COVER && !cover) shut(p, 0);
	if (pad->pressed && !counting) buttons(p, pad->pressed);
	if (*p->gold && racing && p->gold_page != page_number(v->page) && v->page && !p->loading) { p->gold_page = page_number(v->page); page_gold(v->page, p->gold); }
	int free = p->menu == NO_MENU && !*p->aim;

	shadow(p->x, p->y, p->w, p->h, 0.55f);
	/* What isn't an article is ours, and is never white because the article is. */
	const Look *look = p->doc ? around : page;
	panel(p->x, p->y, p->w, p->h, 10, color, color, color);
	rounded(p->x + 2, p->y + 2, p->w - 4, p->h - 4, 8, around->sunken, look->bg);
	box(p->x + 2, p->y + HEAD, p->w - 4, p->h - HEAD - 10, look->bg);
	rounded(p->x + 2, p->y + HEAD, p->w - 4, p->h - HEAD - 2, 8, look->bg, look->bg);
	shade(p->x + 2, p->y + 12, p->w - 4, HEAD - 12, around->panel, around->sunken);
	rounded(p->x + 2, p->y + 2, p->w - 4, 20, 8, around->panel, around->panel);

	Pad still = *pad;
	if (!free) { still.held = still.pressed = 0; still.aims = 0; }
	int busy = counting || p->loading;
	unsigned fx = racing ? effects(p) : 0;
	int link = -1;
	if (!counting) link = view_frame(v, &still, look, fx & 0x3ff, busy);

	clip(v->x, v->y, v->w, v->h);
	Hit *t = racing ? has(p, TOMATO) : NULL;
	if (fx & TORCH && !counting) darkness(p, pad);
	if (t) tomato(p, t);
	if (counting) counting_down(p, waits, color);
	if (!racing) confetti(p);
	clip(v->x, v->y, v->w, v->h);
	if (racing) splash(p);
	if (later(p->flash_until)) box(v->x, v->y, v->w, v->h, 0xffffff00 | (uint32_t)((p->flash_until - now_ms()) * 255 / 500));
	clip(0, 0, W, H);
	heading(p, pad->connected);

	if (p->keys) keyboard(p, pad, color);
	if (*p->aim) aiming(p, pad);
	else if (p->menu) {
		place_menu(p);
		View *m = &p->m;
		float in = ease((now_ms() - p->opened) / 220.0f);
		clip(m->cut_x, m->cut_y, m->cut_w, m->cut_h);
		box(m->cut_x, m->cut_y, m->cut_w, m->cut_h, fade(0x05080cff, 0.62f * in));
		shadow(m->x, m->y, m->w, m->h, 0.6f);
		panel(m->x, m->y, m->w, m->h, 10, blend(around->panel, around->bg, 0.35f), around->bg, fade(color, 0.75f));
		View inner = *m;
		/* In from its frame, so that nothing touches the round corners. */
		m->y += 3; m->h -= 6;
		int press = view_frame(m, pad, around, 0, p->menu_waits && m->page);
		m->y = inner.y; m->h = inner.h;
		clip(0, 0, W, H);
		if (!m->page) for (int i = 0; i < 3; i++)
			icon(S_ROUND, m->x + m->w / 2 - 20 + i * 15, m->y + m->h / 2 - 5, 9, fade(color, 0.3f + 0.7f * fabsf(sinf(now_ms() / 260.0f + i * 0.7f))));
		if (press >= 0) {
			char to[600];
			link_name(m->page, press, to, sizeof to);
			follow(p, to, 1);
		}
	}
	if (p->news_n) {
		/* Long enough to read, but not when there is more to come. */
		if (now_ms() - p->news_from > (p->news_n > 1 ? 1500 : 3500)) {
			memmove(p->news[0], p->news[1], sizeof p->news[0] * (NEWS - 1));
			p->news_n--;
			p->news_from = now_ms();
		}
		float age = (now_ms() - p->news_from) / 180.0f, over = p->news_n == 1 ? (3500.0f - (now_ms() - p->news_from)) / 180 : 1;
		if (p->news_n && !*p->aim && !counting) toast(p, p->news[0], ease(age < over ? age : over), color);
	}
	act(p, &still, busy ? -1 : link);
	keep_menu(p);
	if (pictures) picture_step(p);
}

static void game_screen(const Pad pads[4]) {
	char line[260];
	arrange();
	int asks = later(quit_until);
	if (asks) copy(line, sizeof line, "Press HOME again to give up and leave");
	else if (reached) copy(line, sizeof line, place());
	else snprintf(line, sizeof line, "No answer from %s", place());
	art(art_named("globe", 5), edge_x + 3, edge_y, 17, 1);
	text(F_BOLD, "WikiRace", edge_x + 25, edge_y - 1, 15, WHITE);
	float w = measure(F_BOLD, line, 13.5f), x = (W - w) / 2;
	icon(S_ROUND, x - 13, edge_y + 6, 7, reached && !asks ? GOOD : BAD);
	text(F_BOLD, line, x, edge_y, 13.5f, reached && !asks ? DARK->fg : 0xff9b95ff);
	w = measure(F_UI, "HOME: menu", 13.5f);
	text(F_UI, "HOME: menu", W - edge_x - 4 - w, edge_y, 13.5f, DARK->dim);
	for (int i = 0; i < seated; i++) player_frame(&players[i], &pads[i]);
}

void game_init(const Saved *saved, int width, int height) {
	W = width; H = height;
	srand(now_ms());
	sscanf(saved->options, "%d %d %d", &pictures, &sounds, &speaker);
	speaker_way(speaker &= 1);
	const char *name = saved->names;
	for (int i = 0; i < 4; i++) {
		Player *p = &players[i];
		p->number = i;
		snprintf(p->id, sizeof p->id, "wii-%.24s-%d", saved->console, i + 1);
		default_name(p);
		int n = strcspn(name, "\t\r\n");
		if (n) { snprintf(p->name, sizeof p->name, "%.*s", n, name); p->guest = 0; }
		name += n + (name[n] == '\t');
		p->v.size = 15;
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
	backdrop();
	switch (screen) {
	case MENU: quit |= menu_frame(pads); break;
	case ADDRESS: setup_frame(pads); break;
	case SIZE: size_frame(pads); break;
	case CONTROLS: controls_frame(pads); break;
	case PLAYERS: players_frame(pads); break;
	default: game_screen(pads);
	}
	arrows(pads);
	for (int i = 0; i < 4; i++) sound_step(&players[i]);
	return quit;
}
