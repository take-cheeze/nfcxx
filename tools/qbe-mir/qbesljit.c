/* qbesljit: the sljit baseline tier of qbemir (docs/notes/qbe-mir.md, "sljit tier"; the interface is qbesljit.h).

   A function of QBE's parsed IL is compiled by sljit (3rd/sljit) when it is one sljit takes as it is:
   - at most 4 parameters and calls of at most 4 arguments (sljit's limit, integer and floating point together), none
     an aggregate, an env value or variadic; no aggregate result; the function itself not variadic;
   - no exception tables (ehtype, ehpad, ehnoexcept, ... or an eh.lp pad): sljit's code has no landing pads;
   - integer and floating point arithmetic, comparisons, conversions, loads, stores, copies, casts, blit, jumps,
     jnz, jtab (a chain of compares), returns, hlt, and calls; alloc only in the start block, of a constant size
     (a slot of the frame); no thread-local symbols, va_start/va_arg, xadd or cmpxchg.
   Anything else is MIR's (qbemir.c), function by function.

   The code: every temporary has a stack slot (8 bytes; a w value is the lower half, as in qbemir.c), and each
   instruction reads its operands from the slots, through sljit's memory operands or R0..R2/FR0..FR1, and writes the
   result's slot. A phi has a staging slot that each predecessor writes before its jump (qbemir.c's scheme). A compare
   followed by a jnz of its result branches on the flags. No register allocation and no optimization: the point is
   the compile time.

   Symbols: the address of a symbol is a patchable constant (sljit_emit_const), a direct call a rewritable call
   (SLJIT_REWRITABLE_JUMP); both are patched by qbesljit_link with the address MIR_link gives the symbol's MIR item.
   So an sljit function can call MIR's functions (through their thunks), C functions and other sljit functions, and
   be called by them.

   Unwinding: sljit writes no unwind information, so this file does, like qbemir.c for MIR's code. On x86-64 SysV,
   sljit's prologue pushes the callee-saved registers it uses and then subtracts the frame's size from rsp, and rsp
   then stays put until the epilogue (calls of at most 4 arguments pass them all in registers). The prologue is read
   back from the code, and the FDE says, from the end of the prologue: CFA = rsp + 8 + 8 * pushes + frame size, each
   pushed register in its slot. An exception thrown below an sljit function goes through it to a handler above (no
   handler in it: such functions have no exception tables). */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sljitLir.h"
#include "mir.h"
#include "qbesljit.h"
/* QBE after sljit and MIR (its macros) */
#include "all.h"

extern void __register_frame(void *);
extern void __deregister_frame(void *);

/* a symbol the code refers to: a constant (an address) or a rewritable call, patched by qbesljit_link */
typedef struct {
	char *name;
	int64_t off;
	MIR_item_t item;
	int call;
	struct sljit_const *k;   /* (while compiling) */
	struct sljit_jump *j;
	sljit_uw at;
} SRef;

/* tiering (qbesljit_tier): what a function's code counts down, on entry and on each loop back edge, and its stub */
typedef struct {
	int32_t count;
	int32_t done;
	struct QbeSljit *s;
	unsigned char *stub;
} SHot;

typedef struct {
	char *name;
	void *code;
	void *entry;   /* what callers call: the code, or with tiering its stub (jmp *[rip+2]; the target) */
	SHot *hot;
	size_t len;
	sljit_sw xoff;   /* sljit's executable offset (0 unless its allocator maps code twice) */
	SRef *ref;
	size_t nref;
	unsigned char *frame;   /* the FDE registered (__register_frame) */
	int bound, linked;
} SFn;

struct QbeSljit {
	SFn *fn;
	size_t nfn, nbound;
	size_t made, refused;
	double ms;
	int debug;
	/* tiering: each function's count to start with (0: no tiering), what is called when it runs out, and the stubs'
	   executable memory (chunks of sljit's allocator, kept until qbesljit_free) */
	long tier;
	void *(*hot)(void *, void *);
	void *hotarg;
	unsigned char *stubs;
	size_t nstubs;
	void **chunks;
	size_t nchunks;
};

QbeSljit *
qbesljit_new(void)
{
	QbeSljit *s = calloc(1, sizeof *s);
	if (s)
		s->debug = getenv("QBEMIR_SLJIT_DEBUG") ? atoi(getenv("QBEMIR_SLJIT_DEBUG")) : 0;
	return s;
}

static void
fnfree(SFn *f)
{
	if (f->frame) {
		__deregister_frame(f->frame);
		free(f->frame);
	}
	if (f->code)
		sljit_free_code(f->code, NULL);
	free(f->hot);   /* (its stub stays in its chunk) */
	for (size_t r = 0; r < f->nref; r++)
		free(f->ref[r].name);
	free(f->ref);
	free(f->name);
}

void
qbesljit_free(QbeSljit *s)
{
	if (!s)
		return;
	for (size_t n = 0; n < s->nfn; n++)
		fnfree(&s->fn[n]);
	free(s->fn);
	for (size_t n = 0; n < s->nchunks; n++)
		sljit_free_exec(s->chunks[n]);
	free(s->chunks);
	free(s);
}

/* ---- tiering (qbesljit_tier) ----
   Every entry of a function goes through its stub, 16 bytes of executable memory: jmp *[rip+2], two bytes of padding,
   then the target, aligned (an atomic store redirects it). The target is the sljit code until the function is hot,
   then the code hot() returns. The code counts down hot->count on entry and at each block that ends a loop (a jump
   back in the IL's order of blocks); at zero it calls tierhot, out of line. The count is not atomic: threads may lose
   a decrement, or both reach zero (tierhot and hot() take that). Frames already in the sljit code stay there. */

void
qbesljit_tier(QbeSljit *s, long count, void *(*hot)(void *, void *), void *arg)
{
	s->tier = count > 0 && count < INT32_MAX ? count : count > 0 ? INT32_MAX - 1 : 0;
	s->hot = hot;
	s->hotarg = arg;
}

static unsigned char *
stubnew(QbeSljit *s, void *to)
{
	static const unsigned char jmp[8] = {0xff, 0x25, 0x02, 0x00, 0x00, 0x00, 0x66, 0x90};
	unsigned char *p;

	if (!s->nstubs) {
		void *c = sljit_malloc_exec(4096);
		if (!c)
			return 0;
		s->chunks = realloc(s->chunks, (s->nchunks + 1) * sizeof *s->chunks);
		if (!s->chunks)
			abort();
		s->chunks[s->nchunks++] = c;
		s->stubs = (unsigned char *)(((uintptr_t)c + 15) & ~(uintptr_t)15);
		s->nstubs = (4096 - (size_t)(s->stubs - (unsigned char *)c)) / 16;
	}
	p = s->stubs;
	s->stubs += 16;
	s->nstubs--;
	memcpy(p, jmp, 8);
	memcpy(p + 8, &to, 8);
	return p;
}

static void
tierhot(SHot *h)
{
	void *to;

	__atomic_store_n(&h->count, INT32_MAX, __ATOMIC_RELAXED);
	if (__atomic_load_n(&h->done, __ATOMIC_ACQUIRE))
		return;
	to = h->s->hot(h->s->hotarg, h->stub);
	if (to)
		__atomic_store_n((void **)(h->stub + 8), to, __ATOMIC_RELEASE);
	__atomic_store_n(&h->done, 1, __ATOMIC_RELEASE);
}

/* ---- which functions ---- */

static Fn *fn;
static char why[256];

static int
haseh(Fn *f)
{
	return (f->ehtab && (f->nehpad || f->ehnoexc || f->nehspec)) || f->eh_lp;
}

static int
iscmpop(int op)
{
	return (op >= Ocmpw && op <= Ocmpl1) || (op >= Ocmps && op <= Ocmpd1);
}

