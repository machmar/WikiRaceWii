#include <stdlib.h>
#include <string.h>
#include "font.h"
#include "ui.h"

#define PAD 6

typedef struct {
	const char *s;
	int n, y, link;
	short x, w;
	char big;
} Word;

struct Page {
	char *mem;
	const char *html;
	Word *words;
	int count, room, bottom, width;
	float size;
};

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

static float width_of(const char *s, int n, float size) {
	float w = 0;
	for (const char *end = s + n; s < end;) w += glyphs[glyph(next(&s, end))].w;
	return w * size;
}

static float spell(const char *s, int n, float x, float y, float size, uint32_t color) {
	for (const char *end = s + n; s < end;) {
		int g = glyph(next(&s, end));
		float u = glyphs[g].x, v = glyphs[g].y, w = glyphs[g].w + 4;
		letter(x - 2 * size, y, w * size, FONT_HEIGHT * size,
			u / FONT_SHEET, v / FONT_SHEET, (u + w) / FONT_SHEET, (v + FONT_HEIGHT) / FONT_SHEET, color);
		x += glyphs[g].w * size;
	}
	return x;
}

float measure(const char *s, float size) { return width_of(s, strlen(s), size); }
float text(const char *s, float x, float y, float size, uint32_t color) { return spell(s, strlen(s), x, y, size, color); }

void box(float x, float y, float w, float h, uint32_t color) {
	const float in = 4.0f / FONT_SHEET;       /* the middle of the solid corner */
	letter(x, y, w, h, in, in, in, in, color);
}

static void add(Page *p, Word w) {
	if (p->count == p->room) {
		int room = p->room ? p->room * 2 : 4096;
		Word *more = realloc(p->words, room * sizeof(Word));
		if (!more) return;                    /* the end of a very long page is missing */
		p->words = more; p->room = room;
	}
	p->words[p->count++] = w;
}

/* Breaks the page into lines this wide, in this size of text. */
static void layout(Page *p, int width, float size0) {
	const char *s = p->html;
	int wide = width - 2 * PAD, x = 0, y = 0, indent = 0, link = -1, links = 0, big = 0, space = 0;
	p->width = width; p->size = size0;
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
				indent = !strncmp(s, "<p class=\"li\"", 13) ? 14 : 0;
				if (big && y) y += 8;
				x = indent;
			}
			s = end + 1;
		} else if (*s == ' ') { space = 1; s++; }
		else {
			Word w = {0};
			w.s = s;
			w.n = strcspn(s, " <");
			w.w = width_of(s, w.n, size) + 0.5f;
			if (space && x > indent) x += glyphs[0].w * size;
			if (x > indent && x + w.w > wide) { x = indent; y += FONT_HEIGHT * size; }
			w.x = x; w.y = y; w.link = link; w.big = big;
			add(p, w);
			x += w.w; s += w.n; space = 0;
		}
	}
	p->bottom = y;
}

Page *page_new(char *mem, const char *html, int width, float size) {
	Page *p = calloc(1, sizeof *p);
	if (!p) { free(mem); return NULL; }
	p->mem = mem; p->html = html;
	layout(p, width, size);
	return p;
}

void page_free(Page *p) {
	if (!p) return;
	free(p->words); free(p->mem); free(p);
}

void view_show(View *v, Page *p) {
	page_free(v->page);
	v->page = p; v->at = v->speed = 0; v->hot = -1;
}

void link_name(const Page *p, int link, char *out, int room) {
	const char *s = p->html;
	*out = 0;
	for (int i = 0; (s = strstr(s, "<a rel=\"")); i++) {
		s += 8;
		if (i != link) continue;
		const char *end = strchr(s, '"');
		while (end && s < end && room > 1) {
			const char *was = s;
			int c = next(&s, end);
			if (*was == '&') { *out++ = c; room--; }
			else while (was < s && room > 1) { *out++ = *was++; room--; }
		}
		*out = 0;
		return;
	}
}

/* The same place in the page after its lines have moved. */
static void refit(View *v) {
	float part = v->page->bottom ? v->at / v->page->bottom : 0;
	layout(v->page, v->w, v->size);
	v->at = part * v->page->bottom;
}

int view_frame(View *v, const Pad *pad, uint32_t color, int busy) {
	Page *p = v->page;
	int view = v->h - HEAD_H - 4;
	float line = FONT_HEIGHT * v->size, x0 = v->x + PAD, y0 = v->y + HEAD_H + 2;

	box(v->x, v->y, v->w, v->h, color);
	box(v->x + 2, v->y + 2, v->w - 4, v->h - 4, BG);
	box(v->x + 2, v->y + 2, v->w - 4, HEAD_H - 2, HEAD);
	if (!p) return -1;

	if (pad->pressed & B_PLUS && v->size < 1.4f) v->size += 0.06f;
	if (pad->pressed & B_MINUS && v->size > 0.5f) v->size -= 0.06f;
	if (p->width != v->w || p->size != v->size) refit(v);
	/* The end of the page can come up to the middle, and a short one stays put. */
	float end = p->bottom < view ? 0 : p->bottom - view / 2;

	/* Speeds up while held, so a tap is a line or so and a hold crosses the page. */
	int way = !!(pad->held & B_DOWN) - !!(pad->held & B_UP);
	v->speed = way ? v->speed * 1.03f + way * 0.5f : 0;
	if (v->speed * way < 0) v->speed = 0;
	if (v->speed > 24) v->speed = 24;
	if (v->speed < -24) v->speed = -24;
	v->at += v->speed;
	if (pad->pressed & B_RIGHT) v->at += view - line;
	if (pad->pressed & B_LEFT) v->at -= view - line;
	if (v->at > end) v->at = end;
	if (v->at < 0) v->at = 0;

	/* The words are in order down the page, so the first one in sight is found
	   by halving and not by walking there. */
	int lo = 0, hi = p->count;
	while (lo < hi) {
		int mid = (lo + hi) / 2;
		if (p->words[mid].y < v->at - 2 * line) lo = mid + 1; else hi = mid;
	}
	v->hot = -1;
	int inside = !busy && pad->aims && pad->x > v->x && pad->x < v->x + v->w && pad->y > y0 && pad->y < v->y + v->h;
	for (int j = lo; inside && j < p->count && p->words[j].y < v->at + view; j++) {
		Word *k = &p->words[j];
		float y = y0 + k->y - v->at;
		if (k->link >= 0 && pad->x >= x0 + k->x - 3 && pad->x <= x0 + k->x + k->w + 3 && pad->y >= y && pad->y < y + line) v->hot = k->link;
	}

	clip(v->x + 2, y0, v->w - 4, view);
	for (int j = lo; j < p->count && p->words[j].y < v->at + view; j++) {
		Word *k = &p->words[j];
		float size = v->size * (k->big ? 1.25f : 1), y = y0 + k->y - v->at, x = x0 + k->x;
		int hot = k->link >= 0 && k->link == v->hot;
		if (hot) box(x - 2, y + 1, k->w + 4, FONT_HEIGHT * size - 1, FG);
		else if (k->link >= 0 && !busy) box(x, y + FONT_HEIGHT * size * 0.86f, k->w, 1, LINK);
		spell(k->s, k->n, x, y, size, hot ? BG : busy ? DIM : k->link >= 0 ? LINK : FG);
	}
	return pad->pressed & B_A ? v->hot : -1;
}
