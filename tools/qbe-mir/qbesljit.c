/* qbesljit: the sljit baseline tier of qbemir (docs/notes/qbe-mir.md, "sljit tier"; the interface is qbesljit.h).

   A function of QBE's parsed IL is compiled by sljit (3rd/sljit) when it is one this file takes:
   - not variadic, no env parameter or argument (env goes through qbemir's thread-local cell), no thread-local symbol;
   - integer and floating point arithmetic, comparisons, conversions, loads, stores, copies, casts, blit, jumps,
     jnz, jtab (a chain of compares), returns, hlt, calls, xadd and cmpxchg (qbemir's helpers), ehptr and ehsel;
     alloc of a constant size (at most 16-aligned) in a block on no loop (a slot of the frame);
   - exception tables (ehtype, ehpad, ..., or an eh.lp pad) when no landing pad has phis.
   Anything else is MIR's (qbemir.c), function by function. On another target than x86-64 SysV only what sljit's own
   calls take: at most 4 scalar parameters and arguments, nothing variadic, no aggregates, no exception tables.

   The code: every temporary has a stack slot (8 bytes; a w value is the lower half, as in qbemir.c), or a register
   (regalloc), and each instruction reads its operands from them, through sljit's memory operands or R0..R2/FR0..FR1,
   and writes the result's. A phi has a staging slot that each predecessor writes before its jump (qbemir.c's
   scheme). A compare followed by a jnz of its result branches on the flags. No optimization: the point is the
   compile time.

   Calls and parameters (x86-64 SysV): sljit's own call and entry take at most 4 scalar arguments. A call beyond that
   (more arguments, an aggregate by value, variadic, an aggregate result) is classified as QBE's amd64/sysv.c does:
   its arguments are written to an area at the bottom of the frame (the stack arguments at rsp, where the callee finds
   them, then one slot for each argument register), and a few raw instructions (sljit_emit_op_custom) load the
   registers from it, set al for a variadic call and call through r11. A function beyond sljit's entry declares no
   parameters to sljit and stores its argument registers in that area first; its stack arguments are read from the
   CFA, rsp plus a constant patched once the code is made (8 + the prologue's pushes + its frame). An aggregate result
   in registers is stored from rax, rdx, xmm0 and xmm1 into a buffer of the frame; one in memory gets the buffer's
   address as the hidden first argument. A function's own aggregate result is loaded into those registers before an
   sljit return that does not touch them, or copied to the hidden pointer.

   Symbols: the address of a symbol is a patchable constant (sljit_emit_const), a direct call a rewritable call
   (SLJIT_REWRITABLE_JUMP); both are patched by qbesljit_link with the address MIR_link gives the symbol's MIR item.
   So an sljit function can call MIR's functions (through their thunks), C functions and other sljit functions, and
   be called by them.

   Unwinding: sljit writes no unwind information, so this file does, like qbemir.c for MIR's code. On x86-64 SysV,
   sljit's prologue pushes the callee-saved registers it uses and then subtracts the frame's size from rsp, and rsp
   then stays put until the epilogue (stack arguments are written into the frame, not pushed). The prologue is read
   back from the code, and the FDE says, from the end of the prologue: CFA = rsp + 8 + 8 * pushes + frame size, each
   pushed register in its slot.

   Exceptions: as in MIR's code (qbemir.c, "exceptions"), the personality is qbemir's wrapper, which lands at the
   call's own return address as if the call had returned, the stack and the callee-saved registers restored by the
   unwinder. A call with a landing pad tests qbemir's count of landed exceptions after it, and on that rare path goes
   to an out-of-line stub that takes this thread's exception (qbemir.eh.take: none when the count was another
   thread's, and back after the call) and its selector into two frame slots, which ehptr and ehsel read, then jumps
   to the pad. The LSDA (qbemir.c's qmsl_ehacts and qmsl_lsda) lists each call site by the labels around its call
   instruction; it and the FDE with the personality are made in qbesljit_link, when the typeinfos have addresses. */

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unwind.h>

#include "sljitLir.h"
#include "mir.h"
#include "qbesljit.h"
#include "qbemir-elf.h"
/* QBE after sljit and MIR (its macros) */
#include "all.h"

extern void __register_frame(void *);
extern void __deregister_frame(void *);

/* x86-64 SysV: calls and parameters beyond sljit's (raw instructions), exception tables (the FDE is read from the
   prologue) */
#if (defined SLJIT_CONFIG_X86_64 && SLJIT_CONFIG_X86_64) && !defined _WIN64
#define SYSV 1
#else
#define SYSV 0
#endif

/* a symbol the code refers to: a constant (an address; a thread-local symbol's offset in the block when tls) or a
   rewritable call, patched by qbesljit_link; or a typeinfo of the LSDA (tyid > 0), only bound; or (hot, not bound)
   one of tiering's addresses (QSL_HOTCOUNT...), a constant already in place, which the code cache moves */
typedef struct {
	char *name;
	int64_t off;
	MIR_item_t item;
	int call, tyid, tls;
	int hot;           /* one of tiering's or qbesljit's own addresses (QSL_HOTCOUNT...): patched again by the code cache */
	int cell;          /* a call through a cell: the constant is the cell's address (see cellref) */
	sljit_uw cellv;    /* the cell, unless the callee's stub has one */
	struct sljit_const *k;   /* (while compiling) */
	struct sljit_jump *j;
	struct sljit_label *l;   /* (QSL_EHTLS: the label after the instruction, its offset in the 4 bytes before) */
	sljit_uw at;
} SRef;

/* a function's exception tables, made into an LSDA by qbesljit_link */
typedef struct {
	int kind;
	void *pers;
	QmslSite *site;   /* (offsets in the code) */
	size_t nsite;
	unsigned char *act, *spec;
	size_t nact, nspec;
	int types, nty;
	unsigned char *lsda;
} SEh;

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
	SEh *eh;
	unsigned char *frame;   /* the FDE registered (__register_frame) */
	int bound, linked;
	int put;   /* loaded by qbesljit_put (from qbemir's code cache): code from sljit_malloc_exec */
	char *file;   /* its source file (qbesljit_srcfile) and the code address of each dbgloc line, for GDB */
	QbemirGdbLine *lines;
	size_t nline;
	int dyn;            /* dynamic allocs: its unwinding frees their area (dynpers) */
	sljit_sw dynoff;    /* (while compiling) dynslot */
} SFn;

struct QbeSljit {
	SFn *fn;
	size_t nfn, nbound;
	size_t made, refused;
	double ms;
	int debug, force, lastref;   /* QBEMIR_SLJIT_DEBUG, QBEMIR_SLJIT_FORCE; the last function refused */
	const char *mir;   /* QBEMIR_SLJIT_MIR: names of functions left to MIR, separated by commas (for tests) */
	int ehtls;   /* the test after a call with a landing pad reads this thread's flag at fs:off (see ehtest) */
	/* tiering: each function's count to start with (0: no tiering), what is called when it runs out, and the stubs'
	   executable memory (chunks of sljit's allocator, kept until qbesljit_free) */
	long tier;
	void *(*hot)(void *, void *);
	void *hotarg;
	unsigned char *stubs;
	size_t nstubs;
	void **chunks;
	size_t nchunks;
	/* GDB's JIT interface (qbesljit_gdb): whether to register, and the objects registered (qbemir_gdb_add) */
	int gdb;
	void **gdbobj;
	size_t ngdbobj;
	char *srcfile;
};

static int tlsflagoff(void);

QbeSljit *
qbesljit_new(void)
{
	QbeSljit *s = calloc(1, sizeof *s);
	if (s) {
		const char *e = getenv("QBEMIR_SLJIT_EHTLS");
		s->debug = getenv("QBEMIR_SLJIT_DEBUG") ? atoi(getenv("QBEMIR_SLJIT_DEBUG")) : 0;
		s->force = getenv("QBEMIR_SLJIT_FORCE") && *getenv("QBEMIR_SLJIT_FORCE");
		s->ehtls = !(e && strcmp(e, "0") == 0) && tlsflagoff();   /* (=0: MIR's choice of test, for tests) */
		s->mir = getenv("QBEMIR_SLJIT_MIR");
	}
	return s;
}

static void dynunreg(SFn *);

static void
fnfree(SFn *f)
{
	if (f->dyn && f->frame)
		dynunreg(f);
	if (f->frame) {
		__deregister_frame(f->frame);
		free(f->frame);
	}
	if (f->code && f->put)
		sljit_free_exec(f->code);
	else if (f->code)
		sljit_free_code(f->code, NULL);
	free(f->hot);   /* (its stub stays in its chunk) */
	free(f->file);
	free(f->lines);
	for (size_t r = 0; r < f->nref; r++)
		free(f->ref[r].name);
	free(f->ref);
	if (f->eh) {
		free(f->eh->site);
		free(f->eh->act);
		free(f->eh->spec);
		free(f->eh->lsda);
		free(f->eh);
	}
	free(f->name);
}

void
qbesljit_free(QbeSljit *s)
{
	if (!s)
		return;
	for (size_t n = 0; n < s->ngdbobj; n++)   /* (before the code goes) */
		qbemir_gdb_remove(s->gdbobj[n]);
	free(s->gdbobj);
	free(s->srcfile);
	for (size_t n = 0; n < s->nfn; n++)
		fnfree(&s->fn[n]);
	free(s->fn);
	for (size_t n = 0; n < s->nchunks; n++)
		sljit_free_exec(s->chunks[n]);
	free(s->chunks);
	free(s);
}

