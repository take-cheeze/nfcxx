# gathers: the index of the address is a vector register
.text
f:
	vpgatherdd %ymm15,(%r9,%ymm5,4),%ymm6
	vpgatherdd %xmm15,(%rax,%xmm9,4),%xmm12
	vpgatherdd %xmm5,4(%r12,%xmm4,4),%xmm0
	vpgatherdd %ymm2,(%r13,%ymm12,4),%ymm1
	vpgatherdd %ymm2,300(,%ymm3,4),%ymm1
	ret
