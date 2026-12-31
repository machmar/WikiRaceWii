/* The Wii app on a computer: the same game, pages and networking, with a
   picture in memory for a television and lines on stdin for remotes.
   test_wii_app.py builds and drives it. It takes the sources in whole, so it can
   look inside them.

     wii_host <data folder> <address:port> <width> <edges> <names>

     aim P X Y       point at a place        link P NAME   ...or at a link
     off P           point nowhere           press P BITS  for one frame
     hold P BITS     until told otherwise    run MS        let time pass
     shot FILE       the picture, as a ppm   say           how things stand
     type P WORDS    on the keyboard         enter P       its last key */
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include "../../wii/source/ui.c"
#include "../../wii/source/game.c"

static unsigned char sheet[2 * SHEET * SHEET], arts[ART_W * ART_H * 4], pic[480][854][3];
static int wide, cx, cy, cw, ch;
static char kept[400], heard[400];
static Pad pads[4];

uint32_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000u + t.tv_nsec / 1000000; }
void nap(int ms) { usleep(ms * 1000); }
void spawn(void *(*f)(void *), void *with) { pthread_t t; assert(!pthread_create(&t, NULL, f, with)); }
int online(void) { return 1; }
void save(const char *name, const char *line) { snprintf(kept, sizeof kept, "%s %s", name, line); }
void clip(int x, int y, int w, int h) { cx = x; cy = y; cw = w; ch = h; }

static int texel(int n, int x, int y) {
	if (x < 0 || y < 0 || x >= SHEET || y >= SHEET) return 0;
	return sheet[n * SHEET * SHEET + (y / 4 * (SHEET / 8) + x / 8) * 32 + (y % 4) * 8 + x % 8];
}

static void dot(int x, int y, uint32_t c, float a) {
	if (x < cx || y < cy || x >= cx + cw || y >= cy + ch || x < 0 || y < 0 || x >= wide || y >= 480) return;
	for (int i = 0; i < 3; i++) pic[y][x][i] = pic[y][x][i] * (1 - a) + (c >> (24 - 8 * i) & 255) * a;
}

static float mixed(float a, float b, float c, float d, float u, float v) { return (a * (1 - u) + b * u) * (1 - v) + (c * (1 - u) + d * u) * v; }

void letter(int n, float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t top, uint32_t bottom) {
	int y0 = y > cy ? y : cy, y1 = y + h < cy + ch ? y + h + 1 : cy + ch, x0 = x > cx ? x : cx, x1 = x + w < cx + cw ? x + w + 1 : cx + cw;
	for (int j = y0; j < y1; j++) for (int i = x0; i < x1; i++) {
		if (i + .5f < x || j + .5f < y || i + .5f > x + w || j + .5f > y + h) continue;
		float u = (u0 + (u1 - u0) * (i + .5f - x) / w) * SHEET - .5f, v = (v0 + (v1 - v0) * (j + .5f - y) / h) * SHEET - .5f;
		int a = floorf(u), b = floorf(v);
		uint32_t c = top == bottom ? top : blend(top, bottom, (j + .5f - y) / h);
		dot(i, j, c, mixed(texel(n, a, b), texel(n, a + 1, b), texel(n, a, b + 1), texel(n, a + 1, b + 1), u - a, v - b) / 255 * (c & 255) / 255);
	}
}

static const unsigned char *art_dot(int x, int y, int half) {
	x = x < 0 ? 0 : x >= ART_W ? ART_W - 1 : x; y = y < 0 ? 0 : y >= ART_H ? ART_H - 1 : y;
	return arts + (y / 4 * (ART_W / 4) + x / 4) * 64 + half * 32 + (y % 4 * 4 + x % 4) * 2;
}

