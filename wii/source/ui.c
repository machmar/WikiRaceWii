#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "font.h"
#include "ui.h"

const Look LOOKS[3] = {
	{0x0d1117ff, 0xe6edf3ff, 0x9aa7b4ff, 0x6b7785ff, 0x58a6ffff, 0x141b24ff, 0x1b232eff, 0x26303dff, 0},
	{0xffffffff, 0x1b1f24ff, 0x4a5058ff, 0x767e88ff, 0x0b62d6ff, 0xf6f7f9ff, 0xeceff3ff, 0xd4d9e0ff, 1},
	{0xffffffff, 0x202122ff, 0x54595dff, 0x72777dff, 0x3366ccff, 0xf8f9faff, 0xeaecf0ff, 0xa2a9b1ff, 1},
};

/* ---- colours ---- */

uint32_t blend(uint32_t a, uint32_t b, float t) {
	uint32_t out = 0;
	for (int i = 0; i < 32; i += 8) out |= (uint32_t)((a >> i & 255) * (1 - t) + (b >> i & 255) * t) << i;
	return out;
}

uint32_t fade(uint32_t c, float alpha) {
	alpha = alpha < 0 ? 0 : alpha > 1 ? 1 : alpha;
	return (c & 0xffffff00) | (uint32_t)((c & 255) * alpha);
}

float ease(float t) {
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	return 1 - (1 - t) * (1 - t) * (1 - t);
}

Tone tone_of(int tone, const Look *look) {
	static const Tone DARK[TONES] = {
		{0x222c39ff, 0x18202aff, 0x303c4aff, 0x9aa7b4ff, 0xe6edf3ff, 0x9aa7b4ff},
		{0x1d3f66ff, 0x142638ff, 0x2f5f93ff, 0x79c0ffff, 0xe6edf3ff, 0xa9bdd1ff},
		{0x47306bff, 0x251b3aff, 0x7350a8ff, 0xd2a8ffff, 0xf0e8fbff, 0xbfb0d6ff},
		{0x1d4a2aff, 0x13271aff, 0x2f7a42ff, 0x7ee787ff, 0xe8f7ebff, 0xa9cdb1ff},
		{0x6a4a12ff, 0x33240aff, 0xa07a24ff, 0xf2cc60ff, 0xfdf3dcff, 0xd6c08fff},
		{0x238636ff, 0x1a6a2aff, 0x3fb950ff, 0xffffffff, 0xffffffff, 0xc9f0d0ff},
		{0x5a2630ff, 0x361a21ff, 0x8f3b46ff, 0xff9b95ff, 0xfdeaeaff, 0xd9aeb1ff},
		{0x2a7cf7ff, 0x1a5fcfff, 0x5a9bfaff, 0xffffffff, 0xffffffff, 0xd3e4fdff},
	};
	Tone t = DARK[tone];
	if (!look->light || tone == T_GOOD || tone == T_MAIN) return t;
	/* The same colours on a white page: a wash of each, and dark words. */
	uint32_t deep = blend(t.line, 0x000000ff, 0.25f);
	return (Tone){blend(WHITE, t.line, tone ? 0.20f : 0.08f), blend(WHITE, t.line, tone ? 0.10f : 0.02f), blend(WHITE, t.line, tone ? 0.75f : 0.35f), deep, look->fg, look->dim};
}

/* ---- letters ---- */

/* A page upside down is drawn by turning every piece about its middle. */
static int turned;
static float turn_x, turn_y;

static void put(int sheet, float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t a, uint32_t b) {
	if (turned) letter(sheet, turn_x - x - w, turn_y - y - h, w, h, u1, v1, u0, v0, b, a);
	else letter(sheet, x, y, w, h, u0, v0, u1, v1, a, b);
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

static const Glyph *look_up(const Face *f, int c) {
	int lo = 0, hi = f->count - 1;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		if (f->glyphs[mid].c == c) return &f->glyphs[mid];
		if (f->glyphs[mid].c < c) lo = mid + 1; else hi = mid - 1;
	}
	return NULL;
}

/* A letter its font hasn't got comes out of the plain one of the same kind. */
static const Glyph *glyph(int *face, int c) {
	const Glyph *g = look_up(&FACES[*face], c);
	if (g) return g;
	*face = *face >= F_BODY ? F_BODY : F_UI;
	g = look_up(&FACES[*face], c);
	return g ? g : look_up(&FACES[*face], '?');
}

static float width_of(int face, const char *s, int n, float px) {
	float w = 0;
	for (const char *end = s + n; s < end;) {
		int f = face;
		const Glyph *g = glyph(&f, next(&s, end));
		w += g->w * px / FACES[f].em;
	}
	return w;
}

/* base: where the letters stand. across: how much wider than they are. */
static float spell(int face, const char *s, int n, float x, float base, float px, float across, uint32_t color) {
	for (const char *end = s + n; s < end;) {
		int f = face;
		const Glyph *g = glyph(&f, next(&s, end));
		const Face *of = &FACES[f];
		float z = px / of->em, wide = z * across, u = g->x, v = g->y;
		if (g->c != ' ') put(of->sheet, x - 2 * wide, base - of->up * z, (g->w + 4) * wide, of->high * z,
			u / SHEET, v / SHEET, (u + g->w + 4) / SHEET, (v + of->high) / SHEET, color, color);
		x += g->w * wide;
	}
	return x;
}

#define BASE(px) ((px) * 0.98f)                    /* from the top of a line to where its letters stand */

float measure(int face, const char *s, float px) { return width_of(face, s, strlen(s), px); }
float text(int face, const char *s, float x, float y, float px, uint32_t color) { return spell(face, s, strlen(s), x, y + BASE(px), px, 1, color); }
void text_mid(int face, const char *s, float mid, float y, float px, uint32_t color) { text(face, s, mid - measure(face, s, px) / 2, y, px, color); }

