	.file 1 "dir/a.c"
	.file 2 "/usr/include/b.h"
	.text
	.balign 16
	.globl f
	.type f, @function
f:	.cfi_startproc
	.cfi_personality 0x9b, DW.ref.__gxx_personality_v0
	.cfi_lsda 0x1b, .Llsda
	.loc 1 3
	hint #34
	str q8, [sp, -16]!
	stp x19, x20, [sp, -16]!
	stp x29, x30, [sp, -32]!
	mov x29, sp
	.cfi_def_cfa x29, 64
	.cfi_offset x29, -64
	.cfi_offset x30, -56
	.cfi_offset 19, -32
	.cfi_offset x20, -24
	.cfi_offset d8, -16
	.loc 1 5 9
	cbz x0, .Lout
	.cfi_remember_state
	bl g
	.loc 2 200
	mov sp, x29
	ldp x29, x30, [sp], 32
	.cfi_restore x29
	.cfi_def_cfa sp, 32
	ret
	.cfi_restore_state
.Lout:	.loc 1 1000
	.skip 1200, 0
	brk #1000
	.cfi_endproc
	.size f, .-f
	.section .text.g,"axG",@progbits,g,comdat
	.weak g
	.type g, @function
g:	.cfi_startproc
	.loc 2 7
	ret
	.cfi_endproc
	.size g, .-g
	.section .gcc_except_table,"a",@progbits
	.balign 4
.Llsda:	.byte 0xff, 0xff, 1
	.uleb128 .Le-.Lb
.Lb:	.uleb128 0, 4, 0, 0
.Le:
	.section .note.GNU-stack,"",@progbits
