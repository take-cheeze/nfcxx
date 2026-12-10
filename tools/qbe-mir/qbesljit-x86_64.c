/* qbesljit's x86-64 parts (included by qbesljit.c; the interface is described there, "target"): the tiering stub,
   tierhot with the vector registers kept, and the reading of sljit's prologue for the FDE. */

/* jmp *[rip+2], two bytes of padding, then the target (at +8) */
static void
qs_stub(unsigned char *p, void *to)
{
	static const unsigned char jmp[8] = {0xff, 0x25, 0x02, 0x00, 0x00, 0x00, 0x66, 0x90};
	memcpy(p, jmp, 8);
	memcpy(p + 8, &to, 8);
}

#if !defined(_WIN32)
/* x86-64 SysV: tierhot with the vector registers kept, so that the call needs no fsave (the floating point
   temporaries in registers stay put; the other scratch registers hold nothing there) */
static void tierhot(SHot *h);
__attribute__((visibility("hidden"), used)) void
qbesljit_tierhot(SHot *h)
{
	tierhot(h);
}

void qbesljit_hotsave(SHot *);
__asm__(".text\n"
        ".p2align 4\n"
        ".globl qbesljit_hotsave\n"
        ".hidden qbesljit_hotsave\n"
        ".type qbesljit_hotsave, @function\n"
        "qbesljit_hotsave:\n"
        ".cfi_startproc\n"
        "sub $264, %rsp\n"
        ".cfi_adjust_cfa_offset 264\n"
        "movdqu %xmm0, 0(%rsp)\n movdqu %xmm1, 16(%rsp)\n movdqu %xmm2, 32(%rsp)\n movdqu %xmm3, 48(%rsp)\n"
        "movdqu %xmm4, 64(%rsp)\n movdqu %xmm5, 80(%rsp)\n movdqu %xmm6, 96(%rsp)\n movdqu %xmm7, 112(%rsp)\n"
        "movdqu %xmm8, 128(%rsp)\n movdqu %xmm9, 144(%rsp)\n movdqu %xmm10, 160(%rsp)\n movdqu %xmm11, 176(%rsp)\n"
        "movdqu %xmm12, 192(%rsp)\n movdqu %xmm13, 208(%rsp)\n movdqu %xmm14, 224(%rsp)\n movdqu %xmm15, 240(%rsp)\n"
        "call qbesljit_tierhot\n"
        "movdqu 0(%rsp), %xmm0\n movdqu 16(%rsp), %xmm1\n movdqu 32(%rsp), %xmm2\n movdqu 48(%rsp), %xmm3\n"
        "movdqu 64(%rsp), %xmm4\n movdqu 80(%rsp), %xmm5\n movdqu 96(%rsp), %xmm6\n movdqu 112(%rsp), %xmm7\n"
        "movdqu 128(%rsp), %xmm8\n movdqu 144(%rsp), %xmm9\n movdqu 160(%rsp), %xmm10\n movdqu 176(%rsp), %xmm11\n"
        "movdqu 192(%rsp), %xmm12\n movdqu 208(%rsp), %xmm13\n movdqu 224(%rsp), %xmm14\n movdqu 240(%rsp), %xmm15\n"
        "add $264, %rsp\n"
        ".cfi_adjust_cfa_offset -264\n"
        "ret\n"
        ".cfi_endproc\n"
        ".size qbesljit_hotsave, .-qbesljit_hotsave\n");
#define HOTCALL qbesljit_hotsave
#endif

/* the CIE: CFA = rsp + 8, the return address (16) at CFA - 8 */
static const unsigned char qs_cie[] = {0x0c, 7, 8, 0x80 | 16, 1};
enum { QS_RA = 16, QS_SP = 7 };

static const unsigned char dwreg[16] = {0, 2, 1, 3, 7, 6, 4, 5, 8, 9, 10, 11, 12, 13, 14, 15};

/* sljit's prologue on x86-64 SysV: it pushes the callee-saved registers it uses and then subtracts the frame's size
   from rsp; rsp then stays put until the epilogue (stack arguments are written into the frame, not pushed) */
static int
qs_prologue(const unsigned char *p, size_t len, Prologue *g)
{
	size_t i = 0;
	int npush = 0;
	int64_t sub = 0;

	g->nsaved = 0;
	if (len >= 4 && memcmp(p, "\xf3\x0f\x1e\xfa", 4) == 0)   /* endbr64 */
		i = 4;
	for (; i + 1 < len && npush < 16; npush++) {
		int r;
		if (p[i] == 0x41 && (p[i+1] & 0xf8) == 0x50) {
			r = 8 + (p[i+1] & 7);
			i += 2;
		} else if ((p[i] & 0xf8) == 0x50) {
			r = p[i] & 7;
			i += 1;
		} else
			break;
		g->dw[g->nsaved] = dwreg[r];
		g->off[g->nsaved++] = 16 + 8 * (int64_t)npush;
	}
	/* the parameters moved to saved registers (register to register: mov with mod 3, perhaps a REX prefix) */
	for (;;) {
		size_t j = i + (i < len && (p[i] & 0xf0) == 0x40);
		if (j + 1 < len && (p[j] == 0x89 || p[j] == 0x8b) && (p[j+1] & 0xc0) == 0xc0)
			i = j + 2;
		else
			break;
	}
	if (i + 4 <= len && p[i] == 0x48 && p[i+1] == 0x83 && p[i+2] == 0xec) {
		sub = (int8_t)p[i+3];
		i += 4;
	} else if (i + 7 <= len && p[i] == 0x48 && p[i+1] == 0x81 && p[i+2] == 0xec) {
		int32_t v;
		memcpy(&v, p + i + 3, 4);
		sub = v;
		i += 7;
	}
	g->len = i;
	g->cfa = 8 + 8 * (int64_t)npush + sub;
	g->nsp = 0;
	for (int r = 0; r < g->nsaved; r++)   /* (one row, at the prologue's end) */
		g->at[r] = i;
	return sub > 0 && i < 64;   /* (the frame is never empty: there is always a sub) */
}
