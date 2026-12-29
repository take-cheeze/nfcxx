/* newlib's start-up code leaves tp alone, and Linux's user mode does not set it either: a copy of the thread-local segment for the one
 * thread, found by the program's own headers (rv32-cc.rb). */
#include <string.h>

extern const unsigned char __executable_start[];

__attribute__((constructor(101))) static void set_tp(void)
{
	static unsigned char block[1 << 16] __attribute__((aligned(64)));
	const unsigned char *h = __executable_start;
	unsigned off, type, vaddr, filesz;
	unsigned short num, i;
	memcpy(&off, h + 28, 4), memcpy(&num, h + 44, 2);
	for (i = 0; i < num; i++) {
		memcpy(&type, h + off + 32 * i, 4);
		if (type != 7) /* PT_TLS */
			continue;
		memcpy(&vaddr, h + off + 32 * i + 8, 4), memcpy(&filesz, h + off + 32 * i + 16, 4);
		memcpy(block, (const void *)vaddr, filesz);
		__asm__ volatile("mv tp, %0" : : "r"(block));
	}
}

/* (xPack's newlib leaves the system's part of getentropy to the program, and libstdc++ asks for it: std::random_device) */
__attribute__((weak)) int _getentropy(void *buf, size_t n)
{
	(void)buf, (void)n;
	return -1;
}
