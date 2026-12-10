/* compiled by the host gcc for narrow_return_abi.c: char and short results with the rest of %eax not cleared, which
   the System V ABI allows (the caller may read the low 8 or 16 bits only) */
__attribute__((naked)) unsigned char g_u8(void) { __asm__("movl $0xabcdef05, %eax\n\tret"); }
__attribute__((naked)) signed char g_s8(void) { __asm__("movl $0x123456fe, %eax\n\tret"); }
__attribute__((naked)) unsigned short g_u16(void) { __asm__("movl $0xabcd0007, %eax\n\tret"); }
__attribute__((naked)) short g_s16(void) { __asm__("movl $0x1234fffd, %eax\n\tret"); }
__attribute__((naked)) _Bool g_bool(void) { __asm__("movl $0x12345600, %eax\n\tret"); }
