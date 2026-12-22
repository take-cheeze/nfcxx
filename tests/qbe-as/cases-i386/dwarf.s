# i386: 4-byte addresses in the unwind and line tables
	.file 1 "dir/a.c"
	.file 2 "b.h"
	.text
	.globl f
	.type f, @function
f:
	.cfi_startproc
	.cfi_personality 0x9b, DW.ref.p
	.cfi_lsda 0x1b, tab
	.loc 1 3
	pushl %ebp
	.cfi_def_cfa_offset 8
	.cfi_offset %ebp, -8
	movl %esp, %ebp
	.cfi_def_cfa_register %ebp
	.loc 2 9 4
	pushl %ebx
	.cfi_offset %ebx, -12
	call u
	.loc 1 300
	popl %ebx
	.cfi_restore 3
	leave
	.cfi_def_cfa %esp, 4
	ret
	.cfi_endproc
	.size f, .-f
	.type e, @function
e:	.p2align 4,,1
	.size e, .-e
	.section .text.x, "ax", @progbits
	.type h, @function
h:	.cfi_startproc
	.loc 1 7
	subl $12, %esp
	.cfi_adjust_cfa_offset 12
	ret
	.cfi_endproc
	.size h, .-h
	.section .rodata
tab:	.byte 0xff, 0xff, 1, 0
	.uleb128 9