static int
refuse(const char *fmt, const char *a)
{
	snprintf(why, sizeof why, fmt, a);
	return 0;
}

/* the frame's layout: each temporary's slot (8 bytes from 0), each phi's staging slot, the allocs, a blit buffer */
static sljit_sw phibase, allocbase, blitbuf, framesize;
static sljit_sw *allocoff;   /* by temporary: an alloc's place, or -1 */

static int
eligible(Fn *f)
{
	Blk *b;
	Ins *i, *a;
	int npar = 0, rk = -1;
	sljit_sw nphi = 0, asz = 0;

	if (f->vararg)
		return refuse("variadic%s", "");
	if (f->retty >= 0)
		return refuse("aggregate result%s", "");
	if (haseh(f))
		return refuse("exception tables%s", "");
	for (int c = 0; c < f->ncon; c++)
		if (f->con[c].type == CAddr && (f->con[c].sym.type & SThr))
			return refuse("thread-local $%s", str(f->con[c].sym.id));
	for (b = f->start; b; b = b->link) {
		for (Phi *p = b->phi; p; p = p->link)
			nphi++;
		if (b->jmp.type == Jretc)
			return refuse("aggregate result%s", "");
		if (isret(b->jmp.type) && b->jmp.type != Jret0) {
			if (rk >= 0 && rk != b->jmp.type)
				return refuse("returns of different types%s", "");
			rk = b->jmp.type;
		}
		if (!isret(b->jmp.type) && b->jmp.type != Jjmp && b->jmp.type != Jjnz && b->jmp.type != Jjtab
		&& b->jmp.type != Jhlt)
			return refuse("a jump of kind %s", "?");
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			if (ispar(i->op)) {
				if (b != f->start)
					return refuse("a parameter after the start%s", "");
				if (i->op == Oparc || i->op == Opare)
					return refuse("an aggregate or env parameter%s", "");
				if (++npar > 4)
					return refuse("more than 4 parameters%s", "");
				continue;
			}
			if (isarg(i->op)) {
				int n = 0;
				for (a = i; a < &b->ins[b->nins] && a->op != Ocall; a++) {
					if (a->op == Oargc || a->op == Oarge || a->op == Oargv)
						return refuse("a call with an aggregate, env or variadic argument%s", "");
					n++;
				}
				if (a == &b->ins[b->nins])
					return refuse("arguments without a call%s", "");
				if (n > 4)
					return refuse("a call of more than 4 arguments%s", "");
				i = a;
			}
			if (i->op == Ocall) {
				if (rtype(i->arg[1]) == RType)
					return refuse("a call with an aggregate result%s", "");
				continue;
			}
			if (iscmpop(i->op))
				continue;
			switch (i->op) {
			case Oadd: case Osub: case Oneg: case Omul: case Odiv: case Orem: case Oudiv: case Ourem:
			case Oand: case Oor: case Oxor: case Osar: case Oshr: case Oshl:
			case Ostoreb: case Ostoreh: case Ostorew: case Ostorel: case Ostores: case Ostored:
			case Oloadsb: case Oloadub: case Oloadsh: case Oloaduh: case Oloadsw: case Oloaduw: case Oload:
			case Oextsb: case Oextub: case Oextsh: case Oextuh: case Oextsw: case Oextuw:
			case Oexts: case Otruncd: case Ostosi: case Ostoui: case Odtosi: case Odtoui:
			case Oswtof: case Ouwtof: case Osltof: case Oultof: case Ocast: case Ocopy:
			case Odbgloc: case Onop:
				continue;
			case Oblit0:
				if (i+1 == &b->ins[b->nins] || i[1].op != Oblit1)
					return refuse("blit0 without blit1%s", "");
				i++;
				continue;
			case Oalloc4: case Oalloc8: case Oalloc16: {
				Con *c;
				if (b != f->start || rtype(i->to) != RTmp || rtype(i->arg[0]) != RCon
				|| (c = &f->con[i->arg[0].val])->type != CBits || c->bits.i < 0 || c->bits.i > (1 << 18))
					return refuse("an alloc of a size not known%s", "");
				asz = (asz + 15) & -16;
				allocoff[i->to.val] = asz;
				asz += c->bits.i;
				continue;
			}
			default:
				return refuse("instruction %s", optab[i->op].name);
			}
		}
	}
	phibase = (sljit_sw)f->ntmp * 8;
	allocbase = (phibase + nphi * 8 + 15) & -16;
	blitbuf = (allocbase + asz + 15) & -16;
	framesize = blitbuf + 64;
	if (framesize > SLJIT_MAX_LOCAL_SIZE)
		return refuse("a frame beyond sljit's %s", "1 MB");
	return 1;
}

/* ---- the code ---- */

static struct sljit_compiler *C;
static SFn *cur;
static struct sljit_label **lbl;
static struct { struct sljit_jump *j; Blk *to; } *jmps;
static size_t njmps;
static int retop;   /* the function's result: SLJIT_MOV, SLJIT_MOV32, SLJIT_MOV_F64 or SLJIT_MOV_F32; 0 for none */

typedef struct { sljit_s32 a; sljit_sw w; } Opd;

#define SP(off) ((Opd){SLJIT_MEM1(SLJIT_SP), (off)})

static void *
xalloc(size_t n)
{
	void *p = calloc(1, n ? n : 1);
	if (!p)
		abort();
	return p;
}

/* a temporary's home: its register (treg), or its slot; the floating point ones in registers (fltmp) */
static sljit_s32 *treg;
static int fltmp[16], nfltmp;

static Opd
slot(Ref r)
{
	if (treg[r.val])
		return (Opd){treg[r.val], 0};
	return SP((sljit_sw)r.val * 8);
}

/* Registers for the temporaries used most (no allocation: a temporary has its register for the whole function). The
   weight of a use or a definition is its block's: 10 for each loop around it, a loop being, in the IL's order of
   blocks, the blocks from a jump's target to the jump (structured code's loops). Integer temporaries take the saved
   registers the parameters leave (S(nint) up to S5: kept across calls); floating point ones FR4 up to FR14, when they
   weigh more than twice the function's calls (x86-64 SysV keeps no float register across a call: each call stores
   them in their slots and loads them back, fsave() below). A cast's operand and result keep their slots (the bits
   change class through memory). The counts are returned. */
static void
regalloc(Fn *f, int nint, int *nsaved, int *nfloat)
{
	int64_t *wt = xalloc((f->ntmp + 1) * sizeof *wt), *bw;
	Blk *b, **blk;
	Ins *i;
	int nb = 0, *pos, ni = 0, nfl = 0;
	int64_t callw = 0;   /* the weight of the calls: a float register is saved and restored around each */

	*nsaved = *nfloat = 0;
	for (b = f->start; b; b = b->link)
		nb++;
	blk = xalloc((nb + 1) * sizeof *blk);
	bw = xalloc((nb + 1) * sizeof *bw);
	pos = xalloc((f->nblk + 1) * sizeof *pos);
	nb = 0;
	for (b = f->start; b; b = b->link) {
		pos[b->id] = nb;
		bw[nb] = 1;
		blk[nb++] = b;
	}
	for (int n = 0; n < nb && nb <= 4096; n++) {
		Blk *s[2] = {blk[n]->s1, blk[n]->s2};
		for (int k = 0; k < 2; k++)
			if (s[k] && pos[s[k]->id] <= n)
				for (int m = pos[s[k]->id]; m <= n; m++)
					bw[m] = bw[m] >= 100000 ? bw[m] : bw[m] * 10;
	}
#define USE(r, w) do { if (rtype(r) == RTmp && wt[(r).val] >= 0) wt[(r).val] += (w); } while (0)
	for (int n = 0; n < nb; n++) {
		b = blk[n];
		for (Phi *p = b->phi; p; p = p->link) {
			USE(p->to, bw[n]);
			for (uint a = 0; a < p->narg; a++)
				USE(p->arg[a], bw[pos[p->blk[a]->id]]);
		}
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			if (i->op == Ocall || (i->op == Oblit1 && rsval(i->arg[0]) > 64))
				callw += bw[n];
			if (i->op == Ocast) {
				if (rtype(i->arg[0]) == RTmp)
					wt[i->arg[0].val] = -1;
				wt[i->to.val] = -1;
				continue;
			}
			USE(i->to, bw[n]);
			USE(i->arg[0], bw[n]);
			USE(i->arg[1], bw[n]);
		}
		USE(b->jmp.arg, bw[n]);
	}
