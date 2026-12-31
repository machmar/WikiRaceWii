#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "font.h"
#include "ui.h"

#define PAD 6
#define ODD (sizeof odd / sizeof *odd)

const Look LOOKS[3] = {
	{0x0d1117ff, 0x141b24ff, 0xe6edf3ff, 0x9aa7b4ff, 0x58a6ffff},
	{0xffffffff, 0xeceff3ff, 0x1b1f24ff, 0x4a5058ff, 0x0b62d6ff},
	{0xf8f9faff, 0xeaecf0ff, 0x202122ff, 0x54595dff, 0x3366ccff},
};

enum { PLAIN, H1, H2, H3, H4, PICTURE };
static const float SIZES[] = {1, 1.3f, 1.25f, 1.1f, 1, 1};

typedef struct {
	const char *s;
	int n, y, link;        /* for a picture, link is which one */
	short x, w;
	unsigned char kind, gold;
} Word;

typedef struct { int y, level, n; const char *s; } Heading;

typedef struct {
	const char *src;
	int n, y;
	short x, w, h, wide, high;
	void *got;
	int gave_up;
} Picture;

struct Page {
	char *mem;
	const char *html;
	int number;
	Word *words;
	Heading *heads;
	Picture *pics;
	int count, room, bottom, width, head_count, head_room, pic_count;
	float size;
};

/* ---- letters ---- */

/* A page upside down is drawn by turning every piece about its middle. */
static int turned;
static float turn_x, turn_y;

static void put(float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t c) {
	if (turned) letter(turn_x - x - w, turn_y - y - h, w, h, u1, v1, u0, v0, c);
	else letter(x, y, w, h, u0, v0, u1, v1, c);
}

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

static void shape(int x, int y, int w, int h, float px, float py, float across, float size, uint32_t color) {
	put(px, py, w * across, h * size, (float)x / SHEET_W, (float)y / SHEET_H, (float)(x + w) / SHEET_W, (float)(y + h) / SHEET_H, color);
}

static float spell(const char *s, int n, float x, float y, float size, uint32_t color) {
	for (const char *end = s + n; s < end;) {
		int g = glyph(next(&s, end));
		shape(glyphs[g].x, glyphs[g].y, glyphs[g].w + 4, FONT_HEIGHT, x - 2 * size, y, size, size, color);
		x += glyphs[g].w * size;
	}
	return x;
}

/* A word in one of the ten terrible fonts, squeezed or stretched into the room
   it had, so that the lines stay where they were. */
static void spell_odd(const char *s, int n, float x, float y, float room, float size, int face, uint32_t color) {
	const char *end = s + n, *p = s;
	float w = 0, tall = size * FONT_HEIGHT / ODD_HEIGHT * (0.85f + face * 7 % 5 * 0.08f), across;
	while (p < end) {
		int c = next(&p, end);
		w += c > 32 && c < 127 && odd[face][c - 33].w ? odd[face][c - 33].w : glyphs[glyph(c)].w * 0.75f;
	}
	across = w > 0 ? room / w : 0;
	while (s < end) {
		int c = next(&s, end);
		if (c > 32 && c < 127 && odd[face][c - 33].w) {
			shape(odd[face][c - 33].x, odd[face][c - 33].y, odd[face][c - 33].w + 4, ODD_HEIGHT, x - 2 * across, y, across, tall, color);
			x += odd[face][c - 33].w * across;
		} else {
			int g = glyph(c);
			shape(glyphs[g].x, glyphs[g].y, glyphs[g].w + 4, FONT_HEIGHT, x, y, across * 0.75f, size, color);
			x += glyphs[g].w * 0.75f * across;
		}
	}
}

float measure(const char *s, float size) { return width_of(s, strlen(s), size); }
float text(const char *s, float x, float y, float size, uint32_t color) { return spell(s, strlen(s), x, y, size, color); }

void box(float x, float y, float w, float h, uint32_t color) {
	const float u = 4.0f / SHEET_W, v = 4.0f / SHEET_H;     /* the middle of the solid corner */
	put(x, y, w, h, u, v, u, v, color);
}

void toast(const View *v, const char *s, uint32_t color) {
	int from[5], to[5], lines = 0, n = strlen(s), at = 0;
	float room = v->w - 30, high = FONT_HEIGHT * 0.66f, wide = 0;
	while (at < n && lines < 5) {
		int end = at, good = at;
		while (end < n) {
			end += strcspn(s + end, " ");
			if (width_of(s + at, end - at, 0.66f) > room && good > at) break;
			good = end;
			if (end < n) end++;
		}
		from[lines] = at; to[lines++] = good;
		float w = width_of(s + at, good - at, 0.66f);
		if (w > wide) wide = w;
		at = good + 1;
	}
	float x = v->x + (v->w - wide) / 2, y = v->y + v->h - lines * high - 14;
	box(x - 9, y - 5, wide + 18, lines * high + 10, color);
	box(x - 7, y - 3, wide + 14, lines * high + 6, LOOKS[0].head);
	for (int i = 0; i < lines; i++) spell(s + from[i], to[i] - from[i], x, y + i * high, 0.66f, LOOKS[0].fg);
}

