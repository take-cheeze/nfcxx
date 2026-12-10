/* qbesljit on RISC-V 64 Linux, LP64D (qbesljit-arch.h; docs/notes/qbe-mir.md, "Targets", "RISC-V"): calls and
   parameters classified as the psABI (QBE's rv64/abi.c) says, the raw instructions that load and store the argument
   registers (ld/lw/fld/flw from the frame) and call through t1, the prologue sljit writes (addi sp, then sd of ra and
   the saved registers, perhaps compressed), the tier-up stub (auipc/ld/jr) and tierhot with the floating point
   scratch registers kept. A variadic function stays MIR's: its varargs must follow its register save area, which
   sljit's frame cannot place just below the CFA. */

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
const int qsl_abi = 1, qsl_nint = 8, qsl_nfp = 8, qsl_valist = 2, qsl_vafn = 0;

#define A_FP 8   /* argument register index: 0..7 a0..a7, 8..15 fa0..fa7 */

/* The places of a call's arguments or a function's parameters. A scalar: a<n> (a float or double in fa<n> while
   they last and it is not variadic, then a<n> too), then 8 bytes of the stack. An aggregate: by reference when in
   memory; a floating point struct (qbemir-riscv64.c's fpstruct) in fa<n> and a<n> when both kinds are left and it is
   not variadic; otherwise its eightbytes in a<n> (a variadic one 16-aligned in an even pair), the second on the
   stack when only a7 is left, all on the stack when none is. */
