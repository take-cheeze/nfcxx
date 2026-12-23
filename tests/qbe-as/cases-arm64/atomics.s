	.arch armv8.1-a
	ldadd w0, w1, [x2]
	ldaddal x0, xzr, [sp]
	swpab w0, w1, [x2]
	ldclrlh w3, w4, [x5]
	stset x1, [x2]
	steorlb w1, [x2]
	casal x0, x1, [x2]
	cash w0, w1, [x2]
	caspl x0, x1, x2, x3, [x4]
	ldaxp x0, x1, [x2]
	stlxp w3, x0, x1, [x2]
	crc32cx w0, w1, x2
	crc32b w0, w1, w2
	ld1 {v0.16b}, [x1], #16
	ld1 {v0.4s-v3.4s}, [x1], x2
	st4 {v4.8b, v5.8b, v6.8b, v7.8b}, [sp]
	ld2 {v1.h, v2.h}[5], [x3]
	st1 {v1.d}[1], [x3], #8
	ld3r {v31.2d, v0.2d, v1.2d}, [x3]
	dc zva, x0
	dc civac, x1
	ic ivau, x2
	mrs x0, dczid_el0
	mrs x0, midr_el1
	msr s3_3_c13_c0_2, x1
	prfm pldl1keep, [x0, #64]
	prfm pstl2strm, [x0, x1, lsl #3]
	prfum pldl1keep, [x0, #-8]