/* ---- pages ---- */

static void add(Page *p, Word w) {
	if (p->count == p->room) {
		int room = p->room ? p->room * 2 : 1024;
		Word *more = realloc(p->words, room * sizeof(Word));
		if (!more) return;                    /* the end of a very long page is missing */
		p->words = more; p->room = room;
	}
	p->words[p->count++] = w;
}

static int number_in(const char *s, const char *end, const char *name) {
	const char *at = strstr(s, name);
	return at && at < end ? atoi(at + strlen(name)) : 0;
}

/* Breaks the page into lines this wide, in this size of text. */
static void layout(Page *p, int width, float size0) {
	const char *s = p->html;
	int wide = width - 2 * PAD, x = 0, y = 0, indent = 0, link = -1, links = 0, space = 0, pics = 0, gold = 0, kind = PLAIN;
	p->width = width; p->size = size0;
	p->count = p->head_count = 0;
	while (*s) {
		float size = p->size * SIZES[kind];
		if (*s == '<') {
			const char *end = strchr(s, '>');
			if (!end) break;
			if (!strncmp(s, "<a ", 3)) { link = links++; gold = !strncmp(end - 5, " gold", 5); }
			else if (!strncmp(s, "</a", 3)) link = -1;
			else if (!strncmp(s, "<img", 4)) {
				if (pics < p->pic_count) {
					Picture *q = &p->pics[pics];
					float fit = 1;
					if (q->wide > wide) fit = (float)wide / q->wide;
					if (q->high * fit > 170) fit = 170.0f / q->high;
					int w = q->wide * fit, h = q->high * fit;
					/* One that has to be another size is fetched again. */
					if (q->w != w && q->got) { picture_free(q->got); q->got = NULL; }
					q->w = w; q->h = h; q->x = (wide - w) / 2; q->y = y;
					add(p, (Word){.y = y, .link = pics, .x = q->x, .w = w, .kind = PICTURE});
					y += h + 6;
				}
				pics++;
			} else if (s[1] == '/') {
				if (kind) p->heads[p->head_count - 1].n = s - p->heads[p->head_count - 1].s;
				y += FONT_HEIGHT * size + 5; space = 0; kind = PLAIN; x = 0;
			} else {
				kind = s[1] == 'h' ? s[2] - '0' : PLAIN;
				if (kind < 0 || kind > H4) kind = H4;
				if (kind) {
					if (p->head_count == p->head_room) {
						int room = p->head_room ? p->head_room * 2 : 64;
						Heading *more = realloc(p->heads, room * sizeof(Heading));
						if (!more) return;
						p->heads = more; p->head_room = room;
					}
					if (y) y += 8;
					p->heads[p->head_count++] = (Heading){y, kind, 0, end + 1};
				}
				indent = !strncmp(s, "<p class=\"li\"", 13) ? 14 : 0;
				x = indent;
			}
			s = end + 1;
		} else if (*s == ' ') { space = 1; s++; }
		else {
			Word w = {.s = s, .n = strcspn(s, " <"), .link = link, .kind = kind, .gold = link >= 0 && gold};
			w.w = width_of(s, w.n, size) + 0.5f;
			if (space && x > indent) x += glyphs[0].w * size;
			if (x > indent && x + w.w > wide) { x = indent; y += FONT_HEIGHT * size; }
			w.x = x; w.y = y;
			add(p, w);
			x += w.w; s += w.n; space = 0;
		}
	}
	p->bottom = y;
}

Page *page_new(char *mem, const char *html, int width, float size) {
	static int numbers;
	Page *p = calloc(1, sizeof *p);
	if (!p) { free(mem); return NULL; }
	p->mem = mem; p->html = html;
	p->number = __atomic_add_fetch(&numbers, 1, __ATOMIC_RELAXED);
	int n = 0;
	for (const char *s = html; (s = strstr(s, "<img ")); s++) n++;
	if (n && (p->pics = calloc(n, sizeof(Picture)))) {
		for (const char *s = html; (s = strstr(s, "<img rel=\"")) && p->pic_count < n; s++) {
			const char *end = strchr(s, '>');
			if (!end) break;
			Picture *q = &p->pics[p->pic_count++];
			q->src = s + 10; q->n = strcspn(q->src, "\"");
			q->wide = number_in(s, end, " w=\""); q->high = number_in(s, end, " h=\"");
			if (q->wide < 1) q->wide = 1;
			if (q->high < 1) q->high = 1;
		}
	}
	layout(p, width, size);
	return p;
}

