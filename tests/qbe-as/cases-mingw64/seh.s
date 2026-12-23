	.file	"seh.c"
	.text
	.globl	f
	.def	f;	.scl	2;	.type	32;	.endef
	.seh_proc	f
f:
	pushq	%rbp
	.seh_pushreg	%rbp
	pushq	%rbx
	.seh_pushreg	%rbx
	subq	$56, %rsp
	.seh_stackalloc	56
	leaq	48(%rsp), %rbp
	.seh_setframe	%rbp, 48
	movaps	%xmm6, -16(%rbp)
	.seh_savexmm	%xmm6, 32
	.seh_endprologue
	cmpnlesd	%xmm1, %xmm0
.LEHB0:
	call	g
.LEHE0:
	jmp	*table(,%rax,8)
.L3:	movaps	-16(%rbp), %xmm6
	addq	$56, %rsp
	popq	%rbx
	popq	%rbp
	ret
	.seh_handler	__gxx_personality_seh0, @unwind, @except
	.seh_handlerdata
.LLSDA0:
	.byte	0xff, 0xff, 0x1
	.uleb128 .LLSDACSE0-.LLSDACSB0
.LLSDACSB0:
	.uleb128 .LEHB0-f
	.uleb128 .LEHE0-.LEHB0
	.uleb128 .L3-f
	.uleb128 0
.LLSDACSE0:
	.balign 4
	.long	cell-.
	.text
	.seh_endproc
	.section .text$inline,"x"
	.linkonce discard
	.globl	inline
	.def	inline;	.scl	2;	.type	32;	.endef
	.seh_proc	inline
inline:
	.seh_endprologue
	rex.W jmp	*__imp_h(%rip)
	.seh_endproc
	.section .rdata,"dr"
	.align 8
table:	.quad	.L3, f, inline
	.section .ctors,"w"
	.quad	start
	.text
	.def	start;	.scl	3;	.type	32;	.endef
start:	leaq	counter(%rip), %rax
	incl	shared(%rip)
	ret
	.data
cell:	.quad	_ZTIi
	.bss
	.align 16
counter: .space 20
	.lcomm	mine,12,8
	.comm	shared, 40, 5
	.ident	"nobody"
