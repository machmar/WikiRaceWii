/* The split screen, apart from the machine it is on: main.c puts it on a Wii,
   and .claude/tools/wii_host.c on a computer, to look at it without one. */
#pragma once
#include <stdint.h>

enum { B_A = 1, B_UP = 2, B_DOWN = 4, B_LEFT = 8, B_RIGHT = 16, B_PLUS = 32, B_MINUS = 64 };

typedef struct {
	int connected;
	int aims;              /* sees the sensor bar, so x and y mean something */
	float x, y;
	unsigned held, pressed;
} Pad;

void ui_init(const char *article, int width, int height);
void ui_frame(const Pad pads[4], int fps, int worst_ms);

/* What the machine provides. */
void letter(float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t rgba);
void arrow(float x, float y, float size, uint32_t rgba);
void clip(int x, int y, int w, int h);