void page_free(Page *p) {
	if (!p) return;
	for (int i = 0; i < p->pic_count; i++) picture_free(p->pics[i].got);
	free(p->pics); free(p->heads); free(p->words); free(p->mem); free(p);
}

int page_number(const Page *p) { return p ? p->number : 0; }

void view_show(View *v, Page *p) {
	page_free(v->page);
	v->page = p; v->at = v->speed = 0; v->hot = -1;
}

/* Copies text out with its names for characters spelled out. */
static void plain(const char *s, const char *end, char *out, int room) {
	while (s < end && room > 1) {
		const char *was = s;
		int c = next(&s, end);
		if (*was == '&') { *out++ = c; room--; }
		else while (was < s && room > 1) { *out++ = *was++; room--; }
	}
	*out = 0;
}

void link_name(const Page *p, int link, char *out, int room) {
	const char *s = p->html;
	*out = 0;
	for (int i = 0; (s = strstr(s, "<a rel=\"")); i++) {
		s += 8;
		if (i != link) continue;
		plain(s, s + strcspn(s, "\""), out, room);
		return;
	}
}

char *page_contents(const Page *p, int deepest) {
	int room = 200, n = 0;
	for (int i = 0; i < p->head_count; i++) room += p->heads[i].n + 60;
	char *out = malloc(room);
	if (!out) return NULL;
	n += sprintf(out, "<h1>Contents</h1><p><a rel=\"*heading 0\">The top</a></p>");
	for (int i = 1; i < p->head_count; i++) {
		const Heading *h = &p->heads[i];
		if (h->level > deepest + 1) continue;
		n += sprintf(out + n, h->level > H2 ? "<p class=\"li\"><a rel=\"*heading %d\">" : "<p><a rel=\"*heading %d\">", i);
		/* A heading can have links in it, which would be links in a link. */
		for (int k = 0, in = 0; k < h->n; k++) {
			if (h->s[k] == '<') in = 1;
			if (!in) out[n++] = h->s[k];
			if (h->s[k] == '>') in = 0;
		}
		n += sprintf(out + n, "</a></p>");
	}
	return out;
}

void view_heading(View *v, int which) {
	if (v->page && which >= 0 && which < v->page->head_count) v->at = which ? v->page->heads[which].y : 0;
	v->speed = 0;
}

/* ---- pictures ---- */

int picture_wanted(const View *v, char *src, int room, int *w, int *h) {
	Page *p = v->page;
	for (int i = 0; p && i < p->pic_count; i++) {
		Picture *q = &p->pics[i];
		float up = q->y + q->h - v->at, down = q->y - v->at - v->h;
		/* Far behind or ahead: a long article has more than fit in memory. */
		if (q->got && (up < -1500 || down > 1500)) { picture_free(q->got); q->got = NULL; }
		if (q->got || q->gave_up || up < -100 || down > 250) continue;
		plain(q->src, q->src + q->n, src, room);
		*w = q->w; *h = q->h;
		return i;
	}
	return -1;
}

void picture_set(Page *p, int which, void *picture) {
	p->pics[which].got = picture;
	p->pics[which].gave_up = !picture;
}

/* ---- a page in its place ---- */

/* The same place in the page after its lines have moved. */
static void refit(View *v) {
	float part = v->page->bottom ? v->at / v->page->bottom : 0;
	layout(v->page, v->w, v->size);
	v->at = part * v->page->bottom;
}

static uint32_t fade(uint32_t c, int alpha) { return (c & 0xffffff00) | alpha; }

static uint32_t blend(uint32_t a, uint32_t b, float t) {
	uint32_t out = 0xff;
	for (int i = 8; i < 32; i += 8) out |= (uint32_t)((a >> i & 255) * (1 - t) + (b >> i & 255) * t) << i;
	return out;
}

static void draw_word(const Word *k, int j, float x, float y, float size, uint32_t color, unsigned fx) {
	int face = (j / 3 * 7 + j / 3 % 4) % (int)ODD;       /* a new one every few words */
	if (fx & FX_BLUR) {
		static const float off[5][2] = {{0, 0}, {-1.4f, -.8f}, {1.4f, .8f}, {-1.2f, 1.2f}, {1.2f, -1.2f}};
		for (int i = 0; i < 5; i++) {
			if (fx & FX_FONT) spell_odd(k->s, k->n, x + off[i][0], y + off[i][1], k->w, size, face, fade(color, 75));
			else spell(k->s, k->n, x + off[i][0], y + off[i][1], size, fade(color, 75));
		}
	} else if (fx & FX_FONT) spell_odd(k->s, k->n, x, y, k->w, size, face, color);
	else spell(k->s, k->n, x, y, size, color);
}

