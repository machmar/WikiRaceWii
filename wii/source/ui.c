#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "font.h"
#include "ui.h"

/* The colours of the game's dark theme, and the Wii page's four players. */
#define BG 0x0d1117ff
#define HEAD 0x141b24ff
#define FG 0xe6edf3ff
#define DIM 0x9aa7b4ff
#define LINK 0x58a6ffff
#define GOOD 0x3fb950ff
static const uint32_t COLORS[4] = {0x79c0ffff, 0x7ee787ff, 0xffa657ff, 0xd2a8ffff};

typedef struct {
	const char *s;
	int n, y, link;
	short x, w;
	char big;
} Word;

typedef struct {
	Word *words;
	int count, room, bottom;
	float size;            /* of the text, against the letters as drawn */
	float at, speed;       /* how far down, and how fast that is changing */
	int hot;               /* the link pointed at, or -1 */
	const char *clicked;
	int clicked_n;
} Pane;

static Pane panes[4];
static const char *article;
static int W, H, MX, MY;   /* the picture, and the edge a television may hide */

/* One character, whether it is written in UTF-8 or as one of the few names
   Python's html.escape gives out. */
static int next(const char **p, const char *end) {
	static const struct { const char *name; int c; } names[] =
		{{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&#x27;", '\''}};
	const unsigned char *s = (const unsigned char *)*p;
	int c = *s, more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
	if (c == '&') {
		for (int i = 0; i < 5; i++) {
			int n = strlen(names[i].name);
			if (end - *p >= n && !memcmp(*p, names[i].name, n)) { *p += n; return names[i].c; }
		}
	}
	if (more >= end - *p) { *p = end; return '?'; }
	if (more) c &= 0x3f >> more;
	for (int i = 1; i <= more; i++) c = c << 6 | (s[i] & 0x3f);
	*p += more + 1;
	return c;
}

static int glyph(int c) {
	int lo = 0, hi = sizeof glyphs / sizeof *glyphs - 1;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		if (glyphs[mid].c == c) return mid;
		if (glyphs[mid].c < c) lo = mid + 1; else hi = mid - 1;
	}
	return c == '?' ? 0 : glyph('?');
}

static float measure(const char *s, int n, float size) {
	float w = 0;
	for (const char *end = s + n; s < end;) w += glyphs[glyph(next(&s, end))].w;
	return w * size;
}

static float text(const char *s, int n, float x, float y, float size, uint32_t color) {
	for (const char *end = s + n; s < end;) {
		int g = glyph(next(&s, end));
		float u = glyphs[g].x, v = glyphs[g].y, w = glyphs[g].w + 4;
		letter(x - 2 * size, y, w * size, FONT_HEIGHT * size,
			u / FONT_SHEET, v / FONT_SHEET, (u + w) / FONT_SHEET, (v + FONT_HEIGHT) / FONT_SHEET, color);
		x += glyphs[g].w * size;
	}
	return x;
}

static void box(float x, float y, float w, float h, uint32_t color) {
	const float in = 4.0f / FONT_SHEET;       /* the middle of the solid corner */
	letter(x, y, w, h, in, in, in, in, color);
}

static int pane_w(void) { return W / 2 - MX; }
static int pane_h(void) { return H / 2 - MY; }
#define HEAD_H 24
#define PAD 7

static void add(Pane *p, Word w) {
	if (p->count == p->room) {
		int room = p->room ? p->room * 2 : 4096;
		Word *more = realloc(p->words, room * sizeof(Word));
		if (!more) return;                    /* the end of a very long page is missing */
		p->words = more; p->room = room;
	}
	p->words[p->count++] = w;
}

/* Breaks the article into lines for this pane and this size of text. */
static void layout(Pane *p) {
	const char *s = article;
	int wide = pane_w() - 2 * PAD, x = 0, y = 0, indent = 0, link = -1, links = 0, big = 0, space = 0;
	p->count = 0;
	while (*s) {
		float size = p->size * (big ? 1.25f : 1);
		if (*s == '<') {
			const char *end = strchr(s, '>');
			if (!end) break;
			if (!strncmp(s, "<a ", 3)) link = links++;
			else if (!strncmp(s, "</a", 3)) link = -1;
			else if (s[1] == '/') { y += FONT_HEIGHT * size + 5; space = 0; big = 0; x = 0; }
			else {
				big = s[1] == 'h';
				indent = strstr(s, "\"li\"") && strstr(s, "\"li\"") < end ? 14 : 0;
				if (big && y) y += 8;
				x = indent;
			}
			s = end + 1;
		} else if (*s == ' ') { space = 1; s++; }
		else {
			Word w = {0};
			w.s = s;
			w.n = strcspn(s, " <");
			w.w = measure(s, w.n, size) + 0.5f;
			if (space && x > indent) x += glyphs[0].w * size;
			if (x > indent && x + w.w > wide) { x = indent; y += FONT_HEIGHT * size; }
			w.x = x; w.y = y; w.link = link; w.big = big;
			add(p, w);
			x += w.w; s += w.n; space = 0;
		}
	}
	p->bottom = y;
}

/* The name of a link, for saying which one was pressed. */
static void name_link(Pane *p, int link) {
	const char *s = article;
	for (int i = 0; (s = strstr(s, "<a rel=\"")); i++) {
		s += 8;
		if (i == link) { p->clicked = s; p->clicked_n = strcspn(s, "\""); return; }
	}
}

void ui_init(const char *html, int width, int height) {
	article = html; W = width; H = height; MX = W / 28; MY = H / 28;
	for (int i = 0; i < 4; i++) { panes[i].size = 0.84f; layout(&panes[i]); }
}

static void resize(Pane *p, float by) {
	float size = p->size + by, part = p->bottom ? p->at / p->bottom : 0;
	if (size < 0.6f || size > 1.4f) return;
	p->size = size;
	layout(p);
	p->at = part * p->bottom;                 /* about the same place in the page */
}

static void pane(int i, const Pad *pad) {
	Pane *p = &panes[i];
	int left = MX + (i & 1) * pane_w(), top = MY + (i >> 1) * pane_h(), w = pane_w(), h = pane_h();
	int view = h - HEAD_H - 4, end = p->bottom - view / 2;
	float line = FONT_HEIGHT * p->size, x0 = left + PAD, y0 = top + HEAD_H + 3;
	char note[24];

	/* Speeds up while held, so a tap is a line or so and a hold crosses the page. */
	int way = !!(pad->held & B_DOWN) - !!(pad->held & B_UP);
	p->speed = way ? p->speed * 1.03f + way * 0.5f : 0;
	if (p->speed * way < 0) p->speed = 0;
	if (p->speed > 24) p->speed = 24;
	if (p->speed < -24) p->speed = -24;
	p->at += p->speed;
	if (pad->pressed & B_RIGHT) p->at += view - line;
	if (pad->pressed & B_LEFT) p->at -= view - line;
	if (pad->pressed & B_PLUS) resize(p, 0.08f);
	if (pad->pressed & B_MINUS) resize(p, -0.08f);
	if (p->at > end) p->at = end;
	if (p->at < 0) p->at = 0;

	/* The words are in order down the page, so the first one in sight is found
	   by halving and not by walking there. */
	int lo = 0, hi = p->count;
	while (lo < hi) {
		int mid = (lo + hi) / 2;
		if (p->words[mid].y < p->at - 2 * line) lo = mid + 1; else hi = mid;
	}
	p->hot = -1;
	int inside = pad->aims && pad->x > left && pad->x < left + w && pad->y > y0 && pad->y < top + h;
	for (int j = lo; inside && j < p->count && p->words[j].y < p->at + view; j++) {
		Word *k = &p->words[j];
		float y = y0 + k->y - p->at;
		if (k->link >= 0 && pad->x >= x0 + k->x - 3 && pad->x <= x0 + k->x + k->w + 3 && pad->y >= y && pad->y < y + line) p->hot = k->link;
	}
	if (pad->pressed & B_A && p->hot >= 0) name_link(p, p->hot);

	clip(left, top, w, h);
	box(left, top, w, h, COLORS[i]);
	box(left + 2, top + 2, w - 4, h - 4, BG);
	box(left + 2, top + 2, w - 4, HEAD_H, HEAD);
	snprintf(note, sizeof note, "Player %d  ", i + 1);
	float x = text(note, strlen(note), x0, top + 3, 0.72f, COLORS[i]);
	if (p->clicked) text(p->clicked, p->clicked_n, text("You pressed ", 12, x, top + 3, 0.72f, DIM), top + 3, 0.72f, GOOD);
	else if (pad->connected) text("Remote connected", 16, x, top + 3, 0.72f, GOOD);
	else text("Press a button on a remote", 26, x, top + 3, 0.72f, DIM);

	clip(left + 2, y0, w - 4, view);
	for (int j = lo; j < p->count && p->words[j].y < p->at + view; j++) {
		Word *k = &p->words[j];
		float size = p->size * (k->big ? 1.25f : 1), y = y0 + k->y - p->at, x = x0 + k->x;
		int hot = k->link >= 0 && k->link == p->hot;
		if (hot) box(x - 2, y + 1, k->w + 4, FONT_HEIGHT * size - 1, FG);
		else if (k->link >= 0) box(x, y + FONT_HEIGHT * size * 0.86f, k->w, 1, LINK);
		text(k->s, k->n, x, y, size, hot ? BG : k->link >= 0 ? LINK : FG);
	}
}

void ui_frame(const Pad pads[4], int fps, int worst_ms) {
	char note[48];
	for (int i = 0; i < 4; i++) pane(i, &pads[i]);
	clip(0, 0, W, H);
	snprintf(note, sizeof note, "%d frames a second, slowest %d ms", fps, worst_ms);
	float w = measure(note, strlen(note), 0.6f);
	box((W - w) / 2 - 5, H / 2 - 8, w + 10, 16, HEAD);
	text(note, strlen(note), (W - w) / 2, H / 2 - 9, 0.6f, DIM);
	/* Last, so that everybody's arrow is on top of everything. */
	for (int i = 0; i < 4; i++) if (pads[i].aims) {
		arrow(pads[i].x - 1, pads[i].y - 2, 21, BG);
		arrow(pads[i].x, pads[i].y, 17, COLORS[i]);
	}
}
