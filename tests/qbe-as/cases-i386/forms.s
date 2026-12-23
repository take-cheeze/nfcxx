# i386: the short forms x86-64 does not have, addresses without a register, and what a symbol becomes
	.text
	.globl g
	.weak w
	.type g, @function
g:
	incl %eax
	decw %cx
	incb %cl
	incl (%eax)
	movl dd, %eax
	movl %eax, dd
	movb dd, %al
	movw %ax, dd+2
	movl dd, %ecx
	movl %gs:0, %eax
	movl 4(,%eax), %ecx
	movl 0xfffffffc(%ebp), %ecx
	movl 0xc0000000, %ecx
	xchgl %eax, %eax
	pushl $dd
	pushl $-5
	pushl $1000
	pushl dd
	popl 4(%esp)
	leal dd+4, %edx
	leal (%eax,%ebp,8), %edx
	pushal
	popal
	pushfl
	popfl
	leavel
	call g
	call l
	call u
	calll u@PLT
	call w
	call *u
	jmp *u(,%eax,4)
	jmp u
	jmp g
	jz u
	jnz l
	movl $ms, %eax
	movl $ms+1, %eax
	movl ms+1(%eax), %ecx
	call ms
	jmp ms+1
	cvtsi2sdl dd, %xmm0
	movq dd, %xmm1
	fildll dd
	.p2align 6
l:	ret
	.p2align 5
	ret
	.p2align 3
	.size g, .-g
	.data
	.balign 4
	.long 1
dd:	.long l, g, u, ms, ms+2, g-dd
	.long dd-., u-., ms-.
	.short dd
	.byte dd
	.quad -1
	.section .rodata.s, "aMS", @progbits, 1
ms:	.string "abc"
	.section .init_array, "aw"
	.long g
	.section .text.c, "axG", @progbits, c, comdat
	.weak c
c:	nop
	jmp l
	.long c
	.local lcom
	.comm lcom, 8, 4
	.comm com, 8, 4