#undef USE
	for (;;) {   /* the heaviest first (a few registers: a scan for each) */
		int best = 0, isf;
		for (int t = Tmp0; t < f->ntmp; t++)
			if (wt[t] > 1 && !treg[t] && (best == 0 || wt[t] > wt[best])) {
				isf = f->tmp[t].cls == Ks || f->tmp[t].cls == Kd;
				if (isf ? wt[t] > 2 * callw && nfl < 11 : nint + ni < 6)
					best = t;
			}
		if (!best)
			break;
		if (f->tmp[best].cls == Ks || f->tmp[best].cls == Kd) {
			fltmp[nfl] = best;
			treg[best] = SLJIT_FR(4 + nfl++);
		} else
			treg[best] = SLJIT_S(nint + ni++);
	}
	*nsaved = ni;
	*nfloat = nfltmp = nfl;
	free(wt);
	free(bw);
	free(blk);
	free(pos);
}

static void
addref(Con *c, int call, struct sljit_const *k, struct sljit_jump *j)
{
	SRef *r;
	cur->ref = realloc(cur->ref, (cur->nref + 1) * sizeof *cur->ref);
	if (!cur->ref)
		abort();
	r = &cur->ref[cur->nref++];
	memset(r, 0, sizeof *r);
	r->name = strdup(str(c->sym.id));
	r->off = call ? 0 : c->bits.i;
	r->call = call;
	r->k = k;
	r->j = j;
	if (j)   /* until qbesljit_link */
		sljit_set_target(j, (sljit_uw)(uintptr_t)abort);
}

/* a symbol's address in register reg */
static Opd
symreg(Con *c, sljit_s32 reg)
{
	addref(c, 0, sljit_emit_const(C, SLJIT_MOV, reg, 0, 0), 0);
	return (Opd){reg, 0};
}

/* an integer operand: a temporary's slot, an immediate, or a symbol's address in reg */
static Opd
iop(Ref r, sljit_s32 reg)
{
	Con *c;
	if (rtype(r) == RTmp)
		return slot(r);
	c = &fn->con[r.val];
	if (c->type == CAddr)
		return symreg(c, reg);
	if (c->type == CUndef)
		return (Opd){SLJIT_IMM, 0};
	if (c->flt == 1) {   /* a float constant's bits (cast) */
		uint32_t u;
		memcpy(&u, &c->bits.s, 4);
		return (Opd){SLJIT_IMM, (sljit_sw)u};
	}
	return (Opd){SLJIT_IMM, (sljit_sw)c->bits.i};
}

/* a floating point operand of class k: a temporary's slot, or a constant in freg */
static Opd
fop(Ref r, int k, sljit_s32 freg)
{
	Con *c;
	union { int64_t i; double d; float s; uint32_t w; } u;

	if (rtype(r) == RTmp)
		return slot(r);
	c = &fn->con[r.val];
	if (k == Ks) {
		float v = c->type == CUndef ? 0 : c->flt == 1 ? c->bits.s : c->flt == 2 ? (float)c->bits.d
		          : (u.w = (uint32_t)c->bits.i, u.s);
		sljit_emit_fset32(C, freg, v);
	} else {
		double v = c->type == CUndef ? 0 : c->flt == 2 ? c->bits.d : c->flt == 1 ? c->bits.s
		           : (u.i = c->bits.i, u.d);
		sljit_emit_fset64(C, freg, v);
	}
	return (Opd){freg, 0};
}

/* memory at the address r: [reg] */
static Opd
mop(Ref r, sljit_s32 reg)
{
	Opd a = iop(r, reg);
	if (SLJIT_IS_REG(a.a))   /* reg, or a temporary's register */
		return (Opd){SLJIT_MEM1(a.a), 0};
	sljit_emit_op1(C, SLJIT_MOV, reg, 0, a.a, a.w);
	return (Opd){SLJIT_MEM1(reg), 0};
}

static sljit_s32
movop(int k)
{
	return k == Kw ? SLJIT_MOV32 : k == Kl ? SLJIT_MOV : k == Ks ? SLJIT_MOV_F32 : SLJIT_MOV_F64;
}

/* dst = r, of class k */
static void
mov(int k, Opd d, Ref r)
{
	if (k == Ks || k == Kd) {
		Opd s = fop(r, k, SLJIT_FR0);
		if (s.a != SLJIT_FR0) {
			sljit_emit_fop1(C, movop(k), SLJIT_FR0, 0, s.a, s.w);
			s = (Opd){SLJIT_FR0, 0};
		}
		sljit_emit_fop1(C, movop(k), d.a, d.w, s.a, s.w);
	} else {
		Opd s = iop(r, SLJIT_R0);
		sljit_emit_op1(C, movop(k), d.a, d.w, s.a, s.w);
	}
}

/* the last instruction a compare: its result's temporary and its condition, for a jnz of it */
static int lastcmp = -1, lastcond;

static void
cmp(Ins *i)
{
	static const sljit_s32 ci[10] = {SLJIT_EQUAL, SLJIT_NOT_EQUAL, SLJIT_SIG_GREATER_EQUAL, SLJIT_SIG_GREATER,
		SLJIT_SIG_LESS_EQUAL, SLJIT_SIG_LESS, SLJIT_GREATER_EQUAL, SLJIT_GREATER, SLJIT_LESS_EQUAL, SLJIT_LESS};
	static const sljit_s32 cf[8] = {SLJIT_ORDERED_EQUAL, SLJIT_ORDERED_GREATER_EQUAL, SLJIT_ORDERED_GREATER,
		SLJIT_ORDERED_LESS_EQUAL, SLJIT_ORDERED_LESS, SLJIT_UNORDERED_OR_NOT_EQUAL, SLJIT_ORDERED, SLJIT_UNORDERED};
	sljit_s32 t;

	if (i->op >= Ocmpw && i->op <= Ocmpl1) {
		int l = i->op >= Ocmpl, c = i->op - (l ? Ocmpl : Ocmpw);
		int ka = l ? Kl : Kw;
		Opd a = iop(i->arg[0], SLJIT_R0), b = iop(i->arg[1], SLJIT_R1);
		t = ci[c];
		if (a.a == SLJIT_IMM) {   /* sljit wants the immediate second */
			sljit_emit_op1(C, movop(ka), SLJIT_R0, 0, a.a, a.w);
			a = (Opd){SLJIT_R0, 0};
		}
		sljit_emit_op2u(C, SLJIT_SUB | (l ? 0 : SLJIT_32) | (t <= SLJIT_NOT_EQUAL ? SLJIT_SET_Z : SLJIT_SET(t & ~1)),
		                a.a, a.w, b.a, b.w);
	} else {
		int d = i->op >= Ocmpd, c = i->op - (d ? Ocmpd : Ocmps);
		int ka = d ? Kd : Ks;
		Opd a = fop(i->arg[0], ka, SLJIT_FR0), b = fop(i->arg[1], ka, SLJIT_FR1);
		t = cf[c];
		if (a.a != SLJIT_FR0) {
			sljit_emit_fop1(C, movop(ka), SLJIT_FR0, 0, a.a, a.w);
			a = (Opd){SLJIT_FR0, 0};
		}
		sljit_emit_fop1(C, SLJIT_CMP_F64 | (d ? 0 : SLJIT_32) | SLJIT_SET(t & ~1), a.a, a.w, b.a, b.w);
	}
	sljit_emit_op_flags(C, i->cls == Kw ? SLJIT_MOV32 : SLJIT_MOV, slot(i->to).a, slot(i->to).w, t);
	lastcmp = (int)i->to.val;
	lastcond = t;
}