static void *
xalloc(size_t n)
{
	void *p = calloc(1, n ? n : 1);
	if (!p)
		abort();
	return p;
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

/* a stub of this context's (its entry, 16-aligned in a chunk) */
static int
isstub(QbeSljit *s, sljit_uw v)
{
	for (size_t n = 0; n < s->nchunks; n++)
		if (v >= (sljit_uw)(uintptr_t)s->chunks[n] && v < (sljit_uw)(uintptr_t)s->chunks[n] + 4096 && !(v & 15))
			return 1;
	return 0;
}

void
qbesljit_retarget(QbeSljit *s, void *entry, void *code)
{
	if (code && isstub(s, (sljit_uw)(uintptr_t)entry))
		__atomic_store_n((void **)((unsigned char *)entry + 8), code, __ATOMIC_RELEASE);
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

/* ---- dynamic allocs (see dynamic() below) ----
   The area of a frame is a chain of blocks, each from malloc with a header of 16 bytes (the link; the data stays
   16-aligned), its head in the frame's dynslot, 0 on entry. Every return frees the chain. An exception that unwinds
   the frame without landing in it frees it too: the FDE of such a function names dynpers as its personality, which
   calls the function's own (its exception tables', if any) and, on the cleanup phase, when that one lets the
   exception pass, frees the chain it finds in the slot, at the frame's rsp (what _Unwind_GetCFA gives a personality:
   the CFA of the frame below, rsp at the call) plus dynslot, registered by the code's address. A longjmp over the
   frame leaks it (as C allows for a VLA). */
static void *
dynalloc(void **head, sljit_uw n)
{
	void **b = malloc(16 + (n ? n : 1));
	if (!b)
		abort();
	b[0] = *head;
	*head = b;
	return b + 2;
}

static void
dynfree(void *head)
{
	while (head) {
		void *next = *(void **)head;
		free(head);
		head = next;
	}
}

typedef _Unwind_Reason_Code (*DynReal)(int, _Unwind_Action, _Unwind_Exception_Class, struct _Unwind_Exception *,
                                       struct _Unwind_Context *);
typedef struct DynFn { uintptr_t start; int64_t off; DynReal real; struct DynFn *next; } DynFn;
static DynFn *dynfns;
static pthread_mutex_t dynlock = PTHREAD_MUTEX_INITIALIZER;

static _Unwind_Reason_Code
dynpers(int v, _Unwind_Action a, _Unwind_Exception_Class c, struct _Unwind_Exception *ue, struct _Unwind_Context *uc)
{
	uintptr_t start = _Unwind_GetRegionStart(uc);
	DynFn *d;
	_Unwind_Reason_Code r;

	pthread_mutex_lock(&dynlock);
	for (d = dynfns; d && d->start != start; d = d->next)
		;
	pthread_mutex_unlock(&dynlock);
	if (!d)
		return _URC_CONTINUE_UNWIND;
	r = d->real ? d->real(v, a, c, ue, uc) : _URC_CONTINUE_UNWIND;
	if ((a & _UA_CLEANUP_PHASE) && r == _URC_CONTINUE_UNWIND) {
		void **slot = (void **)(_Unwind_GetCFA(uc) + d->off);
		void *h = *slot;
		*slot = 0;
		dynfree(h);
	}
	return r;
}

/* the personality of f's FDE: dynpers, registered with the function's own (pers, or none) */
static void *
dynreg(SFn *f, void *pers)
{
	DynFn *d;
	if (!f->dyn)
		return pers;
	d = calloc(1, sizeof *d);
	if (!d)
		abort();
	d->start = (uintptr_t)f->code;
	d->off = (int64_t)f->dynoff;
	d->real = (DynReal)pers;
	pthread_mutex_lock(&dynlock);
	d->next = dynfns;
	dynfns = d;
	pthread_mutex_unlock(&dynlock);
	return (void *)dynpers;
}

static void
dynunreg(SFn *f)
{
	pthread_mutex_lock(&dynlock);
	for (DynFn **p = &dynfns; *p; p = &(*p)->next)
		if ((*p)->start == (uintptr_t)f->code) {
			DynFn *d = *p;
			*p = d->next;
			free(d);
			break;
		}
	pthread_mutex_unlock(&dynlock);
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

/* The frame, from rsp up: the stack arguments of calls (outstk bytes), the argument registers' area (argarea: 6
   integer, then 8 SSE, 8 bytes each), each temporary's slot (8 bytes from tbase), each phi's staging slot, the allocs,
   the aggregate buffers (xbase: aggregate parameters passed in registers, aggregate results of calls), the exception
   and the selector a landing pad reads, the hidden result pointer, this thread's block of thread-local data, a
   variadic function's CFA, the head of the dynamic allocs' area (dynslot, see dynalloc), the address of this thread's
   flag of a landed exception (flagslot, see ehtest), the frame record (frecslot, see pbframe), a variadic function's
   register save area (va_list's: 6 integer registers, then 8 SSE ones of 16 bytes), a blit buffer. */
static sljit_sw outstk, argarea, tbase, phibase, allocbase, xbase, ehslot, retslot, tlsslot, cfaslot, dynslot, flagslot,
                frecslot, rsa, blitbuf, framesize;
static sljit_sw *allocs, xat;   /* each alloc's place, in the order of the code; the aggregate buffers' next */
static size_t nalloc, atalloc;
static int abipar;   /* the parameters (or the result) are beyond sljit's entry: read from the argument registers */
static int needtls;  /* thread-local symbols or env: this thread's block (qbemir.tls.base) on entry */
static int ndyn;     /* the dynamic allocs (dynamic()) */
/* (x86-64 SysV) the function calls __pathb_retaddr or __pathb_frameaddr (__builtin_return_address,
   __builtin_frame_address), qbemir's helpers that read the caller's rbp as a frame pointer: the record at 0(%rbp) the
   caller's rbp, at 8(%rbp) the return address, as MIR's and QBE's code keep it. Such a function keeps one: the
   frame's 16 bytes at frecslot get rbp as it was on entry and the return address (from the CFA, a constant patched
   as the stack arguments' is), and rbp points to them for the whole body. sljit's rbp is SLJIT_S4, so the register
   allocator uses S0-S3 only, and the entry declares 5 saved registers: sljit's prologue pushes rbp and its returns
   pop it, and the FDE (read from the prologue) tells the unwinder where it is, so a landing pad gets it back too.
   A callee that walks the chain (__builtin_frame_address(1)) gets this function's record, then its caller's. */
static int pbframe;
#define PBFRAME_S 4   /* the saved registers the allocator may use in such a function */

/* exception tables: their kind (qbemir.c's ehkind: 1 C++, 2 eh.lp), the pads by index (padof: by block id, -1) */
static int ehkind, npads, *padof;
static Blk **pads;

#define A_INT 0      /* argument register index: 0..5 rdi rsi rdx rcx r8 r9, 6..13 xmm0..xmm7 */
#define A_SSE 6
#define NAREG 14

/* where an argument or a parameter goes (x86-64 SysV): registers (an aggregate's eightbytes each in reg[n]), or the
   stack at off */
typedef struct {
	int stk, reg[2], agg, ncls, cls[2];
	sljit_sw off;
	uint64_t size, align;
} Loc;

static void
aggclass(Loc *l, int ty)
{
	qmsl_typclass(ty, &(int){0}, &l->ncls, l->cls, &l->size, &l->align);
	l->agg = 1;
}

/* the places of a call's arguments (a0..a1) or a function's parameters, as QBE's amd64/sysv.c argsclass: the hidden
   result pointer first when retmem; *stk the stack arguments' size (a multiple of 16), *nsse the SSE registers used,
   *va whether variadic. An env argument or parameter has none (stk -1). Also clsgp, the integer registers used, and
   clsstk, the stack arguments' size before its rounding (a variadic function's va_start). */
static int clsgp;
static sljit_sw clsstk;

static int
classify(Ins *a0, Ins *a1, int retmem, Loc *loc, sljit_sw *stk, int *nsse, int *va)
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
			int inmem, ng = 0, nf = 0;
			qmsl_typclass(a->arg[0].val, &inmem, &l->ncls, l->cls, &l->size, &l->align);
			l->agg = 1;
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
	clsgp = gp;
	clsstk = off;
	return 0;
}

/* the size of a call's aggregate result buffer (aligned beyond the frame's 16: room to align its address, bufat) */
static sljit_sw
aggbuf(int ty, Loc *l)
{
	aggclass(l, ty);
	return (sljit_sw)((l->size + 15) & -16) + (l->align > 16 ? (sljit_sw)l->align : 0);
}

/* by block: on a loop (between a jump back, in the IL's order of blocks, and its target; any cycle is covered) */
static char *loopblk;
static int *bpos;

static void
loops(Fn *f)
{
	int nb = 0;
	Blk *b;

	loopblk = xalloc(f->nblk + 1);
	bpos = xalloc((f->nblk + 1) * sizeof *bpos);
	for (b = f->start; b; b = b->link)
		bpos[b->id] = nb++;
	for (b = f->start; b; b = b->link) {
		Blk *s[2] = {b->s1, b->s2};
		for (int k = 0; k < 2; k++)
			if (s[k] && bpos[s[k]->id] <= bpos[b->id])
				for (Blk *c = s[k]; c && c != b->link; c = c->link)
					loopblk[c->id] = 1;
		for (uint n = 0; n < b->ntab; n++)
			if (bpos[b->tab[n]->id] <= bpos[b->id])
				for (Blk *c = b->tab[n]; c && c != b->link; c = c->link)
					loopblk[c->id] = 1;
	}
}

/* An alloc is a slot of the frame when it is in the start block (as in QBE), or in a block on no loop and of a
   constant size (at most 256 KB). Any other is dynamic: QBE's alloc in a loop is a new one on each iteration, all of
   them freed at the return. rsp cannot move for them (the FDE's one rule, and the stack arguments at rsp), so they
   come from a growing area off the stack: blocks of malloc chained from a frame slot (dynslot), which every return
   frees (dynalloc, dynfree), and so does an exception that unwinds the frame (dynpers, the frame's personality). */
static int
dynamic(Blk *b, Ins *i)
{
	Con *c;
	if (rtype(i->arg[0]) != RCon || (c = &fn->con[i->arg[0].val])->type != CBits || c->bits.i < 0
	|| c->bits.i > (1 << 18))
		return 1;
	return b != fn->start && loopblk[b->id];
}

/* the exception tables' kind and pads (qbemir.c's ehsetup) */
static void
ehsetup(Fn *f)
{
	ehkind = npads = 0;
	padof = xalloc((f->nblk + 1) * sizeof *padof);
	for (uint n = 0; n < f->nblk; n++)
		padof[n] = -1;
	pads = xalloc((f->nehpad + 2) * sizeof *pads);
	if (f->ehtab && (f->nehpad || f->ehnoexc || f->nehspec)) {
		ehkind = 1;
		for (uint k = 0; k < f->nehpad; k++) {
			pads[npads] = f->ehpads[k];
			padof[f->ehpads[k]->id] = npads++;
		}
	} else if (f->eh_lp) {
		ehkind = 2;
		pads[0] = f->eh_lp;
		padof[f->eh_lp->id] = 0;
		npads = 1;
	}
}

/* a direct call of a callee the function lists with ehnothrow (QBE's emit.c ehnothrowcall) */
static int
nothrowcall(Ins *i)
{
	Con *c;

	if (!fn->nehnothrow || rtype(i->arg[0]) != RCon)
		return 0;
	c = &fn->con[i->arg[0].val];
	if (c->type != CAddr || c->bits.i != 0)
		return 0;
	for (uint k = 0; k < fn->nehnothrow; k++)
		if (fn->ehnothrow[k] == c->sym.id)
			return 1;
	return 0;
}

/* the call site of a call of block b (qbemir.c's callsite, QBE's emit.c ehcsbegin): *entry when the LSDA lists it;
   the landing pad's index, or -1 */
static int
callsite(Blk *b, Ins *i, int *entry)
{
	*entry = 0;
	if (ehkind == 2) {
		*entry = b != fn->eh_lp;
		return *entry ? 0 : -1;
	}
	if (ehkind != 1 || nothrowcall(i))
		return -1;
	switch (b->ehmode) {
	case EhPad:
		*entry = 1;
		return padof[b->ehlp->id];
	case EhTerm:
		return -1;
	default:
		*entry = !fn->ehnoexc;
		return -1;
	}
}

static int
eligible(Fn *f)
{
	Blk *b;
	Ins *i, *a;
	int npar = 0, rk = -1, retmem = 0;
	sljit_sw nphi = 0, asz = 0, xsz = 0;
	Loc l;

	outstk = 0;
	abipar = 0;
	needtls = 0;
	nalloc = 0;
	ndyn = 0;
	pbframe = 0;
	if (f->vararg) {
		if (!SYSV)
			return refuse("variadic%s", "");
		abipar = 1;
	}
	if (f->retty >= 0) {
		if (!SYSV)
			return refuse("aggregate result%s", "");
		qmsl_typclass(f->retty, &retmem, &l.ncls, l.cls, &l.size, &l.align);
		abipar = 1;
	}
	if (haseh(f)) {
		if (!SYSV)
			return refuse("exception tables%s", "");
		if (!qmsl_personality(ehkind))
			return refuse("exception tables without their personality in the process%s", "");
		for (int k = 0; k < npads; k++)
			if (pads[k]->phi)
				return refuse("a landing pad with phis%s", "");
	}
	for (int c = 0; c < f->ncon; c++)
		if (f->con[c].type == CAddr && (f->con[c].sym.type & SThr))
			needtls = 1;
	for (i = f->start->ins; i < &f->start->ins[f->start->nins] && ispar(i->op); i++) {
		if ((i->op == Oparc || i->op == Opare) && !SYSV)
			return refuse("an aggregate or env parameter%s", "");
		npar++;
		if (i->op == Oparc || i->op == Opare)
			abipar = 1;
		needtls |= i->op == Opare;
	}
	if (npar > 4) {
		if (!SYSV)
			return refuse("more than 4 parameters%s", "");
		abipar = 1;
	}
	if (abipar) {   /* the aggregate parameters passed in registers: a buffer each */
		Loc *pl = xalloc((npar + 1) * sizeof *pl);
		sljit_sw stk;
		int ns, va;
		classify(f->start->ins, f->start->ins + npar, retmem, pl, &stk, &ns, &va);
		for (int n = 0; n < npar; n++)
			if (pl[n].agg && !pl[n].stk)
				xsz += 16;
		free(pl);
	}
	for (b = f->start; b; b = b->link) {
		for (Phi *p = b->phi; p; p = p->link)
			nphi++;
		if (b->jmp.type == Jretc && f->retty < 0)
			return refuse("an aggregate return in a function of no aggregate result%s", "");
		if (isret(b->jmp.type) && b->jmp.type != Jret0 && b->jmp.type != Jretc) {
			if (rk >= 0 && rk != b->jmp.type)
				return refuse("returns of different types%s", "");
			rk = b->jmp.type;
		}
		if (!isret(b->jmp.type) && b->jmp.type != Jjmp && b->jmp.type != Jjnz && b->jmp.type != Jjtab
		&& b->jmp.type != Jhlt)
			return refuse("a jump of kind %s", "?");
		for (i = b->ins; i < &b->ins[b->nins]; i++) {
			if (ispar(i->op)) {
				if (b != f->start || i >= f->start->ins + npar)
					return refuse("a parameter after the start%s", "");
				continue;
			}
			if (isarg(i->op) || i->op == Ocall) {
				int n = 0, cplx = 0;
				Ins *a0 = i;
				for (a = i; a < &b->ins[b->nins] && a->op != Ocall; a++) {
					if (!isarg(a->op))
						return refuse("arguments mixed with instruction %s", optab[a->op].name);
					if (a->op == Oarge)
						needtls = 1;
					if (a->op == Oargc || a->op == Oargv || a->op == Oarge)
						cplx = 1;
					else
						n++;
				}
				if (a == &b->ins[b->nins])
					return refuse("arguments without a call%s", "");
				/* __builtin_return_address and __builtin_frame_address: qbemir's helpers read the caller's rbp
				   as a frame pointer, which such a function keeps (pbframe) */
				if (rtype(a->arg[0]) == RCon && f->con[a->arg[0].val].type == CAddr) {
					const char *nm = str(f->con[a->arg[0].val].sym.id);
					if (strcmp(nm, "__pathb_retaddr") == 0 || strcmp(nm, "__pathb_frameaddr") == 0) {
						if (!SYSV)
							return refuse("a call of %s (it reads the frame pointer)", nm);
						pbframe = 1;
					}
				}
				if (rtype(a->arg[1]) == RType)
					cplx = 1;
				if (n > 4)
					cplx = 1;
				if (cplx && !SYSV)
					return refuse("a call beyond sljit's (more than 4 arguments, aggregates, env or variadic)%s", "");
				if (cplx) {
					Loc *al = xalloc((a - a0 + 1) * sizeof *al);
					sljit_sw stk, sz;
					int ns, va, rm = 0;
					if (rtype(a->arg[1]) == RType) {
						if ((sz = aggbuf(a->arg[1].val, &l)) > (1 << 20)) {
							free(al);
							return refuse("a call's aggregate result beyond 1 MB%s", "");
						}
						int inmem;
						qmsl_typclass(a->arg[1].val, &inmem, &l.ncls, l.cls, &l.size, &l.align);
						rm = inmem;
						xsz += sz;
					}
					classify(a0, a, rm, al, &stk, &ns, &va);
					free(al);
					if (stk > outstk)
						outstk = stk;
				}
				i = a;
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
			case Odbgloc: case Onop: case Oxadd: case Ocmpxchg0:
				continue;
			case Ocmpxchg1:
				if (rtype(i->arg[0]) != RTmp)
					return refuse("cmpxchg1 without its pair%s", "");
				continue;
			case Ovaarg:
				if (!SYSV)
					return refuse("vaarg%s", "");
				continue;
			case Ovastart:
				if (!f->vararg)
					return refuse("vastart in a function not variadic%s", "");
				continue;
			case Oehptr: case Oehsel:
				if (!ehkind)
					return refuse("ehptr or ehsel without exception tables%s", "");
				continue;
			case Oblit0:
				if (i+1 == &b->ins[b->nins] || i[1].op != Oblit1)
					return refuse("blit0 without blit1%s", "");
				i++;
				continue;
			case Oalloc4: case Oalloc8: case Oalloc16: {
				Con *c;
				if (rtype(i->to) != RTmp)
					return refuse("an alloc of no temporary%s", "");
				if (dynamic(b, i)) {   /* (the growing area: dynalloc) */
					ndyn++;
					continue;
				}
				c = &f->con[i->arg[0].val];
				asz = (asz + 15) & -16;
				allocs = realloc(allocs, (nalloc + 1) * sizeof *allocs);
				if (!allocs)
					abort();
				allocs[nalloc++] = asz;
				asz += c->bits.i;
				continue;
			}
			default:
				return refuse("instruction %s", optab[i->op].name);
			}
		}
	}
	argarea = outstk;
	tbase = SYSV ? argarea + NAREG * 8 : 0;
	phibase = tbase + (sljit_sw)f->ntmp * 8;
	allocbase = (phibase + nphi * 8 + 15) & -16;
	xbase = (allocbase + asz + 15) & -16;
	ehslot = xbase + xsz;
	retslot = ehslot + 16;
	tlsslot = retslot + 8;
	cfaslot = tlsslot + 8;
	dynslot = cfaslot + 8;
	flagslot = dynslot + 8;
	frecslot = flagslot + 8;
	rsa = (frecslot + 16 + 15) & -16;
	blitbuf = rsa + (f->vararg ? 176 : 0);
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
static Blk *curblk;
static Ref *cxaddr, *cxexp;   /* by temporary: a cmpxchg0's address and expected value, for its cmpxchg1 */

/* the exception tables' call sites (the labels around each call) and the stubs to the pads */
typedef struct { struct sljit_label *a, *b; int pad; } CSite;
static CSite *csites;
static size_t ncsite;
typedef struct { struct sljit_jump *j; struct sljit_label *back; int pad; } Stub;
static Stub *stubs;
static size_t nstub;

typedef struct { sljit_s32 a; sljit_sw w; } Opd;

#define SP(off) ((Opd){SLJIT_MEM1(SLJIT_SP), (off)})

/* a temporary's home: its register (treg), or its slot; the floating point ones in registers (fltmp) */
static sljit_s32 *treg;
static int fltmp[16], nfltmp;

static Opd
slot(Ref r)
{
	if (treg[r.val])
		return (Opd){treg[r.val], 0};
	return SP(tbase + (sljit_sw)r.val * 8);
}

/* tiering (see hotcheck): the function's count, the blocks that end a loop (they jump back to an earlier block, or
   to themselves), and the register the loops count in (0: in memory) */
static SHot *curhot;
static char *loopend;
static sljit_s32 lcreg;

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
			if (i->op == Ocall || i->op == Oxadd || i->op == Ocmpxchg1 || (i->op == Oblit1 && rsval(i->arg[0]) > 64))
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
	int64_t lcw = 0;   /* tiering's count at the loop ends (hotcheck): a load and a store each, so twice the weight */
	int nsmax = pbframe ? PBFRAME_S : 6;   /* (S4 is rbp, the frame pointer of pbframe) */
	for (int n = 0; loopend && n < nb; n++)
		if (loopend[blk[n]->id])
			lcw += 2 * bw[n];
	for (;;) {   /* the heaviest first (a few registers: a scan for each) */
		int best = 0, isf;
		for (int t = Tmp0; t < f->ntmp; t++)
			if (wt[t] > 1 && !treg[t] && (best == 0 || wt[t] > wt[best])) {
				isf = f->tmp[t].cls == Ks || f->tmp[t].cls == Kd;
				if (isf ? wt[t] > 2 * callw && nfl < 11 : nint + ni < nsmax)
					best = t;
			}
		if (lcw > 1 && !lcreg && nint + ni < nsmax
		&& (!best || f->tmp[best].cls == Ks || f->tmp[best].cls == Kd || lcw >= wt[best])) {
			lcreg = SLJIT_S(nint + ni++);
			continue;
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

static SRef *
newref(const char *name)
{
	SRef *r;
	cur->ref = realloc(cur->ref, (cur->nref + 1) * sizeof *cur->ref);
	if (!cur->ref)
		abort();
	r = &cur->ref[cur->nref++];
	memset(r, 0, sizeof *r);
	r->name = strdup(name);
	return r;
}

static void
addref(Con *c, int call, struct sljit_const *k, struct sljit_jump *j)
{
	SRef *r = newref(str(c->sym.id));
	r->off = call ? 0 : c->bits.i;
	r->call = call;
	r->k = k;
	r->j = j;
	if (j)   /* until qbesljit_link */
		sljit_set_target(j, (sljit_uw)(uintptr_t)abort);
}

/* a symbol's address in register reg: a thread-local one is this thread's block plus its offset */
static Opd
symreg(Con *c, sljit_s32 reg)
{
	addref(c, 0, sljit_emit_const(C, SLJIT_MOV, reg, 0, 0), 0);
	if (c->sym.type & SThr) {
		cur->ref[cur->nref - 1].tls = 1;
		sljit_emit_op2(C, SLJIT_ADD, reg, 0, reg, 0, SLJIT_MEM1(SLJIT_SP), tlsslot);
	}
	return (Opd){reg, 0};
}

/* With tiering, a call by name goes through a cell, call [reg], reg the cell's address (a patched constant): for an
   sljit function of this context, the target word of its stub (so the call goes straight to its current code, sljit's
   or, once tiered, MIR's, without the stub's jump); for anything else a word of the reference, its address. */
static void
cellref(Con *c, sljit_s32 reg)
{
	addref(c, 0, sljit_emit_const(C, SLJIT_MOV, reg, 0, 0), 0);
	cur->ref[cur->nref - 1].cell = 1;
}


static int
calledbycell(Ref r)
{
	Con *c;
	return curhot && rtype(r) == RCon && (c = &fn->con[r.val])->type == CAddr && c->bits.i == 0
	       && !(c->sym.type & SThr);
}

/* a symbol by name, as a constant of the IL */
static Con
namecon(const char *name)
{
	Con c;
	memset(&c, 0, sizeof c);
	c.type = CAddr;
	c.sym.id = intern((char *)name);
	return c;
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

/* an integer operand in register reg */
static void
inreg(Ref r, sljit_s32 reg)
{
	Opd a = iop(r, reg);
	if (a.a != reg)
		sljit_emit_op1(C, SLJIT_MOV, reg, 0, a.a, a.w);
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

/* the function's dbgloc lines, when it has a source file (qbesljit_srcfile): a label at each */
static int dbglines;
static struct { struct sljit_label *l; uint32_t line; } *dlab;
static size_t ndlab;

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
			sljit_emit_fop1(C, op, treg[t], 0, SLJIT_MEM1(SLJIT_SP), tbase + (sljit_sw)t * 8);
		else
			sljit_emit_fop1(C, op, SLJIT_MEM1(SLJIT_SP), tbase + (sljit_sw)t * 8, treg[t], 0);
	}
}

/* tiering: count down the function's SHot (on entry, and where a loop ends); at zero, tierhot out of line, then back
   here. Only the scratch registers and the flags change, which hold nothing between instructions.
   The entry decrements the count in memory. A loop end does too, unless regalloc gave the count a saved register
   (lcreg: when the loop ends weigh more than a temporary would in it): the entry then loads the count into it after
   its decrement, each loop end decrements the register, and each return stores it back. A decrement in memory is a
   load and a store on one word (a dependency chain from iteration to iteration); the register's is one instruction.
   The store back may undo decrements made meanwhile by calls of the function from this frame or by other threads;
   the count only needs to run out at some point. */
static struct { struct sljit_jump *j; struct sljit_label *back; int reload; } *hots;
static size_t nhots;

static void
hotref(int kind, struct sljit_const *k)
{
	SRef *r = newref("qbesljit.hot");
	r->hot = kind;
	r->k = k;
}

/* the address of the function's count in reg (a constant the code cache patches again) */
static void
hotcount(sljit_s32 reg)
{
	hotref(QSL_HOTCOUNT, sljit_emit_const(C, SLJIT_MOV, reg, 0, (sljit_sw)(uintptr_t)&curhot->count));
}

static sljit_sw hotfn(void);

static void
hotcheck(int loop)
{
	struct sljit_jump *j;

	if (!curhot)
		return;
	if (loop && lcreg) {
		sljit_emit_op2(C, SLJIT_SUB32 | SLJIT_SET_Z, lcreg, 0, lcreg, 0, SLJIT_IMM, 1);
	} else {
		hotcount(SLJIT_R0);
		sljit_emit_op2(C, SLJIT_SUB32 | SLJIT_SET_Z, SLJIT_MEM1(SLJIT_R0), 0, SLJIT_MEM1(SLJIT_R0), 0, SLJIT_IMM, 1);
	}
	j = sljit_emit_jump(C, SLJIT_ZERO);
	hots = realloc(hots, (nhots + 1) * sizeof *hots);
	if (!hots)
		abort();
	hots[nhots].j = j;
	hots[nhots].reload = loop && lcreg;
	hots[nhots++].back = sljit_emit_label(C);
	if (!loop && lcreg) {   /* (after the entry's decrement, and after tierhot) */
		hotcount(SLJIT_R0);
		sljit_emit_op1(C, SLJIT_MOV32, lcreg, 0, SLJIT_MEM1(SLJIT_R0), 0);
	}
}

/* before a return: the count in lcreg stored back */
static void
hotret(void)
{
	if (curhot && lcreg) {   /* (R2: not R0, which a function returning nothing leaves as it was) */
		hotcount(SLJIT_R2);
		sljit_emit_op1(C, SLJIT_MOV32, SLJIT_MEM1(SLJIT_R2), 0, lcreg, 0);
	}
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

/* the function the out-of-line count calls */
static sljit_sw
hotfn(void)
{
#ifdef HOTCALL
	return SLJIT_FUNC_ADDR(HOTCALL);
#else
	return SLJIT_FUNC_ADDR(tierhot);
#endif
}

static void
hotcalls(void)
{
	for (size_t n = 0; n < nhots; n++) {
		sljit_set_label(hots[n].j, sljit_emit_label(C));
		/* (the addresses as patchable constants, so that the code cache can move the code: qbesljit_put) */
		hotref(QSL_HOT, sljit_emit_const(C, SLJIT_MOV, SLJIT_R0, 0, (sljit_sw)(uintptr_t)curhot));
		hotref(QSL_HOTFN, sljit_emit_const(C, SLJIT_MOV, SLJIT_R1, 0, (sljit_sw)hotfn()));
#ifdef HOTCALL
		sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS1V(P), SLJIT_R1, 0);
#else
		fsave(0);
		sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS1V(P), SLJIT_R1, 0);
		fsave(1);
#endif
		if (hots[n].reload) {
			hotcount(SLJIT_R0);
			sljit_emit_op1(C, SLJIT_MOV32, lcreg, 0, SLJIT_MEM1(SLJIT_R0), 0);
		}
		sljit_set_label(sljit_emit_jump(C, SLJIT_JUMP), hots[n].back);
	}
	nhots = 0;
}

static void
named(const char *name, sljit_s32 types)
{
	Con c = namecon(name);
	addref(&c, 1, 0, sljit_emit_call(C, SLJIT_CALL | SLJIT_REWRITABLE_JUMP, types));
}

/* n bytes from [sb + soff] to [db + doff] (db: R0 or SP, sb: R1 or SP; the regions do not overlap), through R2, or
   memmove above 64 */
static void
copyb(sljit_s32 db, sljit_sw doff, sljit_s32 sb, sljit_sw soff, int64_t n)
{
	static const struct { int w; sljit_s32 op; } ch[] = {{8, SLJIT_MOV}, {4, SLJIT_MOV32}, {2, SLJIT_MOV_U16},
	                                                     {1, SLJIT_MOV_U8}};
	if (n > 64) {
		if (sb == SLJIT_SP)
			sljit_get_local_base(C, SLJIT_R1, 0, soff);
		else if (soff)
			sljit_emit_op2(C, SLJIT_ADD, SLJIT_R1, 0, sb, 0, SLJIT_IMM, soff);
		if (db == SLJIT_SP)
			sljit_get_local_base(C, SLJIT_R0, 0, doff);
		else if (doff)
			sljit_emit_op2(C, SLJIT_ADD, SLJIT_R0, 0, db, 0, SLJIT_IMM, doff);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R2, 0, SLJIT_IMM, n);
		fsave(0);
		named("memmove", SLJIT_ARGS3(P, P, P, W));
		fsave(1);
		return;
	}
	int64_t o = 0;
	for (int k = 0; k < 4; k++)
		for (; n - o >= ch[k].w; o += ch[k].w) {
			sljit_emit_op1(C, ch[k].op, SLJIT_R2, 0, SLJIT_MEM1(sb), soff + o);
			sljit_emit_op1(C, ch[k].op, SLJIT_MEM1(db), doff + o, SLJIT_R2, 0);
		}
}

/* ---- raw x86-64 instructions (SYSV): the argument registers to and from the frame, al, the call ---- */

static const unsigned char areg[6] = {7, 6, 2, 1, 8, 9};   /* rdi rsi rdx rcx r8 r9 */

/* mov [rsp + off], r64 (load: mov r64, [rsp + off]); r a machine register */
static void
xmov(int load, int r, sljit_sw off)
{
	unsigned char b[8] = {0x48 | (r >= 8 ? 4 : 0), load ? 0x8b : 0x89, 0x84 | (r & 7) << 3, 0x24};
	int32_t d = (int32_t)off;
	memcpy(b + 4, &d, 4);
	sljit_emit_op_custom(C, b, 8);
}

/* movsd [rsp + off], xmm (load: movsd xmm, [rsp + off]) */
static void
xmovsd(int load, int x, sljit_sw off)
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

/* argument register a (A_INT.., A_SSE..) from or to its slot of the area */
static void
xarg(int load, int a)
{
	if (a >= A_SSE)
		xmovsd(load, a - A_SSE, argarea + 8 * a);
	else
		xmov(load, areg[a], argarea + 8 * a);
}

/* this thread's flag of a landed exception (ehtest's mode 2): cmp qword fs:[off], 0, and a jump when not 0 */
static int32_t ehtlsoff;

static struct sljit_jump *
tlsflagtest(void)
{
	unsigned char b[10] = {0x64, 0x48, 0x83, 0x3c, 0x25, 0, 0, 0, 0, 0};
	memcpy(b + 5, &ehtlsoff, 4);
	sljit_emit_op_custom(C, b, 10);
	SRef *r = newref("qbesljit.ehtls");   /* (the offset: another process's may differ, qbesljit_put sets it) */
	r->hot = QSL_EHTLS;
	r->l = sljit_emit_label(C);
	return sljit_emit_jump(C, SLJIT_NOT_EQUAL);
}

/* the flag's offset from the thread pointer (fs:0 holds the thread pointer itself), or 0 when not representable */
static int
tlsflagoff(void)
{
#if SYSV && defined(__x86_64__)
	uintptr_t tp;
	__asm__("mov %%fs:0, %0" : "=r"(tp));
	intptr_t off = (intptr_t)((uintptr_t)qmsl_ehflag() - tp);
	if (off != 0 && off == (int32_t)off) {
		ehtlsoff = (int32_t)off;
		return 1;
	}
#endif
	return 0;
}

/* ---- calls ---- */

/* an argument's or a parameter's integer value of op (arg, argsb, ...) into reg, its extension done */
static sljit_s32
argext(int op, int k)
{
	switch (op) {
	case Oargsb: case Oparsb: return SLJIT_MOV32_S8;
	case Oargub: case Oparub: return SLJIT_MOV32_U8;
	case Oargsh: case Oparsh: return SLJIT_MOV32_S16;
	case Oarguh: case Oparuh: return SLJIT_MOV32_U16;
	default: return movop(k);
	}
}

/* exceptions: the labels around a call (a before it, b after it) when the LSDA lists it, and the test after it when
   it has a landing pad: an exception landed (qbemir.eh.pending, any thread's) goes to the stub (ehstubs) */
static int csentry, cspad;
static int vagp, vafp;      /* a variadic function's named parameters: the registers they use, their stack size */
static sljit_sw vastk;
static struct sljit_label *csa;

static void
ehbefore(Ins *i)
{
	csentry = 0;
	cspad = -1;
	if (!ehkind)
		return;
	cspad = callsite(curblk, i, &csentry);
	if (csentry)
		csa = sljit_emit_label(C);
}

static void
ehafter(void)
{
	if (!csentry)
		return;
	csites = realloc(csites, (ncsite + 1) * sizeof *csites);
	if (!csites)
		abort();
	csites[ncsite++] = (CSite){csa, sljit_emit_label(C), cspad};
}

/* The test after a call with a landing pad (ehmode, chosen by qbesljit_fn):
   0  qbemir.eh.pending, the count of every thread's landed exceptions: a stub of its own for each call, which goes back
      after the call when the exception was another thread's;
   1  this thread's flag (qbemir.c's eh_has), through its address, which the function asks for on entry
      (qbemir.eh.flag) and keeps in flagslot: MIR's choice for a function with many such calls (qmsl_ehshared);
   2  (x86-64) the same flag at its fixed offset from the thread pointer, cmp qword fs:[off], 0: no call on entry.
   The flag is exact, so in 1 and 2 every call of a pad goes to one dispatch of that pad. */
static int ehmode;

static void
ehtest(void)
{
	struct sljit_jump *j;
	if (!csentry || cspad < 0)
		return;
	if (ehmode == 0) {
		Con c = namecon("qbemir.eh.pending");
		symreg(&c, SLJIT_R0);
		j = sljit_emit_cmp(C, SLJIT_NOT_EQUAL, SLJIT_MEM1(SLJIT_R0), 0, SLJIT_IMM, 0);
	} else if (ehmode == 1) {
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_SP), flagslot);
		j = sljit_emit_cmp(C, SLJIT_NOT_EQUAL, SLJIT_MEM1(SLJIT_R0), 0, SLJIT_IMM, 0);
	} else
		j = tlsflagtest();
	stubs = realloc(stubs, (nstub + 1) * sizeof *stubs);
	if (!stubs)
		abort();
	stubs[nstub].j = j;
	stubs[nstub].back = ehmode ? 0 : sljit_emit_label(C);
	stubs[nstub++].pad = cspad;
}

/* after the blocks: each stub takes this thread's exception (none: another thread's, back after the call, the float
   temporaries in registers as they were) and its selector, then goes to the pad; with the flag, one per pad */
static void jumpto(Blk *, struct sljit_jump *);

static void
ehstubs(void)
{
	for (size_t n = 0; n < nstub; n++) {
		if (!stubs[n].j)   /* (a pad's dispatch made already) */
			continue;
		struct sljit_label *at = sljit_emit_label(C);
		sljit_set_label(stubs[n].j, at);
		if (ehmode)
			for (size_t m = n + 1; m < nstub; m++)
				if (stubs[m].pad == stubs[n].pad) {
					sljit_set_label(stubs[m].j, at);
					stubs[m].j = 0;
				}
		if (!ehmode)
			fsave(0);
		named("qbemir.eh.take", SLJIT_ARGS0(P));
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), ehslot, SLJIT_R0, 0);
		if (!ehmode) {
			fsave(1);
			sljit_set_label(sljit_emit_cmp(C, SLJIT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 0), stubs[n].back);
		}
		named("qbemir.eh.sel", SLJIT_ARGS0(W));
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), ehslot + 8, SLJIT_R0, 0);
		fsave(1);
		jumpto(pads[stubs[n].pad], sljit_emit_jump(C, SLJIT_JUMP));
	}
}

