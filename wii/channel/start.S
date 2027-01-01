/* Where the Wii starts a channel: at 0x3400, with the processor just switched on and
   addresses meaning what they say. The library's own start expects 0x80000000 and up
   to be there, as the Homebrew Channel leaves it, so that is set up first.
   LAUNCHER is where the launcher starts; build.sh takes it from its file. */
	.macro	both lower, upper, lo, hi
	mtspr	\lower, \lo
	mtspr	\upper, \hi
	.endm
	.section .text
	.globl _start
_start:
	/* Caches off and emptied, then on; floating point on. */
	lis	%r3, 0x0011
	ori	%r3, %r3, 0x0c64
	mtspr	1008, %r3
	isync
	li	%r4, 0x2000
	mtmsr	%r4
	ori	%r3, %r3, 0xc000
	mtspr	1008, %r3
	isync
	/* No blocks mapped, and no segments. */
	li	%r0, 0
	.irp	bat, 528,530,532,534,536,538,540,542,560,562,564,566,568,570,572,574
	mtspr	\bat, %r0
	.endr
	isync
	lis	%r0, 0x8000
	.irp	sr, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
	mtsr	\sr, %r0
	.endr
	isync
	/* 256 MB each: 0x8 and 0x9 through the cache, for both code and data... */
	li	%r5, 0x0002
	lis	%r6, 0x8000
	ori	%r6, %r6, 0x1fff
	both	529, 528, %r5, %r6
	both	537, 536, %r5, %r6
	lis	%r5, 0x1000
	ori	%r5, %r5, 0x0002
	lis	%r6, 0x9000
	ori	%r6, %r6, 0x1fff
	both	561, 560, %r5, %r6
	both	569, 568, %r5, %r6
	/* ... and 0xC and 0xD past it, for data. */
	li	%r5, 0x002a
	lis	%r6, 0xc000
	ori	%r6, %r6, 0x1fff
	both	539, 538, %r5, %r6
	lis	%r5, 0x1000
	ori	%r5, %r5, 0x002a
	lis	%r6, 0xd000
	ori	%r6, %r6, 0x1fff
	both	571, 570, %r5, %r6
	isync
	/* The upper four blocks count only once HID4 says so. */
	lis	%r3, 0x8200
	mtspr	1011, %r3
	isync
	lis	%r3, LAUNCHER@h
	ori	%r3, %r3, LAUNCHER@l
	mtsrr0	%r3
	mfmsr	%r3
	ori	%r3, %r3, 0x30
	mtsrr1	%r3
	rfi