/* float (k) to unsigned 64-bit, as qbemir.c's ftou64 */
static void
ftou64(Opd d, Ref r, int k)
{
	sljit_s32 s = k == Ks ? SLJIT_32 : 0;
	struct sljit_jump *big, *end;
	Opd x = fop(r, k, SLJIT_FR0);

	if (x.a != SLJIT_FR0)
		sljit_emit_fop1(C, SLJIT_MOV_F64 | s, SLJIT_FR0, 0, x.a, x.w);
	if (s)
		sljit_emit_fset32(C, SLJIT_FR1, 9223372036854775808.0f);
	else
		sljit_emit_fset64(C, SLJIT_FR1, 9223372036854775808.0);
	big = sljit_emit_fcmp(C, SLJIT_ORDERED_GREATER_EQUAL | s, SLJIT_FR0, 0, SLJIT_FR1, 0);
	sljit_emit_fop1(C, SLJIT_CONV_SW_FROM_F64 | s, d.a, d.w, SLJIT_FR0, 0);
	end = sljit_emit_jump(C, SLJIT_JUMP);
	sljit_set_label(big, sljit_emit_label(C));
	sljit_emit_fop2(C, SLJIT_SUB_F64 | s, SLJIT_FR0, 0, SLJIT_FR0, 0, SLJIT_FR1, 0);
	sljit_emit_fop1(C, SLJIT_CONV_SW_FROM_F64 | s, SLJIT_R0, 0, SLJIT_FR0, 0);
	sljit_emit_op2(C, SLJIT_XOR, d.a, d.w, SLJIT_R0, 0, SLJIT_IMM, INT64_MIN);
	sljit_set_label(end, sljit_emit_label(C));
}

/* the floating point temporaries in registers (fltmp): to their slots before a call, back after it */
static void
fsave(int back)
{
	for (int n = 0; n < nfltmp; n++) {
		int t = fltmp[n];
		sljit_s32 op = movop(fn->tmp[t].cls);
		if (back)
			sljit_emit_fop1(C, op, treg[t], 0, SLJIT_MEM1(SLJIT_SP), (sljit_sw)t * 8);
		else
			sljit_emit_fop1(C, op, SLJIT_MEM1(SLJIT_SP), (sljit_sw)t * 8, treg[t], 0);
	}
}

/* tiering: count down the function's SHot (on entry, and where a loop ends); at zero, tierhot out of line, then back
   here. Only the scratch registers and the flags change, which hold nothing between instructions. */
static SHot *curhot;
static struct { struct sljit_jump *j; struct sljit_label *back; } *hots;
static size_t nhots;
static char *loopend;   /* by block: it jumps back to an earlier block (or itself) */

static void
hotcheck(void)
{
	struct sljit_jump *j;

	if (!curhot)
		return;
	sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, (sljit_sw)(uintptr_t)&curhot->count);
	sljit_emit_op2(C, SLJIT_SUB32 | SLJIT_SET_Z, SLJIT_MEM1(SLJIT_R0), 0, SLJIT_MEM1(SLJIT_R0), 0, SLJIT_IMM, 1);
	j = sljit_emit_jump(C, SLJIT_ZERO);
	hots = realloc(hots, (nhots + 1) * sizeof *hots);
	if (!hots)
		abort();
	hots[nhots].j = j;
	hots[nhots++].back = sljit_emit_label(C);
}

#if defined(__x86_64__) && !defined(_WIN32)
/* x86-64 SysV: tierhot with the vector registers kept, so that the call needs no fsave (the floating point
   temporaries in registers stay put; the other scratch registers hold nothing there) */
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

static void
hotcalls(void)
{
	for (size_t n = 0; n < nhots; n++) {
		sljit_set_label(hots[n].j, sljit_emit_label(C));
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, (sljit_sw)(uintptr_t)curhot);
#ifdef HOTCALL
		sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS1V(P), SLJIT_IMM, SLJIT_FUNC_ADDR(HOTCALL));
#else
		fsave(0);
		sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS1V(P), SLJIT_IMM, SLJIT_FUNC_ADDR(tierhot));
		fsave(1);
#endif
		sljit_set_label(sljit_emit_jump(C, SLJIT_JUMP), hots[n].back);
	}
	nhots = 0;
}

static void
callop(Ins *i, Ins *a0, Ins *a1)
{
	sljit_s32 types, ni = 0, nf = 0, n = 0;
	Ins *a;
	Ref f = i->arg[0];
	Con *c;

	types = !req(i->to, R) ? SLJIT_ARG_RETURN(i->cls == Kw ? SLJIT_ARG_TYPE_32 : i->cls == Kl ? SLJIT_ARG_TYPE_W
	                                          : i->cls == Ks ? SLJIT_ARG_TYPE_F32 : SLJIT_ARG_TYPE_F64)
	                       : SLJIT_ARG_RETURN(SLJIT_ARG_TYPE_RET_VOID);
	for (a = a0; a < a1; a++) {
		n++;
		if (a->cls == Ks || a->cls == Kd) {
			sljit_s32 fr = SLJIT_FR(nf++);
			Opd s = fop(a->arg[0], a->cls, fr);
			if (s.a != fr)
				sljit_emit_fop1(C, movop(a->cls), fr, 0, s.a, s.w);
			types |= SLJIT_ARG_VALUE(a->cls == Ks ? SLJIT_ARG_TYPE_F32 : SLJIT_ARG_TYPE_F64, n);
		} else {
			sljit_s32 r = SLJIT_R(ni++), op;
			Opd s = iop(a->arg[0], r);
			switch (a->op) {
			case Oargsb: op = SLJIT_MOV32_S8; break;
			case Oargub: op = SLJIT_MOV32_U8; break;
			case Oargsh: op = SLJIT_MOV32_S16; break;
			case Oarguh: op = SLJIT_MOV32_U16; break;
			default: op = movop(a->cls);
			}
			if (s.a != r || op != movop(a->cls))
				sljit_emit_op1(C, op, r, 0, s.a, s.w);
			types |= SLJIT_ARG_VALUE(a->cls == Kl ? SLJIT_ARG_TYPE_W : SLJIT_ARG_TYPE_32, n);
		}
	}
	fsave(0);
	if (rtype(f) == RCon && (c = &fn->con[f.val])->type == CAddr && c->bits.i == 0)
		addref(c, 1, 0, sljit_emit_call(C, SLJIT_CALL | SLJIT_REWRITABLE_JUMP, types));
	else {
		Opd t = iop(f, SLJIT_R4);
		sljit_emit_icall(C, SLJIT_CALL, types, t.a, t.w);
	}
	fsave(1);
	if (!req(i->to, R)) {
		Opd d = slot(i->to);
		if (i->cls == Ks || i->cls == Kd)
			sljit_emit_fop1(C, movop(i->cls), d.a, d.w, SLJIT_RETURN_FREG, 0);
		else
			sljit_emit_op1(C, movop(i->cls), d.a, d.w, SLJIT_RETURN_REG, 0);
	}
}

static void
named(const char *name, sljit_s32 types)
{
	Con c;
	memset(&c, 0, sizeof c);
	c.type = CAddr;
	c.sym.id = intern((char *)name);
	addref(&c, 1, 0, sljit_emit_call(C, SLJIT_CALL | SLJIT_REWRITABLE_JUMP, types));
}

