/* Puts the app where it belongs, over the launcher, and starts it. It runs from a
   copy of itself out of the way, and uses no stack: that is overwritten too.
   r3: pieces of {to, from, words}, the last with no words. r4: where the app starts.
   The app clears its own bss. */
	.section .text
	.globl hand_over, hand_over_end
hand_over:
	lwz	%r5, 0(%r3)
	lwz	%r6, 4(%r3)
	lwz	%r7, 8(%r3)
	addi	%r3, %r3, 12
	cmpwi	%r7, 0
	beq	2f
	mtctr	%r7
1:	lwz	%r8, 0(%r6)
	stw	%r8, 0(%r5)
	dcbst	0, %r5
	addi	%r6, %r6, 4
	addi	%r5, %r5, 4
	bdnz	1b
	b	hand_over
2:	sync
	/* Forget every instruction read so far (HID0, ICFI). */
	mfspr	%r8, 1008
	ori	%r8, %r8, 0x0800
	mtspr	1008, %r8
	isync
	mtctr	%r4
	bctr
hand_over_end:

/* The app itself, packed by build.sh. */
	.section .rodata
	.globl app_gz, app_gz_end
	.balign 4
app_gz:
	.incbin "build/app.gz"
app_gz_end:
