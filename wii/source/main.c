/* WikiRace on a Wii: the screen and the remotes. What is drawn is in ui.c. */
#include <malloc.h>
#include <fat.h>
#include <gccore.h>
#include <math.h>
#include <network.h>
#include <png.h>
#include <setjmp.h>
#include <stdio.h>
#include <jpeglib.h>     /* wants stdio.h first */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <webp/decode.h>
#include <ogc/conf.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#include <wiiuse/wiiuse.h>
#include <ogc/irq.h>
#include "art_bin.h"
#include "font.h"
#include "font_bin.h"
#include "sounds.h"
#include "sounds_bin.h"
#include "ui.h"

#define FIFO (256 * 1024)
#define FOLDER "sd:/apps/wikirace/"

static GXRModeObj *mode;
static void *buffers[2];
static int width;
static const int height = 480;
static GXTexObj sheets[3];                 /* two of letters and shapes, and one of little pictures */

static void corner(float x, float y, uint32_t rgba, float u, float v) {
	GX_Position2f32(x, y);
	GX_Color1u32(rgba);
	GX_TexCoord2f32(u, v);
}

/* Which sheet is drawn from. The letters only say how solid a dot is, and the
   corners what colour; a picture has its own colours. */
enum { PICTURES = 3 };
static void draw_from(int map) {
	static int last = -1;
	if (map == last) return;
	last = map;
	GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0 + map, GX_COLOR0A0);
	GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, map >= 2 ? GX_CC_TEXC : GX_CC_RASC);
}

static void piece(float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t top, uint32_t bottom) {
	GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
	corner(x, y, top, u0, v0);
	corner(x + w, y, top, u1, v0);
	corner(x + w, y + h, bottom, u1, v1);
	corner(x, y + h, bottom, u0, v1);
	GX_End();
}

void letter(int sheet, float x, float y, float w, float h, float u0, float v0, float u1, float v1, uint32_t top, uint32_t bottom) {
	draw_from(sheet);
	piece(x, y, w, h, u0, v0, u1, v1, top, bottom);
}

void coloured(float x, float y, float w, float h, float u0, float v0, float u1, float v1, int alpha) {
	draw_from(2);
	piece(x, y, w, h, u0, v0, u1, v1, 0xffffff00 | alpha, 0xffffff00 | alpha);
}

void tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t c) {
	const float in = 4.0f / SHEET;                 /* the solid corner of the letters */
	draw_from(0);
	GX_Begin(GX_TRIANGLES, GX_VTXFMT0, 3);
	corner(x0, y0, c, in, in);
	corner(x1, y1, c, in, in);
	corner(x2, y2, c, in, in);
	GX_End();
}

/* ---- pictures ---- */

typedef struct { GXTexObj object; void *dots; int fresh; float u, v; } Picture;

typedef struct { struct jpeg_error_mgr base; jmp_buf out; } Failure;
static void failed(j_common_ptr info) { longjmp(((Failure *)info->err)->out, 1); }
static void quiet(j_common_ptr info) { (void)info; }

static unsigned char *open_jpeg(const char *file, int length, int want, int *w, int *h) {
	struct jpeg_decompress_struct info;
	Failure failure;
	unsigned char *volatile dots = NULL;
	memset(&info, 0, sizeof info);
	info.err = jpeg_std_error(&failure.base);
	failure.base.error_exit = failed;
	failure.base.output_message = quiet;
	if (setjmp(failure.out)) { jpeg_destroy_decompress(&info); free(dots); return NULL; }
	jpeg_create_decompress(&info);
	jpeg_mem_src(&info, (unsigned char *)file, length);
	jpeg_read_header(&info, TRUE);
	info.out_color_space = JCS_RGB;
	info.scale_num = 1;
	for (info.scale_denom = 1; info.scale_denom < 8 && (int)info.image_width / ((int)info.scale_denom * 2) >= want;) info.scale_denom *= 2;
	jpeg_start_decompress(&info);
	*w = info.output_width; *h = info.output_height;
	if (*w > 2000 || *h > 2000 || !(dots = malloc(*w * *h * 3))) longjmp(failure.out, 1);
	while (info.output_scanline < info.output_height) {
		JSAMPROW row = dots + info.output_scanline * *w * 3;
		jpeg_read_scanlines(&info, &row, 1);
	}
	jpeg_finish_decompress(&info);
	jpeg_destroy_decompress(&info);
	return dots;
}