static void
blit(Ref src, Ref dst, int64_t n)
{
	static const struct { int w; sljit_s32 op; } ch[] = {{8, SLJIT_MOV}, {4, SLJIT_MOV32}, {2, SLJIT_MOV_U16},
	                                                     {1, SLJIT_MOV_U8}};
	Opd s = iop(src, SLJIT_R1), d = iop(dst, SLJIT_R0);

	if (d.a != SLJIT_R0)
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, d.a, d.w);
	if (s.a != SLJIT_R1)
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R1, 0, s.a, s.w);
	if (n > 64) {
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R2, 0, SLJIT_IMM, n);
		fsave(0);
		named("memmove", SLJIT_ARGS3(P, P, P, W));
		fsave(1);
		return;
	}
	/* through the frame's buffer: the regions may overlap */
	for (int pass = 0; pass < 2; pass++) {
		int64_t o = 0;
		for (int k = 0; k < 4; k++)
			for (; n - o >= ch[k].w; o += ch[k].w)
				if (pass == 0) {
					sljit_emit_op1(C, ch[k].op, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R1), o);
					sljit_emit_op1(C, ch[k].op, SLJIT_MEM1(SLJIT_SP), blitbuf + o, SLJIT_R2, 0);
				} else {
					sljit_emit_op1(C, ch[k].op, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_SP), blitbuf + o);
					sljit_emit_op1(C, ch[k].op, SLJIT_MEM1(SLJIT_R0), o, SLJIT_R2, 0);
				}
	}
}

static void
instr(Ins *i)
{
	int k = i->cls;
	sljit_s32 w = k == Kw || k == Ks ? SLJIT_32 : 0;
	Opd d = slot(i->to), a, b;
	sljit_s32 op;

	if (iscmpop(i->op)) {
		cmp(i);
		return;
	}
	lastcmp = -1;
	switch (i->op) {
	case Oadd: op = SLJIT_ADD; goto bin;
	case Osub: op = SLJIT_SUB; goto bin;
	case Omul: op = SLJIT_MUL; goto bin;
	case Oand: op = SLJIT_AND; goto bin;
	case Oor: op = SLJIT_OR; goto bin;
	case Oxor: op = SLJIT_XOR; goto bin;
	case Oshl: op = SLJIT_MSHL; goto bin;
	case Oshr: op = SLJIT_MLSHR; goto bin;
	case Osar: op = SLJIT_MASHR; goto bin;
	bin:
		if (k == Ks || k == Kd) {
			op = i->op == Oadd ? SLJIT_ADD_F64 : i->op == Osub ? SLJIT_SUB_F64 : SLJIT_MUL_F64;
			goto fbin;
		}
		a = iop(i->arg[0], SLJIT_R0);
		b = iop(i->arg[1], SLJIT_R1);
		sljit_emit_op2(C, op | w, d.a, d.w, a.a, a.w, b.a, b.w);
		return;
	fbin:
		a = fop(i->arg[0], k, SLJIT_FR0);
		b = fop(i->arg[1], k, SLJIT_FR1);
		sljit_emit_fop2(C, op | w, d.a, d.w, a.a, a.w, b.a, b.w);
		return;
	case Odiv:
		if (k == Ks || k == Kd) {
			op = SLJIT_DIV_F64;
			goto fbin;
		}
		op = SLJIT_DIV_SW;
		goto div;
	case Oudiv: op = SLJIT_DIV_UW; goto div;
	case Orem: op = SLJIT_DIVMOD_SW; goto div;
	case Ourem: op = SLJIT_DIVMOD_UW; goto div;
	div:
		a = iop(i->arg[0], SLJIT_R0);
		sljit_emit_op1(C, movop(k), SLJIT_R0, 0, a.a, a.w);
		b = iop(i->arg[1], SLJIT_R1);
		sljit_emit_op1(C, movop(k), SLJIT_R1, 0, b.a, b.w);
		sljit_emit_op0(C, op | w);
		sljit_emit_op1(C, movop(k), d.a, d.w, i->op == Orem || i->op == Ourem ? SLJIT_R1 : SLJIT_R0, 0);
		return;
	case Oneg:
		if (k == Ks || k == Kd) {
			a = fop(i->arg[0], k, SLJIT_FR0);
			sljit_emit_fop1(C, SLJIT_NEG_F64 | w, d.a, d.w, a.a, a.w);
		} else {
			a = iop(i->arg[0], SLJIT_R0);
			sljit_emit_op2(C, SLJIT_SUB | w, d.a, d.w, SLJIT_IMM, 0, a.a, a.w);
		}
		return;
	case Ocopy:
		mov(k, d, i->arg[0]);
		return;
	case Ocast:   /* the bits, as the other class: from the slot as it is, or a constant's bits */
		if (rtype(i->arg[0]) == RTmp) {
			if (k == Ks || k == Kd) {
				sljit_emit_fop1(C, movop(k), SLJIT_FR0, 0, slot(i->arg[0]).a, slot(i->arg[0]).w);
				sljit_emit_fop1(C, movop(k), d.a, d.w, SLJIT_FR0, 0);
			} else
				sljit_emit_op1(C, movop(k), d.a, d.w, slot(i->arg[0]).a, slot(i->arg[0]).w);
		} else {   /* a constant: its bits (a float written as one: its own bits) */
			Con *c = &fn->con[i->arg[0].val];
			int64_t v = c->type == CBits ? c->bits.i : 0;
			if (c->type == CBits && c->flt == 2)
				memcpy(&v, &c->bits.d, 8);
			else if (c->type == CBits && c->flt == 1) {
				uint32_t x;
				memcpy(&x, &c->bits.s, 4);
				v = x;
			}
			if (k == Kd) {
				double x;
				memcpy(&x, &v, 8);
				sljit_emit_fset64(C, SLJIT_FR0, x);
				sljit_emit_fop1(C, movop(k), d.a, d.w, SLJIT_FR0, 0);
			} else if (k == Ks) {
				uint32_t u = (uint32_t)v;
				float x;
				memcpy(&x, &u, 4);
				sljit_emit_fset32(C, SLJIT_FR0, x);
				sljit_emit_fop1(C, movop(k), d.a, d.w, SLJIT_FR0, 0);
			} else
				sljit_emit_op1(C, movop(k), d.a, d.w, SLJIT_IMM, (sljit_sw)v);
		}
		return;
	case Oloadsb: op = SLJIT_MOV_S8; goto load;
	case Oloadub: op = SLJIT_MOV_U8; goto load;
	case Oloadsh: op = SLJIT_MOV_S16; goto load;
	case Oloaduh: op = SLJIT_MOV_U16; goto load;
	case Oloadsw: op = k == Kw ? SLJIT_MOV32 : SLJIT_MOV_S32; w = 0; goto load;
	case Oloaduw: op = k == Kw ? SLJIT_MOV32 : SLJIT_MOV_U32; w = 0; goto load;
	case Oload:
		a = mop(i->arg[0], SLJIT_R2);
		if (k == Ks || k == Kd) {
			sljit_emit_fop1(C, movop(k), SLJIT_FR0, 0, a.a, a.w);
			sljit_emit_fop1(C, movop(k), d.a, d.w, SLJIT_FR0, 0);
		} else
			sljit_emit_op1(C, movop(k), d.a, d.w, a.a, a.w);
		return;
	load:   /* (through a register: a narrow move to memory stores only its width) */
		a = mop(i->arg[0], SLJIT_R2);
		sljit_emit_op1(C, op | w, SLJIT_R0, 0, a.a, a.w);
		sljit_emit_op1(C, movop(k), d.a, d.w, SLJIT_R0, 0);
		return;
	case Ostoreb: op = SLJIT_MOV_U8; goto store;
	case Ostoreh: op = SLJIT_MOV_U16; goto store;
	case Ostorew: op = SLJIT_MOV32; goto store;
	case Ostorel: op = SLJIT_MOV; goto store;
	store:
		b = mop(i->arg[1], SLJIT_R2);
		a = iop(i->arg[0], SLJIT_R0);
		if (a.a != SLJIT_IMM && a.a != SLJIT_R0) {
			sljit_emit_op1(C, op == SLJIT_MOV ? SLJIT_MOV : SLJIT_MOV32, SLJIT_R0, 0, a.a, a.w);
			a = (Opd){SLJIT_R0, 0};
		}
		sljit_emit_op1(C, op, b.a, b.w, a.a, a.w);
		return;
	case Ostores:
	case Ostored:
		k = i->op == Ostores ? Ks : Kd;
		b = mop(i->arg[1], SLJIT_R2);
		a = fop(i->arg[0], k, SLJIT_FR0);
		if (a.a != SLJIT_FR0)
			sljit_emit_fop1(C, movop(k), SLJIT_FR0, 0, a.a, a.w);
		sljit_emit_fop1(C, movop(k), b.a, b.w, SLJIT_FR0, 0);
		return;
	case Oextsb: op = SLJIT_MOV_S8; goto ext;
	case Oextub: op = SLJIT_MOV_U8; goto ext;
	case Oextsh: op = SLJIT_MOV_S16; goto ext;
	case Oextuh: op = SLJIT_MOV_U16; goto ext;
	case Oextsw: op = SLJIT_MOV_S32; w = 0; goto ext;
	case Oextuw: op = SLJIT_MOV_U32; w = 0; goto ext;
	ext:
		a = iop(i->arg[0], SLJIT_R0);
		sljit_emit_op1(C, op | w, SLJIT_R0, 0, a.a, a.w);
		sljit_emit_op1(C, movop(k), d.a, d.w, SLJIT_R0, 0);
		return;
	case Oexts: op = SLJIT_CONV_F64_FROM_F32; k = Ks; goto conv;
	case Otruncd: op = SLJIT_CONV_F32_FROM_F64; k = Kd; goto conv;
	case Ostosi: op = i->cls == Kw ? SLJIT_CONV_S32_FROM_F32 : SLJIT_CONV_SW_FROM_F32; k = Ks; goto conv;
	case Odtosi: op = i->cls == Kw ? SLJIT_CONV_S32_FROM_F64 : SLJIT_CONV_SW_FROM_F64; k = Kd; goto conv;
	conv:
		a = fop(i->arg[0], k, SLJIT_FR0);
		sljit_emit_fop1(C, op, d.a, d.w, a.a, a.w);
		return;
	case Ostoui:
	case Odtoui:
		k = i->op == Ostoui ? Ks : Kd;
		if (i->cls == Kw) {   /* below 2^32: the signed conversion's lower half */
			a = fop(i->arg[0], k, SLJIT_FR0);
			sljit_emit_fop1(C, k == Ks ? SLJIT_CONV_SW_FROM_F32 : SLJIT_CONV_SW_FROM_F64, d.a, d.w, a.a, a.w);
		} else
			ftou64(d, i->arg[0], k);
		return;
	case Oswtof: op = SLJIT_CONV_F64_FROM_S32; goto itof;
	case Ouwtof: op = SLJIT_CONV_F64_FROM_U32; goto itof;
	case Osltof: op = SLJIT_CONV_F64_FROM_SW; goto itof;
	case Oultof: op = SLJIT_CONV_F64_FROM_UW; goto itof;
	itof:
		a = iop(i->arg[0], SLJIT_R0);
		sljit_emit_fop1(C, op | (k == Ks ? SLJIT_32 : 0), d.a, d.w, a.a, a.w);
		return;
	case Oalloc4: case Oalloc8: case Oalloc16:
		sljit_get_local_base(C, d.a, d.w, allocbase + allocoff[i->to.val]);
		return;
	case Odbgloc:
	case Onop:
		return;
	}
	abort();   /* (eligible() lets nothing else through) */
}