void coloured(float x, float y, float w, float h, float u0, float v0, float u1, float v1, int alpha) {
	for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) {
		if (i < cx || j < cy || i >= cx + cw || j >= cy + ch) continue;
		float u = (u0 + (u1 - u0) * (i + .5f - x) / w) * ART_W - .5f, v = (v0 + (v1 - v0) * (j + .5f - y) / h) * ART_H - .5f;
		int a = floorf(u), b = floorf(v);
		float c[4];
		for (int k = 0; k < 4; k++) c[k] = mixed(art_dot(a, b, k / 2)[k % 2], art_dot(a + 1, b, k / 2)[k % 2], art_dot(a, b + 1, k / 2)[k % 2], art_dot(a + 1, b + 1, k / 2)[k % 2], u - a, v - b);
		dot(i, j, (uint32_t)c[1] << 24 | (uint32_t)c[2] << 16 | (uint32_t)c[3] << 8 | 255, c[0] / 255 * alpha / 255);
	}
}

void tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t c) {
	float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
	if (!area) return;
	int l = fmaxf(cx, fminf(x0, fminf(x1, x2))), r = fminf(cx + cw, fmaxf(x0, fmaxf(x1, x2)) + 1);
	int t = fmaxf(cy, fminf(y0, fminf(y1, y2))), b = fminf(cy + ch, fmaxf(y0, fmaxf(y1, y2)) + 1);
	for (int y = t; y < b; y++) for (int x = l; x < r; x++) {
		float px = x + .5f, py = y + .5f;
		float a = ((x1 - px) * (y2 - py) - (x2 - px) * (y1 - py)) / area, q = ((x2 - px) * (y0 - py) - (x0 - px) * (y2 - py)) / area;
		if (a >= 0 && q >= 0 && a + q < 1) dot(x, y, c, (c & 255) / 255.0f);
	}
}

/* A picture here is a plain colour, light at the top. */
void *picture_open(const char *file, int length, int w, int h) {
	(void)w; (void)h;
	if (length < 4 || memcmp(file, "\xff\xd8", 2)) return NULL;
	uint32_t *c = malloc(sizeof *c);
	*c = 0x3f8f3aff;
	return c;
}
void picture_draw(void *p, float x, float y, float w, float h, int over) {
	for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) dot(x + i, y + j, *(uint32_t *)p, over ? j / h : 1 - j / h);
}
void picture_free(void *p) { free(p); }

void speaker_way(int which) { (void)which; }
const char *speaker_says(int player) { (void)player; return "Speaker on, 7 sent, 0 refused"; }
void sound(int player, int which) {
	int n = strlen(heard);
	snprintf(heard + n, sizeof heard - n, "%d%s ", player, SOUNDS[which].name);
}

static int frame(void) {
	memset(pic, 0, sizeof pic);
	int quit = game_frame(pads);
	for (int i = 0; i < 4; i++) pads[i].pressed = 0;
	return quit;
}

/* Points at a link, a word of it or a tile, scrolling to it if need be. */
static int find(int who, const char *name) {
	Player *p = &players[who];
	/* A menu slides in first. */
	while (p->menu && now_ms() - p->opened < 240) { nap(10); frame(); }
	View *v = p->menu ? &p->m : &p->v;
	char to[300];
	int link = -1;
	for (int i = 0; v->page && i < v->page->links_n && link < 0; i++) {
		link_name(v->page, i, to, sizeof to);
		if (*name == '*' ? !strncmp(to, name, strlen(name)) : !strcmp(to, name)) link = i;
	}
	if (link < 0) return 0;
	for (int turn = 0; turn < 2; turn++) {
		float x = -1, y = 0, w = 0, h = 0;
		for (int i = 0; i < v->page->count; i++) {
			Word *k = &v->page->words[i];
			if (k->link == link) { x = k->x; y = k->y; w = k->w; h = LINE(k->px); break; }
		}
		for (int i = 0; i < v->page->tiles_n; i++) {
			Tile *t = &v->page->tiles[i];
			if (t->link == link) { x = t->x; y = t->y; w = t->w; h = t->h; }
		}
		if (x < 0) return 0;
		if (!turn) { v->at = y > 40 ? y - 40 : 0; v->speed = 0; v->going = 0; frame(); continue; }
		pads[who].aims = 1;
		pads[who].x = v->x + PAD + x + w / 2;
		pads[who].y = v->y + (p->menu ? 3 : 0) + y - v->at + h / 2;
		if (effects(p) & FX_FLIP && !p->menu) {
			pads[who].x = 2 * v->x + v->w - pads[who].x;
			pads[who].y = 2 * v->y + v->h - pads[who].y;
		}
	}
	return 1;
}

