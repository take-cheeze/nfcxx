	.arch armv8-a+sve
	mov x3, #0
	ptrue p0.s
	whilelo p1.s, x3, x2
1:	ld1w {z0.s}, p1/z, [x0, x3, lsl #2]
	ld1w {z1.s}, p1/z, [x1, #1, mul vl]
	movprfx z2, z0
	fmla z2.s, p1/m, z0.s, z1.s
	movprfx z3.s, p1/z, z0.s
	add z3.s, p1/m, z3.s, z1.s
	st1w {z2.s}, p1, [x0, x3, lsl #2]
	incw x3
	whilelo p1.s, x3, x2
	b.mi 1b
	faddv s0, p0, z2.s
	addvl sp, sp, #-1
	str z3, [sp]
	ldr p4, [sp, #3, mul vl]
	addvl sp, sp, #1
	ret
