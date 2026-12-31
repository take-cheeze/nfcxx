// Advanced SIMD as tools/pathb-cg's vectorizer writes it (-t arm64 -V)
	.text
	.globl simd
simd:
	movi	v0.16b, #0
	movi	v29.16b, #255
	movi	v3.8b, #37
	ext	v1.16b, v2.16b, v3.16b, #8
	ext	v30.16b, v30.16b, v30.16b, #15
	ext	v4.8b, v5.8b, v6.8b, #3
	rev64	v1.16b, v2.16b
	rev64	v1.8h, v2.8h
	rev64	v1.4s, v2.4s
	rev64	v1.2s, v2.2s
	rev32	v7.16b, v8.16b
	rev32	v7.8h, v8.8h
	rev16	v9.16b, v10.16b
	mvn	v11.16b, v12.16b
	not	v11.8b, v12.8b
	bsl	v29.16b, v1.16b, v2.16b
	bit	v3.16b, v4.16b, v5.16b
	bif	v6.16b, v7.16b, v8.16b
	sqxtn	v1.2s, v29.2d
	sqxtn	v1.4h, v2.4s
	uqxtn	v1.8b, v2.8h
	fcvtl	v1.2d, v2.2s
	fcvtn	v3.2s, v4.2d
	fcvtl	v1.4s, v2.4h
	fcvtn	v3.4h, v4.4s
	sxtl	v1.8h, v2.8b
	uxtl	v1.2d, v2.2s
	xtn	v1.8b, v2.8h
	dup	v1.4s, v2.s[0]
	dup	v1.2d, x17
	dup	v1.16b, w3
	smov	x1, v2.b[0]
	smov	x1, v2.h[0]
	fmov	w1, s2
	fmov	x1, d2
	cmhi	v1.2d, v2.2d, v3.2d
	cmgt	v1.16b, v2.16b, v3.16b
	fcmge	v1.2d, v2.2d, v3.2d
	scvtf	v1.2d, v1.2d
	fcvtzs	v29.2d, v3.2d
	shl	v1.4s, v2.4s, #31
	ushr	v1.2d, v2.2d, #63
	sshr	v1.16b, v2.16b, #7
	ldr	q1, [x0]
	stur	q1, [x0, #3]
	str	h1, [x0, x1]
	ret
