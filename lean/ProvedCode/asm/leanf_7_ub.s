.text
.globl leanf_7_ub
leanf_7_ub:
	pushq %rbp
	movq %rsp, %rbp
	movq (%rsi), %rax
	addq 8(%rsi), %rax
	testq %rax, %rax
	jl leanf_7_ub__b0
	cmpq $1000, %rax
	jge leanf_7_ub__b1
	cmpq $1000, %rax
	jge leanf_7_ub__b2
	movq %rax, (%rdi)
	movl $1, %eax
	movq %rbp, %rsp
	popq %rbp
	retq
leanf_7_ub__b1:
	movq $1000, (%rdi)
	movl $1, %eax
	movq %rbp, %rsp
	popq %rbp
	retq
leanf_7_ub__b0:
	xorl %eax, %eax
	movq %rbp, %rsp
	popq %rbp
	retq
leanf_7_ub__b2:
	callq abort
.type leanf_7_ub, @function
.size leanf_7_ub, .-leanf_7_ub
