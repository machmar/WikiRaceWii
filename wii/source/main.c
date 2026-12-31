/* WikiRace on a Wii: the screen and the remotes. What is drawn is in ui.c. */
#include <malloc.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <gccore.h>
#include <ogc/conf.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#include "article_bin.h"
#include "font.h"
#include "font_bin.h"
#include "ui.h"

#define FIFO (256 * 1024)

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
		(b & WPAD_BUTTON_PLUS ? B_PLUS : 0) | (b & WPAD_BUTTON_MINUS ? B_MINUS : 0);
}

int main(void) {
	int which = 1, frames = 0, fps = 0, worst = 0, slowest = 0;
	video();
	WPAD_Init();
	WPAD_SetDataFormat(WPAD_CHAN_ALL, WPAD_FMT_BTNS_ACC_IR);
	WPAD_SetVRes(WPAD_CHAN_ALL, width, height);
	ui_init((const char *)article_bin, width, height);

	u64 last = gettime(), second = last;
	while (SYS_MainLoop()) {
		Pad pads[4] = {{0}};
		WPAD_ScanPads();
		for (int i = 0; i < 4; i++) {
			u32 kind;
			ir_t ir;
			if (WPAD_ButtonsDown(i) & WPAD_BUTTON_HOME) exit(0);
			if (WPAD_Probe(i, &kind) != WPAD_ERR_NONE) continue;
			WPAD_IR(i, &ir);
			pads[i] = (Pad){1, ir.valid, ir.x, ir.y, buttons(WPAD_ButtonsHeld(i)), buttons(WPAD_ButtonsDown(i))};
		}
		ui_frame(pads, fps, worst);
		GX_DrawDone();
		clip(0, 0, width, height);
		GX_CopyDisp(buffers[which], GX_TRUE);
		GX_Flush();
		VIDEO_SetNextFramebuffer(buffers[which]);
		VIDEO_Flush();
		VIDEO_WaitVSync();
		which ^= 1;

		u64 t = gettime();
		int ms = ticks_to_millisecs(t - last);
		last = t;
		frames++;
		if (ms > slowest) slowest = ms;
		if (ticks_to_millisecs(t - second) >= 1000) {
			fps = frames; worst = slowest;
			frames = slowest = 0; second = t;
		}
	}
	return 0;
}