static unsigned char *open_png(const char *file, int length, int *w, int *h) {
	png_image info = {.version = PNG_IMAGE_VERSION};
	/* Drawings with nothing behind them are made for a white page. */
	png_color white = {255, 255, 255};
	unsigned char *dots = NULL;
	if (!png_image_begin_read_from_memory(&info, file, length)) return NULL;
	info.format = PNG_FORMAT_RGB;
	*w = info.width; *h = info.height;
	if (*w <= 2000 && *h <= 2000 && (dots = malloc(PNG_IMAGE_SIZE(info))) && !png_image_finish_read(&info, &white, dots, 0, NULL)) {
		free(dots);
		dots = NULL;
	}
	png_image_free(&info);
	return dots;
}

void *picture_open(const char *file, int length, int w, int h) {
	int from_w, from_h, across = (w + 3) & ~3, down = (h + 3) & ~3;
	unsigned char *from = NULL;
	if (length > 3 && !memcmp(file, "\xff\xd8", 2)) from = open_jpeg(file, length, w, &from_w, &from_h);
	else if (length > 8 && !memcmp(file, "\x89PNG", 4)) from = open_png(file, length, &from_w, &from_h);
	else if (length > 12 && !memcmp(file + 8, "WEBP", 4)) from = WebPDecodeRGB((const uint8_t *)file, length, &from_w, &from_h);
	if (!from) return NULL;
	Picture *p = calloc(1, sizeof *p);
	u16 *dots = p && w > 0 && h > 0 ? memalign(32, across * down * 2) : NULL;
	if (!dots) { free(from); free(p); return NULL; }
	for (int y = 0; y < down; y++) for (int x = 0; x < across; x++) {
		/* The mean of the dots it stands for, or thin lines come and go. */
		int x0 = (x < w ? x : w - 1) * from_w / w, x1 = ((x < w ? x : w - 1) + 1) * from_w / w;
		int y0 = (y < h ? y : h - 1) * from_h / h, y1 = ((y < h ? y : h - 1) + 1) * from_h / h;
		int r = 0, g = 0, b = 0, n = 0;
		if (x1 <= x0) x1 = x0 + 1;
		if (y1 <= y0) y1 = y0 + 1;
		for (int j = y0; j < y1 && j < from_h; j++) for (int i = x0; i < x1 && i < from_w; i++) {
			unsigned char *d = from + (j * from_w + i) * 3;
			r += d[0]; g += d[1]; b += d[2]; n++;
		}
		if (!n) n = 1;
		/* In blocks of 4 by 4, which is how the graphics chip reads them. */
		dots[(y / 4 * (across / 4) + x / 4) * 16 + (y % 4) * 4 + x % 4] = (r / n >> 3) << 11 | (g / n >> 2) << 5 | b / n >> 3;
	}
	free(from);
	DCFlushRange(dots, across * down * 2);
	GX_InitTexObj(&p->object, dots, across, down, GX_TF_RGB565, GX_CLAMP, GX_CLAMP, GX_FALSE);
	p->dots = dots; p->fresh = 1;
	p->u = (float)w / across; p->v = (float)h / down;
	return p;
}

void picture_draw(void *picture, float x, float y, float w, float h, int upside_down) {
	Picture *p = picture;
	float u = p->u, v = p->v;
	/* Its memory may have held another one, which the chip still remembers. */
	if (p->fresh) { GX_InvalidateTexAll(); p->fresh = 0; }
	GX_LoadTexObj(&p->object, GX_TEXMAP0 + PICTURES);
	draw_from(PICTURES);
	if (upside_down) piece(x, y, w, h, u, v, 0, 0, 0xffffffff, 0xffffffff);
	else piece(x, y, w, h, 0, 0, u, v, 0xffffffff, 0xffffffff);
}

