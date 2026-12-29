.text
.globl leanf_3_ub
leanf_3_ub:
	pushq %rbp
	movq %rsp, %rbp
	movq (%rsi), %rax
	movq 8(%rsi), %rcx
	addq %rcx, %rax
	testq %rax, %rax
	jl leanf_3_ub__b0
	cmpq $1000, %rax
	jge leanf_3_ub__b1
	cmpq $1000, %rax
	jge leanf_3_ub__b2
	movq %rax, (%rdi)
	movl $1, %eax
	movq %rbp, %rsp
	popq %rbp
	retq
leanf_3_ub__b1:
	movq $1000, (%rdi)
	movl $1, %eax
	movq %rbp, %rsp
	popq %rbp
	retq
leanf_3_ub__b0:
	xorl %eax, %eax
	movq %rbp, %rsp
	popq %rbp
	retq
leanf_3_ub__b2:
	callq abort
.type leanf_3_ub, @function
.size leanf_3_ub, .-leanf_3_ub
