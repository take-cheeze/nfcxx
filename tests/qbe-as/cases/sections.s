	.file "a.c"
	.weak u1
	.hidden u2
	.globl u3
	.type u4, @object
	.section .text.f,"axG",@progbits,f,comdat
	.weak f
	.p2align 4,,15
f:	jmp f
	call f
	.section .text.g,"axG",@progbits,"sig x",comdat
g:	ret
	.section .foo,"aw"
	.quad g, f
	.section .bar,"aw",@nobits
	.zero 100
	.section .data.rel.ro.local,"aw"
	.quad g+1
	.text
	.set c, 5
	.globl gc
	.set gc, 77
	mov $c, %eax
	mov $gc, %eax
	add $c, %rax
	.quad c, gc
	.set undefalias, undef
	call undefalias
	call undefalias@plt
	mov undefalias(%rip), %eax
	mov undefalias@gotpcrel(%rip), %rax
	.pushsection .altx,"a"
	.long 1f - .
	.popsection
1:	jmp 1b
	.uleb128 2f-1b
	jmp 3f
	.skip 200
2:	nop
3:	.sleb128 1b-2b