int paragraph(int face, const char *s, int n, float x, float y, float wide, float px, int most, uint32_t color) {
	int at = 0, lines = 0;
	while (at < n && lines < most) {
		int end = at, good = at;
		while (end < n) {
			while (end < n && s[end] != ' ') end++;
			if (width_of(face, s + at, end - at, px) > wide && good > at) break;
			good = end;
			while (end < n && s[end] == ' ') end++;
		}
		int last = lines == most - 1 && good < n;
		if (color) {
			int fits = good - at;
			float dots = last ? width_of(face, "...", 3, px) : 0;
			/* One word too long for the line is cut, and not in the middle of a letter. */
			while (fits > 0 && width_of(face, s + at, fits, px) + dots > wide + 1) do fits--; while (fits > 0 && (s[at + fits] & 0xc0) == 0x80);
			float to = spell(face, s + at, fits, x, y + BASE(px), px, 1, color);
			if (last || fits < good - at) spell(face, "...", 3, to, y + BASE(px), px, 1, color);
		}
		lines++;
		y += LINE(px);
		at = good;
		while (at < n && s[at] == ' ') at++;
	}
	return lines;
}

/* ---- shapes ---- */

void shade(float x, float y, float w, float h, uint32_t top, uint32_t bottom) {
	const float in = 4.0f / SHEET;                 /* the middle of the solid corner */
	put(0, x, y, w, h, in, in, in, in, top, bottom);
}

void box(float x, float y, float w, float h, uint32_t color) { shade(x, y, w, h, color, color); }

/* A shape cut in nine: its corners stay as they are and the rest is stretched. */
static void nine(int shape, float x, float y, float w, float h, float r, uint32_t top, uint32_t bottom) {
	const Shape *s = &SHAPES[shape];
	float half = s->w / 2.0f, xs[4] = {x, x + r, x + w - r, x + w}, ys[4] = {y, y + r, y + h - r, y + h};
	float us[4] = {s->x, s->x + half, s->x + half, s->x + s->w}, vs[4] = {s->y, s->y + half, s->y + half, s->y + s->h};
	for (int j = 0; j < 3; j++) {
		uint32_t a = top == bottom ? top : blend(top, bottom, (ys[j] - y) / h), b = top == bottom ? top : blend(top, bottom, (ys[j + 1] - y) / h);
		for (int i = 0; i < 3; i++) if (xs[i + 1] > xs[i] && ys[j + 1] > ys[j])
			put(0, xs[i], ys[j], xs[i + 1] - xs[i], ys[j + 1] - ys[j], us[i] / SHEET, vs[j] / SHEET, us[i + 1] / SHEET, vs[j + 1] / SHEET, a, b);
	}
}

void rounded(float x, float y, float w, float h, float r, uint32_t top, uint32_t bottom) {
	if (w <= 0 || h <= 0) return;
	if (r > w / 2) r = w / 2;
	if (r > h / 2) r = h / 2;
	nine(S_ROUND, x, y, w, h, r, top, bottom);
}

void panel(float x, float y, float w, float h, float r, uint32_t top, uint32_t bottom, uint32_t line) {
	rounded(x, y, w, h, r, line, line);
	rounded(x + 1.3f, y + 1.1f, w - 2.6f, h - 2.2f, r - 1, top, bottom);
}

void shadow(float x, float y, float w, float h, float alpha) {
	uint32_t c = fade(0x000000ff, alpha);
	nine(S_SHADOW, x - 12, y - 8, w + 24, h + 24, 24, c, c);
}

void icon(int shape, float x, float y, float size, uint32_t color) {
	const Shape *s = &SHAPES[shape];
	put(0, x, y, size, size, (float)s->x / SHEET, (float)s->y / SHEET, (float)(s->x + s->w) / SHEET, (float)(s->y + s->h) / SHEET, color, color);
}

#define ARTS (int)(sizeof ART / sizeof *ART)

int art_named(const char *s, int n) {
	for (int i = 0; i < ARTS; i++) if ((int)strlen(ART[i]) == n && !memcmp(ART[i], s, n)) return i;
	return -1;
}

void art(int which, float x, float y, float size, float alpha) {
	if (which < 0 || alpha <= 0) return;
	const int across = ART_W / ART_CELL;
	float u = (float)(which % across * ART_CELL) / ART_W, v = (float)(which / across * ART_CELL) / ART_H;
	float du = (float)ART_CELL / ART_W, dv = (float)ART_CELL / ART_H, in = 0.5f / ART_W;
	if (turned) coloured(turn_x - x - size, turn_y - y - size, size, size, u + du - in, v + dv - in, u + in, v + in, (alpha > 1 ? 1 : alpha) * 255);
	else coloured(x, y, size, size, u + in, v + in, u + du - in, v + dv - in, (alpha > 1 ? 1 : alpha) * 255);
}

float pill(const char *s, float x, float y, float px, uint32_t bg, uint32_t line, uint32_t fg) {
	float w = measure(F_BOLD, s, px) + px * 1.1f, h = px * 1.5f;
	panel(x, y, w, h, h / 2, bg, bg, line);
	text(F_BOLD, s, x + px * 0.55f, y + px * 0.1f, px, fg);
	return x + w;
}

/* ---- pages ---- */

enum { PLAIN, H1, H2, H3, H4 };
enum { MARK = 1, HERE = 2, COIN = 4, SHINES = 8, FAINT = 16 };

typedef struct {
	const char *s;
	int n, link;
	float x, y, w;
	unsigned char face, kind, px, flags, space;
} Word;

typedef struct { int level, n; float y; const char *s; } Heading;
typedef struct { const char *s; int n; } Name;

typedef struct {
	const char *src;
	int n, wide, high, gave_up;
	float x, y, w, h;
	void *got;
} Picture;

/* Lines, dots and frames, which are under the words. */
enum { D_RULE, D_DOT, D_BOX, D_BAR, D_ROW, D_HEAD };
typedef struct { int kind; float x, y, w, h; } Deco;

/* Something to press that isn't words in a line: a card, a player, a switch. */
enum { K_CARD, K_ROW, K_PLAYER, K_TOGGLE, K_BUTTON, K_PICK };
typedef struct {
	int kind, art, icon, tone, on, off, link;
	Name title, sub, note, pills;
	uint32_t color;
	float x, y, w, h, lift;
} Tile;

struct Page {
	char *mem;
	const char *html;
	int number, article, count, heads_n, pics_n, decos_n, tiles_n, links_n, found;
	int words_room, heads_room, pics_room, decos_room, tiles_room, links_room;
	Word *words;
	Heading *heads;
	Picture *pics;
	Deco *decos;
	Tile *tiles;
	Name *links;
	float bottom, width, size;
};

