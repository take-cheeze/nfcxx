/* qbesljit on x86-64 SysV (qbesljit-arch.h; docs/notes/qbe-mir.md, "sljit tier"): calls and parameters classified as
   QBE's amd64/sysv.c does, the raw instructions that load and store the argument registers and call through r11, the
   prologue sljit writes (pushes, then a sub of rsp), the tier-up stub (jmp *[rip+2]) and tierhot with the vector
   registers kept. */

#include <stdint.h>
#include <string.h>

#include "sljitLir.h"
#include "mir.h"
#include "mir-gen.h"
#include "all.h"
#include "qbesljit-arch.h"

const int qsl_hidreg = 0;   /* the hidden result pointer: the first integer argument register */
/* (not called: SLJIT_LOCALS_OFFSET is 0) */

void
qsl_spadj(struct sljit_compiler *c, sljit_sw d)
{
	(void)c, (void)d;
}
const int qsl_abi = 1, qsl_nint = 6, qsl_nfp = 8, qsl_valist = 1, qsl_vafn = 1;

#define A_INT 0      /* argument register index: 0..5 rdi rsi rdx rcx r8 r9, 6..13 xmm0..xmm7 */
#define A_SSE 6

/* the places of a call's arguments or a function's parameters, as QBE's amd64/sysv.c argsclass */
void
qsl_classify(Ins *a0, Ins *a1, int retmem, Loc *loc, sljit_sw *stk, int *nsse, int *va, int *ngp, sljit_sw *stkused)
{
	int gp = retmem, fp = 0;
	sljit_sw off = 0;

	*va = 0;
	for (Ins *a = a0; a < a1; a++) {
		Loc *l = &loc[a - a0];
		int op = ispar(a->op) ? a->op - Opar + Oarg : a->op;
		memset(l, 0, sizeof *l);
		switch (op) {
		case Oargv:
			*va = 1;
			l->stk = -1;   /* (nothing) */
			continue;
		case Oarge:   /* (through this thread's env cell) */
			l->stk = -1;
			continue;
		case Oargc: {
			int inmem = qsl_aggclass(l, a->arg[0].val), ng = 0, nf = 0;
			if (!inmem) {
				for (int n = 0; n < l->ncls; n++)
					l->cls[n] == Kd ? nf++ : ng++;
				if (gp + ng <= 6 && fp + nf <= 8) {
					for (int n = 0; n < l->ncls; n++)
						l->reg[n] = l->cls[n] == Kd ? A_SSE + fp++ : A_INT + gp++;
					continue;
				}
			}
			l->stk = 1;
			if (l->align >= 16)
				off = (off + 15) & -16;
			l->off = off;
			off += (sljit_sw)((l->size + (l->align > 8 ? l->align : 8) - 1) & -(l->align > 8 ? l->align : 8));
			continue;
		}
		default:
			l->ncls = 1;
			l->cls[0] = a->cls;
			if (a->cls == Ks || a->cls == Kd ? fp < 8 : gp < 6) {
				l->reg[0] = a->cls == Ks || a->cls == Kd ? A_SSE + fp++ : A_INT + gp++;
				continue;
			}
			l->stk = 1;
			l->off = off;
			off += 8;
		}
	}
	*stk = (off + 15) & -16;
	*nsse = fp;
	*ngp = gp;
	*stkused = off;
}

/* ---- raw x86-64 instructions: the argument registers to and from the frame, al, the call ---- */

static const unsigned char areg[6] = {7, 6, 2, 1, 8, 9};   /* rdi rsi rdx rcx r8 r9 */

/* mov [rsp + off], r64 (load: mov r64, [rsp + off]); r a machine register */
static void
xmov(struct sljit_compiler *C, int load, int r, sljit_sw off)
{
	unsigned char b[8] = {0x48 | (r >= 8 ? 4 : 0), load ? 0x8b : 0x89, 0x84 | (r & 7) << 3, 0x24};
	int32_t d = (int32_t)off;
	memcpy(b + 4, &d, 4);
	sljit_emit_op_custom(C, b, 8);
}

/* movsd [rsp + off], xmm (load: movsd xmm, [rsp + off]) */
static void
xmovsd(struct sljit_compiler *C, int load, int x, sljit_sw off)
{
	unsigned char b[9];
	int n = 0;
	int32_t d = (int32_t)off;
	b[n++] = 0xf2;
	if (x >= 8)
		b[n++] = 0x44;
	b[n++] = 0x0f;
	b[n++] = load ? 0x10 : 0x11;
	b[n++] = 0x84 | (x & 7) << 3;
	b[n++] = 0x24;
	memcpy(b + n, &d, 4);
	sljit_emit_op_custom(C, b, n + 4);
}

void
qsl_argreg(struct sljit_compiler *C, int load, int a, int k, sljit_sw off)
{
	(void)k;
	if (a >= A_SSE)
		xmovsd(C, load, a - A_SSE, off);
	else
		xmov(C, load, areg[a], off);
}

