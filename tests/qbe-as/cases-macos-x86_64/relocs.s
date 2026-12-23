.text
.globl _f
_f:	callq _f
	callq _g
	jmp _g
	jmp _f
	jne _g
	jmp L1
	jmp _ext
L1:	movq _ext@GOTPCREL(%rip), %rax
	addq _ext@GOTPCREL(%rip), %rax
	callq *_ext@GOTPCREL(%rip)
	addsd Lfp0(%rip), %xmm0
	addsd "Lfp1"(%rip), %xmm0
	movl $1, _d(%rip)
	movl $1, _d+8(%rip)
	movb $1, _d+3(%rip)
	movw $1, Lt(%rip)
	movl $1, Lt(%rip)
	leaq Lt(%rip), %rcx
	leaq L1(%rip), %rcx
	leaq _g(%rip), %rcx
	movq _tl@TLVP(%rip), %rdi
	.balign 16
_g:	ret
.section __TEXT,__literal8,8byte_literals
.p2align 3
Lfp0: .quad 5
Lfp1: .quad 6
.data
Lt:	.quad 3
_d: .quad _f, L1, _ext+4, Lt, _d+8, Lfp1
.lcomm _lc,12,3
.zerofill __DATA,__bss,_zz,20,4
