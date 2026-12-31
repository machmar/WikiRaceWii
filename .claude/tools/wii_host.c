/* Draws a frame of the Wii app on a computer, as a picture, to look at it without
   a Wii. From the top of the checkout:

     gcc -Iwii/source -o wii_host .claude/tools/wii_host.c wii/source/ui.c
     ./wii_host wii/data out.ppm 854

   It also presses a few buttons and stops if they did nothing. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ui.h"

#define SHEET 512
static unsigned char font[SHEET * SHEET], *art, pic[480][854][3];
static int W, H = 480, cx, cy, cw, ch;

static unsigned char *load(const char *dir, const char *name, long *n) {
	char path[512];
	snprintf(path, sizeof path, "%s/%s", dir, name);
	FILE *f = fopen(path, "rb");
	assert(f);
	fseek(f, 0, SEEK_END); *n = ftell(f); rewind(f);
	unsigned char *b = malloc(*n);
	assert(fread(b, 1, *n, f) == (size_t)*n);
	fclose(f);
	return b;
}

static int texel(int x, int y) {
	if (x < 0 || y < 0 || x >= SHEET || y >= SHEET) return 0;
	return font[(y / 4 * (SHEET / 8) + x / 8) * 32 + (y % 4) * 8 + x % 8];
}

static void dot(int x, int y, uint32_t c, float a) {
	if (x < cx || y < cy || x >= cx + cw || y >= cy + ch || x < 0 || y < 0 || x >= W || y >= H) return;
	for (int i = 0; i < 3; i++) pic[y][x][i] = pic[y][x][i] * (1 - a) + (c >> (24 - 8 * i) & 255) * a;
}

void clip(int x, int y, int w, int h) { cx = x; cy = y; cw = w; ch = h; }

void letter(float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t c) {
	for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) {
		if (i + .5f < x || j + .5f < y || i + .5f > x + w || j + .5f > y + h) continue;
		float u = (u0 + (u1 - u0) * (i + .5f - x) / w) * SHEET - .5f, v = (v0 + (v1 - v0) * (j + .5f - y) / h) * SHEET - .5f;
		int a = u, b = v; float fu = u - a, fv = v - b;
		float t = (texel(a, b) * (1 - fu) + texel(a + 1, b) * fu) * (1 - fv) + (texel(a, b + 1) * (1 - fu) + texel(a + 1, b + 1) * fu) * fv;
		dot(i, j, c, t / 255);
	}
}

void arrow(float x, float y, float s, uint32_t c) {
	for (int j = 0; j < s; j++) for (int i = 0; i < s - j; i++) dot(x + i, y + j, c, 1);
}

int main(int argc, char **argv) {
	long n;
	Pad pads[4] = {{1, 1, 150, 90}, {1, 1, 600, 120}, {1, 1, 150, 330}, {0}};
	W = argc > 3 ? atoi(argv[3]) : 640;
	unsigned char *f = load(argv[1], "font.bin", &n);
	assert(n == sizeof font);
	memcpy(font, f, n);
	art = load(argv[1], "article.bin", &n);
	assert(!art[n - 1]);
	ui_init((char *)art, W, H);
	ui_frame(pads, 60, 17);
	static unsigned char first[sizeof pic];
	memcpy(first, pic, sizeof pic);
	pads[1].held = B_DOWN;
	for (int i = 0; i < 30; i++) ui_frame(pads, 60, 17);
	pads[1].held = 0;
	assert(memcmp(first, pic, sizeof pic));
	pads[2].pressed = B_PLUS;
	ui_frame(pads, 60, 17);
	ui_frame(pads, 60, 17);
	pads[2].pressed = 0;
	/* Sweeps the first player along the page, pressing A all the way. */
	pads[0].pressed = B_A;
	for (pads[0].x = 40; pads[0].x < 300; pads[0].x += 6) ui_frame(pads, 60, 17);
	pads[0].x = 150; pads[0].pressed = 0;
	ui_frame(pads, 60, 17);
	FILE *o = fopen(argv[2], "wb");
	fprintf(o, "P6 %d %d 255\n", W, H);
	for (int y = 0; y < H; y++) fwrite(pic[y], 3, W, o);
	fclose(o);
	return 0;
}
