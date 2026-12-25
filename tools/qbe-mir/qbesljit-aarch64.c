/* qbesljit on AArch64, Linux (AAPCS64) and macOS (Apple's variant of it) (qbesljit-arch.h; docs/notes/qbe-mir.md, "Targets", "AArch64"): calls and
   parameters classified as AAPCS64 (QBE's arm64/abi.c) says, the raw instructions that load and store the argument
   registers (ldr/str from the frame) and call through x16, the prologue sljit writes (stp x29, x30 with sp lowered,
   or sub sp, then stp/str of the saved x and d registers, mov x29, sp), the tier-up stub (ldr x16; br x16) and
   tierhot with the vector scratch registers kept. A variadic function stays MIR's (its va_list is AAPCS64's
   structure, or Apple's pointer, which vaarg does not read); a variadic call is as a named one on Linux, and has its
   variadic arguments on the stack on macOS. */

#include <stdint.h>
#include <string.h>

#include "sljitLir.h"
#include "mir.h"
#include "mir-gen.h"
#include "il.h"
#include "qbesljit-arch.h"
#include "qbemir-os.h"

/* argument register index: 0..7 x0..x7, 8 x8 (the hidden result pointer), 9..16 v0..v7 */
const int qsl_hidreg = 8;
/* sp += d, d a multiple of 16: add or sub sp, sp, imm12 (lsl 12) */
void
qsl_spadj(struct sljit_compiler *c, sljit_sw d)
{
	uint32_t op = d < 0 ? 0xd10003ffu : 0x910003ffu;
	uint64_t m = (uint64_t)(d < 0 ? -d : d);
	if (m >> 12) {
		uint32_t w = op | 1u << 22 | (uint32_t)((m >> 12) & 0xfff) << 10;
		sljit_emit_op_custom(c, &w, 4);
		m &= 0xfff;
	}
	if (m) {
		uint32_t w = op | (uint32_t)m << 10;
		sljit_emit_op_custom(c, &w, 4);
	}
}

const int qsl_abi = 1, qsl_nint = 9, qsl_nfp = 8, qsl_valist = 0, qsl_vafn = 0;

#define A_FP 9

/* The places of a call's arguments or a function's parameters (AAPCS64, variadic ones as named on Linux). A scalar:
   x<n> or v<n> while they last, then 8 bytes of the stack. An aggregate: in memory (over 16 bytes, dark) by reference,
   its copy's address as an x scalar; an HFA in as many v registers when they are left, else all of it on the stack
   (and no v register after it); another in one or two x registers (an even pair when 16-aligned) when they are left,
   else on the stack (and no x register after it). The hidden result pointer is x8, apart.
   Apple: a named argument on the stack takes its own size there, at its own alignment, not 8 bytes (an HFA its
   members'); the variadic ones are all on the stack, 8 bytes each. */
#ifdef __APPLE__
enum { APPLE = 1 };
#else
enum { APPLE = 0 };
#endif

/* the bytes of a named scalar argument on Apple's stack */
static int
scalarsize(int op, int k)
{
	switch (op) {
	case Oargsb: case Oargub: return 1;
	case Oargsh: case Oarguh: return 2;
	}
	return k == Kw || k == Ks ? 4 : 8;
}