/* Room for one more of something, or 0 when there is no more memory: then the
   end of a very long page is missing. */
static int room_for(void **list, int count, int *room, int size) {
	if (count < *room) return 1;
	int more = *room ? *room * 2 : 64;
	void *bigger = realloc(*list, more * size);
	if (!bigger) return 0;
	*list = bigger; *room = more;
	return 1;
}
#define ADD(p, list, count, room) (room_for((void **)&(p)->list, (p)->count, &(p)->room, sizeof *(p)->list) ? &(p)->list[(p)->count++] : NULL)

static void deco(Page *p, int kind, float x, float y, float w, float h) {
	Deco *d = ADD(p, decos, decos_n, decos_room);
	if (d) *d = (Deco){kind, x, y, w, h};
}

/* What a tag says something is, out of <tag name="...">. */
static Name said(const char *s, const char *end, const char *name) {
	int n = strlen(name);
	for (; (s = strstr(s, name)) && s < end; s += n) {
		if (s[-1] != ' ' || s[n] != '=' || s[n + 1] != '"') continue;
		const char *from = s + n + 2;
		return (Name){from, strcspn(from, "\"")};
	}
	return (Name){"", 0};
}

static int is(Name n, const char *s) { return n.n == (int)strlen(s) && !memcmp(n.s, s, n.n); }

static int new_link(Page *p, Name to) {
	Name *n = ADD(p, links, links_n, links_room);
	if (!n) return -1;
	*n = to;
	return p->links_n - 1;
}

#define PAD 10

static void read_tile(Page *p, const char *s, const char *end) {
	static const char *KINDS[] = {"card", "row", "player", "toggle", "button", "pick"};
	static const char *TONE[] = {"", "easy", "fancy", "defence", "powerful", "good", "bad", "main"};
	static const struct { const char *name; int shape; } ICON[] = {
		{"search", I_SEARCH}, {"people", I_PEOPLE}, {"flag", I_FLAG}, {"timer", I_TIMER}, {"back", I_BACK}, {"close", I_CLOSE}, {"list", I_LIST},
		{"sound", I_SOUND}, {"silent", I_SILENT}, {"picture", I_PICTURE}, {"palette", I_PALETTE}, {"size", I_SIZE}, {"random", I_RANDOM}, {"yes", I_YES},
		{"ready", I_READY}, {"person", I_PERSON}, {"eye", I_EYE}, {"hidden", I_HIDDEN}, {"keys", I_KEYS}, {"star", I_STAR}, {"place", I_PLACE},
		{"coin", I_COIN}, {"run", I_RUN}, {"wait", I_WAIT}, {"edit", I_EDIT}, {"play", I_PLAY}, {"vote", I_VOTE}, {"info", I_INFO}, {"leave", I_LEAVE}, {"up", I_UP}, {"down", I_DOWN}};
	Tile *t = ADD(p, tiles, tiles_n, tiles_room);
	if (!t) return;
	Name kind = said(s, end, "k"), tone = said(s, end, "tone"), pic = said(s, end, "art"), ic = said(s, end, "icon"), to = said(s, end, "rel"), color = said(s, end, "color");
	*t = (Tile){.art = art_named(pic.s, pic.n), .icon = -1, .link = -1, .title = said(s, end, "t"), .sub = said(s, end, "s"), .note = said(s, end, "n"),
		.pills = said(s, end, "pills"), .on = is(said(s, end, "on"), "1"), .off = is(said(s, end, "off"), "1")};
	for (int i = 0; i < 6; i++) if (is(kind, KINDS[i])) t->kind = i;
	for (int i = 0; i < TONES; i++) if (is(tone, TONE[i])) t->tone = i;
	for (int i = 0; i < (int)(sizeof ICON / sizeof *ICON); i++) if (is(ic, ICON[i].name)) t->icon = ICON[i].shape;
	if (color.n) t->color = strtoul(color.s, NULL, 16) << 8 | 255;
	if (to.n) t->link = new_link(p, to);
}

/* How far down the pills of a tile go, drawing them on the way if there is a look. */
static float pills(Name list, float x, float y, float wide, float px, const Look *look) {
	float at = x, line = px * 1.75f;
	if (!list.n) return 0;
	float top = y;
	for (const char *s = list.s, *end = s + list.n; s < end;) {
		int n = 0, tone = T_NONE;
		while (s + n < end && s[n] != '|') n++;
		const char *next_one = s + n + 1;
		/* A first letter says which colour: + good, - bad, $ gold. */
		if (n && strchr("+-$", *s)) { tone = *s == '+' ? T_DEFENCE : *s == '-' ? T_BAD : T_POWERFUL; s++; n--; }
		float w = width_of(F_BOLD, s, n, px) + px * 1.1f;
		if (at > x && at + w > x + wide) { at = x; y += line; }
		if (look) {
			Tone t = tone_of(tone, look);
			panel(at, y, w, px * 1.5f, px * 0.75f, t.bottom, t.bottom, t.line);
			spell(F_BOLD, s, n, at + px * 0.55f, y + px * 0.1f + BASE(px), px, 1, tone ? t.accent : t.dim);
		}
		at += w + 4;
		s = next_one;
	}
	return y + line - top;
}

