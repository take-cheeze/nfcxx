// the encodings gas picks among
	.arch armv8-a
	add x0, x0, #4096
	add x0, x0, #-5
	add w0, w0, #-4096
	sub x1, sp, 0xfff000
	cmp x0, #-1
	cmn w0, #1, lsl #12
	add x1, sp, x2
	add x1, x3, w2, uxtw #2
	add x1, sp, x2, lsl 3
	sub sp, sp, x16
	mov w0, #0xffffffff
	mov w0, #-0x80000001
	mov x0, #0xffffffff
	mov x0, #0xaaaaaaaaaaaaaaaa
	mov w0, #0xffff0000
	mov w0, #0xfffeffff
	mov w0, #0xffff1234
	mov x0, #0xffffffffffff1234
	mov w0, wsp
	mov sp, #16
	movk x16, #18, lsl #16
	and w0, w1, #-2
	and w0, w1, #0xfffffffe
	and x0, x0, -16
	tst w0, #1
	ldr x0, [x1, #7]
	ldr x0, [x1, #256]
	ldr x0, [x1, #-256]
	ldr x0, [x1, #32760]
	ldr w0, [x1, x2, lsl 0]
	ldrb w0, [x1, x2, lsl 0]
	ldrb w0, [x1, x2]
	ldr w0, [x1, w2, sxtw 2]
	str q8, [sp, -16]!
	ldp x29, x30, [sp], 504
	stp q0, q1, [sp, #-1024]
	lsl w0, w1, #0
	lsl x0, x1, #63
	ror w0, w1, #3
	fmov d0, #1.0
	fmov s0, #-31.0
	fcmpe d0, #0.0
	bcs .
	b.lo .
	b.al .
