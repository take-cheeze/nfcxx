; what macOS's processors have without .arch
	.text
	.globl _f
_f:
	ldaddal	x1, x0, [x2]
	ldaddal	w1, wzr, [x2]
	ldaddalb	w1, w3, [sp]
	casal	x17, x2, [x3]
	casalh	w17, w2, [x3]
	swpal	x1, x2, [x3]
	ldarb	w1, [x0]
	stlrh	w1, [x0]
	ldaxr	x17, [x0]
	stlxr	w16, x17, [x0]
	crc32cb	w0, w1, w2
	ret
