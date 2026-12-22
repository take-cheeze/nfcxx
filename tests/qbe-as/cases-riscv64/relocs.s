# riscv64: what keeps a relocation (nearly all), the pairs of a difference, branches that need a jump, mapping symbols
	.text
	.globl g, gg
	.weak wk
	.type g, @function
	.int 1
g:
	nop
g2:
	.int g2-g
	.int 7
	.quad g2-g+4
l3:	.int g2-l3
	beqz a0, gg
	beqz a0, wk
	beqz a0, od
	bgt a0, a1, ext
	bltu a0, a1, ext+4
	bgez a0, g+4
gg:	nop
wk:	nop
	j gg+4
	.balign 16
	.int 5
	.balign 16
	.zero 8
	.ascii "abcd"
	.byte 1, 2, 3, 4
1:	lr.w a0, (a1)
	sc.w.rl a2, a0, 0(a1)
	bnez a2, 1b
	beqz a2, 1f
1:	jal 1b
	jal t0, far
	tail ext
	call ext@plt
	call g2+4
	lla a0, od+4
	lga a1, ext
	lw a0, od
	ld a0, od+8
	sw a0, od, t0
	fld fa0, od, t0
	fsd fa0, od, t1
	lui a0, %hi(od)
	addi a0, a0, %lo(od)
	lw a0, %lo(od+4)(a0)
	sw a0, %lo(od+4)(a0)
2:	auipc a0, %pcrel_hi(ext)
	ld a0, %pcrel_lo(2b)(a0)
	lui a0, %tprel_hi(t+4)
	add a0, a0, tp, %tprel_add(t+4)
	addi a0, a0, %tprel_lo(t+4)
	lw a1, %tprel_lo(t)(a0)
	.int ext-.
	.int od-g
	.short g2-g
	.byte g2-g, 0
	.size g, .-g
	bnez a0, g
	.zero 4100
	bnez a0, g
	beqz a1, far
	.zero 4080
far:	ret
	.balign 32
	.int 3
	.section .text.b, "axG", @progbits, b, comdat
	.weak b
b:	nop
	bnez a0, g
	.section .text.c, "ax"
	.int 3
	.section .text.d, "ax"
	.balign 8
	nop
	.int 9
	.section .text.e, "ax"
	.data
	.balign 8
od:	.int 1
	.int od-., g-od, ext-od, od-g, od2-od
	.quad ext, g2, g2-g, od, od2
	.word 5
	.half 1, 2
	.dword -1
	.align 3
od2:	.int .-od
	.section .rodata.s, "aMS", @progbits, 1
.Ls:	.string "abc"
ms:	.string "abc"
	.section .rodata
	.int .Ls, ms+1, .Ls-.
	.section .tdata, "awT", @progbits
t:	.int 1, 2
	.local lcom
	.comm lcom, 9, 8
	.comm com, 4, 4
	.bss
	.zero 3
