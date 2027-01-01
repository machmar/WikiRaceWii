/* What the channel starts with. The app is in here, packed, so that the channel is all
   there is to install. One on the SD card goes first unless it is older: a new version
   can still be copied there, and nothing in the Wii has to be written again. */
#include <gccore.h>
#include <fat.h>
#include <ogc/irq.h>
#include <sdcard/wiisd_io.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <zlib.h>

#define APP "sd:/apps/wikirace/boot.dol"
#define ABOUT "sd:/apps/wikirace/meta.xml"
#define ROOM (16 * 1024 * 1024)            /* for the app, unpacked */
/* The app goes below this, and what moves it there stays above. */
#define TOP 0x81200000u

typedef struct { u32 at[18], to[18], size[18], bss, bss_size, entry; } Dol;
typedef struct { u32 to, from, words; } Piece;

extern const u8 hand_over[], hand_over_end[], app_gz[], app_gz_end[];

static int find_card(void) {
	/* A card needs a moment after the Wii is switched on. */
	for (int i = 0; i < 20; i++) {
		if (fatMountSimple("sd", &__io_wiisd)) return 1;
		usleep(150000);
	}
	return 0;
}

/* "0.7" in meta.xml, as 7. Without one somebody put the app there by hand: that goes first. */
static int on_card(void) {
	static char text[2048];
	FILE *f = fopen(ABOUT, "rb");
	if (!f) return 1 << 30;
	text[fread(text, 1, sizeof text - 1, f)] = 0;
	fclose(f);
	char *at = strstr(text, "<version>"), *dot = NULL;
	if (!at) return 1 << 30;
	int big = strtol(at + 9, &dot, 10);
	return big * 1000 + (*dot == '.' ? atoi(dot + 1) : 0);
}

/* Both of these give the size, or 0. */
static u32 from_card(u8 *to) {
	FILE *f = fopen(APP, "rb");
	if (!f) return 0;
	u32 n = fread(to, 1, ROOM, f);
	int whole = feof(f) && !ferror(f);
	fclose(f);
	return whole ? n : 0;
}

static u32 from_here(u8 *to) {
	z_stream z = {.next_in = (u8 *)app_gz, .avail_in = app_gz_end - app_gz, .next_out = to, .avail_out = ROOM};
	if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK) return 0;
	int end = inflate(&z, Z_FINISH);
	inflateEnd(&z);
	return end == Z_STREAM_END ? z.total_out : 0;
}

/* Half a copy must not be jumped into: everything has to be in the file, and to go
   where nothing else is. */
static int pieces(const u8 *file, u32 size, Piece *out) {
	const Dol *d = (const Dol *)file;
	if (size < sizeof *d) return 0;
	int n = 0, starts = 0;
	for (int i = 0; i < 18; i++) {
		u32 bytes = d->size[i];
		if (!bytes) continue;
		if (d->at[i] < 0x100 || d->at[i] > size || bytes > size - d->at[i] || (d->at[i] | d->to[i] | bytes) & 3) return 0;
		if (d->to[i] < 0x80003400u || d->to[i] >= TOP || bytes > TOP - d->to[i]) return 0;
		if (i < 7 && d->entry >= d->to[i] && d->entry < d->to[i] + bytes) starts = 1;
		out[n++] = (Piece){d->to[i], (u32)file + d->at[i], bytes / 4};
	}
	out[n].words = 0;
	return starts;
}

static void sorry(const char *why) {
	VIDEO_Init();
	GXRModeObj *mode = VIDEO_GetPreferredMode(NULL);
	void *screen = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
	console_init(screen, 20, 20, mode->fbWidth, mode->xfbHeight, mode->fbWidth * VI_DISPLAY_PIX_SZ);
	VIDEO_Configure(mode);
	VIDEO_SetNextFramebuffer(screen);
	VIDEO_SetBlack(FALSE);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	printf("\n\n\n\n\n   WikiRace\n\n   %s\n\n   Going back to the Wii Menu...", why);
	sleep(8);
	SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
}

int main(void) {
	u8 *file = (u8 *)(((u32)SYS_GetArena2Lo() + 31) & ~31u);
	SYS_SetArena2Lo(file + ROOM);
	/* Out of the way of the app, with the table right behind it. */
	u8 *mover = (u8 *)TOP;
	Piece *table = (Piece *)(mover + 0x400);
	SYS_SetArena1Hi(mover);
	int card = find_card();
	u32 size = card && on_card() >= VERSION ? from_card(file) : 0;
	if (!pieces(file, size, table)) {
		size = from_here(file);
		if (!pieces(file, size, table)) { sorry("The channel is damaged. Install it again."); return 0; }
	}
	u32 entry = ((const Dol *)file)->entry;
	if (card) {
		fatUnmount("sd:");
		__io_wiisd.shutdown();
	}

	memcpy(mover, hand_over, hand_over_end - hand_over);
	DCFlushRange(mover, 0x1000);
	ICInvalidateRange(mover, 0x1000);
	DCFlushRange(file, size);
	/* Left by the Homebrew Channel, if that ran before: the app would go back there
	   when it is done, and not to the Wii Menu. */
	memset((void *)0x80001804, 0, 8);
	DCFlushRange((void *)0x80001800, 32);

	SYS_ResetSystem(SYS_SHUTDOWN, 0, 0);
	IRQ_Disable();
	((void (*)(Piece *, u32))mover)(table, entry);
	return 0;
}
