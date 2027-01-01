# the zmm instructions of pathb-cg's loops with 64-bit lanes (-Yz)
.text
f:
	vpaddq %zmm1, %zmm2, %zmm3
	vpsubq 64(%rax), %zmm2, %zmm12
	vpandq %zmm1, %zmm2, %zmm3
	vporq %zmm9, %zmm2, %zmm3
	vpxorq %zmm9, %zmm10, %zmm11
	vpandnq %zmm1, %zmm2, %zmm3
	vpmullq %zmm1, %zmm2, %zmm3
	vpmuldq %zmm1, %zmm2, %zmm3
	vpmuludq -8(%rbp), %zmm2, %zmm3
	vpsllq $5, %zmm2, %zmm3
	vpsrlq $28, %zmm2, %zmm13
	vpsraq $32, %zmm2, %zmm3
	vpmovsxdq %ymm4, %zmm5
	vpmovzxdq %ymm14, %zmm15
	vpmovqd %zmm5, %ymm4
	vpmovqd %zmm15, %ymm9
	vmovups %zmm1, -128(%rbp)
	vmovups 64(%rsp), %zmm8
	vmovaps %zmm8, %zmm1
	vmovaps %zmm12, %zmm14
	vmovd %eax, %xmm2
	vpbroadcastq %xmm2, %zmm3
	vpbroadcastd %xmm12, %zmm3
	vbroadcasti32x4 16(%rsi), %zmm3
	vbroadcasti32x4 .Lc(%rip), %zmm11
	ret
.section .rodata
.p2align 4
.Lc:
	.quad 1, 2
