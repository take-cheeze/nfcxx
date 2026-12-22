# riscv64: how a constant is made, and the forms with one
	.text
	li a0, 0
	li a0, 2047
	li a0, -2048
	li a0, 2048
	li a0, -2049
	li a0, 4096
	li a0, 0x7ffff800
	li a0, 0x7fffffff
	li a0, -0x80000000
	li a0, 0x80000000
	li a0, 0xffffffff
	li a0, 0x100000000
	li a0, 0x123456789abcdef
	li a0, -0x123456789abcdef
	li a0, 0x8000000000000000
	li a0, 0xffffffffffffffff
	li a0, 0x7fffffffffffffff
	li a0, 0xfff800
	li a0, 0xfffffffff800
	li a0, 0x800000000800
	add sp, sp, -2048
	addw a0, a1, 7
	and a0, a1, -1
	sll a0, a1, 63
	sraiw a0, a1, 31
	srl a0, a1, 0
	sltu a0, a1, 1
	lui a0, 0xfffff
	auipc a0, 0
	lw a0, 2047(sp)
	lw a0, (sp)
	sd a0, -2048(fp)
	jalr a0
	jalr t0, a0
	jalr t0, a0, 4
	jalr t0, -4(a0)
	jr a0
	sext.b a0, a1
	sext.h a0, a1
	zext.b a0, a1
	zext.h a0, a1
	zext.w a0, a1
	fence
	fence rw, w
	fence.tso
	csrr a0, fcsr
	csrw 0x300, a0
	csrrwi zero, frm, 1
	fcvt.w.s a0, fa0
	fcvt.w.s a0, fa0, rtz
	fcvt.d.w fa0, a0
	fcvt.d.l fa0, a0
	fcvt.s.d ft11, fs11, rup
	fcvt.d.s fa0, fa1
	fmadd.d fa0, fa1, fa2, fa3
	fnmadd.s fa0, fa1, fa2, fa3, rne
	fsqrt.d ft8, ft7
	fmv.s fs0, fs1
	fge.d a0, fa0, fa1
