.text
.balign 4
.globl _f
_f:
	.cfi_startproc
	.cfi_personality 155, ___gxx_personality_v0
	.cfi_lsda 16, Llsda0
	bl _f
	bl _g
	bl _ext
	b _g
	bl l_loc
	b.eq L9
	b L9
	adrp x0, _d@page
	add x0, x0, _d@pageoff
	ldr x1, [x0, _d@pageoff+8]
	adrp x0, _d@page+16
	adrp x0, _ext@gotpage
	ldr x0, [x0, _ext@gotpageoff]
	adrp x0, "Lfp0"@page
	ldr d0, [x0, "Lfp0"@pageoff]
	.cfi_def_cfa_offset 16
	stp x29,x30,[sp]
	ret
	.cfi_endproc
_g:
	.cfi_startproc
L9:	ret
	.cfi_endproc
l_loc:	ret
.section __TEXT,__literal8,8byte_literals
.p2align 3
Lfp0: .quad 5
Lfp1: .quad 6
.section __TEXT,__gcc_except_tab
Llsda0: .byte 255
	.long L9-_g
.data
	.byte 1
	.balign 8
_d: .quad _f, L9, _ext+4, Lx, _w, _d+8
Lx: .quad 1
	.long 7
.globl _al
.set _al, _d
.globl _w
.weak_definition _w
_w: .quad 0
.weak_reference _wr
	.quad _wr
.comm _com,40,4
.section __DATA,__mod_init_func,mod_init_funcs
.balign 8
.quad _f
