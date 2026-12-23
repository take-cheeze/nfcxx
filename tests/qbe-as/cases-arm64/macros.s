// macros over registers and labels
.macro save a, b, at
	stp	\a, \b, [sp, #\at]	// a comment
.endm
.macro addr reg, sym
	adrp	\reg, \sym
	add	\reg, \reg, :lo12:\sym
.endm
	.text
f:
	save x29, x30, 16
	addr x0, f
	.irp n, 0, 1, 2
	add v\n\().4s, v\n\().4s, v\n\().4s
	mov w\n, #\n
	.endr
	.if 1
	cbz x0, 1f
	.endif
1:	ret
# a comment
	.data
a:	.long 1, 2, 3
b:
	.fill (b - a) / 4, 1, 5