static void
jumpto(Blk *b, struct sljit_jump *j)
{
	jmps = realloc(jmps, (njmps + 1) * sizeof *jmps);
	if (!jmps)
		abort();
	jmps[njmps].j = j;
	jmps[njmps++].to = b;
}

/* by block: its phis are written by its predecessors' edges directly, not through their staging slots (see the top) */
static char *direct;

static void
phicopies(Blk *b, Blk *s)
{
	for (Phi *p = s->phi; p; p = p->link)
		mov(p->cls, direct[s->id] ? slot(p->to) : SP((sljit_sw)p->visit), phiarg(p, b));
}

static void
jump(Blk *b)
{
	Opd a;
	struct sljit_jump *j;
	Blk *s;
	int fuse;

	switch (b->jmp.type) {
	case Jjmp:
		phicopies(b, b->s1);
		if (b->s1 != b->link)
			jumpto(b->s1, sljit_emit_jump(C, SLJIT_JUMP));
		return;
	case Jjnz:   /* each edge's phi copies on the edge: s1's out of line, after s2's */
		fuse = rtype(b->jmp.arg) == RTmp && (int)b->jmp.arg.val == lastcmp;   /* on the compare's flags */
		a = iop(b->jmp.arg, SLJIT_R0);
		if (!fuse && a.a == SLJIT_IMM) {
			s = (int32_t)a.w ? b->s1 : b->s2;
			phicopies(b, s);
			if (s != b->link)
				jumpto(s, sljit_emit_jump(C, SLJIT_JUMP));
			return;
		}
		if (fuse)
			j = sljit_emit_jump(C, lastcond);
		else
			j = sljit_emit_cmp(C, SLJIT_NOT_EQUAL | SLJIT_32, a.a, a.w, SLJIT_IMM, 0);
		if (!b->s1->phi) {
			jumpto(b->s1, j);
			j = 0;
		}
		phicopies(b, b->s2);
		if (b->s2 != b->link || j)
			jumpto(b->s2, sljit_emit_jump(C, SLJIT_JUMP));
		if (j) {
			sljit_set_label(j, sljit_emit_label(C));
			phicopies(b, b->s1);
			jumpto(b->s1, sljit_emit_jump(C, SLJIT_JUMP));
		}
		return;
	case Jjtab:   /* (its targets' phis are staged: copies before the jump change no phi) */
		phicopies(b, b->s1);
		for (uint n = 0; n < b->ntab; n++)
			phicopies(b, b->tab[n]);
		{
		int k = rtype(b->jmp.arg) == RTmp ? fn->tmp[b->jmp.arg.val].cls : Kl;
		a = iop(b->jmp.arg, SLJIT_R0);
		sljit_emit_op1(C, k == Kw ? SLJIT_MOV_U32 : SLJIT_MOV, SLJIT_R0, 0, a.a, a.w);
		for (uint n = 0; n < b->ntab; n++)
			jumpto(b->tab[n], sljit_emit_cmp(C, SLJIT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, n));
		jumpto(b->s1, sljit_emit_jump(C, SLJIT_JUMP));
		return;
	}
	case Jhlt:
		named("abort", SLJIT_ARGS0V());
		return;
	case Jret0:
		if (retop == SLJIT_MOV_F64 || retop == SLJIT_MOV_F32) {
			sljit_emit_fset64(C, SLJIT_FR0, 0);
			sljit_emit_return(C, retop, SLJIT_FR0, 0);
		} else if (retop)
			sljit_emit_return(C, retop, SLJIT_IMM, 0);
		else
			sljit_emit_return_void(C);
		return;
	default: {
		static const int rk[] = {Kw, Kl, Ks, Kd, Kw, Kw, Kw, Kw};
		static const sljit_s32 ext[] = {SLJIT_MOV32_S8, SLJIT_MOV32_U8, SLJIT_MOV32_S16, SLJIT_MOV32_U16};
		int k = rk[b->jmp.type - Jretw];
		if (k == Ks || k == Kd) {
			a = fop(b->jmp.arg, k, SLJIT_FR0);
			sljit_emit_return(C, retop, a.a, a.w);
		} else if (isretbh(b->jmp.type)) {
			a = iop(b->jmp.arg, SLJIT_R0);
			sljit_emit_op1(C, ext[b->jmp.type - Jretsb], SLJIT_R0, 0, a.a, a.w);
			sljit_emit_return(C, SLJIT_MOV32, SLJIT_R0, 0);
		} else {
			a = iop(b->jmp.arg, SLJIT_R0);
			sljit_emit_return(C, retop, a.a, a.w);
		}
	}
	}
}

