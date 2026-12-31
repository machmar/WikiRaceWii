/* Everything but the machine. main.c puts it on a Wii, and
   .claude/tools/wii_host.c on a computer, to try it without one. */
#pragma once
#include <stdint.h>
#include "art.h"

enum { B_A = 1, B_UP = 2, B_DOWN = 4, B_LEFT = 8, B_RIGHT = 16, B_PLUS = 32, B_MINUS = 64, B_B = 128, B_1 = 256, B_2 = 512, B_HOME = 1024 };

typedef struct {
	int connected;
	int aims;              /* sees the sensor bar, so x and y mean something */
	float x, y;
	unsigned held, pressed;
} Pad;

/* ---- what the machine provides ---- */
/* A piece of one of the sheets of letters, stretched over a place, with one
   colour at the top and another at the bottom. */
void letter(int sheet, float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t top, uint32_t bottom);
/* The same out of the sheet of little pictures, which have their own colours. */
void coloured(float x, float y, float w, float h, float u0, float v0, float u1, float v1, int alpha);
void tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t rgba);
void clip(int x, int y, int w, int h);
/* A picture out of a JPEG, a PNG or a WebP, as big as it will be shown, or NULL.
   It may be slow, so it is only called away from the drawing. */
void *picture_open(const char *file, int length, int width, int height);
void picture_draw(void *picture, float x, float y, float w, float h, int upside_down);
void picture_free(void *picture);
/* Out of one player's remote. `which` is a row of sounds.h. Whoever calls it sees
   to it that the last one is over. */
void sound(int player, int which);
/* There are two ways to get it there, 0 and 1. This starts all of them again. */
void speaker_way(int which);
const char *speaker_says(int player);      /* how it is doing, for somebody who hears nothing */
uint32_t now_ms(void);
void nap(int ms);
void spawn(void *(*work)(void *), void *with);
int online(void);                          /* 0 not yet, 1 yes, -1 it can't be */
void save(const char *name, const char *line);     /* so it is there next time */

/* ---- ui.c: shapes ---- */
#define GOOD 0x3fb950ff
#define BAD 0xf85149ff
#define GOLD 0xe3b341ff
#define WHITE 0xffffffff

typedef struct { uint32_t bg, fg, dim, faint, link, panel, sunken, line; int light; } Look;
extern const Look LOOKS[3];                /* dark, light, and an article like Wikipedia's */

enum { T_NONE, T_EASY, T_FANCY, T_DEFENCE, T_POWERFUL, T_GOOD, T_BAD, T_MAIN, TONES };
typedef struct { uint32_t top, bottom, line, accent, fg, dim; } Tone;
Tone tone_of(int tone, const Look *look);

uint32_t blend(uint32_t a, uint32_t b, float t);
uint32_t fade(uint32_t c, float alpha);
float ease(float t);                       /* 0 to 1, quick at first */

float measure(int face, const char *s, float px);
/* y is the top of the line. Where it ended. */
float text(int face, const char *s, float x, float y, float px, uint32_t color);
void text_mid(int face, const char *s, float mid, float y, float px, uint32_t color);
/* Text in lines no wider than this, at most so many of them, the last one ending
   in dots if there is more. How many it took; draws nothing without a colour. */
int paragraph(int face, const char *s, int n, float x, float y, float wide, float px, int most, uint32_t color);
#define LINE(px) ((px) * 1.32f)

void box(float x, float y, float w, float h, uint32_t color);
void shade(float x, float y, float w, float h, uint32_t top, uint32_t bottom);
void rounded(float x, float y, float w, float h, float r, uint32_t top, uint32_t bottom);
void panel(float x, float y, float w, float h, float r, uint32_t top, uint32_t bottom, uint32_t line);
void shadow(float x, float y, float w, float h, float alpha);
void icon(int shape, float x, float y, float size, uint32_t color);
void art(int which, float x, float y, float size, float alpha);
int art_named(const char *s, int n);       /* or -1 */
/* A few words in a rounded box. Where it ended. */
float pill(const char *s, float x, float y, float px, uint32_t bg, uint32_t line, uint32_t fg);

/* ---- ui.c: pages ---- */

/* What a card does to a page. The rest of them are game.c's. */
enum { FX_INVERT = 1, FX_FONT = 2, FX_HIDE = 4, FX_BLUR = 8, FX_REDACT = 16, FX_FLIP = 32, FX_ALL = 64 };
#define NOT_A_LINK (-2)

typedef struct Page Page;

typedef struct {
	float x, y, w, h;      /* where it is; */
	float cut_x, cut_y, cut_w, cut_h;      /* and what it must stay inside of, while it slides in */
	Page *page;
	float size;            /* of the text, in dots */
	float at, speed;       /* how far down, and how fast that is changing */
	float to; int going;   /* on the way somewhere */
	int hot, was_hot;      /* the link pointed at, or -1 */
	uint32_t born;         /* when it was first shown, for things to come in one by one */
} View;

/* A page out of its HTML, broken into lines. It takes `mem`, which `html` is
   somewhere in, and frees it with itself. An article has an article's letters. */
Page *page_new(char *mem, const char *html, float width, float size, int article);
void page_free(Page *p);
int page_number(const Page *p);            /* no two are the same */
float page_height(const Page *p);
void view_show(View *v, Page *p);
/* Moves the page as the buttons say and draws it, but not what is behind it. The
   link A was pressed on, -1, or NOT_A_LINK for a word that only looks like one. */
int view_frame(View *v, const Pad *pad, const Look *look, unsigned fx, int busy);
/* Where a link goes, spelled out. */
void link_name(const Page *p, int link, char *out, int room);
/* The headings down to a level, as a page of links to them, and going to one. */
char *page_contents(const Page *p, int deepest);
void view_heading(View *v, int which);
/* Makes a link glow. */
void page_gold(Page *p, const char *title);
/* Marks every place some words are. How many, and going to one of them. */
int page_find(Page *p, const char *words);
void view_found(View *v, int which);
/* The next picture in sight that isn't here yet: its number, or -1. */
int picture_wanted(const View *v, char *src, int room, int *w, int *h);
void picture_set(Page *p, int which, void *picture);

/* ---- net.c ---- */
/* The body of the answer, ended with a 0 and the caller's to free, or NULL. */
char *http(const char *host, int port, const char *method, const char *path, const char *body, int *length);

/* ---- game.c ---- */
typedef struct {
	const char *server;    /* "address:port code"; the port and the code can be left out */
	const char *edges;     /* how much the television hides at the sides and at the top */
	const char *options;   /* pictures and sounds, 1 or 0 */
	const char *names;     /* who had which remote, with tabs between */
	const char *console;
} Saved;
void game_init(const Saved *saved, int width, int height);
/* Whether it is time to leave. */
int game_frame(const Pad pads[4]);