/* a call sljit's own call takes: at most 4 scalar arguments, a scalar result */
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
			sljit_s32 r = SLJIT_R(ni++), op = argext(a->op, a->cls);
			Opd s = iop(a->arg[0], r);
			if (s.a != r || op != movop(a->cls))
				sljit_emit_op1(C, op, r, 0, s.a, s.w);
			types |= SLJIT_ARG_VALUE(a->cls == Kl ? SLJIT_ARG_TYPE_W : SLJIT_ARG_TYPE_32, n);
		}
	}
	fsave(0);
	ehbefore(i);
	if (calledbycell(f)) {
		cellref(&fn->con[f.val], SLJIT_R4);
		sljit_emit_icall(C, SLJIT_CALL, types, SLJIT_MEM1(SLJIT_R4), 0);
	} else if (rtype(f) == RCon && (c = &fn->con[f.val])->type == CAddr && c->bits.i == 0)
		addref(c, 1, 0, sljit_emit_call(C, SLJIT_CALL | SLJIT_REWRITABLE_JUMP, types));
	else {
		Opd t = iop(f, SLJIT_R4);
		sljit_emit_icall(C, SLJIT_CALL, types, t.a, t.w);
	}
	ehafter();
	fsave(1);
	if (!req(i->to, R)) {
		Opd d = slot(i->to);
		if (i->cls == Ks || i->cls == Kd)
			sljit_emit_fop1(C, movop(i->cls), d.a, d.w, SLJIT_RETURN_FREG, 0);
		else
			sljit_emit_op1(C, movop(i->cls), d.a, d.w, SLJIT_RETURN_REG, 0);
	}
	ehtest();
}