int main(int argc, char **argv) {
	static const char *screens[] = {"menu", "address", "size", "controls", "players", "game"};
	static const char *stages[] = {"off", "lobby", "count", "race", "done"};
	char line[400], word[20], rest[380];
	assert(argc == 6);
	snprintf(line, sizeof line, "%s/font.bin", argv[1]);
	FILE *f = fopen(line, "rb");
	assert(f && fread(sheet, 1, sizeof sheet, f) == sizeof sheet);
	fclose(f);
	snprintf(line, sizeof line, "%s/art.bin", argv[1]);
	f = fopen(line, "rb");
	assert(f && fread(arts, 1, sizeof arts, f) == sizeof arts);
	fclose(f);
	wide = atoi(argv[3]);
	for (int i = 0; i < 4; i++) pads[i].connected = 1;
	game_init(&(Saved){argv[2], argv[4], "1 1", argv[5], "test"}, wide, 480);
	while (fgets(line, sizeof line, stdin)) {
		int who = 0, used = 0;
		line[strcspn(line, "\r\n")] = 0;
		if (sscanf(line, "%19s %n", word, &used) < 1) continue;
		snprintf(rest, sizeof rest, "%s", line + used);
		who = *rest >= '0' && *rest <= '3' ? *rest - '0' : 0;
		if (!strcmp(word, "aim")) { sscanf(rest + 1, "%f %f", &pads[who].x, &pads[who].y); pads[who].aims = 1; frame(); }
		else if (!strcmp(word, "type")) { for (const char *c = rest + 2; *c; c++) type(&players[who], *c == ' ' ? K_SPACE : *c); }
		else if (!strcmp(word, "enter")) type(&players[who], K_DONE);
		else if (!strcmp(word, "gold")) {
			int n = 0;
			for (int i = 0; players[who].v.page && i < players[who].v.page->count; i++) n += !!(players[who].v.page->words[i].flags & SHINES);
			printf("%d\n", n);
		}
		else if (!strcmp(word, "found")) printf("%d %d\n", players[who].found, players[who].found_at);
		else if (!strcmp(word, "off")) pads[who].aims = 0;
		else if (!strcmp(word, "link")) printf("%d\n", find(who, rest + 2));
		else if (!strcmp(word, "press")) { pads[who].pressed = atoi(rest + 1); printf("%d\n", frame()); }
		else if (!strcmp(word, "hold")) pads[who].held = atoi(rest + 1);
		else if (!strcmp(word, "run")) for (uint32_t t = now_ms() + atoi(rest); later(t); nap(10)) frame();
		else if (!strcmp(word, "shot")) {
			frame();
			f = fopen(rest, "wb");
			fprintf(f, "P6 %d 480 255\n", wide);
			for (int y = 0; y < 480; y++) fwrite(pic[y], 3, wide, f);
			fclose(f);
		} else if (!strcmp(word, "say")) {
			printf("%d\t%s\t%s\t%s\t%s\t%s\n", reached, screens[screen], place(), kept, race.now, heard);
			*heard = 0;
			for (int i = 0; i < 4; i++) {
				Player *p = &players[i];
				const char *s = p->v.page ? p->v.page->html : "", *m = p->m.page ? p->m.page->html : "";
				char all[NEWS * 262] = "";
				for (int k = 0; k < p->news_n; k++) { strcat(all, p->news[k]); strcat(all, "|"); }
				printf("%s\t%d\t%.1f\t%.0f\t%.0f\t%.2f\t%s\t%s\t%s\t%s\t%s\t%d\t%d\t%x\t%d\t%d\t%.*s\t%s\n", stages[p->stage], p->loading, elapsed(p),
					p->v.w, p->v.at, p->v.size, p->goal, p->score, p->back, p->shown, all, p->menu, p->theme, effects(p),
					p->v.page ? p->v.page->pics_n : 0, p->v.page && p->v.page->pics_n && p->v.page->pics[0].got, 6000, s, p->keys ? p->typed : m);
			}
		}
		fflush(stdout);
	}
	return 0;
}
