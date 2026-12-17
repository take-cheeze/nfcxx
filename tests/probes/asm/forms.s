	.text
chain:                          # f1: five xors into %xmm0 -> a chain of 5 (a tree has depth 3)
	pxor	%xmm1, %xmm0
	pxor	%xmm2, %xmm0
	pxor	%xmm3, %xmm0
	pxor	%xmm4, %xmm0
	pxor	%xmm5, %xmm0
	ret
tree:                           # the same value as a tree: no chain of 4 or more
	pxor	%xmm3, %xmm2
	pxor	%xmm5, %xmm4
	pxor	%xmm1, %xmm0
	pxor	%xmm2, %xmm0
	pxor	%xmm4, %xmm0
	ret
merges:
	pxor	%xmm0, %xmm0            # zeroed
	cvtsi2sdl	%edi, %xmm0
	cvtsi2sdl	%edi, %xmm1     # open: no writer in the block
	addsd	%xmm2, %xmm3
	cvtsi2sdl	%esi, %xmm3     # chained to addsd
	movapd	%xmm2, %xmm4
	cvtsi2sdl	%esi, %xmm4     # renamed by a full move
	sqrtsd	%xmm5, %xmm5            # reads its own result: a true dependence, not counted
	ret