int view_frame(View *v, const Pad *pad, uint32_t color, const Look *look, unsigned fx, int busy) {
	Page *p = v->page;
	int top = v->bare ? 2 : HEAD_H, view = v->h - top - 4, wrong = 0;
	float line = FONT_HEIGHT * v->size, x0 = v->x + PAD, y0 = v->y + top + 2, px = pad->x, py = pad->y;

	box(v->x, v->y, v->w, v->h, color);
	box(v->x + 2, v->y + 2, v->w - 4, v->h - 4, look->bg);
	if (!v->bare) box(v->x + 2, v->y + 2, v->w - 4, HEAD_H - 2, look->head);
	if (!p) return -1;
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
	if (v->at > end) v->at = end;
	if (v->at < 0) v->at = 0;

	/* The words are in order down the page, so the first one in sight is found
	   by halving and not by walking there. A picture can reach a long way down. */
	int lo = 0, hi = p->count;
	while (lo < hi) {
		int mid = (lo + hi) / 2;
		if (p->words[mid].y < v->at - 200) lo = mid + 1; else hi = mid;
	}
	turned = !!(fx & FX_FLIP);
	turn_x = 2 * v->x + v->w; turn_y = 2 * y0 + view;
	int inside = !busy && pad->aims && px > v->x && px < v->x + v->w && py > y0 && py < v->y + v->h;
	if (turned) { px = turn_x - px; py = turn_y - py; }
	v->hot = -1;
	for (int j = lo; inside && j < p->count && p->words[j].y < v->at + view; j++) {
		Word *k = &p->words[j];
		float y = y0 + k->y - v->at;
		if (k->kind == PICTURE || px < x0 + k->x - 3 || px > x0 + k->x + k->w + 3 || py < y || py >= y + line) continue;
		if (k->link >= 0) v->hot = k->link; else wrong = 1;
	}

	clip(v->x + 2, y0, v->w - 4, view);
	/* A coin under a word shimmers now and then, and that is all there is to see. */
	int beat = now_ms() % 2600;
	float glint = beat < 700 ? 1 - (beat < 350 ? 350 - beat : beat - 350) / 350.0f : 0;
	for (int j = lo; j < p->count && p->words[j].y < v->at + view; j++) {
		Word *k = &p->words[j];
		float size = v->size * SIZES[k->kind], y = y0 + k->y - v->at, x = x0 + k->x, high = FONT_HEIGHT * size;
		if (k->kind == PICTURE) {
			Picture *q = &p->pics[k->link];
			if (y + q->h < y0) continue;
			if (q->got) {
				if (turned) picture_draw(q->got, turn_x - x - q->w, turn_y - y - q->h, q->w, q->h, 1);
				else picture_draw(q->got, x, y, q->w, q->h, 0);
			} else box(x, y, q->w, q->h, look->head);
			continue;
		}
		if (y + high < y0) continue;
		int coin = k->link >= 0 && k->s[-1] == '>' && !strncmp(k->s - 9, "=\"*coin\">", 9);
		int is = k->link >= 0 && !coin, hot = is && k->link == v->hot && !(fx & (FX_ALL | FX_HIDE));
		int looks = fx & FX_ALL ? k->kind != H1 : is && !(fx & FX_HIDE);
		uint32_t c = busy ? look->dim : looks ? look->link : coin ? blend(look->fg, GOLD, glint * .85f) : look->fg;
		if (fx & FX_INVERT) { box(x - 1, y, k->w + 2, high, coin ? c : look->fg); c = look->bg; }
		if (k->gold && looks) {
			box(x - 2, y + 1, k->w + 4, high - 1, blend(GOLD, 0xffffffff, glint * .6f));
			c = 0x1b1f24ff;
		}
		if (hot) { box(x - 2, y + 1, k->w + 4, high - 1, look->fg); c = look->bg; }
		else if (looks && !busy) box(x, y + high * 0.86f, k->w, 1, c);
		draw_word(k, j, x, y, size, c, fx);
		if (fx & FX_REDACT && !is && k->kind != H1 && (j * 7919 + k->n) % 3 == 0)
			box(x - 1, y + 2, k->w + 2, high - 4, fx & FX_INVERT ? look->dim : look->fg);
	}
	turned = 0;
	if (!(pad->pressed & B_A)) return -1;
	return v->hot < 0 && wrong && fx & FX_ALL ? NOT_A_LINK : v->hot;
}