void
qsl_classify(Ins *a0, Ins *a1, int retmem, Loc *loc, sljit_sw *stk, int *nfp, int *va, int *ngp, sljit_sw *stkused)
{
	int gp = 0, fp = 0;
	sljit_sw off = 0;

	int var = 0;   /* Apple's variadic arguments, from here on */

	(void)retmem;
	*va = 0;
	for (Ins *a = a0; a < a1; a++) {
		Loc *l = &loc[a - a0];
		int op = ispar(a->op) ? a->op - Opar + Oarg : a->op, k;
		memset(l, 0, sizeof *l);
		switch (op) {
		case Oargv:
			*va = 1;
			l->stk = -1;
			if (APPLE) {
				var = 1;
				gp = fp = 8;
				off = (off + 7) & -8;
			}
			continue;
		case Oarge:   /* (through this thread's env cell) */
			l->stk = -1;
			continue;
		case Oargc: {
			if (qsl_aggclass(l, a->arg[0].val)) {   /* by reference: its copy's address */
				l->byref = 1;
				l->ncls = 1;
				l->cls[0] = k = Kl;
				break;
			}
			if (l->cls[0] == Ks || l->cls[0] == Kd) {   /* an HFA */
				if (fp + l->ncls <= 8) {
					for (int n = 0; n < l->ncls; n++)
						l->reg[n] = A_FP + fp++;
					continue;
				}
				fp = 8;
			} else {
				if (l->align >= 16 && l->ncls == 2)
					gp = (gp + 1) & ~1;
				if (gp + l->ncls <= 8) {
					for (int n = 0; n < l->ncls; n++) {
						l->cls[n] = Kl;
						l->reg[n] = gp++;
					}
					continue;
				}
				gp = 8;
			}
			l->stk = 1;
			if (APPLE && !var && (l->cls[0] == Ks || l->cls[0] == Kd)) {
				sljit_sw el = l->cls[0] == Ks ? 4 : 8;
				l->off = off = (off + el - 1) & -el;
				off += (sljit_sw)l->size;
				continue;
			}
			off = l->align >= 16 ? (off + 15) & -16 : (off + 7) & -8;
			l->off = off;
			off += (sljit_sw)((l->size + 7) & -8);
			continue;
		}
		default:
			k = a->cls;
			l->ncls = 1;
			l->cls[0] = k;
		}
		if ((k == Ks || k == Kd) && fp < 8)
			l->reg[0] = A_FP + fp++;
		else if (k != Ks && k != Kd && gp < 8)
			l->reg[0] = gp++;
		else {
			sljit_sw n = APPLE && !var && !l->byref ? scalarsize(op, k) : 8;
			l->stk = 1;
			if (!l->byref)
				l->size = (uint64_t)n;
			l->off = off = (off + n - 1) & -n;
			off += n;
		}
	}
	*stk = (off + 15) & -16;
	*nfp = fp;
	*ngp = gp;
	*stkused = off;
}

/* ---- raw instructions ---- */

static void
ins(struct sljit_compiler *C, uint32_t w)
{
	sljit_emit_op_custom(C, &w, 4);
}

/* a load or store of register r (x/w: fp 0; d/s: fp 1; w8: 8 bytes) at [sp + off]; x17 the base when off does not
   fit an unsigned scaled 12-bit offset (x16 may hold a call's target) */
static void
memop(struct sljit_compiler *C, int load, int fp, int w8, int r, sljit_sw off)
{
	uint32_t base = 31, sc = w8 ? 3 : 2, op;

	off += SLJIT_LOCALS_OFFSET;   /* (x29 and x30 below the frame's data, as sljit has it) */
	if (off < 0 || (off & ((1 << sc) - 1)) || (off >> sc) > 0xfff) {
		ins(C, 0xd2800000 | (uint32_t)(off & 0xffff) << 5 | 17);           /* movz x17, lo */
		ins(C, 0xf2a00000 | (uint32_t)((off >> 16) & 0xffff) << 5 | 17);   /* movk x17, hi, lsl 16 */
		ins(C, 0x8b3163f1);                                                /* add x17, sp, x17 */
		base = 17;
		off = 0;
	}
	op = fp ? (w8 ? 0xfd000000 : 0xbd000000) : (w8 ? 0xf9000000 : 0xb9000000);
	ins(C, op | (load ? 0x00400000 : 0) | (uint32_t)(off >> sc) << 10 | base << 5 | (uint32_t)r);
}

/* argument register a: loaded as class k, stored whole */
void
qsl_argreg(struct sljit_compiler *C, int load, int a, int k, sljit_sw off)
{
	int fp = a >= A_FP;
	memop(C, load, fp, load ? k == Kl || k == Kd : 1, fp ? a - A_FP : a, off);
}

/* the result registers: x0, x1; v0..v3 (stored at their part's width) */
void
qsl_retreg(struct sljit_compiler *C, int load, int fp, int idx, int k, sljit_sw off)
{
	memop(C, load, fp, k == Kl || k == Kd || (!fp && !load), idx, off);
}

void
qsl_vasave(struct sljit_compiler *C, sljit_sw off)
{
	(void)C, (void)off;   /* (qsl_vafn is 0) */
}

const sljit_s32 qsl_callreg = SLJIT_R5;   /* x5, moved to x16 before the argument registers are loaded */

void
qsl_callpre(struct sljit_compiler *C)
{
	ins(C, 0xaa0503f0);   /* mov x16, x5 */
}

void
qsl_call(struct sljit_compiler *C, int va, int nfp)
{
	(void)va, (void)nfp;
	ins(C, 0xd63f0200);   /* blr x16 */
}