/* a buffer's address in reg, aligned to al */
static void
bufat(sljit_s32 reg, sljit_sw buf, uint64_t al)
{
	sljit_get_local_base(C, reg, 0, buf);
	if (al > 16) {
		sljit_emit_op2(C, SLJIT_ADD, reg, 0, reg, 0, SLJIT_IMM, (sljit_sw)al - 1);
		sljit_emit_op2(C, SLJIT_AND, reg, 0, reg, 0, SLJIT_IMM, -(sljit_sw)al);
	}
}

/* Any other call (x86-64 SysV, see the top): the arguments into the frame's area (the stack ones at rsp), then the
   registers loaded from it, al for a variadic call, and a call through r11; an aggregate result in a buffer of the
   frame (xbase), whose address is the result. */
static void
abicall(Ins *i, Ins *a0, Ins *a1)
{
	Loc *loc = xalloc((a1 - a0 + 1) * sizeof *loc), rl;
	sljit_sw stk, buf = 0;
	int nsse, va, retagg = rtype(i->arg[1]) == RType, retmem = 0, used[NAREG] = {0};
	unsigned char b[5];

	if (retagg) {
		int inmem;
		sljit_sw sz = aggbuf(i->arg[1].val, &rl);
		qmsl_typclass(i->arg[1].val, &inmem, &rl.ncls, rl.cls, &rl.size, &rl.align);
		retmem = inmem;
		buf = xbase + xat;
		xat += sz;
	}
	classify(a0, a1, retmem, loc, &stk, &nsse, &va);
	if (retmem) {   /* the hidden pointer: the buffer */
		bufat(SLJIT_R0, buf, rl.align);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), argarea + 8 * A_INT, SLJIT_R0, 0);
		used[A_INT] = 1;
	}
	for (Ins *a = a0; a < a1; a++) {
		Loc *l = &loc[a - a0];
		if (l->stk < 0)
			continue;
		if (l->agg) {
			inreg(a->arg[1], SLJIT_R1);
			if (l->stk)
				copyb(SLJIT_SP, l->off, SLJIT_R1, 0, (int64_t)l->size);
			else
				for (int n = 0; n < l->ncls; n++) {
					int64_t w = (int64_t)l->size - 8 * n;
					copyb(SLJIT_SP, argarea + 8 * l->reg[n], SLJIT_R1, 8 * n, w > 8 ? 8 : w);
					used[l->reg[n]] = 1;
				}
			continue;
		}
		sljit_sw at = l->stk ? l->off : argarea + 8 * l->reg[0];
		if (!l->stk)
			used[l->reg[0]] = 1;
		if (a->cls == Ks || a->cls == Kd)
			mov(a->cls, SP(at), a->arg[0]);
		else {
			Opd s = iop(a->arg[0], SLJIT_R0);
			sljit_s32 op = argext(a->op, a->cls);
			if (op != movop(a->cls) || s.a == SLJIT_IMM) {
				sljit_emit_op1(C, op, SLJIT_R0, 0, s.a, s.w);
				s = (Opd){SLJIT_R0, 0};
			}
			sljit_emit_op1(C, a->cls == Kl ? SLJIT_MOV : SLJIT_MOV32, SLJIT_MEM1(SLJIT_SP), at, s.a, s.w);
		}
	}
	for (Ins *a = a0; a < a1; a++)
		if (a->op == Oarge) {   /* to this thread's env cell (qbemir.c, "env"), just before the call */
			Opd v = iop(a->arg[0], SLJIT_R1);
			sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_SP), tlsslot);
			sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_R0), 0);
			sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_R0), 0, v.a, v.w);
		}
	fsave(0);
	if (calledbycell(i->arg[0])) {   /* r11 */
		cellref(&fn->con[i->arg[0].val], SLJIT_R5);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R5, 0, SLJIT_MEM1(SLJIT_R5), 0);
	} else
		inreg(i->arg[0], SLJIT_R5);
	ehbefore(i);
	for (int r = 0; r < NAREG; r++)
		if (used[r])
			xarg(1, r);
	if (va) {   /* mov eax, the SSE registers used */
		int32_t v = nsse;
		b[0] = 0xb8;
		memcpy(b + 1, &v, 4);
		sljit_emit_op_custom(C, b, 5);
	}
	b[0] = 0x41, b[1] = 0xff, b[2] = 0xd3;   /* call r11 */
	sljit_emit_op_custom(C, b, 3);
	ehafter();
	if (retagg && !retmem) {   /* rax, rdx, xmm0, xmm1 into the buffer */
		int ni = 0, nf = 0;
		for (int n = 0; n < rl.ncls; n++)
			if (rl.cls[n] == Kd)
				xmovsd(0, nf++, buf + 8 * n);
			else
				xmov(0, ni++ ? 2 : 0, buf + 8 * n);
	}
	fsave(1);
	if (!req(i->to, R)) {
		Opd d = slot(i->to);
		if (retagg) {
			bufat(SLJIT_R0, buf, rl.align);
			sljit_emit_op1(C, SLJIT_MOV, d.a, d.w, SLJIT_R0, 0);
		}
		else if (i->cls == Ks || i->cls == Kd)
			sljit_emit_fop1(C, movop(i->cls), d.a, d.w, SLJIT_RETURN_FREG, 0);
		else
			sljit_emit_op1(C, movop(i->cls), d.a, d.w, SLJIT_RETURN_REG, 0);
	}
	ehtest();
	free(loc);
}

