.text
.globl leanf_10_ub
leanf_10_ub:
	movq (%rsi), %rax
	cmpq $1000, %rax
	setl %al
	movzbl %al, %eax
	movq %rax, (%rdi)
	movl $1, %eax
	retq
.type leanf_10_ub, @function
.size leanf_10_ub, .-leanf_10_ub
