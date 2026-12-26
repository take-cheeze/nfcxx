# The same line several times: its bytes are found by its text the second time, where they depend on nothing else. Lines that look alike
# and are not: a symbol whose value changes, a branch, the place, a comment or a second statement behind it. Bytes of data before
# an alignment's padding, one a line.
	.text
f:
	movq %rax, %rcx
	movq %rax, %rcx
	addl $1, 8(%rsp, %rdi, 4)
	addl $1, 8(%rsp, %rdi, 4)
	.set k, 1
	movl $k, %eax
	.set k, 2
	movl $k, %eax
	movl $k, %eax
	jmp 1f
	jmp 1f
1:	leaq g(%rip), %rax
	leaq g(%rip), %rax
	movl $., %eax
	movl $., %eax
	ret # the end
	ret ; ret
	ret
	ret
	lock
	addl $1, (%rax)
	lock
	addl $1, (%rax)
	rep movsb
	rep movsb
	.byte 1
	.balign 16
	movq %rax, %rcx
	.balign 16
	.byte 1
	.byte 255
	.byte 0
	.byte 07
	.byte 0x10
	.byte 12 , 13
	.byte 256 - 1
	.byte -1
	.data
g:
	.byte 115
	.byte 115
	.bss
	.byte 0
	.text
# A jump or a call to a label, several times each; and what looks like one
h:
	jmp h
	jmp h
	jne 3f
	jne h
	jne later
	jmp later
	callq h
	callq h
	callq later@PLT
	callq later
	call later
	call later
	jmp *%rax
	jmp *%rax
	pushq h
	pushq h
	jmp h+4
	jmp h
3:	jmp 3b
	jmp .
	jmp .
later:
	ret
