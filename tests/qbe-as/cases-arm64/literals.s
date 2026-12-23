	.text
	.globl g
f:	ldr x0, =5
	ldr w1, =5
	ldr x2, =0x123456789abcdef0
	ldr x3, =5
	ldr x4, =-1
	ldr x5, =0x7fffffffffffffff
	ldr w6, =-1
	ldr x7, =g
	ldr x8, =g+8
	ldr x9, =undefined
	ldr x10, =g
	ldr d0, =undefined
	ldr s0, =0x3f800000
	ldrsw x1, =7
	ldr x11, 1f
	ldr x12, undefined
	ldr x13, g
	ldr w14, local
	ldr q1, local
	b g
	.ltorg
1:	nop
g:	ldr x0, =5
	ldr w1, =6
	ret
	.pool
	.ltorg
local:	ldr x0, =5
	ldr x0, =local
	.arch armv8-a+crc
	crc32w w0, w1, w2
	.arch_extension lse
	ldadd x0, x1, [x2]
	.balign 16
	ldr w0, =1
	.section .text.b,"ax",@progbits
	nop
	ldr w0, =2
	ldr x0, =3
	.section .text.c,"ax",@progbits
	ldr x0, =4
	nop
	nop
	.section .text.b
	nop
	.text
	nop
