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
void letter(float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t rgba);
void arrow(float x, float y, float size, uint32_t rgba);
void clip(int x, int y, int w, int h);
uint32_t now_ms(void);
void nap(int ms);
void spawn(void *(*work)(void *), void *with);
int online(void);                          /* 0 not yet, 1 yes, -1 it can't be */
void save(const char *name, const char *line);     /* so it is there next time */

/* ---- ui.c: pages and text ---- */
#define BG 0x0d1117ff
#define HEAD 0x141b24ff
#define EDGE 0x26303dff
#define FG 0xe6edf3ff
#define DIM 0x9aa7b4ff
#define LINK 0x58a6ffff
#define GOOD 0x3fb950ff
#define BAD 0xf85149ff
#define FINE 0.62f                         /* the size of the lines around a page */
#define HEAD_H 21

typedef struct Page Page;

typedef struct {
	int x, y, w, h;
	Page *page;
	float size;            /* of the text, against the letters as drawn */
	float at, speed;       /* how far down, and how fast that is changing */
	int hot;               /* the link pointed at, or -1 */
} View;

/* A page out of its HTML, broken into lines. It takes `mem`, which `html` is
   somewhere in, and frees it with itself. */
Page *page_new(char *mem, const char *html, int width, float size);
void page_free(Page *p);
void view_show(View *v, Page *p);
/* Moves the page as the buttons say and draws it. The link A was pressed on, or -1. */
int view_frame(View *v, const Pad *pad, uint32_t color, int busy);
/* Where a link goes, spelled out. */
void link_name(const Page *p, int link, char *out, int room);

float measure(const char *s, float size);
float text(const char *s, float x, float y, float size, uint32_t color);
void box(float x, float y, float w, float h, uint32_t color);

/* ---- net.c ---- */
/* The body of the answer, ended with a 0 and the caller's to free, or NULL. */
char *http(const char *host, int port, const char *method, const char *path, const char *body);

/* ---- game.c ---- */
/* server: "address:port code", where the port and the code can be left out.
   edges: how much the television hides at the sides and at the top, or "". */
void game_init(const char *server, const char *edges, const char *console, int width, int height);
/* Whether it is time to leave. */
int game_frame(const Pad pads[4]);
