/* The Wii app on a computer: the same game, pages and networking, with a
   picture in memory for a television and lines on stdin for remotes.
   test_wii_app.py builds and drives it. It takes the sources in whole, so it can
   look inside them.

     wii_host <font.bin> <address:port> <width> <edges> <names>

     aim P X Y       point at a place        link P NAME   ...or at a link
     off P           point nowhere           press P BITS  for one frame
     hold P BITS     until told otherwise    run MS        let time pass
     shot FILE       the picture, as a ppm   say           how things stand */
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include "../../wii/source/ui.c"
#include "../../wii/source/game.c"

static unsigned char sheet[SHEET_W * SHEET_H], pic[480][854][3];
static int wide, cx, cy, cw, ch;
static char kept[400], heard[400];
static Pad pads[4];

uint32_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000u + t.tv_nsec / 1000000; }
void nap(int ms) { usleep(ms * 1000); }
void spawn(void *(*f)(void *), void *with) { pthread_t t; assert(!pthread_create(&t, NULL, f, with)); }
int online(void) { return 1; }
void save(const char *name, const char *line) { snprintf(kept, sizeof kept, "%s %s", name, line); }
void clip(int x, int y, int w, int h) { cx = x; cy = y; cw = w; ch = h; }

static int texel(int x, int y) {
	if (x < 0 || y < 0 || x >= SHEET_W || y >= SHEET_H) return 0;
	return sheet[(y / 4 * (SHEET_W / 8) + x / 8) * 32 + (y % 4) * 8 + x % 8];
}

static void dot(int x, int y, uint32_t c, float a) {
	if (x < cx || y < cy || x >= cx + cw || y >= cy + ch || x < 0 || y < 0 || x >= wide || y >= 480) return;
	for (int i = 0; i < 3; i++) pic[y][x][i] = pic[y][x][i] * (1 - a) + (c >> (24 - 8 * i) & 255) * a;
}

void letter(float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t c) {
	for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) {
		if (i + .5f < x || j + .5f < y || i + .5f > x + w || j + .5f > y + h) continue;
		float u = (u0 + (u1 - u0) * (i + .5f - x) / w) * SHEET_W - .5f, v = (v0 + (v1 - v0) * (j + .5f - y) / h) * SHEET_H - .5f;
		int a = u, b = v; float fu = u - a, fv = v - b;
		float t = (texel(a, b) * (1 - fu) + texel(a + 1, b) * fu) * (1 - fv) + (texel(a, b + 1) * (1 - fu) + texel(a + 1, b + 1) * fu) * fv;
		dot(i, j, c, t / 255 * (c & 255) / 255);
	}
}

void tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t c) {
	float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
	if (!area) return;
	for (int y = cy; y < cy + ch; y++) for (int x = cx; x < cx + cw; x++) {
		float px = x + .5f, py = y + .5f;
		float a = ((x1 - px) * (y2 - py) - (x2 - px) * (y1 - py)) / area, b = ((x2 - px) * (y0 - py) - (x0 - px) * (y2 - py)) / area;
		if (a >= 0 && b >= 0 && a + b < 1) dot(x, y, c, (c & 255) / 255.0f);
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

/* Points at the first word of a link, scrolling to it if need be. */
static int find(int who, const char *name) {
	Player *p = &players[who];
	/* A menu slides in first. */
	while (p->menu && now_ms() - p->opened < 140) { nap(10); frame(); }
	View *v = p->menu ? &p->m : &p->v;
	int over = v->bare ? 2 : HEAD_H;
	char to[300];
	for (int i = 0; v->page && i < v->page->count; i++) {
		Word *k = &v->page->words[i];
		if (k->link < 0 || k->kind == PICTURE) continue;
		link_name(v->page, k->link, to, sizeof to);
		if (*name == '*' ? strncmp(to, name, strlen(name)) : strcmp(to, name)) continue;
		v->at = k->y > 60 ? k->y - 60 : 0;
		frame();
		pads[who].aims = 1;
		pads[who].x = v->x + PAD + k->x + k->w / 2;
		pads[who].y = v->y + over + 2 + k->y - v->at + 8;
		if (effects(p) & FX_FLIP && !p->menu) {
			pads[who].x = 2 * v->x + v->w - pads[who].x;
			pads[who].y = 2 * (v->y + over + 2) + v->h - over - 4 - pads[who].y;
		}
		return 1;
	}
	return 0;
}

int main(int argc, char **argv) {
	static const char *screens[] = {"menu", "address", "size", "controls", "players", "game"};
	static const char *stages[] = {"off", "lobby", "count", "race", "done"};
	char line[400], word[20], rest[380];
	FILE *f = fopen(argv[1], "rb");
	assert(argc == 6 && f && fread(sheet, 1, sizeof sheet, f) == sizeof sheet);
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
				printf("%s\t%d\t%.1f\t%d\t%.0f\t%.2f\t%s\t%s\t%s\t%s\t%s\t%d\t%d\t%x\t%d\t%d\t%.*s\t%s\n", stages[p->stage], p->loading, elapsed(p),
					p->v.w, p->v.at, p->v.size, p->goal, p->score, p->back, p->shown, all, p->menu, p->theme, effects(p),
					p->v.page ? p->v.page->pic_count : 0, p->v.page && p->v.page->pic_count && p->v.page->pics[0].got, 6000, s, m);
			}
		}
		fflush(stdout);
	}
	return 0;
}
