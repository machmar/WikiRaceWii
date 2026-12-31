/* WikiRace on a Wii: the screen and the remotes. What is drawn is in ui.c. */
#include <malloc.h>
#include <fat.h>
#include <gccore.h>
#include <math.h>
#include <network.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ogc/conf.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#include "font.h"
#include "font_bin.h"
#include "ui.h"

#define FIFO (256 * 1024)
#define FOLDER "sd:/apps/wikirace/"

static GXRModeObj *mode;
static void *buffers[2];
static int width;
static const int height = 480;

static void corner(float x, float y, uint32_t rgba, float u, float v) {
	GX_Position2f32(x, y);
	GX_Color1u32(rgba);
	GX_TexCoord2f32(u, v);
}

void letter(float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t c) {
	GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
	corner(x, y, c, u0, v0);
	corner(x + w, y, c, u1, v0);
	corner(x + w, y + h, c, u1, v1);
	corner(x, y + h, c, u0, v1);
	GX_End();
}

void arrow(float x, float y, float s, uint32_t c) {
	const float in = 4.0f / FONT_SHEET;       /* the solid corner of the letters */
	GX_Begin(GX_TRIANGLES, GX_VTXFMT0, 3);
	corner(x, y, c, in, in);
	corner(x + s, y, c, in, in);
	corner(x, y + s, c, in, in);
	GX_End();
}

/* Everything else is in picture units; cutting off is in dots of the real one. */
void clip(int x, int y, int w, int h) {
	float sx = (float)mode->fbWidth / width, sy = (float)mode->efbHeight / height;
	int x0 = ceilf(x * sx), y0 = ceilf(y * sy);
	GX_SetScissor(x0, y0, (int)((x + w) * sx) - x0, (int)((y + h) * sy) - y0);
}

static void video(void) {
	static GXTexObj letters;
	Mtx44 flat;
	Mtx still;
	VIDEO_Init();
	mode = VIDEO_GetPreferredMode(NULL);
	/* The usual picture leaves black bars at the sides. The Screen size setting
	   brings it back in on a television that cuts this off. */
	mode->viWidth = 704;
	mode->viXOrigin = (VI_MAX_WIDTH_NTSC - mode->viWidth) / 2;
	buffers[0] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
	buffers[1] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
	VIDEO_ClearFrameBuffer(mode, buffers[0], COLOR_BLACK);
	VIDEO_Configure(mode);
	VIDEO_SetNextFramebuffer(buffers[0]);
	VIDEO_SetBlack(false);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	if (mode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
	/* A wide television stretches the picture, so it is drawn wider to begin with. */
	width = CONF_GetAspectRatio() == CONF_ASPECT_16_9 ? 854 : 640;

	void *fifo = memalign(32, FIFO);
	memset(fifo, 0, FIFO);
	GX_Init(fifo, FIFO);
	GX_SetCopyClear((GXColor){0x0d, 0x11, 0x17, 0xff}, 0x00ffffff);
	GX_SetViewport(0, 0, mode->fbWidth, mode->efbHeight, 0, 1);
	u32 lines = GX_SetDispCopyYScale(GX_GetYScaleFactor(mode->efbHeight, mode->xfbHeight));
	GX_SetDispCopySrc(0, 0, mode->fbWidth, mode->efbHeight);
	GX_SetDispCopyDst(mode->fbWidth, lines);
	GX_SetCopyFilter(mode->aa, mode->sample_pattern, GX_TRUE, mode->vfilter);
	GX_SetFieldMode(mode->field_rendering, mode->viHeight == 2 * mode->xfbHeight ? GX_ENABLE : GX_DISABLE);
	GX_SetPixelFmt(mode->aa ? GX_PF_RGB565_Z16 : GX_PF_RGB8_Z24, GX_ZC_LINEAR);
	GX_SetDispCopyGamma(GX_GM_1_0);
	GX_SetCullMode(GX_CULL_NONE);
	GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
	GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
	GX_SetAlphaUpdate(GX_FALSE);
	GX_SetColorUpdate(GX_TRUE);

	GX_ClearVtxDesc();
	GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
	GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
	GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XY, GX_F32, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
	GX_SetNumChans(1);
	GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
	GX_SetNumTexGens(1);
	GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
	GX_SetNumTevStages(1);
	GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
	/* The letters say how solid a dot is, and the corner says what colour. */
	GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC);
	GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO);
	GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
	GX_SetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

	/* A copy, because the graphics chip wants it on a 32 byte boundary. */
	void *sheet = memalign(32, font_bin_size);
	memcpy(sheet, font_bin, font_bin_size);
	DCFlushRange(sheet, font_bin_size);
	GX_InitTexObj(&letters, sheet, FONT_SHEET, FONT_SHEET, GX_TF_I8, GX_CLAMP, GX_CLAMP, GX_FALSE);
	GX_InvalidateTexAll();
	GX_LoadTexObj(&letters, GX_TEXMAP0);

	guOrtho(flat, 0, height, 0, width, 0, 10);
	GX_LoadProjectionMtx(flat, GX_ORTHOGRAPHIC);
	guMtxIdentity(still);
	guMtxTransApply(still, still, 0, 0, -5);
	GX_LoadPosMtxImm(still, GX_PNMTX0);
}