/* ---- unwinding ---- */

static const unsigned char dwreg[16] = {0, 2, 1, 3, 7, 6, 4, 5, 8, 9, 10, 11, 12, 13, 14, 15};

typedef struct { unsigned char *b; size_t n, cap; } Bytes;

static void
bput(Bytes *x, const void *p, size_t n)
{
	if (x->n + n > x->cap) {
		x->cap = (x->n + n) * 2 + 64;
		x->b = realloc(x->b, x->cap);
		if (!x->b)
			abort();
	}
	memcpy(x->b + x->n, p, n);
	x->n += n;
}

static void bbyte(Bytes *x, unsigned v) { unsigned char c = (unsigned char)v; bput(x, &c, 1); }
static void bu32(Bytes *x, uint32_t v) { bput(x, &v, 4); }
static void bu64(Bytes *x, uint64_t v) { bput(x, &v, 8); }

static void
buleb(Bytes *x, uint64_t v)
{
	do {
		unsigned char c = v & 0x7f;
		v >>= 7;
		bbyte(x, c | (v ? 0x80 : 0));
	} while (v);
}

/* the FDE of an sljit function from its prologue (see the top): 0 when the prologue is not one this reads */
static unsigned char *
frame(const unsigned char *p, size_t len)
{
	int reg[16], npush = 0;
	size_t i = 0, cie, fde;
	uint32_t n32;
	int64_t sub = 0;
	Bytes x = {0};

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
	if (sub <= 0 || i >= 64)   /* (the frame is never empty: there is always a sub) */
		return 0;
	/* the CIE: CFA = rsp + 8, the return address at CFA - 8 */
	cie = x.n;
	bu32(&x, 0);
	bu32(&x, 0);
	bbyte(&x, 1);
	bput(&x, "zR", 3);
	buleb(&x, 1);
	bbyte(&x, 0x78);   /* data alignment -8 (sleb) */
	bbyte(&x, 16);
	buleb(&x, 1);
	bbyte(&x, 0x00);   /* the FDE's addresses: absolute */
	bbyte(&x, 0x0c); bbyte(&x, 7); buleb(&x, 8);
	bbyte(&x, 0x80 | 16); buleb(&x, 1);
	while ((x.n - cie) % 8)
		bbyte(&x, 0);
	n32 = (uint32_t)(x.n - cie - 4);
	memcpy(x.b + cie, &n32, 4);
	/* the FDE: from the end of the prologue, CFA = rsp + 8 + 8 * pushes + sub, each pushed register in its slot */
	fde = x.n;
	bu32(&x, 0);
	bu32(&x, (uint32_t)(x.n - cie));
	bu64(&x, (uint64_t)(uintptr_t)p);
	bu64(&x, len);
	buleb(&x, 0);
	bbyte(&x, 0x40 | (unsigned)i);   /* advance_loc */
	bbyte(&x, 0x0e); buleb(&x, (uint64_t)(8 + 8 * npush + sub));   /* def_cfa_offset */
	for (int r = 0; r < npush; r++) {
		bbyte(&x, 0x80 | dwreg[reg[r]]);
		buleb(&x, (uint64_t)(2 + r));
	}
	while ((x.n - fde) % 8)
		bbyte(&x, 0);
	n32 = (uint32_t)(x.n - fde - 4);
	memcpy(x.b + fde, &n32, 4);
	bu32(&x, 0);
	return x.b;
}

/* ---- a function ---- */

static double
now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static char *
plainname(const char *s)
{
	char *r = xalloc(strlen(s) + 1), *q = r;
	if (s[0] != '"')
		return strcpy(r, s);
	for (s++; *s && *s != '"'; s++) {
		if (*s == '\\' && s[1])
			s++;
		*q++ = *s;
	}
	*q = 0;
	return r;
}