/* Puts a run of tiles next to each other and under each other. */
static float place_tiles(Page *p, int from, float y, float wide) {
	const float gap = 7, px = p->size > 17 ? 17 : p->size < 12 ? 12 : p->size;
	int n = p->tiles_n - from;
	Tile *t = p->tiles + from;
	for (int i = 0; i < n;) {
		int kind = t[i].kind, run = 1;
		while (i + run < n && t[i + run].kind == kind) run++;
		int across = kind == K_CARD ? (wide + gap) / (112 + gap) : kind == K_PICK ? wide > 520 ? 5 : 3 : kind == K_BUTTON ? run : wide > 470 && run > 1 ? 2 : 1;
		if (across < 1) across = 1;
		if (kind == K_CARD && across > 6) across = 6;
		if (kind == K_BUTTON) {
			/* As many to a line as their words leave room for. */
			float most = 0;
			for (int k = i; k < i + run; k++) {
				float w = width_of(F_BOLD, t[k].title.s, t[k].title.n, px) + 26 + (t[k].icon >= 0 || t[k].art >= 0 ? px * 1.5f : 0);
				if (w > most) most = w;
			}
			while (across > 1 && across * most + (across - 1) * gap > wide) across--;
		}
		float w = (wide - gap * (across - 1)) / across;
		for (int k = 0; k < run; k += across) {
			float high = 0;
			for (int j = k; j < run && j < k + across; j++) {
				Tile *a = &t[i + j];
				float h = 34;
				if (kind == K_CARD) h = 50 + LINE(px) * paragraph(F_BOLD, a->title.s, a->title.n, 0, 0, w - 14, px, 2, 0) +
					LINE(px * 0.82f) * paragraph(F_UI, a->sub.s, a->sub.n, 0, 0, w - 14, px * 0.82f, 6, 0) + (a->note.n ? px * 1.35f : 0) + 12;
				else if (kind == K_PICK) h = 50;
				else if (kind == K_BUTTON) h = px * 1.95f;
				else {
					float in = w - (kind == K_PLAYER ? 58 : a->art >= 0 || a->icon >= 0 ? 52 : 20) - (kind == K_TOGGLE ? 48 : 0);
					h = 14 + LINE(px) + LINE(px * 0.85f) * (a->sub.n ? paragraph(F_UI, a->sub.s, a->sub.n, 0, 0, in, px * 0.85f, 3, 0) : 0);
					h += pills(a->pills, 0, 0, in, px * 0.74f, NULL);
					if (h < 36) h = 36;
				}
				if (h > high) high = h;
			}
			for (int j = k; j < run && j < k + across; j++) {
				Tile *a = &t[i + j];
				a->x = (j - k) * (w + gap); a->y = y; a->w = w; a->h = high;
				/* The last button on its own takes the whole line. */
				if (kind == K_BUTTON && run - k < across) { a->w = (wide - gap * (run - k - 1)) / (run - k); a->x = (j - k) * (a->w + gap); }
			}
			y += high + gap;
		}
		i += run;
	}
	return y + 3;
}

static float headed(const Page *p, int kind) {
	static const float ARTICLE[] = {1, 1.75f, 1.42f, 1.12f, 1}, MENU[] = {1, 1.45f, 1.2f, 1.08f, 1};
	return (p->article ? ARTICLE : MENU)[kind] * p->size;
}

/* Breaks the page into lines this wide, in this size of text. */
static void layout(Page *p, float width, float size0) {
	const char *s = p->html;
	float left = 0, right = width - 2 * PAD, x = 0, y = 2, whole = right, box_y = 0, row_y = 0, row_end = 0;
	int link = -1, space = 0, flags = 0, kind = PLAIN, bold = 0, italic = 0, small = 0, pics = 0, in_box = 0, first = 0;
	Tile *kept = p->tiles;
	int kept_n = p->tiles_n;
	p->width = width; p->size = size0;
	p->count = p->heads_n = p->decos_n = p->links_n = 0;
	/* Tiles keep how far up they were, so that nothing jumps when a menu is
	   brought up to date. */
	p->tiles = NULL; p->tiles_n = p->tiles_room = 0;
	while (*s) {
		float px = small ? p->size * 0.87f : headed(p, kind), line = LINE(px) * (p->article && !kind ? 1.08f : 1);
		if (*s == '<') {
			const char *end = strchr(s, '>');
			if (!end) break;
			if (!strncmp(s, "<a ", 3)) {
				Name to = said(s, end, "rel");
				link = new_link(p, to);
				flags = is(to, "*coin") ? COIN : !strncmp(end - 5, " gold", 5) ? SHINES : 0;
			} else if (!strncmp(s, "</a", 3)) { link = -1; flags = 0; }
			else if (!strncmp(s, "<b>", 3)) bold = 1;
			else if (!strncmp(s, "</b>", 4)) bold = 0;
			else if (!strncmp(s, "<i>", 3)) italic = 1;
			else if (!strncmp(s, "</i>", 4)) italic = 0;
			else if (!strncmp(s, "<img", 4)) {
				if (pics < p->pics_n) {
					Picture *q = &p->pics[pics];
					float fit = 1, most = right - left;
					if (q->wide > most) fit = most / q->wide;
					if (q->high * fit > 170) fit = 170.0f / q->high;
					int w = q->wide * fit, h = q->high * fit;
					/* One that has to be another size is fetched again. */
					if ((int)q->w != w && q->got) { picture_free(q->got); q->got = NULL; }
					q->w = w; q->h = h; q->x = left + (most - w) / 2; q->y = y + 3;
					y += h + 9;
				}
				pics++;
			} else if (!strncmp(s, "<tile", 5)) {
				int from = p->tiles_n;
				while (!strncmp(s, "<tile", 5) && (end = strchr(s, '>'))) { read_tile(p, s, end); s = end + 1; }
				for (int i = from; i < p->tiles_n && i < kept_n; i++) p->tiles[i].lift = kept[i].lift;
				y = place_tiles(p, from, y, right - left);
				continue;
			} else if (!strncmp(s, "<box", 4)) {
				in_box = 1; box_y = y + 3; left = 9; right = whole - 9; y += 9; first = 1;
			} else if (!strncmp(s, "</box", 5)) {
				deco(p, D_BOX, 0, box_y, whole, y + 4 - box_y);
				in_box = 0; left = 0; right = whole; y += 14;
			} else if (!strncmp(s, "<row", 4)) {
				if (!first) deco(p, D_ROW, left, y - 1, right - left, 1);
				first = 0; row_y = y + 1; row_end = y;
			} else if (!strncmp(s, "<k", 2)) { y = row_y; bold = 1; small = 1; left = 9; right = whole * 0.36f; x = left; space = 0; }
			else if (!strncmp(s, "<v", 2)) { y = row_y; small = 1; left = whole * 0.36f + 8; right = whole - 9; x = left; space = 0; }
			else if (!strncmp(s, "</k", 3) || !strncmp(s, "</v", 3)) { if (y + line > row_end) row_end = y + line; bold = small = 0; }
			else if (!strncmp(s, "</row", 5)) { y = row_end + 3; left = 9; right = whole - 9; x = left; }
			else if (s[1] == '/') {
				if (kind) p->heads[p->heads_n - 1].n = s - p->heads[p->heads_n - 1].s;
				y += line;
				if (kind && kind <= H2 && p->article && !in_box) { deco(p, D_RULE, 0, y + 1, whole, 1); y += 4; }
				y += kind ? 3 : small ? 5 : p->article ? 6 : 5;
				space = 0; kind = PLAIN; small = bold = italic = 0; left = in_box ? 9 : 0; right = in_box ? whole - 9 : whole; x = left;
			} else {
				kind = s[1] == 'h' ? s[2] - '0' : PLAIN;
				if (kind < 0 || kind > H4) kind = H4;
				Name class = said(s, end, "class");
				if (kind) {
					Heading *h = ADD(p, heads, heads_n, heads_room);
					if (!h) break;
					if (y > 4) y += kind <= H2 ? 9 : 5;
					*h = (Heading){kind, 0, y, end + 1};
				}
				if (class.n > 1 && !strncmp(class.s, "li", 2)) {
					int deep = class.n > 2 ? class.s[2] - '0' : 1;
					left += 15 * deep;
					deco(p, D_DOT, left - 10, y + p->size * 0.62f, 4, 4);
				} else if (is(class, "hat")) { italic = small = 1; left += 12; }
				else if (is(class, "cap")) { small = 1; }
				else if (is(class, "bq")) { left += 14; deco(p, D_BAR, left - 9, y, 3, 0); }
				else if (is(class, "top")) { bold = 1; deco(p, D_HEAD, left - 7, y - 5, right - left + 14, LINE(p->size) + 7); first = 0; }
				else if (is(class, "tr")) { small = 1; deco(p, D_ROW, 0, y - 3, whole, 1); }
				x = left;
			}
			s = end + 1;
		} else if (*s == ' ') { space = 1; s++; }
		else {
			int face = !p->article ? kind == H1 ? F_BIG : kind || bold ? F_BOLD : F_UI :
				kind == H1 || kind == H2 ? F_SERIF : kind || bold ? F_BODY_B : italic ? F_BODY_I : F_BODY;
			Word w = {.s = s, .n = strcspn(s, " <"), .link = link, .kind = kind, .flags = flags | (small && !bold ? FAINT : 0), .face = face, .px = px + 0.5f, .space = space};
			w.w = width_of(face, s, w.n, w.px);
			if (space && x > left) x += width_of(face, " ", 1, w.px);
			if (x > left && x + w.w > right) { x = left; y += line; }
			w.x = x; w.y = y;
			Word *to = ADD(p, words, count, words_room);
			if (!to) break;
			*to = w;
			x += w.w; s += w.n; space = 0;
		}
	}
	free(kept);
	p->bottom = y;
}

