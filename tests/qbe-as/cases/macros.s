# macros over registers and labels
.macro save regs:vararg
	.irp r, \regs
	pushq %\r
	.endr
.endm
.macro load dst, src, off=0
	movq \off(\src), \dst
.endm
	.text
f:
	save rbx, rbp, r12
	load %rax, %rsp
	load %rcx, src=%rdx, off=8
	load off=16 dst=%rsi src=%rdi
.macro loop n
	movl $\n, %ecx
1:	decl %ecx
.Lagain\@:
	jne 1b
	jmp .Lagain\@
.endm
	loop 3
	loop 100
	.rept 40
	nop
	jmp f
	.endr
s:	nop
	ret
e:	addl $(e - s), %eax
	.if e - s == 2
	.skip 3 - (e - s), 0x90
	.endif
	.data
a:	.long 1, 2, 3
b:
	.fill (b - a) / 4, 1, 5
