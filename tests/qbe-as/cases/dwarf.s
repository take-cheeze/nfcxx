	.file 1 "a.c"
	.file 2 "/x/b.c"
	.text
	.globl f
	.type f,@function
f:	.cfi_startproc
	.cfi_personality 0x9b, DW.ref.p
	.cfi_lsda 0x1b, .Ll
	.loc 1 1 1
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	.loc 1 20
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	jne f2
	.loc 2 300 5 is_stmt 0
	.skip 300, 0x90
	.cfi_remember_state
	.loc 1 5 discriminator 3
	leave
	.cfi_def_cfa %rsp, 8
	.cfi_restore %rbp
	ret
	.cfi_restore_state
f2:	leave
	ret
	.cfi_endproc
	.size f,.-f
	.section .text.k,"ax"
	.p2align 4
	.type k,@function
k:	.cfi_startproc
	.cfi_def_cfa 7, 8
	.loc 1 7
	sub $8, %rsp
	.cfi_adjust_cfa_offset 8
	call f
	add $8, %rsp
	.cfi_adjust_cfa_offset -8
	ret
	.cfi_endproc
	.size k,.-k
	.section .gcc_except_table,"a",@progbits
	.p2align 2
.Ll:	.byte 0xff,0xff,1
	.uleb128 .Lb-.La
.La:	.uleb128 f2-f
	.uleb128 f2-f
.Lb:
