.text
.globl leanf_6_ub
leanf_6_ub:
	cmpq $1000, (%rsi)
	setl %al
	movzbl %al, %eax
	movq %rax, (%rdi)
	movl $1, %eax
	retq
.type leanf_6_ub, @function
.size leanf_6_ub, .-leanf_6_ub