void picture_free(void *picture) {
	Picture *p = picture;
	if (!p) return;
	free(p->dots);
	free(p);
}

/* Everything else is in picture units; cutting off is in dots of the real one. */
void clip(int x, int y, int w, int h) {
	float sx = (float)mode->fbWidth / width, sy = (float)mode->efbHeight / height;
	int x0 = ceilf(x * sx), y0 = ceilf(y * sy);
	GX_SetScissor(x0, y0, (int)((x + w) * sx) - x0, (int)((y + h) * sy) - y0);
}

static void video(void) {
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
	draw_from(0);
	/* A picture has no alpha of its own, which reads as solid. */
	GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO);
	GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
	GX_SetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

	/* A copy, because the graphics chip wants them on a 32 byte boundary. */
	u8 *sheet = memalign(32, font_bin_size), *art = memalign(32, art_bin_size);
	memcpy(sheet, font_bin, font_bin_size);
	memcpy(art, art_bin, art_bin_size);
	DCFlushRange(sheet, font_bin_size);
	DCFlushRange(art, art_bin_size);
	GX_InitTexObj(&sheets[0], sheet, SHEET, SHEET, GX_TF_I8, GX_CLAMP, GX_CLAMP, GX_FALSE);
	GX_InitTexObj(&sheets[1], sheet + SHEET * SHEET, SHEET, SHEET, GX_TF_I8, GX_CLAMP, GX_CLAMP, GX_FALSE);
	GX_InitTexObj(&sheets[2], art, ART_W, ART_H, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
	GX_InvalidateTexAll();
	for (int i = 0; i < 3; i++) GX_LoadTexObj(&sheets[i], GX_TEXMAP0 + i);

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
	LWP_CreateThread(&thread, work, with, NULL, 128 * 1024, 40);
}

static void *connect_wii(void *unused) {
	char ip[16], mask[16], gate[16];
	network = if_config(ip, mask, gate, true, 20) >= 0 ? 1 : -1;
	return unused;
}

/* The channel has a place of its own in the Wii's memory, so that it remembers things
   without a card. Started from the Homebrew Channel, the app has none. */
static s32 ours(const char *name, u8 how) {
	static char path[64] ATTRIBUTE_ALIGN(32);
	u64 title = 0;
	if (ES_GetTitleID(&title) < 0 || title != 0x000100014F574B52ULL || ISFS_Initialize() < 0) return -1;
	snprintf(path, sizeof path, "/title/00010001/4f574b52/data/%s", name);
	if (how == ISFS_OPEN_WRITE) ISFS_CreateFile(path, 0, 3, 3, 0);      /* it may be there already */
	return ISFS_Open(path, how);
}
static char block[512] ATTRIBUTE_ALIGN(32);

void save(const char *name, const char *line) {
	char path[80];
	snprintf(path, sizeof path, FOLDER "%s", name);
	FILE *f = fopen(path, "w");
	if (f) {
		fprintf(f, "%s\n", line);
		fclose(f);
	}
	s32 there = ours(name, ISFS_OPEN_WRITE);
	if (there < 0) return;
	memset(block, 0, sizeof block);
	snprintf(block, sizeof block, "%s\n", line);
	ISFS_Write(there, block, sizeof block);
	ISFS_Close(there);
}

static void saved(const char *name, char *line, int room) {
	char path[80];
	snprintf(path, sizeof path, FOLDER "%s", name);
	FILE *f = fopen(path, "r");
	if (f) {
		if (!fgets(line, room, f)) *line = 0;
		fclose(f);
		return;
	}
	s32 there = ours(name, ISFS_OPEN_READ);
	if (there < 0) return;
	memset(block, 0, sizeof block);
	if (ISFS_Read(there, block, sizeof block - 1) > 0) snprintf(line, room, "%s", block);
	ISFS_Close(there);
}