Page *page_new(char *mem, const char *html, float width, float size, int article) {
	static int numbers;
	Page *p = calloc(1, sizeof *p);
	if (!p) { free(mem); return NULL; }
	p->mem = mem; p->html = html; p->article = article;
	p->number = __atomic_add_fetch(&numbers, 1, __ATOMIC_RELAXED);
	for (const char *s = html; (s = strstr(s, "<img ")); s++) {
		const char *end = strchr(s, '>');
		Picture *q = end ? ADD(p, pics, pics_n, pics_room) : NULL;
		if (!q) break;
		Name src = said(s, end, "rel");
		*q = (Picture){.src = src.s, .n = src.n, .wide = atoi(said(s, end, "w").s), .high = atoi(said(s, end, "h").s)};
		if (q->wide < 1) q->wide = 1;
		if (q->high < 1) q->high = 1;
	}
	layout(p, width, size);
	return p;
}

void page_free(Page *p) {
	if (!p) return;
	for (int i = 0; i < p->pics_n; i++) picture_free(p->pics[i].got);
	free(p->pics); free(p->heads); free(p->words); free(p->decos); free(p->tiles); free(p->links); free(p->mem); free(p);
}

int page_number(const Page *p) { return p ? p->number : 0; }
float page_height(const Page *p) { return p ? p->bottom : 0; }

void view_show(View *v, Page *p) {
	page_free(v->page);
	v->page = p; v->at = v->speed = 0; v->hot = v->was_hot = -1; v->going = 0; v->born = now_ms();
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
	*out = 0;
	if (link >= 0 && link < p->links_n) plain(p->links[link].s, p->links[link].s + p->links[link].n, out, room);
}

char *page_contents(const Page *p, int deepest) {
	int room = 400, n = 0;
	for (int i = 0; i < p->heads_n; i++) room += p->heads[i].n + 90;
	char *out = malloc(room);
	if (!out) return NULL;
	*out = 0;
	for (int i = 0; i < p->heads_n; i++) {
		const Heading *h = &p->heads[i];
		if (h->level > deepest + 1) continue;
		if (h->level > H2) n += sprintf(out + n, "<p class=\"li%d\"><a rel=\"*heading %d\">", h->level - 2, i);
		else n += sprintf(out + n, "<h4><a rel=\"*heading %d\">", i);
		/* A heading can have links in it, which would be links in a link. */
		for (int k = 0, in = 0; k < h->n; k++) {
			if (h->s[k] == '<') in = 1;
			if (!in) out[n++] = h->s[k];
			if (h->s[k] == '>') in = 0;
		}
		n += sprintf(out + n, h->level > H2 ? "</a></p>" : "</a></h4>");
	}
	return out;
}

static void go_to(View *v, float y) { v->to = y < 0 ? 0 : y; v->going = 1; v->speed = 0; }

void view_heading(View *v, int which) {
	if (v->page && which >= 0 && which < v->page->heads_n) go_to(v, which ? v->page->heads[which].y : 0);
}

void page_gold(Page *p, const char *title) {
	char to[300];
	for (int i = 0; i < p->links_n; i++) {
		link_name(p, i, to, sizeof to);
		if (strcmp(to, title)) continue;
		for (int j = 0; j < p->count; j++) if (p->words[j].link == i) p->words[j].flags |= SHINES;
		return;
	}
}

/* ---- finding ---- */

/* One character for all the ways of writing it, for the letters it carries. */
static int folded(int c) {
	if (c >= 'A' && c <= 'Z') return c + 32;
	if (c >= 0xc0 && c < 0x180) return FOLD[c - 0xc0];
	return c;
}

