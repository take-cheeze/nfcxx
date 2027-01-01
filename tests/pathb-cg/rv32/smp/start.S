# The harts of qemu's virt machine (smp.cpp): each has a stack and a thread-local block of its own, and calls hart_main(mhartid).
# Hart 0 clears .bss and runs the constructors first.
	.option arch, +zicsr
	.section .text.start, "ax"
	.globl _start
_start:
	csrr s0, mhartid
	.option push
	.option norelax
	la gp, __global_pointer$
	.option pop
	la sp, __stacks
	addi t0, s0, 1
	slli t0, t0, 14          # 16 KiB a hart
	add sp, sp, t0
	la tp, __tls_blocks      # tp: the start of the hart's block (local-exec: offsets from it)
	slli t0, s0, 8           # 256 bytes a hart (smp.ld asserts that they are enough)
	add tp, tp, t0
	la t1, __tdata_start     # the initialized part; the rest of the block is zero, as memory is here
	la t2, __tdata_end
	mv t3, tp
1:	bgeu t1, t2, 2f
	lw t4, 0(t1)
	sw t4, 0(t3)
	addi t1, t1, 4
	addi t3, t3, 4
	j 1b
2:	bnez s0, 5f
	la t1, __bss_start
	la t2, __bss_end
3:	bgeu t1, t2, 4f
	sw zero, 0(t1)
	addi t1, t1, 4
	j 3b
4:	la s1, __init_array_start
	la s2, __init_array_end
6:	bgeu s1, s2, 7f
	lw t0, 0(s1)
	jalr t0
	addi s1, s1, 4
	j 6b
7:	la t0, __started
	fence rw, w
	li t1, 1
	sw t1, 0(t0)
	j 8f
5:	la t0, __started
9:	lw t1, 0(t0)
	fence r, rw
	beqz t1, 9b
8:	mv a0, s0
	call hart_main
	j .

	.data
	.align 2
__started:
	.word 0