/* ---- the speaker in a remote ---- */

/* libogc's own way of playing sound has never worked. Whatever is sent to a remote
   waits in line until the one before it has been confirmed, and a piece of sound
   isn't something a remote confirms: the first piece plays, half a click, and the
   line stands still for good, for everything else as well. So the pieces go past
   the line here, straight to the remote, on a clock of our own.

   There are two ways. The first is what Nintendo's games do: 150 pieces a second,
   which an older remote can only keep up with when its link is put in sniff mode.
   The second needs nothing of the kind, and sounds duller. */
static const struct { int rate, pieces; } WAYS[2] = {{6000, 150}, {4000, 100}};
static int way;

#define SOUND_COUNT (int)(sizeof SOUNDS / sizeof *SOUNDS)
#define PIECE 20                           /* bytes, of two samples each */
static struct { u8 *data; int length; } packed_sounds[2][SOUND_COUNT];

typedef struct {
	struct wiimote_t *remote;
	syswd_t clock;
	const u8 *data;
	volatile int left;
	int sent, refused, sniffs;
} Speaker;
static Speaker speakers[4];
#define CONNECTED(remote) ((remote)->state & 0x0010)     /* the library's own WIIMOTE_STATE_CONNECTED */
static u32 ask_again[4];

int wiiuse_io_write(struct wiimote_t *remote, u8 *data, int length);
s8 hci_sniff_mode(struct bd_addr *address, u16 longest, u16 shortest, u16 attempt, u16 timeout);

static void feed(syswd_t clock, void *with) {
	Speaker *s = with;
	if (s->left <= 0 || !s->remote || !CONNECTED(s->remote)) {
		s->left = 0;
		SYS_CancelAlarm(clock);
		return;
	}
	u8 piece[2 + PIECE] = {0x18, PIECE << 3};
	memcpy(piece + 2, s->data, PIECE);
	s->data += PIECE; s->left -= PIECE;
	if (wiiuse_io_write(s->remote, piece, sizeof piece) < 0) s->refused++; else s->sent++;
}

/* The linker sends the library's calls to these two through here (see the
   Makefile): the first is how to come by the remote behind a number, the second
   how to say how fast the sound will come. */
void __real_wiiuse_set_speaker(struct wiimote_t *remote, int on);
void __wrap_wiiuse_set_speaker(struct wiimote_t *remote, int on) {
	if (remote && remote->unid >= 0 && remote->unid < 4) speakers[remote->unid].remote = remote;
	__real_wiiuse_set_speaker(remote, on);
}

int __real_wiiuse_write_data(struct wiimote_t *remote, unsigned address, u8 *data, u8 length, void *then);
int __wrap_wiiuse_write_data(struct wiimote_t *remote, unsigned address, u8 *data, u8 length, void *then) {
	u8 settings[7];
	if (address == 0x04a20001 && length == 7) {
		int divided = 12000000 / WAYS[way].rate;
		memcpy(settings, data, 7);
		settings[2] = divided & 255; settings[3] = divided >> 8;
		data = settings;
	}
	return __real_wiiuse_write_data(remote, address, data, length, then);
}

/* Two samples to a byte, which is the only way it all gets there in time. */
static void pack_sounds(void) {
	for (int w = 0; w < 2; w++) for (int i = 0; i < SOUND_COUNT; i++) {
		const s16 *from = (const s16 *)sounds_bin + SOUNDS[i].at;
		int n = SOUNDS[i].length * WAYS[w].rate / WAYS[0].rate, room = (n / (PIECE * 2) + 1) * PIECE * 2;
		s16 *samples = calloc(room, sizeof(s16));
		u8 *data = malloc(room / 2);
		if (!samples || !data) { free(samples); free(data); continue; }
		for (int k = 0; k < n; k++) {
			/* Between the two samples it falls between. */
			float at = (float)k * WAYS[0].rate / WAYS[w].rate;
			int a = at, b = a + 1 < SOUNDS[i].length ? a + 1 : a;
			samples[k] = from[a] + (from[b] - from[a]) * (at - a);
		}
		WPADEncStatus status = {0};
		WPAD_EncodeData(&status, WPAD_ENC_FIRST, samples, room, data);
		packed_sounds[w][i].data = data;
		packed_sounds[w][i].length = room / 2;
		free(samples);
	}
	for (int i = 0; i < 4; i++) SYS_CreateAlarm(&speakers[i].clock);
}