int page_find(Page *p, const char *words) {
	int want[60], n = 0;
	p->found = 0;
	for (const char *s = words, *end = s + strlen(s); s < end && n < 60;) want[n++] = folded(next(&s, end));
	for (int j = 0; j < p->count; j++) p->words[j].flags &= ~(MARK | HERE);
	while (n && want[n - 1] == ' ') n--;
	if (!n) return 0;
	for (int j = 0; j < p->count; j++) {
		const char *start = p->words[j].s;
		for (int hit = 0; start < p->words[j].s + p->words[j].n && !hit;) {
			/* From here, over the ends of words, as far as it goes on fitting. */
			int k = j, i = 0;
			const char *s = start, *end = p->words[j].s + p->words[j].n;
			while (i < n) {
				if (s == end) {
					if (++k == p->count) break;
					s = p->words[k].s; end = s + p->words[k].n;
					if (p->words[k].space && want[i++] != ' ') break;
					if (i >= n) break;
				}
				if (folded(next(&s, end)) != want[i]) break;
				i++;
			}
			if (i == n) {
				hit = 1; p->found++;
				for (int m = j; m <= k; m++) p->words[m].flags |= MARK;
			} else next(&start, p->words[j].s + p->words[j].n);
		}
	}
	return p->found;
}

void view_found(View *v, int which) {
	Page *p = v->page;
	int n = -1;
	for (int j = 0; j < p->count; j++) {
		Word *w = &p->words[j];
		w->flags &= ~HERE;
		if (w->flags & MARK && (!j || !(p->words[j - 1].flags & MARK))) n++;
		if (w->flags & MARK && n == which) {
			if (!j || !(p->words[j - 1].flags & HERE)) go_to(v, w->y - (v->h > 130 ? 40 : v->h * 0.25f));
			w->flags |= HERE;
		}
	}
}

/* ---- pictures ---- */

