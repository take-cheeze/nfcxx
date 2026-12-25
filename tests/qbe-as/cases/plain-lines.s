# Lines that start as an instruction's does (a tab, small letters): assignments, labels, a second statement, a comment.
	.text
	movq %rax, %rcx
	movq %rax, %rcx
	ret
	ret
foo = 5
	bar = 6
	movl $foo, %eax
	movl $bar, %eax
lab:	ret
	lab2: ret
	.byte 1
	nop;nop
	nop # x
	nop
