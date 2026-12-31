/* The Wii app on a computer: the same game, pages and networking, with a
   picture in memory for a television and lines on stdin for remotes.
   test_wii_app.py builds and drives it. It takes the sources in whole, so it can
   look inside them.

     wii_host <font.bin> <address:port> <width> <edges>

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

static unsigned char sheet[FONT_SHEET * FONT_SHEET], pic[480][854][3];
static int wide, cx, cy, cw, ch;
static char saved[200];
static Pad pads[4];

uint32_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000u + t.tv_nsec / 1000000; }
void nap(int ms) { usleep(ms * 1000); }
void spawn(void *(*f)(void *), void *with) { pthread_t t; assert(!pthread_create(&t, NULL, f, with)); }
int online(void) { return 1; }
void save(const char *name, const char *line) { snprintf(saved, sizeof saved, "%s %s", name, line); }
void clip(int x, int y, int w, int h) { cx = x; cy = y; cw = w; ch = h; }

static int texel(int x, int y) {
	if (x < 0 || y < 0 || x >= FONT_SHEET || y >= FONT_SHEET) return 0;
	return sheet[(y / 4 * (FONT_SHEET / 8) + x / 8) * 32 + (y % 4) * 8 + x % 8];
}

static void dot(int x, int y, uint32_t c, float a) {
	if (x < cx || y < cy || x >= cx + cw || y >= cy + ch || x < 0 || y < 0 || x >= wide || y >= 480) return;
	for (int i = 0; i < 3; i++) pic[y][x][i] = pic[y][x][i] * (1 - a) + (c >> (24 - 8 * i) & 255) * a;
}

void letter(float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t c) {
	for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) {
		if (i + .5f < x || j + .5f < y || i + .5f > x + w || j + .5f > y + h) continue;
		float u = (u0 + (u1 - u0) * (i + .5f - x) / w) * FONT_SHEET - .5f, v = (v0 + (v1 - v0) * (j + .5f - y) / h) * FONT_SHEET - .5f;
		int a = u, b = v; float fu = u - a, fv = v - b;
		float t = (texel(a, b) * (1 - fu) + texel(a + 1, b) * fu) * (1 - fv) + (texel(a, b + 1) * (1 - fu) + texel(a + 1, b + 1) * fu) * fv;
		dot(i, j, c, t / 255);
	}
}

void arrow(float x, float y, float s, uint32_t c) {
	for (int j = 0; j < s; j++) for (int i = 0; i < s - j; i++) dot(x + i, y + j, c, 1);
}

static int frame(void) {
	memset(pic, 0, sizeof pic);
	int quit = game_frame(pads);
	for (int i = 0; i < 4; i++) pads[i].pressed = 0;
	return quit;
}

/* Points at the first word of a link, scrolling to it if need be. */
static int find(int who, const char *name) {
	View *v = &players[who].v;
	char to[300];
	for (int i = 0; v->page && i < v->page->count; i++) {
		Word *k = &v->page->words[i];
		if (k->link < 0) continue;
		link_name(v->page, k->link, to, sizeof to);
		if (strcmp(to, name)) continue;
		v->at = k->y > 60 ? k->y - 60 : 0;
		frame();
		pads[who].aims = 1;
		pads[who].x = v->x + PAD + k->x + k->w / 2;
		pads[who].y = v->y + HEAD_H + 2 + k->y - v->at + 8;
		return 1;
	}
	return 0;
}

int main(int argc, char **argv) {
	static const char *screens[] = {"menu", "address", "size", "controls", "players", "game"};
	static const char *stages[] = {"off", "lobby", "count", "race", "done"};
	char line[400], word[20], rest[300];
	FILE *f = fopen(argv[1], "rb");
	assert(argc == 5 && f && fread(sheet, 1, sizeof sheet, f) == sizeof sheet);
	wide = atoi(argv[3]);
	for (int i = 0; i < 4; i++) pads[i].connected = 1;
	game_init(argv[2], argv[4], "test", wide, 480);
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
			printf("%d\t%s\t%s\t%s\t%s\t%s\n", reached, screens[screen], place(), saved, race.now, race.here);
			for (int i = 0; i < 4; i++) {
				Player *p = &players[i];
				const char *s = p->v.page ? p->v.page->html : "";
				printf("%s\t%d\t%d\t%.1f\t%d\t%.0f\t%s\t%s\t%.*s\n", stages[p->stage], p->clicks, p->loading, elapsed(p), p->v.w, p->v.at,
					p->goal, later(p->note_until) ? p->note : "", (int)strcspn(s, "\n") > 200 ? 200 : (int)strlen(s), s);
			}
		}
		fflush(stdout);
	}
	return 0;
}
