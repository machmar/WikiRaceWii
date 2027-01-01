/* What the channel holds: it opens the app that lies on the SD card, as the Homebrew
   Channel does. The app itself isn't in the channel, so a new version is still only
   copied to the card, and nothing in the Wii has to be written again. */
#include <gccore.h>
#include <fat.h>
#include <ogc/irq.h>
#include <sdcard/wiisd_io.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define APP "sd:/apps/wikirace/boot.dol"
/* The app goes below this, and what moves it there stays above. */
#define TOP 0x81200000u

typedef struct { u32 at[18], to[18], size[18], bss, bss_size, entry; } Dol;
typedef struct { u32 to, from, words; } Piece;

extern const u8 hand_over[], hand_over_end[];

/* Why it can't be opened, or NULL with the whole file in memory. */
static const char *load(u8 **file, u32 *size) {
	int there = 0;
	/* A card needs a moment after the Wii is switched on. */
	for (int i = 0; i < 20 && !(there = fatMountSimple("sd", &__io_wiisd)); i++) usleep(150000);
	if (!there) return "There is no SD card in the Wii.";
	FILE *f = fopen(APP, "rb");
	if (!f) return "WikiRace isn't on the SD card. It belongs in apps/wikirace/boot.dol.";
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	*file = (u8 *)(((u32)SYS_GetArena2Lo() + 31) & ~31u);
	*size = n > 0 ? n : 0;
	int fits = n > 0x100 && *file + n < (u8 *)SYS_GetArena2Hi(), whole = fits && fread(*file, 1, n, f) == (size_t)n;
	fclose(f);
	SYS_SetArena2Lo(*file + *size);
	return whole ? NULL : "WikiRace couldn't be read from the SD card. Copy it there again.";
}

/* Half a copy must not be jumped into: everything has to be in the file, and to go
   where nothing else is. */
static int pieces(const u8 *file, u32 size, Piece *out) {
	const Dol *d = (const Dol *)file;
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
	u8 *file = NULL;
	u32 size = 0;
	/* Out of the way of the app, with the table right behind it. */
	u8 *mover = (u8 *)TOP;
	Piece *table = (Piece *)(mover + 0x400);
	SYS_SetArena1Hi(mover);
	const char *why = load(&file, &size);
	if (!why && !pieces(file, size, table)) why = "WikiRace on the SD card is damaged. Copy it there again.";
	if (why) { sorry(why); return 0; }
	u32 entry = ((const Dol *)file)->entry;
	fatUnmount("sd:");
	__io_wiisd.shutdown();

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