/* a helper of qbemir.c (xadd, cmpxchg): its result to i's */
static void
helper(Ins *i, const char *name, int n, Ref *a)
{
	int k = i->cls;
	sljit_s32 t = k == Kw ? SLJIT_ARG_TYPE_32 : SLJIT_ARG_TYPE_W;
	inreg(a[0], SLJIT_R0);
	for (int m = 1; m < n; m++) {
		Opd s = iop(a[m], SLJIT_R(m));
		if (s.a != SLJIT_R(m))
			sljit_emit_op1(C, movop(k), SLJIT_R(m), 0, s.a, s.w);
	}
	fsave(0);
	named(name, SLJIT_ARG_RETURN(t) | SLJIT_ARG_VALUE(SLJIT_ARG_TYPE_P, 1) | SLJIT_ARG_VALUE(t, 2)
	            | (n == 3 ? SLJIT_ARG_VALUE(t, 3) : 0));
	fsave(1);
	if (!req(i->to, R)) {
		Opd d = slot(i->to);
		sljit_emit_op1(C, movop(k), d.a, d.w, SLJIT_RETURN_REG, 0);
	}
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
		copyb(SLJIT_R0, 0, SLJIT_R1, 0, n);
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
			/* (into a register: sljit negates a value in memory with a constant of its own, by absolute address,
			   which the code cache could not move) */
			a = fop(i->arg[0], k, SLJIT_FR0);
			sljit_emit_fop1(C, SLJIT_NEG_F64 | w, SLJIT_FR1, 0, a.a, a.w);
			sljit_emit_fop1(C, movop(k), d.a, d.w, SLJIT_FR1, 0);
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
		if (dynamic(curblk, i)) {   /* a block of the frame's growing area */
			a = iop(i->arg[0], SLJIT_R1);
			if (a.a != SLJIT_R1)
				sljit_emit_op1(C, SLJIT_MOV, SLJIT_R1, 0, a.a, a.w);
			sljit_get_local_base(C, SLJIT_R0, 0, dynslot);
			fsave(0);
			hotref(QSL_DYNALLOC, sljit_emit_const(C, SLJIT_MOV, SLJIT_R2, 0, SLJIT_FUNC_ADDR(dynalloc)));
			sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS2(P, P, W), SLJIT_R2, 0);
			fsave(1);
			sljit_emit_op1(C, SLJIT_MOV, d.a, d.w, SLJIT_RETURN_REG, 0);
			return;
		}
		sljit_get_local_base(C, d.a, d.w, allocbase + allocs[atalloc++]);
		return;
	case Oxadd: {
		Ref r[2] = {i->arg[0], i->arg[1]};
		helper(i, k == Kw ? "qbemir.xadd.w" : "qbemir.xadd.l", 2, r);
		return;
	}
	case Ocmpxchg0:
		cxaddr[i->to.val] = i->arg[0];
		cxexp[i->to.val] = i->arg[1];
		return;
	case Ocmpxchg1: {
		Ref r[3] = {cxaddr[i->arg[0].val], cxexp[i->arg[0].val], i->arg[1]};
		helper(i, k == Kw ? "qbemir.cas.w" : "qbemir.cas.l", 3, r);
		return;
	}
	case Oehptr:
	case Oehsel:
		sljit_emit_op1(C, SLJIT_MOV, d.a, d.w, SLJIT_MEM1(SLJIT_SP), ehslot + (i->op == Oehsel ? 8 : 0));
		return;
	case Ovastart:   /* va_list: gp_offset, fp_offset, overflow_arg_area, reg_save_area (x86-64 SysV) */
		inreg(i->arg[0], SLJIT_R1);
		sljit_emit_op1(C, SLJIT_MOV32, SLJIT_MEM1(SLJIT_R1), 0, SLJIT_IMM, 8 * vagp);
		sljit_emit_op1(C, SLJIT_MOV32, SLJIT_MEM1(SLJIT_R1), 4, SLJIT_IMM, 48 + 16 * vafp);
		sljit_emit_op2(C, SLJIT_ADD, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_SP), cfaslot, SLJIT_IMM, vastk);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_R1), 8, SLJIT_R0, 0);
		sljit_get_local_base(C, SLJIT_R0, 0, rsa);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_R1), 16, SLJIT_R0, 0);
		return;
	case Ovaarg: {   /* the next register of the save area, or the next stack argument; then its value */
		int fl = k == Ks || k == Kd;
		struct sljit_jump *stk, *done;
		inreg(i->arg[0], SLJIT_R1);
		sljit_emit_op1(C, SLJIT_MOV_U32, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_R1), fl ? 4 : 0);
		stk = sljit_emit_cmp(C, SLJIT_GREATER_EQUAL, SLJIT_R0, 0, SLJIT_IMM, fl ? 176 : 48);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R1), 16);
		sljit_emit_op2(C, SLJIT_ADD, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_R0, 0);
		sljit_emit_op2(C, SLJIT_ADD, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, fl ? 16 : 8);
		sljit_emit_op1(C, SLJIT_MOV32, SLJIT_MEM1(SLJIT_R1), fl ? 4 : 0, SLJIT_R0, 0);
		done = sljit_emit_jump(C, SLJIT_JUMP);
		sljit_set_label(stk, sljit_emit_label(C));
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R1), 8);
		sljit_emit_op2(C, SLJIT_ADD, SLJIT_R0, 0, SLJIT_R2, 0, SLJIT_IMM, 8);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_R1), 8, SLJIT_R0, 0);
		sljit_set_label(done, sljit_emit_label(C));
		if (fl) {
			sljit_emit_fop1(C, movop(k), SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_R2), 0);
			sljit_emit_fop1(C, movop(k), d.a, d.w, SLJIT_FR0, 0);
		} else
			sljit_emit_op1(C, movop(k), d.a, d.w, SLJIT_MEM1(SLJIT_R2), 0);
		return;
	}
	case Odbgloc:   /* a line: a label, whose address is the line's (only with a source file, for GDB) */
		if (dbglines && i->arg[0].val > 0) {
			dlab = realloc(dlab, (ndlab + 1) * sizeof *dlab);
			if (!dlab)
				abort();
			dlab[ndlab].l = sljit_emit_label(C);
			dlab[ndlab++].line = (uint32_t)i->arg[0].val;
		}
		return;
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