/* the result registers: rax, rdx; xmm0, xmm1 */
void
qsl_retreg(struct sljit_compiler *C, int load, int fp, int idx, int k, sljit_sw off)
{
	(void)k;
	if (fp)
		xmovsd(C, load, idx, off);
	else
		xmov(C, load, idx ? 2 : 0, off);
}

/* the register save area of va_list: the 6 integer registers, then the 8 SSE ones, 16 bytes each */
void
qsl_vasave(struct sljit_compiler *C, sljit_sw off)
{
	for (int r = 0; r < 6; r++)
		xmov(C, 0, areg[r], off + 8 * r);
	for (int x = 0; x < 8; x++)
		xmovsd(C, 0, x, off + 48 + 16 * x);
}

const sljit_s32 qsl_callreg = SLJIT_R5;   /* r11 */

void
qsl_callpre(struct sljit_compiler *C)
{
	(void)C;
}

void
qsl_call(struct sljit_compiler *C, int va, int nsse)
{
	unsigned char b[5];

	if (va) {   /* mov eax, the SSE registers used */
		int32_t v = nsse;
		b[0] = 0xb8;
		memcpy(b + 1, &v, 4);
		sljit_emit_op_custom(C, b, 5);
	}
	b[0] = 0x41, b[1] = 0xff, b[2] = 0xd3;   /* call r11 */
	sljit_emit_op_custom(C, b, 3);
}

size_t
qsl_codesize(size_t n)
{
	return n;
}

/* ---- unwinding ----
   sljit's prologue pushes the callee-saved registers it uses and then subtracts the frame's size from rsp, and rsp
   then stays put until the epilogue (stack arguments are written into the frame, not pushed). From the end of the
   prologue: CFA = rsp + 8 + 8 * pushes + frame size, each pushed register in its slot. */

static const unsigned char dwreg[16] = {0, 2, 1, 3, 7, 6, 4, 5, 8, 9, 10, 11, 12, 13, 14, 15};

int
qsl_prologue(const unsigned char *p, size_t len, QslPrologue *g)
{
	size_t i = 0;
	int npush = 0, reg[16];
	int64_t sub = 0;

	if (len >= 4 && memcmp(p, "\xf3\x0f\x1e\xfa", 4) == 0)   /* endbr64 */
		i = 4;
	for (; i + 1 < len && npush < 16; npush++) {
		if (p[i] == 0x41 && (p[i+1] & 0xf8) == 0x50) {
			reg[npush] = 8 + (p[i+1] & 7);
			i += 2;
		} else if ((p[i] & 0xf8) == 0x50) {
			reg[npush] = p[i] & 7;
			i += 1;
		} else
			break;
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
	g->n = npush;
	for (int r = 0; r < npush; r++) {
		g->reg[r] = dwreg[reg[r]];
		g->off[r] = -16 - 8 * (int64_t)r;
	}
	return sub > 0 && i < 64;   /* (the frame is never empty: there is always a sub) */
}

/* ---- tiering ---- */

const size_t qsl_stubsize = 16, qsl_stubto = 8;

void
qsl_stubinit(unsigned char *p)
{
	static const unsigned char jmp[8] = {0xff, 0x25, 0x02, 0x00, 0x00, 0x00, 0x66, 0x90};   /* jmp *[rip+2] */
	memcpy(p, jmp, 8);
}

/* tierhot with the vector registers kept, so that the call needs no fsave (the floating point temporaries in
   registers stay put; the other scratch registers hold nothing there) */
void qbesljit_tierhot(void *);
void qbesljit_hotsave(void *);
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

void *
qsl_hotcall(void)
{
	return (void *)qbesljit_hotsave;
}

/* this thread's flag of a landed exception at fs:off: the thread pointer is fs:0 (the TCB's own address) */
int
qsl_tpoff(void *addr, int32_t *off)
{
	uintptr_t tp;
	__asm__("mov %%fs:0, %0" : "=r"(tp));
	intptr_t o = (intptr_t)((uintptr_t)addr - tp);
	if (o == 0 || o != (int32_t)o)
		return 0;
	*off = (int32_t)o;
	return 1;
}

/* cmp qword fs:[off], 0 (10 bytes, the offset in the last 4 but one byte: 64 48 83 3c 25 off32 00), then a jump on
   the flags */
const size_t qsl_tplen = 10;

void
qsl_tpload(struct sljit_compiler *C, int32_t off)
{
	unsigned char b[10] = {0x64, 0x48, 0x83, 0x3c, 0x25, 0, 0, 0, 0, 0};
	memcpy(b + 5, &off, 4);
	sljit_emit_op_custom(C, b, 10);
}

struct sljit_jump *
qsl_tpjump(struct sljit_compiler *C)
{
	return sljit_emit_jump(C, SLJIT_NOT_EQUAL);
}

void
qsl_tpset(unsigned char *p, int32_t off)
{
	memcpy(p + 5, &off, 4);
}

/* the frame record (qbesljit.c, pbframe): rbp is sljit's SLJIT_S4 */
const int qsl_fprec = 4;