static int speaking(int player) { return speakers[player].remote && WPAD_IsSpeakerEnabled(player) == WPAD_ERR_NONE; }

void sound(int player, int which) {
	Speaker *s = &speakers[player];
	if (!speaking(player) || !packed_sounds[way][which].data) return;
	struct timespec every = {0, 1000000000 / WAYS[way].pieces};
	SYS_CancelAlarm(s->clock);
	u32 level = IRQ_Disable();
	s->data = packed_sounds[way][which].data;
	s->left = packed_sounds[way][which].length;
	IRQ_Restore(level);
	SYS_SetPeriodicAlarm(s->clock, &every, &every, feed, s);
}

/* It is off until asked for, and a remote that has just connected isn't ready to
   be asked. */
static void speaker_on(int player) {
	Speaker *s = &speakers[player];
	if (now_ms() < ask_again[player]) return;
	if (!speaking(player)) {
		s->sniffs = 0;
		WPAD_ControlSpeaker(player, 1);
		ask_again[player] = now_ms() + 1500;
	} else if (!way && !s->sniffs) {
		/* Every 5 ms, in steps of 0.625: the numbers are the ones the games use. */
		u32 level = IRQ_Disable();
		s->sniffs = hci_sniff_mode((struct bd_addr *)&s->remote->bdaddr, 8, 8, 1, 0) == 0 ? 1 : -1;
		IRQ_Restore(level);
	}
}

void speaker_off(int player) {
	SYS_CancelAlarm(speakers[player].clock);
	speakers[player].left = 0;
	WPAD_ControlSpeaker(player, 0);
}

void speaker_way(int which) {
	way = which & 1;
	for (int i = 0; i < 4; i++) {
		speaker_off(i);
		ask_again[i] = now_ms() + 500;
	}
}

const char *speaker_says(int player) {
	static char line[120];
	const Speaker *s = &speakers[player];
	if (!s->remote) return "No remote to talk to yet";
	snprintf(line, sizeof line, "Speaker %s, %d sent, %d refused%s", speaking(player) ? "on" : "off", s->sent, s->refused,
		way ? "" : s->sniffs > 0 ? ", fast link" : ", slow link");
	return line;
}

int main(void) {
	int which = 1;
	char server[128] = "", edges[40] = "", options[20] = "", names[320] = "", console[24];
	u8 mac[6] = {0};
	video();
	WPAD_Init();
	WPAD_SetDataFormat(WPAD_CHAN_ALL, WPAD_FMT_BTNS_ACC_IR);
	WPAD_SetVRes(WPAD_CHAN_ALL, width, height);
	fatInitDefault();
	saved("server.txt", server, sizeof server);
	saved("screen.txt", edges, sizeof edges);
	saved("options.txt", options, sizeof options);
	saved("players.txt", names, sizeof names);
	/* Something that stays the same, so that a Wii switched off in the middle of
	   a race comes back to the same players. */
	net_get_mac_address(mac);
	snprintf(console, sizeof console, "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	spawn(connect_wii, NULL);
	pack_sounds();
	game_init(&(Saved){server, edges, options, names, console}, width, height);

	while (SYS_MainLoop()) {
		Pad pads[4] = {{0}};
		WPAD_ScanPads();
		for (int i = 0; i < 4; i++) {
			u32 kind;
			ir_t ir;
			if (WPAD_Probe(i, &kind) != WPAD_ERR_NONE) continue;
			speaker_on(i);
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
	for (int i = 0; i < 4; i++) speaker_off(i);
	return 0;
}