/* the function's aggregate result (x86-64 SysV): copied to the hidden pointer and that returned, or its eightbytes
   in rax, rdx, xmm0 and xmm1 (from the argument area) for an sljit return that leaves them */
/* before a return: the dynamic allocs' area freed (the result is in its slot or register, or copied already) */
static void
dynret(void)
{
	struct sljit_jump *none;
	if (!ndyn)
		return;
	sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_SP), dynslot);
	none = sljit_emit_cmp(C, SLJIT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 0);
	fsave(0);
	hotref(QSL_DYNFREE, sljit_emit_const(C, SLJIT_MOV, SLJIT_R1, 0, SLJIT_FUNC_ADDR(dynfree)));
	sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS1V(P), SLJIT_R1, 0);
	fsave(1);
	sljit_set_label(none, sljit_emit_label(C));
}

static void
retaggr(Ref r)
{
	Loc l;
	int inmem;

	qmsl_typclass(fn->retty, &inmem, &l.ncls, l.cls, &l.size, &l.align);
	inreg(r, SLJIT_R1);
	if (inmem) {
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_SP), retslot);
		copyb(SLJIT_R0, 0, SLJIT_R1, 0, (int64_t)l.size);
		hotret();
		dynret();
		sljit_emit_return(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), retslot);
		return;
	}
	copyb(SLJIT_SP, argarea, SLJIT_R1, 0, (int64_t)l.size);
	hotret();
	dynret();
	for (int n = 0, ni = 0, nf = 0; n < l.ncls; n++)
		if (l.cls[n] == Kd)
			xmovsd(1, nf++, argarea + 8 * n);
		else
			xmov(1, ni++ ? 2 : 0, argarea + 8 * n);
	sljit_emit_return_void(C);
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
		hotret();
		dynret();
		if (retop == SLJIT_MOV_F64 || retop == SLJIT_MOV_F32) {
			sljit_emit_fset64(C, SLJIT_FR0, 0);
			sljit_emit_return(C, retop, SLJIT_FR0, 0);
		} else if (retop)
			sljit_emit_return(C, retop, SLJIT_IMM, 0);
		else
			sljit_emit_return_void(C);
		return;
	case Jretc:
		retaggr(b->jmp.arg);
		return;
	default: {
		static const int rk[] = {Kw, Kl, Ks, Kd, Kw, Kw, Kw, Kw};
		static const sljit_s32 ext[] = {SLJIT_MOV32_S8, SLJIT_MOV32_U8, SLJIT_MOV32_S16, SLJIT_MOV32_U16};
		int k = rk[b->jmp.type - Jretw];
		hotret();
		dynret();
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

/* this thread's block of thread-local data (qbemir.c, "thread-local data"), once on entry */
static void
tlsbase(void)
{
	Con c = namecon("qbemir.tls.desc");
	symreg(&c, SLJIT_R0);
	fsave(0);
	named("qbemir.tls.base", SLJIT_ARGS1(P, P));
	fsave(1);
	sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), tlsslot, SLJIT_R0, 0);
}

/* The parameters beyond sljit's entry (abipar; x86-64 SysV, see the top): the argument registers into the area
   first, then each parameter from its register's slot or from the stack above the CFA, whose offset from rsp is a
   constant patched once the prologue is known (*cfa); an aggregate passed in registers into a buffer (xbase). */
static struct sljit_const *
abiparams(Fn *f, int npar)
{
	Loc *loc = xalloc((npar + 1) * sizeof *loc);
	sljit_sw stk;
	int nsse, va, retmem = 0, used[NAREG] = {0}, anystk = 0;
	struct sljit_const *cfa = 0;
	Ins *i0 = f->start->ins;

	if (f->retty >= 0) {
		Loc l;
		qmsl_typclass(f->retty, &retmem, &l.ncls, l.cls, &l.size, &l.align);
	}
	classify(i0, i0 + npar, retmem, loc, &stk, &nsse, &va);
	vagp = clsgp;
	vafp = nsse;
	vastk = clsstk;
	used[A_INT] = retmem;
	for (int n = 0; n < npar; n++) {
		anystk |= loc[n].stk > 0;
		if (!loc[n].stk)
			for (int c = 0; c < loc[n].ncls; c++)
				used[loc[n].reg[c]] = 1;
	}
	for (int r = 0; r < NAREG; r++)
		if (used[r])
			xarg(0, r);
	if (f->vararg) {   /* the register save area: all of them */
		for (int r = 0; r < 6; r++)
			xmov(0, areg[r], rsa + 8 * r);
		for (int x = 0; x < 8; x++)
			xmovsd(0, x, rsa + 48 + 16 * x);
	}
	if (retmem) {
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_SP), argarea + 8 * A_INT);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), retslot, SLJIT_R0, 0);
	}
	if (needtls)   /* (the argument registers are in the area: a call may come) */
		tlsbase();
	if (anystk || f->vararg) {   /* R1: the CFA, where the stack arguments start */
		cfa = sljit_emit_const(C, SLJIT_MOV, SLJIT_R1, 0, 0);
		sljit_emit_op2(C, SLJIT_ADD, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_SP, 0);
		if (f->vararg)
			sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), cfaslot, SLJIT_R1, 0);
	}
	for (int n = 0; n < npar; n++) {
		Ins *i = &i0[n];
		Loc *l = &loc[n];
		Opd d = slot(i->to);
		if (i->op == Opare) {   /* from this thread's env cell */
			sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_SP), tlsslot);
			sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_R0), 0);
			sljit_emit_op1(C, SLJIT_MOV, d.a, d.w, SLJIT_MEM1(SLJIT_R0), 0);
			continue;
		}
		if (l->agg) {
			if (l->stk)
				sljit_emit_op2(C, SLJIT_ADD, d.a, d.w, SLJIT_R1, 0, SLJIT_IMM, l->off);
			else {
				sljit_sw buf = xbase + xat;
				xat += 16;
				for (int c = 0; c < l->ncls; c++) {
					sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_SP), argarea + 8 * l->reg[c]);
					sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), buf + 8 * c, SLJIT_R0, 0);
				}
				sljit_get_local_base(C, d.a, d.w, buf);
			}
			continue;
		}
		Opd s = l->stk ? (Opd){SLJIT_MEM1(SLJIT_R1), l->off} : SP(argarea + 8 * l->reg[0]);
		if (i->cls == Ks || i->cls == Kd) {
			sljit_emit_fop1(C, movop(i->cls), SLJIT_FR0, 0, s.a, s.w);
			sljit_emit_fop1(C, movop(i->cls), d.a, d.w, SLJIT_FR0, 0);
		} else {
			sljit_emit_op1(C, argext(i->op, i->cls), SLJIT_R0, 0, s.a, s.w);
			sljit_emit_op1(C, movop(i->cls), d.a, d.w, SLJIT_R0, 0);
		}
	}
	free(loc);
	return cfa;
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

/* an sljit prologue (see the top): its length, the registers pushed (reg[0..npush)) and the frame below them; 0 when
   it is not one this reads */
typedef struct { size_t len; int reg[16], npush; int64_t sub; } Prologue;