void
qsl_classify(Ins *a0, Ins *a1, int retmem, Loc *loc, sljit_sw *stk, int *nfp, int *va, int *ngp, sljit_sw *stkused)
{
	int gp = retmem, fp = 0, named = 1;
	sljit_sw off = 0;

	*va = 0;
	for (Ins *a = a0; a < a1; a++) {
		Loc *l = &loc[a - a0];
		int op = ispar(a->op) ? a->op - Opar + Oarg : a->op, k;
		memset(l, 0, sizeof *l);
		switch (op) {
		case Oargv:
			*va = 1;
			named = 0;
			l->stk = -1;
			continue;
		case Oarge:   /* (through this thread's env cell) */
			l->stk = -1;
			continue;
		case Oargc: {
			int ng = 0, nf = 0;
			if (qsl_aggclass(l, a->arg[0].val)) {   /* by reference: its copy's address */
				l->byref = 1;
				l->ncls = 1;
				l->cls[0] = k = Kl;
				break;
			}
			for (int n = 0; n < l->ncls; n++)
				l->cls[n] == Ks || l->cls[n] == Kd ? nf++ : ng++;
			if (nf && named && gp + ng <= 8 && fp + nf <= 8) {
				for (int n = 0; n < l->ncls; n++)
					l->reg[n] = l->cls[n] == Ks || l->cls[n] == Kd ? A_FP + fp++ : gp++;
				continue;
			}
			l->ncls = l->size > 8 ? 2 : 1;
			l->cls[0] = l->cls[1] = Kl;
			l->poff[0] = 0;
			l->poff[1] = 8;
			if (!named && l->align >= 16 && l->ncls == 2)
				gp = (gp + 1) & ~1;
			if (gp >= 8) {
				l->stk = 1;
				if (l->align >= 16)
					off = (off + 15) & -16;
				l->off = off;
				off += (sljit_sw)((l->size + 7) & -8);
				continue;
			}
			for (int n = 0; n < l->ncls; n++)
				if (gp < 8)
					l->reg[n] = gp++;
				else {   /* the second eightbyte past a7 */
					l->reg[n] = -1;
					l->off = off;
					off += 8;
				}
			continue;
		}
		default:
			k = a->cls;
			l->ncls = 1;
			l->cls[0] = k;
		}
		if ((k == Ks || k == Kd) && named && fp < 8)
			l->reg[0] = A_FP + fp++;
		else if (gp < 8)
			l->reg[0] = gp++;
		else {
			l->stk = 1;
			l->off = off;
			off += 8;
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

/* a load (ld, lw; fld, flw) or store (sd, sw; fsd, fsw) of register r at [sp + off]; t2 the base when off does not
   fit 12 bits (t1 may hold a call's target) */
static void
memop(struct sljit_compiler *C, int load, int fp, int w8, int r, sljit_sw off)
{
	uint32_t base = 2, f3 = w8 ? 3 : 2;

	if (off < -2048 || off > 2047) {
		int64_t hi = (off + 0x800) >> 12;
		ins(C, 0x37 | 7u << 7 | (uint32_t)(hi & 0xfffff) << 12);   /* lui t2, hi */
		ins(C, 0x33 | 7u << 7 | 7u << 15 | 2u << 20);              /* add t2, t2, sp */
		off -= hi << 12;
		base = 7;
	}
	if (load)
		ins(C, (fp ? 0x07 : 0x03) | (uint32_t)r << 7 | f3 << 12 | base << 15 | (uint32_t)(off & 0xfff) << 20);
	else
		ins(C, (fp ? 0x27 : 0x23) | (uint32_t)(off & 0x1f) << 7 | f3 << 12 | base << 15 | (uint32_t)r << 20
		       | (uint32_t)((off >> 5) & 0x7f) << 25);
}

/* argument register a: loaded as class k (a w value sign-extended, as the psABI has it; a float NaN-boxed), stored
   whole */
void
qsl_argreg(struct sljit_compiler *C, int load, int a, int k, sljit_sw off)
{
	int fp = a >= A_FP;
	memop(C, load, fp, load ? k == Kl || k == Kd : 1, 10 + (fp ? a - A_FP : a), off);
}

/* the result registers: a0, a1; fa0, fa1 (stored at their part's width) */
void
qsl_retreg(struct sljit_compiler *C, int load, int fp, int idx, int k, sljit_sw off)
{
	memop(C, load, fp, k == Kl || k == Kd, 10 + idx, off);
}

void
qsl_vasave(struct sljit_compiler *C, sljit_sw off)
{
	(void)C, (void)off;   /* (qsl_vafn is 0) */
}

const sljit_s32 qsl_callreg = SLJIT_R5;   /* a5, moved to t1 before the argument registers are loaded */

void
qsl_callpre(struct sljit_compiler *C)
{
	ins(C, 0x00078313);   /* addi t1, a5, 0 */
}

void
qsl_call(struct sljit_compiler *C, int va, int nfp)
{
	(void)va, (void)nfp;
	ins(C, 0x000300e7);   /* jalr ra, 0(t1) */
}

/* sljit's riscv generate_code counts its 16-bit units as 4 bytes each (executable_size = (code_ptr - code) *
   sizeof(sljit_ins), code_ptr a sljit_u16 *): the size it says is twice the code's, which would make each function's
   FDE (and GDB's symbol) cover the next function's code */
size_t
qsl_codesize(size_t n)
{
	return n / 2;
}

/* ---- unwinding ----
   sljit's prologue: addi sp, sp, -N (c.addi16sp when it fits; for a frame past 2 KiB first -2048, then the rest after
   the saves, by an addi or, past 4 KiB, a sub of t1 loaded before the saves), sd ra at the top, the saved registers below it, then fsd of the saved floating point ones (c.sdsp and
   c.fsdsp when they fit). From its end: CFA = sp + N, each saved register in its slot. The saves are read up to the
   first store of a register that is not callee-saved (the parameters' stores that follow). */

static int
calleesaved(int r)   /* DWARF: x0..x31, f0..f31 as 32..63 */
{
	return r == 1 || r == 8 || r == 9 || (r >= 18 && r <= 27) || r == 40 || r == 41 || (r >= 50 && r <= 59);
}

int
qsl_prologue(const unsigned char *p, size_t len, QslPrologue *g)
{
	size_t i = 0;
	int64_t cur = 0, t1 = 0;   /* t1: the rest of a frame past 4 KiB, loaded to subtract */

	g->n = 0;
	while (i + 2 <= len) {
		uint32_t h = (uint32_t)p[i] | (uint32_t)p[i+1] << 8;
		int r = -1;
		int64_t off = 0;
		size_t step = 2;
		if ((h & 3) != 3) {
			if ((h & 0xef83) == 0x6101) {   /* c.addi16sp sp, imm */
				int32_t imm = (int32_t)((h >> 12 & 1) << 9 | (h >> 6 & 1) << 4 | (h >> 5 & 1) << 6
				                        | (h >> 3 & 3) << 7 | (h >> 2 & 1) << 5);
				if (imm & 0x200)
					imm -= 0x400;
				cur -= imm;
			} else if ((h & 0xef83) == 0x6301) {   /* c.lui t1, imm */
				t1 = (int32_t)((h >> 12 & 1) << 17 | (h >> 2 & 31) << 12);
				if (t1 & 0x20000)
					t1 -= 0x40000;
			} else if ((h & 0xef83) == 0x0301 || (h & 0xef83) == 0x4301) {   /* c.addi, c.li t1, imm */
				int32_t imm = (int32_t)((h >> 12 & 1) << 5 | (h >> 2 & 31));
				if (imm & 0x20)
					imm -= 0x40;
				t1 = (h & 0x4000 ? 0 : t1) + imm;
			} else if ((h & 0xe003) == 0xe002 || (h & 0xe003) == 0xa002) {   /* c.sdsp, c.fsdsp */
				r = (int)(h >> 2 & 31) + ((h & 0xe003) == 0xa002 ? 32 : 0);
				off = (h >> 10 & 7) << 3 | (h >> 7 & 7) << 6;
			} else
				break;
		} else {
			uint32_t w;
			if (i + 4 > len)
				break;
			memcpy(&w, p + i, 4);
			step = 4;
			if ((w & 0xfffff) == 0x10113)   /* addi sp, sp, imm */
				cur -= (int32_t)w >> 20;
			else if ((w & 0xfff) == 0x337)   /* lui t1, imm */
				t1 = (int32_t)(w & 0xfffff000);
			else if ((w & 0xfffff) == 0x30313 || (w & 0xfffff) == 0x00313)   /* addi t1, t1 (zero), imm */
				t1 = ((w & 0xfffff) == 0x30313 ? t1 : 0) + ((int32_t)w >> 20);
			else if ((w & 0xfffff) == 0x34313)   /* xori t1, t1, imm */
				t1 ^= (int32_t)w >> 20;
			else if (w == 0x40610133)   /* sub sp, sp, t1 */
				cur += t1;
			else if ((w & 0xff07f) == 0x13023 || (w & 0xff07f) == 0x13027) {   /* sd, fsd r, off(sp) */
				r = (int)(w >> 20 & 31) + ((w & 0x7f) == 0x27 ? 32 : 0);
				off = (int32_t)(w & 0xfe000000) >> 20 | (w >> 7 & 31);
			} else
				break;
		}
		if (r >= 0) {
			if (!calleesaved(r) || g->n == 48)
				break;
			g->reg[g->n] = r;
			g->off[g->n++] = off - cur;
		}
		i += step;
	}
	g->len = i;
	g->cfa = cur;
	return cur > 0 && g->n > 0 && g->reg[0] == 1 && i < 256;
}

/* ---- tiering ---- */

const size_t qsl_stubsize = 24, qsl_stubto = 16;

void
qsl_stubinit(unsigned char *p)
{
	static const uint32_t code[4] = {
		0x00000317,   /* auipc t1, 0 */
		0x01033303,   /* ld t1, 16(t1) */
		0x00030067,   /* jr t1 */
		0x00000013,   /* nop */
	};
	memcpy(p, code, sizeof code);
}

/* tierhot with the floating point scratch registers kept (ft0..ft11, fa0..fa7): the floating point temporaries in
   registers stay put; the other scratch registers hold nothing there */
void qbesljit_tierhot(void *);
void qbesljit_hotsave(void *);
__asm__(".text\n"
        ".p2align 2\n"
        ".globl qbesljit_hotsave\n"
        ".hidden qbesljit_hotsave\n"
        ".type qbesljit_hotsave, @function\n"
        "qbesljit_hotsave:\n"
        ".cfi_startproc\n"
        "addi sp, sp, -176\n"
        ".cfi_def_cfa_offset 176\n"
        "sd ra, 168(sp)\n"
        ".cfi_offset ra, -8\n"
        "fsd ft0, 0(sp)\n fsd ft1, 8(sp)\n fsd ft2, 16(sp)\n fsd ft3, 24(sp)\n"
        "fsd ft4, 32(sp)\n fsd ft5, 40(sp)\n fsd ft6, 48(sp)\n fsd ft7, 56(sp)\n"
        "fsd fa0, 64(sp)\n fsd fa1, 72(sp)\n fsd fa2, 80(sp)\n fsd fa3, 88(sp)\n"
        "fsd fa4, 96(sp)\n fsd fa5, 104(sp)\n fsd fa6, 112(sp)\n fsd fa7, 120(sp)\n"
        "fsd ft8, 128(sp)\n fsd ft9, 136(sp)\n fsd ft10, 144(sp)\n fsd ft11, 152(sp)\n"
        "call qbesljit_tierhot\n"
        "fld ft0, 0(sp)\n fld ft1, 8(sp)\n fld ft2, 16(sp)\n fld ft3, 24(sp)\n"
        "fld ft4, 32(sp)\n fld ft5, 40(sp)\n fld ft6, 48(sp)\n fld ft7, 56(sp)\n"
        "fld fa0, 64(sp)\n fld fa1, 72(sp)\n fld fa2, 80(sp)\n fld fa3, 88(sp)\n"
        "fld fa4, 96(sp)\n fld fa5, 104(sp)\n fld fa6, 112(sp)\n fld fa7, 120(sp)\n"
        "fld ft8, 128(sp)\n fld ft9, 136(sp)\n fld ft10, 144(sp)\n fld ft11, 152(sp)\n"
        "ld ra, 168(sp)\n"
        ".cfi_restore ra\n"
        "addi sp, sp, 176\n"
        ".cfi_def_cfa_offset 0\n"
        "ret\n"
        ".cfi_endproc\n"
        ".size qbesljit_hotsave, .-qbesljit_hotsave\n");

void *
qsl_hotcall(void)
{
	return (void *)qbesljit_hotsave;
}

/* this thread's flag of a landed exception at tp + off (an initial-exec thread-local: TLS variant I, the same offset
   from tp in every thread; 0 too: the executable's first thread-local is at tp) */
int
qsl_tpoff(void *addr, int32_t *off)
{
	uintptr_t tp;
	__asm__("mv %0, tp" : "=r"(tp));
	intptr_t o = (intptr_t)((uintptr_t)addr - tp);
	if (o > 0x7ffff7ff || o < -0x7ffff800)
		return 0;
	*off = (int32_t)o;
	return 1;
}

/* the word at tp + off into a0 (SLJIT_R0: free after a call, its result stored), always in the form that takes any
   offset, so that the code cache can set another (qsl_tpset): lui a0, hi; add a0, a0, tp; ld a0, lo(a0); then a jump
   when a0 is not 0 */
const size_t qsl_tplen = 12;

static void
tpimm(uint32_t w[3], int32_t off)
{
	int32_t hi = (int32_t)(((int64_t)off + 0x800) >> 12), lo = off - (int32_t)((uint32_t)hi << 12);
	w[0] = ((uint32_t)hi & 0xfffff) << 12 | 10 << 7 | 0x37;
	w[1] = 4 << 20 | 10 << 15 | 10 << 7 | 0x33;
	w[2] = (uint32_t)(lo & 0xfff) << 20 | 10 << 15 | 3 << 12 | 10 << 7 | 0x03;
}

void
qsl_tpload(struct sljit_compiler *C, int32_t off)
{
	uint32_t w[3];
	tpimm(w, off);
	for (int n = 0; n < 3; n++)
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
	uint32_t w[3];
	tpimm(w, off);
	memcpy(p, w, 12);
}

/* the frame record (qbesljit.c, pbframe): in s0, MIR's frame pointer, which is sljit's SLJIT_S0 (so the function's
   parameters come from the argument registers, and the register allocator keeps no temporary in a saved register);
   sljit's prologue stores ra at CFA - 8 */
const int qsl_fprec = 0;
