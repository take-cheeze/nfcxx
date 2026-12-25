# The same line in 32-bit and in 16-bit code: its bytes are not found by its text alone (cases/repeated.s).
	.text
	xorl %eax, %eax
	xorl %eax, %eax
	.code16gcc
	xorl %eax, %eax
	xorl %eax, %eax
	.code32
	xorl %eax, %eax