static int
prologue(const unsigned char *p, size_t len, Prologue *g)
{
	size_t i = 0;

	g->npush = 0;
	g->sub = 0;
	if (len >= 4 && memcmp(p, "\xf3\x0f\x1e\xfa", 4) == 0)   /* endbr64 */
		i = 4;
	for (; i + 1 < len && g->npush < 16; g->npush++) {
		if (p[i] == 0x41 && (p[i+1] & 0xf8) == 0x50) {
			g->reg[g->npush] = 8 + (p[i+1] & 7);
			i += 2;
		} else if ((p[i] & 0xf8) == 0x50) {
			g->reg[g->npush] = p[i] & 7;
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
		g->sub = (int8_t)p[i+3];
		i += 4;
	} else if (i + 7 <= len && p[i] == 0x48 && p[i+1] == 0x81 && p[i+2] == 0xec) {
		int32_t v;
		memcpy(&v, p + i + 3, 4);
		g->sub = v;
		i += 7;
	}
	g->len = i;
	return g->sub > 0 && i < 64;   /* (the frame is never empty: there is always a sub) */
}

/* the CFA's offset from rsp after the prologue */
static int64_t
cfaoff(const Prologue *g)
{
	return 8 + 8 * (int64_t)g->npush + g->sub;
}

/* the FDE of an sljit function (and its CIE), with a personality and an LSDA when pers is not 0 */
static unsigned char *
frame(const unsigned char *p, size_t len, const Prologue *g, void *pers, void *lsda)
{
	size_t cie, fde;
	uint32_t n32;
	Bytes x = {0};

	/* the CIE: CFA = rsp + 8, the return address at CFA - 8 */
	cie = x.n;
	bu32(&x, 0);
	bu32(&x, 0);
	bbyte(&x, 1);
	bput(&x, pers ? "zPLR" : "zR", pers ? 5 : 3);
	buleb(&x, 1);
	bbyte(&x, 0x78);   /* data alignment -8 (sleb) */
	bbyte(&x, 16);
	if (pers) {
		buleb(&x, 11);
		bbyte(&x, 0x00);   /* the personality: an absolute pointer */
		bu64(&x, (uint64_t)(uintptr_t)pers);
		bbyte(&x, 0x00);   /* the LSDA pointers: absolute */
		bbyte(&x, 0x00);   /* the FDE's addresses: absolute */
	} else {
		buleb(&x, 1);
		bbyte(&x, 0x00);   /* the FDE's addresses: absolute */
	}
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
	if (pers) {
		buleb(&x, 8);
		bu64(&x, (uint64_t)(uintptr_t)lsda);
	} else
		buleb(&x, 0);
	bbyte(&x, 0x40 | (unsigned)g->len);   /* advance_loc */
	bbyte(&x, 0x0e); buleb(&x, (uint64_t)cfaoff(g));   /* def_cfa_offset */
	for (int r = 0; r < g->npush; r++) {
		bbyte(&x, 0x80 | dwreg[g->reg[r]]);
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

/* the function's exception tables, once its code is made: the call sites by their labels' offsets, the LSDA's static
   parts, and a reference to each typeinfo (bound, not patched) */
static SEh *
ehtables(Fn *f, void *code)
{
	SEh *e = xalloc(sizeof *e);
	int *padact = xalloc((npads + 1) * sizeof *padact);

	e->kind = ehkind;
	e->pers = qmsl_personality(ehkind);
	if (ehkind == 1)
		qmsl_ehacts(f, pads, npads, padact, &e->act, &e->nact, &e->spec, &e->nspec, &e->types, &e->nty);
	e->site = xalloc((ncsite + 1) * sizeof *e->site);
	for (size_t n = 0; n < ncsite; n++) {
		CSite *c = &csites[n];
		uint64_t a = sljit_get_label_addr(c->a) - (sljit_uw)code, b = sljit_get_label_addr(c->b) - (sljit_uw)code;
		e->site[n] = (QmslSite){a, b - a, c->pad >= 0 ? b : 0, c->pad >= 0 ? (uint64_t)padact[c->pad] : 0};
	}
	e->nsite = ncsite;
	for (int t = 1; t < e->nty; t++)
		if (f->ehty[t])
			newref(f->ehty[t])->tyid = t;
	free(padact);
	return e;
}

void *
qbesljit_fn(QbeSljit *s, Fn *f)
{
	double t0 = now();
	Ins *i;
	Blk *b;
	int npar = 0, nint = 0, nsaved = 0, nfloat = 0, ok;
	sljit_s32 types;
	SFn sf;
	Prologue g;
	struct sljit_const *cfa = 0, *frcfa = 0;
	sljit_uw cfaat = 0, frcfaat = 0;

	fn = f;
	s->lastref = 0;
	memset(&sf, 0, sizeof sf);
	dbglines = s->srcfile != 0;
	ndlab = 0;
	cur = &sf;
	loops(f);
	ehsetup(f);
	ok = eligible(f);
	if (ok && s->mir) {   /* named in QBEMIR_SLJIT_MIR */
		size_t n = strlen(f->name);
		for (const char *m = s->mir; (m = strstr(m, f->name)); m += n)
			if ((m == s->mir || m[-1] == ',') && (m[n] == ',' || !m[n])) {
				ok = refuse("QBEMIR_SLJIT_MIR%s", "");
				break;
			}
	}
	if (!ok) {
		free(allocs);
		allocs = 0;
		free(loopblk);
		free(bpos);
		free(padof);
		free(pads);
		s->refused++;
		s->lastref = 1;
		s->ms += now() - t0;
		if (s->debug)
			fprintf(stderr, "qbemir sljit: $%s: MIR's: %s\n", f->name, why);
		return 0;
	}
	ehmode = 0;
	if (ehkind && npads) {   /* the test after a call with a landing pad (ehtest) */
		int n = 0, entry, min = qmsl_ehshared();
		for (b = f->start; b && n < min; b = b->link)
			for (i = b->ins; i < &b->ins[b->nins]; i++)
				n += i->op == Ocall && callsite(b, i, &entry) >= 0 && entry;
		ehmode = s->ehtls ? 2 : n >= min;
	}
	C = sljit_create_compiler(NULL);
	if (!C)
		abort();
	/* the result and the parameters */
	retop = 0;
	for (b = f->start; b; b = b->link)
		if (isret(b->jmp.type) && b->jmp.type != Jret0 && b->jmp.type != Jretc) {
			static const sljit_s32 ro[] = {SLJIT_MOV32, SLJIT_MOV, SLJIT_MOV_F32, SLJIT_MOV_F64,
			                               SLJIT_MOV32, SLJIT_MOV32, SLJIT_MOV32, SLJIT_MOV32};
			retop = ro[b->jmp.type - Jretw];
			break;
		}
	if (f->retty >= 0) {   /* in memory: the hidden pointer is the result; in registers: loaded by retaggr */
		Loc l;
		int inmem;
		qmsl_typclass(f->retty, &inmem, &l.ncls, l.cls, &l.size, &l.align);
		retop = inmem ? SLJIT_MOV : 0;
	}
	types = SLJIT_ARG_RETURN(retop == SLJIT_MOV32 ? SLJIT_ARG_TYPE_32 : retop == SLJIT_MOV ? SLJIT_ARG_TYPE_W
	                         : retop == SLJIT_MOV_F32 ? SLJIT_ARG_TYPE_F32 : retop == SLJIT_MOV_F64 ? SLJIT_ARG_TYPE_F64
	                         : SLJIT_ARG_TYPE_RET_VOID);
	for (i = f->start->ins; i < &f->start->ins[f->start->nins] && ispar(i->op); i++) {
		npar++;
		if (abipar)
			continue;
		if (i->cls == Ks || i->cls == Kd)
			types |= SLJIT_ARG_VALUE(i->cls == Ks ? SLJIT_ARG_TYPE_F32 : SLJIT_ARG_TYPE_F64, npar);
		else {
			types |= SLJIT_ARG_VALUE(i->cls == Kl && i->op == Opar ? SLJIT_ARG_TYPE_W : SLJIT_ARG_TYPE_32, npar);
			nint++;
		}
	}
	treg = xalloc((f->ntmp + 1) * sizeof *treg);
	cxaddr = xalloc((f->ntmp + 1) * sizeof *cxaddr);
	cxexp = xalloc((f->ntmp + 1) * sizeof *cxexp);
	nfltmp = 0;
	xat = 0;
	atalloc = 0;
	ncsite = nstub = 0;
	lcreg = 0;
	if (s->tier) {   /* tiering: loopend[b] when b jumps back (a loop's last block: it counts) */
		loopend = xalloc(f->nblk + 1);
		for (b = f->start; b; b = b->link) {
			loopend[b->id] = (b->s1 && bpos[b->s1->id] <= bpos[b->id]) || (b->s2 && bpos[b->s2->id] <= bpos[b->id]);
			for (uint n = 0; n < b->ntab; n++)
				loopend[b->id] |= bpos[b->tab[n]->id] <= bpos[b->id];
		}
	}
	if (!getenv("QBEMIR_SLJIT_NOREG"))
		regalloc(f, nint, &nsaved, &nfloat);
	sljit_emit_enter(C, 0, types, 6 | SLJIT_ENTER_FLOAT(4 + nfloat), pbframe ? PBFRAME_S + 1 : nint + nsaved,
	                 (sljit_s32)framesize);
	if (abipar)
		cfa = abiparams(f, npar);
	else {   /* the parameters into their slots */
		int ni = 0, nf = 0;
		for (i = f->start->ins; i < &f->start->ins[npar]; i++) {
			Opd d = slot(i->to);
			if (i->cls == Ks || i->cls == Kd)
				sljit_emit_fop1(C, movop(i->cls), d.a, d.w, SLJIT_FR(nf++), 0);
			else {
				sljit_emit_op1(C, argext(i->op, i->cls), SLJIT_R0, 0, SLJIT_S(ni++), 0);
				sljit_emit_op1(C, movop(i->cls), d.a, d.w, SLJIT_R0, 0);
			}
		}
		if (needtls)   /* (after the parameters: the call keeps no float register) */
			tlsbase();
	}
	if (pbframe) {   /* the frame record: rbp on entry, the return address at CFA - 8; rbp points to it */
		frcfa = sljit_emit_const(C, SLJIT_MOV, SLJIT_R1, 0, 0);
		sljit_emit_op2(C, SLJIT_ADD, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_SP, 0);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_R1), -8);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), frecslot + 8, SLJIT_R0, 0);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), frecslot, SLJIT_S(PBFRAME_S), 0);
		sljit_get_local_base(C, SLJIT_S(PBFRAME_S), 0, frecslot);
	}
	if (ehmode == 1) {   /* this thread's flag of a landed exception */
		fsave(0);
		named("qbemir.eh.flag", SLJIT_ARGS0(P));
		fsave(1);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), flagslot, SLJIT_R0, 0);
	}
	if (ndyn)   /* the dynamic allocs' area: none yet */
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), dynslot, SLJIT_IMM, 0);
	sf.dyn = ndyn > 0;
	sf.dynoff = dynslot;
	curhot = 0;
	if (s->tier) {   /* tiering: count the entry; loopend[b] when b jumps back (a loop's last block) */
		curhot = xalloc(sizeof *curhot);
		curhot->count = (int32_t)s->tier;
		curhot->s = s;
		sf.hot = curhot;
		hotcheck(0);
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
		curblk = b;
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
			hotcheck(1);
		i = b->ins;
		if (b == f->start)
			i += npar;
		for (; i < &b->ins[b->nins]; i++) {
			if (isarg(i->op) || i->op == Ocall) {
				Ins *a0 = i;
				int n = 0, cplx = 0;
				for (; i->op != Ocall; i++)
					if (i->op == Oargc || i->op == Oargv || i->op == Oarge)
						cplx = 1;
					else
						n++;
				if (cplx || n > 4 || rtype(i->arg[1]) == RType)
					abicall(i, a0, i);
				else
					callop(i, a0, i);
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
	ehstubs();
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
			sf.ref[r].at = sf.ref[r].call ? sljit_get_jump_addr(sf.ref[r].j)
			             : sf.ref[r].l ? sljit_get_label_addr(sf.ref[r].l) - 5 : sljit_get_const_addr(sf.ref[r].k);
		if (cfa)
			cfaat = sljit_get_const_addr(cfa);
		if (frcfa)
			frcfaat = sljit_get_const_addr(frcfa);
		if (ndlab && (sf.lines = malloc(ndlab * sizeof *sf.lines))) {
			for (size_t n = 0; n < ndlab; n++)   /* (the file: its number in gdbreg's object) */
				sf.lines[sf.nline++] = (QbemirGdbLine){sljit_get_label_addr(dlab[n].l), 0, dlab[n].line};
			sf.file = strdup(s->srcfile);
		}
		if (ehkind)
			sf.eh = ehtables(f, sf.code);
	}
	sljit_free_compiler(C);
	C = 0;
	free(lbl);
	free(allocs);
	allocs = 0;
	free(treg);
	free(cxaddr);
	free(cxexp);
	free(direct);
	free(loopblk);
	free(bpos);
	free(padof);
	free(pads);
	free(csites);
	csites = 0;
	free(stubs);
	stubs = 0;
	free(jmps);
	jmps = 0;
	free(dlab);
	dlab = 0;
	ndlab = 0;
	free(loopend);
	loopend = 0;
	curhot = 0;
	if (ok && !prologue(sf.code, sf.len, &g)) {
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
		s->lastref = 1;
		s->ms += now() - t0;
		if (s->debug)
			fprintf(stderr, "qbemir sljit: $%s: MIR's: %s\n", f->name, why);
		return 0;
	}
	if (cfaat)   /* where the stack arguments are */
		sljit_set_const(cfaat, SLJIT_MOV, (sljit_sw)cfaoff(&g), sf.xoff);
	if (frcfaat)   /* (and the return address, for the frame record) */
		sljit_set_const(frcfaat, SLJIT_MOV, (sljit_sw)cfaoff(&g), sf.xoff);
	if (!sf.eh) {   /* (with exception tables: in qbesljit_link, when the typeinfos have addresses) */
		sf.frame = frame(sf.code, sf.len, &g, dynreg(&sf, 0), 0);
		__register_frame(sf.frame);
	}
	sf.name = plainname(f->name);
	s->fn = realloc(s->fn, (s->nfn + 1) * sizeof *s->fn);
	if (!s->fn)
		abort();
	s->fn[s->nfn++] = sf;
	s->made++;
	s->ms += now() - t0;
	if (s->debug) {   /* (with the test after calls with landing pads: ehtest) */
		static const char *eh[] = {", eh count", ", eh flag", ", eh tls"};
		fprintf(stderr, "qbemir sljit: $%s: %zu bytes%s%s\n", f->name, sf.len, ehkind && npads ? eh[ehmode] : "",
		        sf.dyn ? ", dynamic allocs" : "");
	}
	if (s->debug > 1)   /* QBEMIR_SLJIT_DEBUG=2: the code, in hex */
		for (size_t n = 0; n < sf.len; n++)
			fprintf(stderr, "%02x%s", ((unsigned char *)sf.code)[n], n + 1 < sf.len ? " " : "\n");
	return sf.entry;
}

void
qbesljit_bind(QbeSljit *s, void *(*item)(const char *), int64_t (*tlsoff)(const char *, void **))
{
	for (size_t n = s->nbound; n < s->nfn; n++) {
		SFn *f = &s->fn[n];
		for (size_t r = 0; r < f->nref; r++) {
			SRef *x = &f->ref[r];
			if (x->hot)
				continue;
			if (x->tls) {   /* the offset in the block: a constant, or an item's address */
				void *it;
				x->off += tlsoff(x->name, &it);
				x->item = it;
			} else
				x->item = item(x->name);
		}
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

/* a function's LSDA and its FDE with the personality, now that the typeinfos have addresses */
static void
ehlink(SFn *f)
{
	SEh *e = f->eh;
	uint64_t *ty = xalloc(((size_t)e->nty + 1) * sizeof *ty);
	Prologue g;

	for (size_t r = 0; r < f->nref; r++)
		if (f->ref[r].tyid)
			ty[f->ref[r].tyid] = (uint64_t)(uintptr_t)f->ref[r].item->addr;
	e->lsda = qmsl_lsda(e->site, e->nsite, e->act, e->nact, e->types, ty, e->nty, e->spec, e->nspec);
	free(ty);
	prologue(f->code, f->len, &g);
	f->frame = frame(f->code, f->len, &g, dynreg(f, e->pers), e->lsda);
	__register_frame(f->frame);
}

void
qbesljit_gdb(QbeSljit *s, int on)
{
	s->gdb = on;
}

void
qbesljit_srcfile(QbeSljit *s, const char *file)
{
	free(s->srcfile);
	s->srcfile = file ? strdup(file) : 0;
}

/* GDB's JIT interface: the functions linked since the last call, in one object (see qbemir-elf.h), each with the FDE
   registered for it (its rules start after the prologue, so a stop at the entry finds the caller), and its tier-up stub,
   if any, as "NAME [entry]" (a jmp: the return address at rsp) */
static void
gdbreg(QbeSljit *s, size_t from)
{
	size_t k = 0, cap = 2 * (s->nfn - from);
	const char **nm;
	uint8_t **code;
	size_t *len;
	const unsigned char **fr;
	char **own;

	if (!cap)
		return;
	nm = xalloc(cap * sizeof *nm);
	code = xalloc(cap * sizeof *code);
	len = xalloc(cap * sizeof *len);
	fr = xalloc(cap * sizeof *fr);
	own = xalloc(cap * sizeof *own);
	for (size_t n = from; n < s->nfn; n++) {
		SFn *f = &s->fn[n];
		if (!f->linked)
			continue;
		nm[k] = f->name;
		code[k] = f->code;
		len[k] = f->len;
		fr[k++] = f->frame;
		if (f->hot) {
			own[k] = xalloc(strlen(f->name) + 9);
			strcat(strcpy(own[k], f->name), " [entry]");
			nm[k] = own[k];
			code[k] = f->hot->stub;
			len[k] = 16;
			fr[k++] = 0;
		}
	}
	/* the line tables: the functions' files, each once, and their rows */
	const char **files = xalloc(cap * sizeof *files);
	size_t nfile = 0, nline = 0;
	for (size_t n = from; n < s->nfn; n++)
		nline += s->fn[n].linked ? s->fn[n].nline : 0;
	QbemirGdbLine *lines = xalloc((nline + 1) * sizeof *lines);
	nline = 0;
	for (size_t n = from; n < s->nfn; n++) {
		SFn *f = &s->fn[n];
		size_t fi;
		if (!f->linked || !f->nline)
			continue;
		for (fi = 0; fi < nfile && strcmp(files[fi], f->file) != 0; fi++)
			;
		if (fi == nfile)
			files[nfile++] = f->file;
		for (size_t r = 0; r < f->nline; r++) {
			lines[nline] = f->lines[r];
			lines[nline++].file = (uint32_t)fi;
		}
	}
	QbemirGdbExtra ex = {.files = files, .nfile = nfile, .lines = lines, .nline = nline};
	void *o = k ? qbemir_gdb_addx(k, nm, code, len, fr, nline ? &ex : 0) : 0;
	free(files);
	free(lines);
	if (o) {
		s->gdbobj = realloc(s->gdbobj, (s->ngdbobj + 1) * sizeof *s->gdbobj);
		if (!s->gdbobj)
			abort();
		s->gdbobj[s->ngdbobj++] = o;
	}
	for (size_t i = 0; i < k; i++)
		free(own[i]);
	free(own);
	free(nm);
	free(code);
	free(len);
	free(fr);
}

void
qbesljit_link(QbeSljit *s)
{
	size_t from = s->nfn;
	for (size_t n = 0; n < s->nfn; n++) {
		if (s->fn[n].bound && !s->fn[n].linked && n < from)
			from = n;
		SFn *f = &s->fn[n];
		if (!f->bound || f->linked)
			continue;
		for (size_t r = 0; r < f->nref; r++) {
			SRef *x = &f->ref[r];
			sljit_uw v = (x->item ? (sljit_uw)(uintptr_t)x->item->addr : 0) + (sljit_uw)x->off;
			if (x->tyid || x->hot)
				continue;
			if (x->cell) {   /* the stub's target word, or the reference's own */
				if (isstub(s, v))
					v += 8;
				else {
					x->cellv = v;
					v = (sljit_uw)(uintptr_t)&x->cellv;
				}
				sljit_set_const(x->at, SLJIT_MOV, (sljit_sw)v, f->xoff);
			} else if (x->call)
				sljit_set_jump_addr(x->at, v, f->xoff);
			else
				sljit_set_const(x->at, SLJIT_MOV, (sljit_sw)v, f->xoff);
		}
		if (f->eh)
			ehlink(f);
		f->linked = 1;
	}
	if (s->gdb)
		gdbreg(s, from);
}

void *
qbesljit_sym(QbeSljit *s, const char *name)
{
	for (size_t n = 0; n < s->nfn; n++)
		if (strcmp(s->fn[n].name, name) == 0)
			return s->fn[n].entry;
	return 0;
}

const char *
qbesljit_forced(QbeSljit *s)
{
	return s->force && s->lastref ? why : 0;
}

void
qbesljit_stats(QbeSljit *s, size_t *made, size_t *refused, double *ms)
{
	*made = s->made;
	*refused = s->refused;
	*ms = s->ms;
}

/* ---- the code cache (qbemir-cache.c; qbesljit.h): a linked function saved, and loaded again ---- */

size_t
qbesljit_count(QbeSljit *s)
{
	return s->nfn;
}

void *
qbesljit_entry(QbeSljit *s, size_t n)
{
	return n < s->nfn ? s->fn[n].entry : 0;
}

int
qbesljit_get(QbeSljit *s, size_t n, QslFn *o)
{
	SFn *f;

	memset(o, 0, sizeof *o);
	if (n >= s->nfn || !s->fn[n].linked)
		return 0;
	f = &s->fn[n];
	o->name = f->name;
	o->code = f->code;
	o->len = f->len;
	o->hot = f->hot != 0;
	o->dyn = f->dyn;
	o->dynoff = (int64_t)f->dynoff;
	o->ref = xalloc((f->nref + 1) * sizeof *o->ref);
	for (size_t r = 0; r < f->nref; r++) {
		SRef *x = &f->ref[r];
		QslRef *y = &o->ref[o->nref++];
		y->at = x->tyid ? 0 : (size_t)(x->at - (sljit_uw)(uintptr_t)f->code);
		y->kind = x->hot ? x->hot : x->tyid ? QSL_TYPE : x->call ? QSL_CALL : x->cell ? QSL_CELL : QSL_SYM;
		y->tyid = x->tyid;
		y->off = x->off;
		y->item = x->item;
	}
	if (f->eh) {
		o->ehkind = f->eh->kind;
		o->site = f->eh->site;
		o->nsite = f->eh->nsite;
		o->act = f->eh->act;
		o->nact = f->eh->nact;
		o->spec = f->eh->spec;
		o->nspec = f->eh->nspec;
		o->types = f->eh->types;
		o->nty = f->eh->nty;
	}
	return 1;
}

long
qbesljit_put(QbeSljit *s, const QslFn *f)
{
	SFn sf;
	Prologue g;

	memset(&sf, 0, sizeof sf);
	if (!f->len || !prologue(f->code, f->len, &g) || (f->hot && !s->tier) || (f->ehkind && !qmsl_personality(f->ehkind)))
		return -1;
	if (!(sf.code = sljit_malloc_exec(f->len)))
		return -1;
	sf.put = 1;
	sf.dyn = f->dyn;
	sf.dynoff = (sljit_sw)f->dynoff;
	memcpy(sf.code, f->code, f->len);
	sf.len = f->len;
	sf.name = xalloc(strlen(f->name) + 1);
	strcpy(sf.name, f->name);
	sf.ref = xalloc((f->nref + 1) * sizeof *sf.ref);
	for (size_t r = 0; r < f->nref; r++) {
		const QslRef *y = &f->ref[r];
		SRef *x = &sf.ref[sf.nref++];
		x->name = xalloc(1);
		x->off = y->off;
		x->call = y->kind == QSL_CALL;
		x->tyid = y->kind == QSL_TYPE ? y->tyid : 0;
		x->hot = y->kind >= QSL_HOTCOUNT ? y->kind : 0;
		x->cell = y->kind == QSL_CELL;
		if (y->kind == QSL_EHTLS && !tlsflagoff()) {   /* (this process has no fixed offset for the flag) */
			fnfree(&sf);
			return -1;
		}
		x->at = (sljit_uw)(uintptr_t)sf.code + y->at;
		if ((y->kind != QSL_TYPE && y->at > f->len) || (x->tyid && (x->tyid < 1 || x->tyid >= f->nty))) {
			fnfree(&sf);
			return -1;
		}
	}
	if (f->ehkind) {
		SEh *e = sf.eh = xalloc(sizeof *e);
		e->kind = f->ehkind;
		e->pers = qmsl_personality(f->ehkind);
		e->site = xalloc((f->nsite + 1) * sizeof *e->site);
		memcpy(e->site, f->site, f->nsite * sizeof *e->site);
		e->nsite = f->nsite;
		e->act = xalloc(f->nact + 1);
		memcpy(e->act, f->act, f->nact);
		e->nact = f->nact;
		e->spec = xalloc(f->nspec + 1);
		memcpy(e->spec, f->spec, f->nspec);
		e->nspec = f->nspec;
		e->types = f->types;
		e->nty = f->nty;
	}
	sf.entry = sf.code;
	if (f->hot) {
		sf.hot = xalloc(sizeof *sf.hot);
		sf.hot->count = (int32_t)s->tier;
		sf.hot->s = s;
		if (!(sf.entry = sf.hot->stub = stubnew(s, sf.code))) {
			fnfree(&sf);
			return -1;
		}
	}
	s->fn = realloc(s->fn, (s->nfn + 1) * sizeof *s->fn);
	if (!s->fn)
		abort();
	s->fn[s->nfn++] = sf;   /* (not counted in made: it was compiled by an earlier run) */
	return (long)(s->nfn - 1);
}

void
qbesljit_putlink(QbeSljit *s, size_t n, const uint64_t *val)
{
	SFn *f = &s->fn[n];
	uint64_t *ty = 0;
	Prologue g;

	if (f->eh)
		ty = xalloc(((size_t)f->eh->nty + 1) * sizeof *ty);
	for (size_t r = 0; r < f->nref; r++) {
		SRef *x = &f->ref[r];
		sljit_uw v = (sljit_uw)val[r];
		switch (x->hot) {
		case QSL_HOTCOUNT: v = (sljit_uw)(uintptr_t)&f->hot->count; break;
		case QSL_HOT: v = (sljit_uw)(uintptr_t)f->hot; break;
		case QSL_HOTFN: v = (sljit_uw)hotfn(); break;
		case QSL_DYNALLOC: v = (sljit_uw)SLJIT_FUNC_ADDR(dynalloc); break;
		case QSL_DYNFREE: v = (sljit_uw)SLJIT_FUNC_ADDR(dynfree); break;
		case QSL_EHTLS:
			memcpy((unsigned char *)x->at, &ehtlsoff, 4);
			continue;
		}
		if (x->tyid) {
			if (ty)
				ty[x->tyid] = val[r];
		} else if (x->cell) {   /* the stub's target word, or the reference's own (as qbesljit_link) */
			if (isstub(s, v))
				v += 8;
			else {
				x->cellv = v;
				v = (sljit_uw)(uintptr_t)&x->cellv;
			}
			sljit_set_const(x->at, SLJIT_MOV, (sljit_sw)v, 0);
		} else if (x->call)
			sljit_set_jump_addr(x->at, v, 0);
		else
			sljit_set_const(x->at, SLJIT_MOV, (sljit_sw)v, 0);
	}
	prologue(f->code, f->len, &g);
	if (f->eh) {
		SEh *e = f->eh;
		e->lsda = qmsl_lsda(e->site, e->nsite, e->act, e->nact, e->types, ty, e->nty, e->spec, e->nspec);
		f->frame = frame(f->code, f->len, &g, dynreg(f, e->pers), e->lsda);
	} else
		f->frame = frame(f->code, f->len, &g, dynreg(f, 0), 0);
	free(ty);
	SLJIT_CACHE_FLUSH((char *)f->code, (char *)f->code + f->len);
	__register_frame(f->frame);
	f->bound = f->linked = 1;
}

void
qbesljit_putdone(QbeSljit *s)
{
	size_t from = s->nbound;
	s->nbound = s->nfn;
	if (s->gdb)
		gdbreg(s, from);
}
