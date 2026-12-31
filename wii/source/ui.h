/* Everything but the machine. main.c puts it on a Wii, and
   .claude/tools/wii_host.c on a computer, to try it without one. */
#pragma once
#include <stdint.h>

enum { B_A = 1, B_UP = 2, B_DOWN = 4, B_LEFT = 8, B_RIGHT = 16, B_PLUS = 32, B_MINUS = 64, B_B = 128, B_1 = 256, B_2 = 512, B_HOME = 1024 };

typedef struct {
	int connected;
	int aims;              /* sees the sensor bar, so x and y mean something */
	float x, y;
	unsigned held, pressed;
} Pad;

/* ---- what the machine provides ---- */
/* A piece of the letters' picture, stretched over a place. */
void letter(float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t rgba);
void tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t rgba);
void clip(int x, int y, int w, int h);
/* A picture out of a JPEG or a PNG, as big as it will be shown, or NULL. It may
   be slow, so it is only called away from the drawing. */
void *picture_open(const char *file, int length, int width, int height);
void picture_draw(void *picture, float x, float y, float w, float h, int upside_down);
void picture_free(void *picture);
/* Out of one player's remote. `which` is a row of sounds.h. */
void sound(int player, int which);
uint32_t now_ms(void);
void nap(int ms);
void spawn(void *(*work)(void *), void *with);
int online(void);                          /* 0 not yet, 1 yes, -1 it can't be */
void save(const char *name, const char *line);     /* so it is there next time */

/* ---- ui.c: pages and text ---- */
#define EDGE 0x26303dff
#define GOOD 0x3fb950ff
#define BAD 0xf85149ff
#define GOLD 0xe3b341ff
#define FINE 0.62f                         /* the size of the lines around a page */
#define HEAD_H 21

typedef struct { uint32_t bg, head, fg, dim, link; } Look;
extern const Look LOOKS[3];                /* dark, light, wiki */

/* What a card does to a page. The rest of them are game.c's. */
enum { FX_INVERT = 1, FX_FONT = 2, FX_HIDE = 4, FX_BLUR = 8, FX_REDACT = 16, FX_FLIP = 32, FX_ALL = 64 };
#define NOT_A_LINK (-2)

typedef struct Page Page;

typedef struct {
	int x, y, w, h;
	int bare;              /* no line along the top */
	Page *page;
	float size;            /* of the text, against the letters as drawn */
	float at, speed;       /* how far down, and how fast that is changing */
	int hot;               /* the link pointed at, or -1 */
} View;

/* A page out of its HTML, broken into lines. It takes `mem`, which `html` is
   somewhere in, and frees it with itself. */
Page *page_new(char *mem, const char *html, int width, float size);
void page_free(Page *p);
int page_number(const Page *p);            /* no two are the same */
void view_show(View *v, Page *p);
/* Moves the page as the buttons say and draws it. The link A was pressed on,
   -1, or NOT_A_LINK for a word that only looks like one. */
int view_frame(View *v, const Pad *pad, uint32_t color, const Look *look, unsigned fx, int busy);
/* Where a link goes, spelled out. */
void link_name(const Page *p, int link, char *out, int room);
/* The headings down to a level, as a page of links to them, and going to one. */
char *page_contents(const Page *p, int deepest);
void view_heading(View *v, int which);
/* The next picture in sight that isn't here yet: its number, or -1. */
int picture_wanted(const View *v, char *src, int room, int *w, int *h);
void picture_set(Page *p, int which, void *picture);

float measure(const char *s, float size);
float text(const char *s, float x, float y, float size, uint32_t color);
void box(float x, float y, float w, float h, uint32_t color);
/* A few words over the foot of a pane, on as many lines as they need. */
void toast(const View *v, const char *s, uint32_t color);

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