void *
qbesljit_fn(QbeSljit *s, Fn *f)
{
	double t0 = now();
	Ins *i, *a0;
	Blk *b;
	int npar = 0, nint = 0, nsaved = 0, nfloat = 0, ok;
	sljit_s32 types;
	SFn sf;

	fn = f;
	allocoff = xalloc((f->ntmp + 1) * sizeof *allocoff);
	ok = eligible(f);
	if (!ok) {
		free(allocoff);
		s->refused++;
		s->ms += now() - t0;
		if (s->debug)
			fprintf(stderr, "qbemir sljit: $%s: MIR's: %s\n", f->name, why);
		return 0;
	}
	memset(&sf, 0, sizeof sf);
	cur = &sf;
	C = sljit_create_compiler(NULL);
	if (!C)
		abort();
	/* the result and the parameters */
	retop = 0;
	for (b = f->start; b; b = b->link)
		if (isret(b->jmp.type) && b->jmp.type != Jret0) {
			static const sljit_s32 ro[] = {SLJIT_MOV32, SLJIT_MOV, SLJIT_MOV_F32, SLJIT_MOV_F64,
			                               SLJIT_MOV32, SLJIT_MOV32, SLJIT_MOV32, SLJIT_MOV32};
			retop = ro[b->jmp.type - Jretw];
			break;
		}
	types = SLJIT_ARG_RETURN(retop == SLJIT_MOV32 ? SLJIT_ARG_TYPE_32 : retop == SLJIT_MOV ? SLJIT_ARG_TYPE_W
	                         : retop == SLJIT_MOV_F32 ? SLJIT_ARG_TYPE_F32 : retop == SLJIT_MOV_F64 ? SLJIT_ARG_TYPE_F64
	                         : SLJIT_ARG_TYPE_RET_VOID);
	for (i = f->start->ins; i < &f->start->ins[f->start->nins] && ispar(i->op); i++) {
		npar++;
		if (i->cls == Ks || i->cls == Kd)
			types |= SLJIT_ARG_VALUE(i->cls == Ks ? SLJIT_ARG_TYPE_F32 : SLJIT_ARG_TYPE_F64, npar);
		else {
			types |= SLJIT_ARG_VALUE(i->cls == Kl && i->op == Opar ? SLJIT_ARG_TYPE_W : SLJIT_ARG_TYPE_32, npar);
			nint++;
		}
	}
	treg = xalloc((f->ntmp + 1) * sizeof *treg);
	nfltmp = 0;
	if (!getenv("QBEMIR_SLJIT_NOREG"))
		regalloc(f, nint, &nsaved, &nfloat);
	sljit_emit_enter(C, 0, types, 5 | SLJIT_ENTER_FLOAT(4 + nfloat), nint + nsaved, (sljit_s32)framesize);
	{   /* the parameters into their slots */
		int ni = 0, nf = 0;
		for (i = f->start->ins; i < &f->start->ins[npar]; i++) {
			Opd d = slot(i->to);
			if (i->cls == Ks || i->cls == Kd)
				sljit_emit_fop1(C, movop(i->cls), d.a, d.w, SLJIT_FR(nf++), 0);
			else {
				static const sljit_s32 ext[] = {SLJIT_MOV32_S8, SLJIT_MOV32_U8, SLJIT_MOV32_S16, SLJIT_MOV32_U16};
				sljit_s32 op = isparbh(i->op) ? ext[i->op - Oparsb] : movop(i->cls);
				sljit_emit_op1(C, op, SLJIT_R0, 0, SLJIT_S(ni++), 0);
				sljit_emit_op1(C, movop(i->cls), d.a, d.w, SLJIT_R0, 0);
			}
		}
	}
	curhot = 0;
	if (s->tier) {   /* tiering: count the entry; loopend[b] when b jumps back (a loop's last block) */
		curhot = xalloc(sizeof *curhot);
		curhot->count = (int32_t)s->tier;
		curhot->s = s;
		sf.hot = curhot;
		hotcheck();
		loopend = xalloc(f->nblk + 1);
		int *pos = xalloc((f->nblk + 1) * sizeof *pos), np = 0;
		for (b = f->start; b; b = b->link)
			pos[b->id] = np++;
		for (b = f->start; b; b = b->link) {
			loopend[b->id] = (b->s1 && pos[b->s1->id] <= pos[b->id]) || (b->s2 && pos[b->s2->id] <= pos[b->id]);
			for (uint n = 0; n < b->ntab; n++)
				loopend[b->id] |= pos[b->tab[n]->id] <= pos[b->id];
		}
		free(pos);
	}
	lbl = xalloc(f->nblk * sizeof *lbl);
	njmps = 0;
	{
		sljit_sw at = phibase;
		for (b = f->start; b; b = b->link)
			for (Phi *p = b->phi; p; p = p->link) {
				p->visit = (int)at;
				at += 8;
			}
	}
	/* a block's phis are written directly when no phi reads another phi of the block (the copies of an edge are then
	   independent of their order) and no jtab reaches it (its copies come before the jump) */
	direct = xalloc(f->nblk + 1);
	for (b = f->start; b; b = b->link) {
		direct[b->id] = 1;
		for (Phi *p = b->phi; p; p = p->link)
			for (uint n = 0; n < p->narg; n++)
				for (Phi *q = b->phi; q; q = q->link)
					if (req(p->arg[n], q->to))
						direct[b->id] = 0;
	}
	for (b = f->start; b; b = b->link)
		if (b->jmp.type == Jjtab) {
			direct[b->s1->id] = 0;
			for (uint n = 0; n < b->ntab; n++)
				direct[b->tab[n]->id] = 0;
		}
	for (b = f->start; b; b = b->link) {
		lbl[b->id] = sljit_emit_label(C);
		lastcmp = -1;
		for (Phi *p = direct[b->id] ? 0 : b->phi; p; p = p->link) {
			Opd d = slot(p->to);
			if (p->cls == Ks || p->cls == Kd) {
				sljit_emit_fop1(C, movop(p->cls), SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_SP), p->visit);
				sljit_emit_fop1(C, movop(p->cls), d.a, d.w, SLJIT_FR0, 0);
			} else
				sljit_emit_op1(C, movop(p->cls), d.a, d.w, SLJIT_MEM1(SLJIT_SP), p->visit);
		}
		if (curhot && loopend[b->id])
			hotcheck();
		i = b->ins;
		if (b == f->start)
			i += npar;
		for (; i < &b->ins[b->nins]; i++) {
			if (isarg(i->op)) {
				for (a0 = i; i->op != Ocall; i++)
					;
				callop(i, a0, i);
				lastcmp = -1;
				continue;
			}
			if (i->op == Ocall) {
				callop(i, i, i);
				lastcmp = -1;
				continue;
			}
			if (i->op == Oblit0) {
				blit(i->arg[0], i->arg[1], rsval(i[1].arg[0]));
				lastcmp = -1;
				i++;
				continue;
			}
			instr(i);
		}
		jump(b);
	}
	hotcalls();
	for (size_t n = 0; n < njmps; n++)
		sljit_set_label(jmps[n].j, lbl[jmps[n].to->id]);
	ok = sljit_get_compiler_error(C);
	sf.code = ok ? 0 : sljit_generate_code(C, 0, NULL);
	if (!sf.code)
		snprintf(why, sizeof why, "sljit error %d", ok ? ok : (int)sljit_get_compiler_error(C));
	ok = sf.code != 0;
	if (ok) {
		sf.len = sljit_get_generated_code_size(C);
		sf.xoff = sljit_get_executable_offset(C);
		for (size_t r = 0; r < sf.nref; r++)
			sf.ref[r].at = sf.ref[r].call ? sljit_get_jump_addr(sf.ref[r].j) : sljit_get_const_addr(sf.ref[r].k);
	}
	sljit_free_compiler(C);
	C = 0;
	free(lbl);
	free(allocoff);
	free(treg);
	free(direct);
	free(loopend);
	loopend = 0;
	curhot = 0;
	if (ok && !(sf.frame = frame(sf.code, sf.len))) {
		snprintf(why, sizeof why, "a prologue this file does not read");
		ok = 0;
	}
	sf.entry = sf.code;
	if (ok && sf.hot && !(sf.entry = sf.hot->stub = stubnew(s, sf.code))) {
		snprintf(why, sizeof why, "no memory for its stub");
		ok = 0;
	}
	if (!ok) {
		fnfree(&sf);
		s->refused++;
		s->ms += now() - t0;
		if (s->debug)
			fprintf(stderr, "qbemir sljit: $%s: MIR's: %s\n", f->name, why);
		return 0;
	}
	__register_frame(sf.frame);
	sf.name = plainname(f->name);
	s->fn = realloc(s->fn, (s->nfn + 1) * sizeof *s->fn);
	if (!s->fn)
		abort();
	s->fn[s->nfn++] = sf;
	s->made++;
	s->ms += now() - t0;
	if (s->debug)
		fprintf(stderr, "qbemir sljit: $%s: %zu bytes\n", f->name, sf.len);
	if (s->debug > 1)   /* QBEMIR_SLJIT_DEBUG=2: the code, in hex */
		for (size_t n = 0; n < sf.len; n++)
			fprintf(stderr, "%02x%s", ((unsigned char *)sf.code)[n], n + 1 < sf.len ? " " : "\n");
	return sf.entry;
}

void
qbesljit_bind(QbeSljit *s, void *(*item)(const char *))
{
	for (size_t n = s->nbound; n < s->nfn; n++) {
		SFn *f = &s->fn[n];
		for (size_t r = 0; r < f->nref; r++)
			f->ref[r].item = item(f->ref[r].name);
		f->bound = 1;
	}
	s->nbound = s->nfn;
}

void
qbesljit_drop(QbeSljit *s)
{
	for (size_t n = s->nbound; n < s->nfn; n++)
		fnfree(&s->fn[n]);
	s->nfn = s->nbound;
}

void
qbesljit_link(QbeSljit *s)
{
	for (size_t n = 0; n < s->nfn; n++) {
		SFn *f = &s->fn[n];
		if (!f->bound || f->linked)
			continue;
		for (size_t r = 0; r < f->nref; r++) {
			SRef *x = &f->ref[r];
			sljit_uw v = (sljit_uw)(uintptr_t)x->item->addr + (sljit_uw)x->off;
			if (x->call)
				sljit_set_jump_addr(x->at, v, f->xoff);
			else
				sljit_set_const(x->at, SLJIT_MOV, (sljit_sw)v, f->xoff);
		}
		f->linked = 1;
	}
}

void *
qbesljit_sym(QbeSljit *s, const char *name)
{
	for (size_t n = 0; n < s->nfn; n++)
		if (strcmp(s->fn[n].name, name) == 0)
			return s->fn[n].entry;
	return 0;
}

void
qbesljit_stats(QbeSljit *s, size_t *made, size_t *refused, double *ms)
{
	*made = s->made;
	*refused = s->refused;
	*ms = s->ms;
}
