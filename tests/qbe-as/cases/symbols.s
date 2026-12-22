	.text
	.globl f
	.type f, @function
f:	ret
	.size f, .-f
	.globl alias
	.set alias, f
	.weak walias
	walias = f
	.type fi, @gnu_indirect_function
	.globl fi
fi:	lea f(%rip), %rax
	ret
	call fi
	call fi@PLT
	jmp alias
	call alias
	call walias
	lea alias(%rip), %rax
	mov alias@GOTPCREL(%rip), %rax
	call *foo@GOTPCREL(%rip)
	jmp *foo@GOTPCREL(%rip)
	mov foo@GOTPCREL(%rip), %eax
	cmp foo@GOTPCREL(%rip), %r8
	push foo@GOTPCREL(%rip)
	cmovne foo@GOTPCREL(%rip), %r8
	test %r8, foo@GOTPCREL(%rip)
	.comm c1,16,8
	.local lc
	.comm lc,24,16
	.local lc2
	.comm lc2,3,1
	lea c1(%rip), %rax
	lea lc(%rip), %rax
	mov lc2(%rip), %al
	.section .tdata,"awT",@progbits
	.globl tv
	.align 8
tv:	.quad 5
ltv:	.long 7
	.section .tbss,"awT",@nobits
tb:	.zero 4
	.text
	mov %fs:tv@tpoff, %eax
	mov %fs:ltv@tpoff, %eax
	mov tb@gottpoff(%rip), %rax
	add %fs:0, %rax
	mov %fs:tb@tpoff+4, %eax
	data16
	lea tv@tlsgd(%rip), %rdi
	.value 0x6666
	rex64
	call __tls_get_addr@PLT
	lea tb@tlsld(%rip), %rdi
	call __tls_get_addr@PLT
	lea tb@dtpoff(%rax), %rax
	.data
	.quad f, f+4, .Ld, .Ld-f2, 5
	.long .Ld-., f-.
	.byte 1,2,-1
	.short 0x1234
	.ascii "a\tb\0\101"
	.asciz "q", "r"
	.string "s"
	.balign 8
.Ld:	.quad .Ld
f2:	.quad ltv@dtpoff, tv@tpoff
	.section .init_array,"aw",@init_array
	.quad f
	.section .text._Z1x,"axG",@progbits,_Z1x,comdat
	.weak _Z1x
_Z1x:	ret
	.section .rodata._Z1x,"aG",@progbits,_Z1x,comdat
rx:	.long 1
	.section .rodata.str1.1,"aMS",@progbits,1
.LC0:	.string "hello"
	.section .rodata.cst8,"aM",@progbits,8
.LC1:	.quad 1
	.text
	lea .LC0(%rip), %rax
	movsd .LC1(%rip), %xmm0
	lea rx(%rip), %rax
	.section .note.GNU-stack,"",@progbits