static unsigned buttons(u32 b) {
	return (b & WPAD_BUTTON_A ? B_A : 0) | (b & WPAD_BUTTON_UP ? B_UP : 0) | (b & WPAD_BUTTON_DOWN ? B_DOWN : 0) |
		(b & WPAD_BUTTON_LEFT ? B_LEFT : 0) | (b & WPAD_BUTTON_RIGHT ? B_RIGHT : 0) |
		(b & WPAD_BUTTON_PLUS ? B_PLUS : 0) | (b & WPAD_BUTTON_MINUS ? B_MINUS : 0) |
		(b & WPAD_BUTTON_B ? B_B : 0) | (b & WPAD_BUTTON_1 ? B_1 : 0) | (b & WPAD_BUTTON_2 ? B_2 : 0) |
		(b & WPAD_BUTTON_HOME ? B_HOME : 0);
}

/* ---- what ui.h asks of a machine ---- */

static volatile int network;

int online(void) { return network; }
uint32_t now_ms(void) { return ticks_to_millisecs(gettime()); }
void nap(int ms) { usleep(ms * 1000); }

void spawn(void *(*work)(void *), void *with) {
	lwp_t thread;
	/* Below the drawing, which is at 64: a page that is slow to lay out must
	   not hold up anybody's pointer. */
	LWP_CreateThread(&thread, work, with, NULL, 64 * 1024, 40);
}

static void *connect_wii(void *unused) {
	char ip[16], mask[16], gate[16];
	network = if_config(ip, mask, gate, true, 20) >= 0 ? 1 : -1;
	return unused;
}

/* The card may be missing, when the app came over the network. Then the address
   is only remembered until it is switched off. */
void save(const char *name, const char *line) {
	char path[80];
	snprintf(path, sizeof path, FOLDER "%s", name);
	FILE *f = fopen(path, "w");
	if (!f) return;
	fprintf(f, "%s\n", line);
	fclose(f);
}

static void saved(const char *name, char *line, int room) {
	char path[80];
	snprintf(path, sizeof path, FOLDER "%s", name);
	FILE *f = fopen(path, "r");
	if (!f) return;
	if (!fgets(line, room, f)) *line = 0;
	fclose(f);
}

int main(void) {
	int which = 1;
	char server[128] = "", edges[40] = "", console[24];
	u8 mac[6] = {0};
	video();
	WPAD_Init();
	WPAD_SetDataFormat(WPAD_CHAN_ALL, WPAD_FMT_BTNS_ACC_IR);
	WPAD_SetVRes(WPAD_CHAN_ALL, width, height);
	if (fatInitDefault()) {
		saved("server.txt", server, sizeof server);
		saved("screen.txt", edges, sizeof edges);
	}
	/* Something that stays the same, so that a Wii switched off in the middle of
	   a race comes back to the same players. */
	net_get_mac_address(mac);
	snprintf(console, sizeof console, "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	spawn(connect_wii, NULL);
	game_init(server, edges, console, width, height);

	while (SYS_MainLoop()) {
		Pad pads[4] = {{0}};
		WPAD_ScanPads();
		for (int i = 0; i < 4; i++) {
			u32 kind;
			ir_t ir;
			if (WPAD_Probe(i, &kind) != WPAD_ERR_NONE) continue;
			WPAD_IR(i, &ir);
			pads[i] = (Pad){1, ir.valid, ir.x, ir.y, buttons(WPAD_ButtonsHeld(i)), buttons(WPAD_ButtonsDown(i))};
		}
		int quit = game_frame(pads);
		GX_DrawDone();
		clip(0, 0, width, height);
		GX_CopyDisp(buffers[which], GX_TRUE);
		GX_Flush();
		VIDEO_SetNextFramebuffer(buffers[which]);
		VIDEO_Flush();
		VIDEO_WaitVSync();
		which ^= 1;
		if (quit) break;
	}
	return 0;
}
