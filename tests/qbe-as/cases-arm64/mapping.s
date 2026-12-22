// $x and $d: where the kind of contents changes, and which of them gas drops
	.text
	.balign 16
	nop
	.word 5
	.quad 7, relocs
	nop
	.skip 8
	.ascii "abcd"
	.balign 8
	.section .text.empty,"ax"
	.balign 16
	.section .text.tail,"ax"
	ret
	.word 1
	.balign 32
	.section .a,"a"
	.int 1
	.section .b,"a"
	.balign 4
	.int 1
	.section .c,"aw"
	.byte 1
	.balign 4
	.string "a"
	.balign 4
	.section .d,"aw"
	.fill 3,1,0
	.section .e,"aw"
	.balign 1
	.byte 1
	.p2align 0
	.zero 0
	.section .f,"aw",@nobits
	.balign 16
	.zero 5
	.section .g,"a"
	.ascii "abc"
	.uleb128 3
	.uleb128 .L2-.L1
.L1:	.byte 1
.L2:
	.data
	.balign 4
	.int 1
	mov x0, x1
	.int 2
	/* .word is 4 bytes, .hword 2, .align a power of 2 */
	.word 1
	.hword 2
	.align 3
	.xword 3
	.local lcom1
	.comm lcom1,9,1
	.local lcom2
	.comm lcom2,19,8
	.bss
	.align 4
bss:
