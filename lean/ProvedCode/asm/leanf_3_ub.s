.text
.globl leanf_3_ub
leanf_3_ub:
	pushq %rbp
	movq %rsp, %rbp
	movq (%rsi), %rax
	movq 8(%rsi), %rcx
	addq %rcx, %rax
	testq %rax, %rax
	jl leanf_3_ub__xbb344
	cmpq $1000, %rax
	jge leanf_3_ub__xbb342
	cmpq $1000, %rax
	jge leanf_3_ub__xbb341
	movq %rax, (%rdi)
	movl $1, %eax
	movq %rbp, %rsp
	popq %rbp
	retq
leanf_3_ub__xbb342:
	movq $1000, (%rdi)
	movl $1, %eax
	movq %rbp, %rsp
	popq %rbp
	retq
leanf_3_ub__xbb344:
	xorl %eax, %eax
	movq %rbp, %rsp
	popq %rbp
	retq
leanf_3_ub__xbb341:
	callq abort
.type leanf_3_ub, @function
.size leanf_3_ub, .-leanf_3_ub