size_t
qsl_codesize(size_t n)
{
	return n;
}

/* ---- unwinding ----
   sljit's prologue (sljitNativeARM_64.c, sljit_emit_enter): stp x29, x30, [sp, -N]! or sub sp, sp, N, the stores of
   the saved registers (stp/str of x and d registers) at sp offsets, movs of the parameters to saved registers, for a
   large frame more sub sp and stp x29, x30, [sp], and last mov x29, sp. sp then stays put until the epilogue. The
   rows follow each instruction (at, spat), so that a debugger stopped inside the prologue unwinds too. */

static int
spat(QslPrologue *g, size_t at, int64_t cfa)
{
	if (g->nsp >= (int)(sizeof g->spat / sizeof *g->spat))
		return 0;
	g->spat[g->nsp] = at;
	g->spcfa[g->nsp++] = cfa;
	return 1;
}

int
qsl_prologue(const unsigned char *p, size_t len, QslPrologue *g)
{
	int64_t sp = 0;   /* sp's distance below the CFA */

	g->n = 0;
	g->nsp = 0;
	for (size_t i = 0; i + 4 <= len && i < 256; i += 4) {
		uint32_t w;
		int fp, rt, rt2, rn;
		int64_t imm;

		memcpy(&w, p + i, 4);
		rt = w & 31, rn = (w >> 5) & 31, rt2 = (w >> 10) & 31;
		if (w == 0x910003fd) {   /* mov x29, sp: the end, or the frame's sub sp (qsl_spadj) right after it */
			g->len = i + 4;
			while (g->len + 4 <= len && g->len < i + 12) {   /* (one or two: the high part first) */
				memcpy(&w, p + g->len, 4);
				if ((w & 0xff8003ff) != 0xd10003ff)
					break;
				sp += (int64_t)((w >> 10) & 0xfff) << ((w >> 22) & 1 ? 12 : 0);
				g->len += 4;
			}
			g->cfa = sp;
			return sp > 0;
		}
		if ((w & 0xff8003ff) == 0xd10003ff) {   /* sub sp, sp, imm12 (lsl 12) */
			sp += (int64_t)((w >> 10) & 0xfff) << ((w >> 22) & 1 ? 12 : 0);
			if (!spat(g, i + 4, sp))
				return 0;
			continue;
		}
		if ((w & 0xffe0ffe0) == 0xaa0003e0)   /* mov xd, xm */
			continue;
		if (rn != 31)
			return 0;
		imm = (int64_t)(int32_t)(w << 10) >> 25;   /* imm7 (signed) */
		fp = 0;
		switch (w & 0xffc00000) {
		case 0xa9800000:   /* stp xt, xt2, [sp, imm]! */
			sp -= imm * 8;
			imm = 0;
			if (!spat(g, i + 4, sp))
				return 0;
			break;
		case 0x6d000000:   /* stp dt, dt2, [sp, imm] */
			fp = 1;
			/* fall through */
		case 0xa9000000:   /* stp xt, xt2, [sp, imm] */
			break;
		case 0xfd000000:   /* str dt, [sp, imm12] */
			fp = 1;
			/* fall through */
		case 0xf9000000:   /* str xt, [sp, imm12] */
			imm = (w >> 10) & 0xfff;
			rt2 = -1;
			break;
		default:
			return 0;
		}
		if (g->n + 2 > (int)(sizeof g->reg / sizeof *g->reg))
			return 0;
		g->at[g->n] = i + 4;
		g->reg[g->n] = (fp ? 64 : 0) + rt;
		g->off[g->n++] = imm * 8 - sp;
		if (rt2 >= 0) {
			g->at[g->n] = i + 4;
			g->reg[g->n] = (fp ? 64 : 0) + rt2;
			g->off[g->n++] = imm * 8 + 8 - sp;
		}
	}
	return 0;
}

/* ---- tiering ---- */

const size_t qsl_stubsize = 16, qsl_stubto = 8;

void
qsl_stubinit(unsigned char *p)
{
	static const uint32_t code[2] = {
		0x58000050,   /* ldr x16, 8 */
		0xd61f0200,   /* br x16 */
	};
	memcpy(p, code, sizeof code);
}

/* tierhot with the vector scratch registers kept (v0..v7, v16..v31, whole): the floating point temporaries in
   registers stay put; the other scratch registers hold nothing there */
