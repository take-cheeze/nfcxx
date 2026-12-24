# unwind tables, whose distances a linker may shorten: one of each size, an LSDA, and differences as LEB128
.text
f:
	.cfi_startproc
	.cfi_personality 0x9b, DW.ref.__gxx_personality_v0
	.cfi_lsda 0x1b, .LL
	addi	sp, sp, -32
	.cfi_def_cfa_offset 32
	sd	ra, 8(sp)
	fsd	fs0, 16(sp)
	.cfi_offset ra, -24
	.cfi_offset fs0, -16
.Lb0:
	call	foo
.Le0:
	.cfi_remember_state
	addi	sp, sp, 32
	.cfi_def_cfa_offset 0
	ret
	.cfi_restore_state
.Lp0:
	ebreak
	.cfi_endproc
	.size f, .-f
	.section .gcc_except_table,"a",@progbits
	.p2align 2
.LL:
	.byte 0xff
	.byte 0xff
	.byte 1
	.uleb128 .Le-.Lc
.Lc:
	.uleb128 .Lb0-f
	.uleb128 .Le0-.Lb0
	.uleb128 .Lp0-f
	.uleb128 0
.Le:
	.text
g:
	.cfi_startproc
	ret
	.cfi_endproc
	.text
h:
	.cfi_startproc
	.cfi_undefined 5
	addi sp, sp, -64
	.cfi_def_cfa_offset 64
	sd ra, 8(sp)
	.cfi_offset ra, -56
.La:
	beqz a0, .Lb
	nop
	.cfi_offset s1, -48
	call g
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	add a0, a1, a2
	.cfi_offset s2, -40
	call g
	.rept 300
	add a0, a1, a2
	.endr
	.cfi_remember_state
	call g
	.rept 20000
	add a0, a1, a2
	.endr
.Lb:
	.cfi_restore_state
	ret
	.cfi_endproc
	.size h, .-h
	.section .x,"a"
	.uleb128 .La-h
	.uleb128 5
.Lx:
	.uleb128 .Ly-.Lx
	.uleb128 .Lb-h
.Ly:
	.4byte .Lb-h
	.byte .La-h
	.text
i:
	la.tls.ie a0, x
	la.tls.ie t0, y
	ret
	.section .tdata,"awT"
y:	.word 4
