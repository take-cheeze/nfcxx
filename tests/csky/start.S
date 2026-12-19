/* user-mode entry for qemu-cskyv2: newlib's crt0 uses privileged instructions */
	.text
	.align 2
	.global __start
	.type __start, @function
__start:
	bsr	__libc_init_array
	bsr	main
	bsr	exit
	.size __start, .-__start

	.global __csky_syscall
	.type __csky_syscall, @function
/* long __csky_syscall(long n, long a, long b, long c) */
__csky_syscall:
	subi	sp, 4
	st.w	r7, (sp, 0)
	mov	r7, r0
	mov	r0, r1
	mov	r1, r2
	mov	r2, r3
	trap	0
	ld.w	r7, (sp, 0)
	addi	sp, 4
	rts
	.size __csky_syscall, .-__csky_syscall