void qbesljit_tierhot(void *);
void qbesljit_hotsave(void *);
__asm__(".text\n"
        ".p2align 2\n"
        QOS_HIDDEN("qbesljit_hotsave") QOS_FUNC("qbesljit_hotsave")
        QOS_ASM("qbesljit_hotsave") ":\n"
        ".cfi_startproc\n"
        "stp x29, x30, [sp, -400]!\n"
        ".cfi_def_cfa_offset 400\n"
        ".cfi_offset x29, -400\n"
        ".cfi_offset x30, -392\n"
        "mov x29, sp\n"
        "stp q0, q1, [sp, 16]\n stp q2, q3, [sp, 48]\n stp q4, q5, [sp, 80]\n stp q6, q7, [sp, 112]\n"
        "stp q16, q17, [sp, 144]\n stp q18, q19, [sp, 176]\n stp q20, q21, [sp, 208]\n stp q22, q23, [sp, 240]\n"
        "stp q24, q25, [sp, 272]\n stp q26, q27, [sp, 304]\n stp q28, q29, [sp, 336]\n stp q30, q31, [sp, 368]\n"
        "bl " QOS_ASM("qbesljit_tierhot") "\n"
        "ldp q0, q1, [sp, 16]\n ldp q2, q3, [sp, 48]\n ldp q4, q5, [sp, 80]\n ldp q6, q7, [sp, 112]\n"
        "ldp q16, q17, [sp, 144]\n ldp q18, q19, [sp, 176]\n ldp q20, q21, [sp, 208]\n ldp q22, q23, [sp, 240]\n"
        "ldp q24, q25, [sp, 272]\n ldp q26, q27, [sp, 304]\n ldp q28, q29, [sp, 336]\n ldp q30, q31, [sp, 368]\n"
        "ldp x29, x30, [sp], 400\n"
        ".cfi_restore x29\n"
        ".cfi_restore x30\n"
        ".cfi_def_cfa_offset 0\n"
        "ret\n"
        ".cfi_endproc\n"
        QOS_SIZE("qbesljit_hotsave"));

void *
qsl_hotcall(void)
{
	return (void *)qbesljit_hotsave;
}

/* ---- exceptions ----
   this thread's flag of a landed exception at tpidr_el0 + off (initial-exec TLS: off positive, past the TCB). The
   load takes any 32-bit offset in two 16-bit halves, so that the code cache can put another process's in (qsl_tpset):
   mrs x0, tpidr_el0; movz x17, lo; movk x17, hi, lsl 16; ldr x0, [x0, x17]
   None on macOS: a library's thread-local data is in a block of its own for each thread, at no fixed offset. */
int
qsl_tpoff(void *addr, int32_t *off)
{
	uintptr_t tp;
	if (APPLE)
		return 0;
	__asm__("mrs %0, tpidr_el0" : "=r"(tp));
	intptr_t o = (intptr_t)((uintptr_t)addr - tp);
	if (o <= 0 || o != (int32_t)o)
		return 0;
	*off = (int32_t)o;
	return 1;
}

const size_t qsl_tplen = 16;

static void
tpimm(uint32_t w[4], int32_t off)
{
	uint32_t u = (uint32_t)off;
	w[0] = 0xd53bd040;                          /* mrs x0, tpidr_el0 */
	w[1] = 0xd2800000 | (u & 0xffff) << 5 | 17;  /* movz x17, lo */
	w[2] = 0xf2a00000 | (u >> 16) << 5 | 17;     /* movk x17, hi, lsl 16 */
	w[3] = 0xf8716800;                          /* ldr x0, [x0, x17] */
}

void
qsl_tpload(struct sljit_compiler *C, int32_t off)
{
	uint32_t w[4];
	tpimm(w, off);
	for (int n = 0; n < 4; n++)
		ins(C, w[n]);
}

struct sljit_jump *
qsl_tpjump(struct sljit_compiler *C)
{
	return sljit_emit_cmp(C, SLJIT_NOT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 0);
}

void
qsl_tpset(unsigned char *p, int32_t off)
{
	uint32_t w[4];
	tpimm(w, off);
	memcpy(p, w, 16);
}

/* the frame record (qbesljit.c, pbframe): sljit's own prologue keeps one, x29 and x30 at [sp] and x29 pointing to them
   for the whole body (TMP_FP, which no code of sljit's changes after the prologue): as MIR's frames have it */
const int qsl_fprec = -2;