int picture_wanted(const View *v, char *src, int room, int *w, int *h) {
	Page *p = v->page;
	for (int i = 0; p && i < p->pics_n; i++) {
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

/* Cuts off outside both this and what the view must stay inside of. */
static void inside_of(const View *v, float x, float y, float w, float h) {
	float r = x + w, b = y + h;
	if (v->cut_w > 0) {
		if (x < v->cut_x) x = v->cut_x;
		if (y < v->cut_y) y = v->cut_y;
		if (r > v->cut_x + v->cut_w) r = v->cut_x + v->cut_w;
		if (b > v->cut_y + v->cut_h) b = v->cut_y + v->cut_h;
	}
	clip(x, y, r > x ? r - x : 0, b > y ? b - y : 0);
}

/* A word in one of the ten terrible fonts, squeezed or stretched into the room
   it had, so that the lines stay where they were. */
static void draw_word(const Word *k, int j, float x, float y, uint32_t color, unsigned fx) {
	int face = k->face, some = j / 3;
	float across = 1, px = k->px, base = y + BASE(k->px);
	if (fx & FX_FONT) {
		face = F_ODD + (some * 7 + some % 4) % 10;         /* a new one every few words */
		px *= 0.9f + some * 7 % 5 * 0.07f;
		float w = width_of(face, k->s, k->n, px);
		if (w > 0) across = k->w / w;
	}
	if (fx & FX_BLUR) {
		static const float off[5][2] = {{0, 0}, {-1.4f, -.8f}, {1.4f, .8f}, {-1.2f, 1.2f}, {1.2f, -1.2f}};
		for (int i = 0; i < 5; i++) spell(face, k->s, k->n, x + off[i][0], base + off[i][1], px, across, fade(color, 0.3f));
	} else spell(face, k->s, k->n, x, base, px, across, color);
}

static void draw_tile(Tile *t, float x, float y, float size, const Look *look, int hot, int busy, float in) {
	float px = size > 17 ? 17 : size < 12 ? 12 : size, up = t->lift;
	Tone tone = tone_of(t->tone, look);
	float seen = t->off || busy ? 0.5f : 1;
	/* Comes up from below a little after the one before it, and up again when it
	   is pointed at. */
	y += (1 - in) * 22 - up * 3;
	uint32_t line = hot ? look->light ? look->link : blend(tone.line, WHITE, 0.55f) : tone.line;
	if (t->on && t->kind != K_TOGGLE) line = GOOD;
	if (in < 0.05f) return;
	shadow(x, y, t->w, t->h, (0.22f + up * 0.25f) * in);
	uint32_t top = up > 0 ? blend(tone.top, WHITE, up * 0.08f) : tone.top;
	panel(x, y, t->w, t->h, t->kind == K_BUTTON ? 8 : 9, top, tone.bottom, line);
	uint32_t fg = fade(tone.fg, seen), dim = fade(tone.dim, seen);
	float line1 = LINE(px), small = px * 0.85f;

	if (t->kind == K_CARD) {
		/* Its picture large behind everything, and small and bright on top. */
		art(t->art, x + t->w - 70, y + t->h - 74, 84, 0.10f * seen);
		rounded(x + 5, y + 5, t->w - 10, 42, 6, fade(blend(tone.accent, tone.bottom, 0.35f), 0.35f), fade(tone.bottom, 0.2f));
		icon(S_GLOW, x + t->w / 2 - 38, y - 12, 76, fade(tone.accent, (0.35f + up * 0.35f) * seen));
		art(t->art, x + t->w / 2 - 18 - up * 2, y + 8 - up * 2, 36 + up * 4, seen);
		float at = y + 50;
		at += line1 * paragraph(F_BOLD, t->title.s, t->title.n, x + 7, at, t->w - 14, px, 2, fg);
		paragraph(F_UI, t->sub.s, t->sub.n, x + 7, at, t->w - 14, px * 0.82f, 6, dim);
		if (t->note.n) {
			box(x + 8, y + t->h - px * 1.35f - 5, t->w - 16, 1, fade(tone.line, 0.8f));
			paragraph(F_BOLD, t->note.s, t->note.n, x + 8, y + t->h - px * 1.3f - 2, t->w - 16, px * 0.76f, 1, fade(tone.accent, seen));
		}
		return;
	}
	if (t->kind == K_PICK) {
		art(t->art, x + t->w / 2 - 18, y + 6, 36, seen);
		if (t->on) { icon(S_ROUND, x + t->w - 17, y + 3, 15, GOOD); icon(I_YES, x + t->w - 16, y + 4, 13, WHITE); }
		return;
	}
	if (t->kind == K_BUTTON) {
		float w = width_of(F_BOLD, t->title.s, t->title.n, px), extra = t->icon >= 0 || t->art >= 0 ? px * 1.4f : 0, at = x + (t->w - w - extra) / 2;
		if (at < x + 6) at = x + 6;
		float mid = y + t->h / 2;
		if (t->icon >= 0) icon(t->icon, at, mid - px * 0.58f, px * 1.15f, fg);
		else art(t->art, at, mid - px * 0.62f, px * 1.2f, seen);
		paragraph(F_BOLD, t->title.s, t->title.n, at + extra, mid - px * 0.68f, x + t->w - at - extra - 5, px, 1, fg);
		return;
	}
	float left = x + 10, room = t->w - 20, at = y + 7;
	if (t->kind == K_PLAYER) {
		/* A disc in their colour with the first letter of their name on it. */
		float r = t->h - 14 < 36 ? t->h - 14 : 36;
		icon(S_ROUND, x + 9, y + 7, r, t->color);
		icon(S_ROUND, x + 11, y + 9, r - 4, blend(t->color, tone.bottom, 0.72f));
		const char *s = t->title.s;
		if (t->art >= 0) art(t->art, x + 9 + r * 0.18f, y + 7 + r * 0.18f, r * 0.64f, 1);
		else if (t->title.n) {
			next(&s, t->title.s + t->title.n);
			float w = width_of(F_BOLD, t->title.s, s - t->title.s, r * 0.52f);
			spell(F_BOLD, t->title.s, s - t->title.s, x + 9 + (r - w) / 2, y + 7 + r * 0.68f, r * 0.52f, 1, blend(t->color, WHITE, look->light ? 0 : 0.3f));
		}
		left = x + 16 + r; room = t->w - r - 26;
	} else if (t->art >= 0) { art(t->art, x + 9, y + t->h / 2 - 15, 30, seen); left = x + 46; room = t->w - 56; }
	else if (t->icon >= 0) { icon(t->icon, x + 11, y + t->h / 2 - 11, 22, fade(tone.accent, seen)); left = x + 42; room = t->w - 52; }
	if (t->kind == K_TOGGLE) {
		float sx = x + t->w - 46, sy = y + t->h / 2 - 9;
		panel(sx, sy, 36, 18, 9, t->on ? GOOD : look->sunken, t->on ? GOOD : look->sunken, t->on ? GOOD : look->line);
		icon(S_ROUND, sx + (t->on ? 20 : 2), sy + 2, 14, t->on ? WHITE : look->dim);
		room -= 48;
	}
	if (t->note.n) {
		float w = width_of(F_BOLD, t->note.s, t->note.n, small);
		if (w > room * 0.5f) w = room * 0.5f;
		paragraph(F_BOLD, t->note.s, t->note.n, x + t->w - 10 - w, at + (px - small) * 0.7f, w + 2, small, 1, fade(tone.accent, seen));
		paragraph(F_BOLD, t->title.s, t->title.n, left, at, room - w - 6, px, 1, fg);
	} else paragraph(F_BOLD, t->title.s, t->title.n, left, at, room, px, 1, fg);
	at += line1;
	if (t->sub.n) at += LINE(small) * paragraph(F_UI, t->sub.s, t->sub.n, left, at, room, small, 3, dim);
	pills(t->pills, left, at + 1, room, px * 0.74f, look);
}

int view_frame(View *v, const Pad *pad, const Look *look, unsigned fx, int busy) {
	Page *p = v->page;
	int wrong = 0, tile = -1;
	float x0 = v->x + PAD, y0 = v->y, view = v->h, px = pad->x, py = pad->y;
	if (!p) return -1;
	if (p->width != v->w || p->size != v->size) refit(v);
	/* The end of an article can come up to the middle, and a short page stays put. */
	float end = p->bottom < view ? 0 : p->bottom - (p->article ? view / 2 : view - 12);

	/* Speeds up while held, so a tap is a line or so and a hold crosses the page. */
	int way = !!(pad->held & B_DOWN) - !!(pad->held & B_UP);
	if (way) v->going = 0;
	v->speed = way ? v->speed * 1.03f + way * 0.5f : v->speed * 0.8f;
	if (v->speed * way < 0 || (!way && fabsf(v->speed) < 0.1f)) v->speed = 0;
	if (v->speed > 24) v->speed = 24;
	if (v->speed < -24) v->speed = -24;
	v->at += v->speed;
	if (v->going) {
		float to = v->to > end ? end : v->to;
		v->at += (to - v->at) * 0.22f;
		if (fabsf(to - v->at) < 0.6f) { v->at = to; v->going = 0; }
	}
	if (v->at > end) v->at = end;
	if (v->at < 0) v->at = 0;

	/* The words are in order down the page, so the first one in sight is found by
	   halving and not by walking there. The two sides of a row aren't, hence the
	   room to spare. */
	int lo = 0, hi = p->count;
	while (lo < hi) {
		int mid = (lo + hi) / 2;
		if (p->words[mid].y < v->at - 260) lo = mid + 1; else hi = mid;
	}
	float last = v->at + view, spare = last + 260;
	turned = !!(fx & FX_FLIP);
	turn_x = 2 * v->x + v->w; turn_y = 2 * y0 + view;
	int inside = !busy && pad->aims && px > v->x && px < v->x + v->w && py > y0 && py < y0 + view;
	if (turned) { px = turn_x - px; py = turn_y - py; }
	v->hot = -1;
	for (int j = lo; inside && j < p->count && p->words[j].y < spare; j++) {
		Word *k = &p->words[j];
		float y = y0 + k->y - v->at;
		if (px < x0 + k->x - 3 || px > x0 + k->x + k->w + 3 || py < y || py >= y + LINE(k->px)) continue;
		if (k->link >= 0) v->hot = k->link; else wrong = 1;
	}
	for (int i = 0; inside && i < p->tiles_n; i++) {
		Tile *t = &p->tiles[i];
		float y = y0 + t->y - v->at;
		if (px < x0 + t->x || px > x0 + t->x + t->w || py < y || py > y + t->h) continue;
		if (t->link >= 0 && !t->off) { v->hot = t->link; tile = i; }
	}
	v->was_hot = v->hot;

	inside_of(v, v->x, y0, v->w, view);
	uint32_t age = now_ms() - v->born;
	for (int i = 0; i < p->decos_n; i++) {
		const Deco *d = &p->decos[i];
		float y = y0 + d->y - v->at, x = x0 + d->x;
		if (d->y + d->h < v->at || d->y > last) continue;
		switch (d->kind) {
		case D_RULE: box(x, y, d->w, 1, look->line); break;
		case D_ROW: box(x, y, d->w, 1, fade(look->line, 0.55f)); break;
		case D_DOT: icon(S_ROUND, x, y, 4.5f, look->dim); break;
		case D_BAR: box(x, y, 3, LINE(p->size), look->line); break;
		case D_BOX: panel(x, y, d->w, d->h, 5, look->panel, look->panel, look->line); break;
		case D_HEAD: rounded(x, y, d->w, d->h, 4, look->sunken, look->sunken); break;
		}
	}
	/* Frames are written down when they end, so what is in their title comes after. */
	for (int i = 0; i < p->decos_n; i++) {
		const Deco *d = &p->decos[i];
		if (d->kind != D_HEAD && d->kind != D_ROW) continue;
		float y = y0 + d->y - v->at;
		if (d->y + d->h < v->at || d->y > last) continue;
		if (d->kind == D_HEAD) rounded(x0 + d->x, y, d->w, d->h, 4, look->sunken, look->sunken);
		else box(x0 + d->x, y, d->w, 1, fade(look->line, 0.55f));
	}
	for (int i = 0; i < p->pics_n; i++) {
		Picture *q = &p->pics[i];
		float x = x0 + q->x, y = y0 + q->y - v->at;
		if (q->y + q->h < v->at || q->y > last || q->gave_up) continue;
		box(x - 1, y - 1, q->w + 2, q->h + 2, look->line);
		if (!q->got) { box(x, y, q->w, q->h, look->sunken); icon(I_PICTURE, x + q->w / 2 - 12, y + q->h / 2 - 12, 24, look->faint); }
		else if (turned) picture_draw(q->got, turn_x - x - q->w, turn_y - y - q->h, q->w, q->h, 1);
		else picture_draw(q->got, x, y, q->w, q->h, 0);
	}

	/* A coin under a word shimmers now and then, and that is all there is to see. */
	int beat = now_ms() % 2600;
	float glint = beat < 700 ? 1 - (beat < 350 ? 350 - beat : beat - 350) / 350.0f : 0, glow = 0.5f + 0.5f * sinf(now_ms() / 300.0f);
	for (int j = lo; j < p->count && p->words[j].y < spare; j++) {
		Word *k = &p->words[j];
		float y = y0 + k->y - v->at, x = x0 + k->x, high = LINE(k->px);
		if (k->y + high < v->at || k->y > last) continue;
		int coin = k->flags & COIN, is_link = k->link >= 0 && !coin, hot = is_link && k->link == v->hot && !(fx & (FX_ALL | FX_HIDE));
		int looks = fx & FX_ALL ? k->kind != H1 : is_link && !(fx & FX_HIDE), shines = k->flags & SHINES && !(fx & FX_HIDE);
		uint32_t c = looks ? look->link : coin ? blend(look->fg, GOLD, 0.15f + glint * .85f) : k->flags & FAINT ? look->dim : look->fg;
		if (k->flags & MARK) { box(x - 1, y, k->w + 2, high, k->flags & HERE ? 0xff9632ff : 0xffe066ff); c = 0x1b1f24ff; }
		if (fx & FX_INVERT) { box(x - 2, y, k->w + 5, high, coin ? c : look->fg); c = look->bg; }
		if (shines) {
			/* Unmissable, which is the whole idea of it. */
			icon(S_GLOW, x - 14, y - 12, k->w + 28 > high + 24 ? high + 24 : k->w + 28, fade(GOLD, 0.25f + glow * 0.3f));
			rounded(x - 4, y - 1, k->w + 8, high + 2, 5, fade(0xffe9a3ff, 0.75f + glow * 0.25f), GOLD);
			c = 0x3a2a00ff;
		}
		if (hot) { rounded(x - 3, y - 1, k->w + 6, high + 1, 4, look->link, look->link); c = look->bg; }
		else if (is_link && looks && !p->article) box(x, y + high * 0.92f, k->w, 1, fade(c, 0.5f));
		else if (fx & FX_ALL && looks) box(x, y + high * 0.92f, k->w, 1, c);
		draw_word(k, j, x, y, busy ? fade(c, 0.45f) : c, fx);
		if (fx & FX_REDACT && !is_link && k->kind != H1 && (j * 7919 + k->n) % 3 == 0)
			box(x - 1, y + 1, k->w + 2, high - 2, fx & FX_INVERT ? look->dim : look->fg);
	}
	for (int i = 0; i < p->tiles_n; i++) {
		Tile *t = &p->tiles[i];
		t->lift += ((i == tile) - t->lift) * 0.3f;
		if (t->lift < 0.01f) t->lift = 0;
		if (t->y + t->h + 8 < v->at || t->y - 8 > last) continue;
		draw_tile(t, x0 + t->x, y0 + t->y - v->at, p->size, look, i == tile, busy, ease((age - (i > 12 ? 12 : i) * 35.0f) / 260.0f));
	}
	/* Where it goes on, it fades out, and a line at the side says how far along it is. */
	if (!turned && !(fx & FX_INVERT)) {
		if (v->at > 1) shade(v->x + 1, y0, v->w - 2, 12, look->bg, look->bg & 0xffffff00);
		if (v->at < end - 1) shade(v->x + 1, y0 + view - 16, v->w - 2, 16, look->bg & 0xffffff00, look->bg);
	}
	turned = 0;
	if (end > 0) {
		float high = view * view / (view + end), top = (view - 8 - high) * v->at / end;
		if (high < 14) { high = 14; top = (view - 8 - high) * v->at / end; }
		rounded(v->x + v->w - 6, y0 + 4 + top, 3, high, 1.5f, fade(look->dim, 0.7f), fade(look->dim, 0.7f));
	}
	if (!(pad->pressed & B_A)) return -1;
	return v->hot < 0 && wrong && fx & FX_ALL ? NOT_A_LINK : v->hot;
}
