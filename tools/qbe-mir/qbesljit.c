/* qbesljit: the sljit baseline tier of qbemir (docs/notes/qbe-mir.md, "sljit tier"; the interface is qbesljit.h).

   A function of QBE's parsed IL is compiled by sljit (3rd/sljit) when it is one this file takes:
   - not variadic, no env parameter or argument (env goes through qbemir's thread-local cell), no thread-local symbol;
   - integer and floating point arithmetic, comparisons, conversions, loads, stores, copies, casts, blit, jumps,
     jnz, jtab (a chain of compares), returns, hlt, calls, xadd and cmpxchg (qbemir's helpers), ehptr and ehsel;
     alloc of a constant size (at most 16-aligned) in a block on no loop (a slot of the frame);
   - exception tables (ehtype, ehpad, ..., or an eh.lp pad) when no landing pad has phis.
   Anything else is MIR's (qbemir.c), function by function. The target's pieces are in qbesljit-<arch>.c
   (qbesljit-arch.h): x86-64 SysV and riscv64 LP64D (where a variadic function stays MIR's); on a target without
   them (qsl_abi 0) only what sljit's own calls take: at most 4 scalar parameters and arguments, nothing variadic, no
   aggregates, no exception tables.

   The code: every temporary has a stack slot (8 bytes; a w value is the lower half, as in qbemir.c), or a register
   (regalloc), and each instruction reads its operands from them, through sljit's memory operands or R0..R2/FR0..FR1,
   and writes the result's. A phi has a staging slot that each predecessor writes before its jump (qbemir.c's
   scheme). A compare followed by a jnz of its result branches on the flags. No optimization: the point is the
   compile time.

   Calls and parameters: sljit's own call and entry take at most 4 scalar arguments. A call beyond that (more
   arguments, an aggregate by value, variadic, an aggregate result) is classified as the target's C ABI does
   (qsl_classify; on x86-64 as QBE's amd64/sysv.c): its arguments are written to an area at the bottom of the frame
   (the stack arguments at sp, where the callee finds them, then one slot for each argument register), and a few raw
   instructions (sljit_emit_op_custom; x86-64: set al for a variadic call, call through r11; riscv64: call through t1)
   load the registers from it. A function beyond sljit's entry declares no parameters to sljit and stores its argument
   registers in that area first; its stack arguments are read from the CFA, sp plus a constant patched once the code
   is made (qsl_prologue's). An aggregate result in registers (x86-64: rax, rdx, xmm0, xmm1; riscv64: a0, a1, fa0,
   fa1) is stored into a buffer of the frame; one in memory gets the buffer's address as the hidden first argument.
   An aggregate passed by reference (riscv64, larger than 16 bytes) is copied into a buffer of the frame first. A
   function's own aggregate result is loaded into those registers before an sljit return that does not touch them,
   or copied to the hidden pointer.

   Symbols: the address of a symbol is a patchable constant (sljit_emit_const), a direct call a rewritable call
   (SLJIT_REWRITABLE_JUMP); both are patched by qbesljit_link with the address MIR_link gives the symbol's MIR item.
   So an sljit function can call MIR's functions (through their thunks), C functions and other sljit functions, and
   be called by them.

   Unwinding: sljit writes no unwind information, so this file does, like qbemir.c for MIR's code. sljit's prologue
   saves the callee-saved registers it uses and makes the frame, and sp then stays put until the epilogue (stack
   arguments are written into the frame, not pushed). The prologue is read back from the code (qsl_prologue; on
   x86-64 pushes, then a sub of rsp), and the FDE says, from the end of the prologue: CFA = sp + the frame's size,
   each saved register in its slot.

   Exceptions: as in MIR's code (qbemir.c, "exceptions"), the personality is qbemir's wrapper, which lands at the
   call's own return address as if the call had returned, the stack and the callee-saved registers restored by the
   unwinder. A call with a landing pad tests qbemir's count of landed exceptions after it, and on that rare path goes
   to an out-of-line stub that takes this thread's exception (qbemir.eh.take: none when the count was another
   thread's, and back after the call) and its selector into two frame slots, which ehptr and ehsel read, then jumps
   to the pad. The LSDA (qbemir.c's qmsl_ehacts and qmsl_lsda) lists each call site by the labels around its call
   instruction; it and the FDE with the personality are made in qbesljit_link, when the typeinfos have addresses. */

#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unwind.h>

#include "sljitLir.h"
#include "mir.h"
#include "mir-gen.h"
#include "qbesljit.h"
#include "qbemir-elf.h"
/* QBE after sljit and MIR (its macros) */
#include "all.h"
#include "qbesljit-arch.h"

extern void __register_frame(void *);
extern void __deregister_frame(void *);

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
enum { PROFSWAP = 16 };   /* (the call-target profile: see profsite) */
enum { SAMPCHASE = 256 }; /* (the argument profile: see tierhot) */
typedef struct SHot SHot;
static void profinit(SHot *, int);
struct SHot {
	int32_t count;
	int32_t done;
	int32_t osr;   /* its loop ends ask for a continuation (qbesljit_osr) */
	struct QbeSljit *s;
	unsigned char *stub;
	/* the call-target profile (qbesljit_prof): each indirect call site's first target and the calls that went
	   elsewhere, at their offsets from count (the code addresses them by the count's constant) */
	int32_t nsite;
	/* the argument profile (qbesljit_vals): the entry's out-of-line code stores the sampled parameters in arg and
	   which in entered (bit k: parameter k; bit QSL_NARG + k: it is an l); tierhot keeps the first sample (val), the
	   parameters equal in all (same), the samples taken, and sets the count to rearm for the next one */
	int32_t entered, nsamp, same, kinds, rearm, chase, fail;
	int64_t arg[QSL_NARG], val[QSL_NARG];
	struct SSite { void *target; uint32_t miss, pad; } site[];
};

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
	int ehtls;   /* the test after a call with a pad reads this thread's flag off the thread pointer (see ehtest) */
	/* tiering: each function's count to start with (0: no tiering), what is called when it runs out, and the stubs'
	   executable memory (chunks of sljit's allocator, kept until qbesljit_free) */
	long tier;
	void *(*hot)(void *, void *);
	void *hotarg;
	void *(*osr)(void *, void *, long, int *);   /* on-stack replacement (qbesljit_osr) */
	int osreager;
	int prof;   /* the call-target profile (qbesljit_prof) */
	int vals;   /* the argument profile (qbesljit_vals) */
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

#define STUBSTEP ((qsl_stubsize + 15) & ~(size_t)15)   /* (each stub 16-aligned: isstub) */

static unsigned char *
stubnew(QbeSljit *s, void *to)
{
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
		s->nstubs = (4096 - (size_t)(s->stubs - (unsigned char *)c)) / STUBSTEP;
	}
	p = s->stubs;
	s->stubs += STUBSTEP;
	s->nstubs--;
	qsl_stubinit(p);
	memcpy(p + qsl_stubto, &to, 8);
	__builtin___clear_cache((char *)p, (char *)p + qsl_stubsize);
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
		__atomic_store_n((void **)((unsigned char *)entry + qsl_stubto), code, __ATOMIC_RELEASE);
}

void
qbesljit_prof(QbeSljit *s, int on)
{
	s->prof = on;
}

void
qbesljit_vals(QbeSljit *s, int on)
{
	s->vals = on;
}

int
qbesljit_argvals(QbeSljit *s, void *entry, int64_t val[QSL_NARG], int *wide)
{
	for (size_t n = 0; s->tier && n < s->nfn; n++)
		if (s->fn[n].entry == entry && s->fn[n].hot) {
			SHot *h = s->fn[n].hot;
			if (__atomic_load_n(&h->nsamp, __ATOMIC_RELAXED) < QSL_NSAMP)
				return 0;
			for (int k = 0; k < QSL_NARG; k++)
				val[k] = __atomic_load_n(&h->val[k], __ATOMIC_RELAXED);
			*wide = h->kinds >> QSL_NARG;
			return h->same & h->kinds & ((1 << QSL_NARG) - 1);
		}
	return 0;
}

/* the count of a function that samples its arguments (rearm > 0): the last QSL_NSAMP - 1 samples are rearm apart */
static int32_t
hotstart(QbeSljit *s, SHot *h, int sampled)
{
	h->rearm = s->vals && sampled ? (int32_t)(s->tier / 16) : 0;
	return (int32_t)s->tier - (QSL_NSAMP - 1) * h->rearm;
}

/* (tierhot, from the entry's out-of-line code: e is its `entered`) a sample of the arguments; 1 when the count is set
   again for another */
static int
argsample(SHot *h, int e)
{
	int n = __atomic_load_n(&h->nsamp, __ATOMIC_RELAXED);

	if (!n) {
		for (int k = 0; k < QSL_NARG; k++)
			h->val[k] = h->arg[k];
		h->kinds = e;
		h->same = e & ((1 << QSL_NARG) - 1);
	} else
		for (int k = 0; k < QSL_NARG; k++)
			if (e >> (QSL_NARG + k) & 1 ? h->val[k] != h->arg[k] : (int32_t)h->val[k] != (int32_t)h->arg[k])
				h->same &= ~(1 << k);
	__atomic_store_n(&h->nsamp, n + 1, __ATOMIC_RELAXED);
	if (n + 1 >= QSL_NSAMP || h->rearm <= 0)
		return 0;
	__atomic_store_n(&h->count, h->rearm, __ATOMIC_RELAXED);
	return 1;
}

int
qbesljit_sites(QbeSljit *s, void *entry, void *target[QSL_NSITE], uint32_t miss[QSL_NSITE])
{
	for (size_t n = 0; s->tier && n < s->nfn; n++)
		if (s->fn[n].entry == entry && s->fn[n].hot) {
			SHot *h = s->fn[n].hot;
			for (int k = 0; k < h->nsite; k++) {
				target[k] = __atomic_load_n(&h->site[k].target, __ATOMIC_RELAXED);
				miss[k] = __atomic_load_n(&h->site[k].miss, __ATOMIC_RELAXED) - (PROFSWAP - 1);   /* (profinit) */
			}
			return h->nsite;
		}
	return 0;
}

int
qbesljit_used(QbeSljit *s, void *entry)
{
	for (size_t n = 0; s->tier && n < s->nfn; n++)
		if (s->fn[n].entry == entry && s->fn[n].hot) {
			int64_t c = __atomic_load_n(&s->fn[n].hot->count, __ATOMIC_RELAXED);
			if (c > s->tier || c <= 0)   /* (INT32_MAX once it ran out) */
				return 1000;
			return (int)((s->tier - c) * 1000 / s->tier);
		}
	return 0;
}

static void
tierhot(SHot *h)
{
	void *to;
	int e = h->entered ? __atomic_exchange_n(&h->entered, 0, __ATOMIC_RELAXED) : 0;

	/* a function that samples its arguments, and has not all its samples yet: the count ran out at an entry, which
	   stored them (again a little later, for the next sample), or in a loop: then the count is 1 until the next
	   entry, so that it is that entry's, for SAMPCHASE loop ends at most (a long loop: the count again, once) */
	if (h->rearm && h->nsamp < QSL_NSAMP && h->fail < 2 && !__atomic_load_n(&h->done, __ATOMIC_ACQUIRE)) {
		if (e) {
			h->chase = 0;
			if (argsample(h, e))
				return;
		} else if (h->chase < SAMPCHASE) {
			h->chase++;
			__atomic_store_n(&h->count, 1, __ATOMIC_RELAXED);
			return;
		} else {
			h->chase = 0;
			if (++h->fail < 2) {
				__atomic_store_n(&h->count, h->rearm, __ATOMIC_RELAXED);
				return;
			}
		}
	}
	/* (with on-stack replacement the count starts again: the loops of the frames that stay in this code, this one's
	   too, ask for a continuation when it runs out) */
	__atomic_store_n(&h->count, h->osr ? (int32_t)h->s->tier : INT32_MAX, __ATOMIC_RELAXED);
	if (__atomic_load_n(&h->done, __ATOMIC_ACQUIRE))
		return;
	to = h->s->hot(h->s->hotarg, h->stub);
	if (to)
		__atomic_store_n((void **)(h->stub + qsl_stubto), to, __ATOMIC_RELEASE);
	__atomic_store_n(&h->done, 1, __ATOMIC_RELEASE);
}

/* ---- on-stack replacement (qbesljit_osr; docs/notes/qbe-mir.md, "On-stack replacement") ----
   The count has run out at the end of a loop, at the start of block blk (osrcall made the call, every temporary in
   its frame slot): the frame gets the function's continuation at blk, if there is one. The function itself is not
   made then (this call needs it no more, and a function entered once never does): the count is left at 1, so that
   its next entry asks for it as any hot function's does (tierhot), and so that a loop end of another frame comes here
   at once. Once the function is made the count starts again at each visit, for the frames still in this code. A
   block that has no continuation gets the function made as before, and the count is left to run long. */
void
qbesljit_osr(QbeSljit *s, void *(*osr)(void *, void *, long, int *), int eager)
{
	s->osr = osr;
	s->osreager = eager;
}

static void *
osrhot(SHot *h, sljit_sw blk)
{
	QbeSljit *s = h->s;
	void *code = 0;
	int again = 0;

	if (s->osreager)
		tierhot(h);
	if (s->osr)
		code = s->osr(s->hotarg, h->stub, (long)blk, &again);
	if (code)
		__atomic_store_n(&h->count, __atomic_load_n(&h->done, __ATOMIC_ACQUIRE) ? (int32_t)s->tier : 1, __ATOMIC_RELAXED);
	else if (again)
		__atomic_store_n(&h->count, (int32_t)s->tier, __ATOMIC_RELAXED);
	else {
		tierhot(h);
		__atomic_store_n(&h->count, INT32_MAX, __ATOMIC_RELAXED);
	}
	return code;
}

/* ---- dynamic allocs (see dynamic() below) ----
   The area of a frame is a chain of blocks, each from malloc with a header of 16 bytes (the link; the data stays
   16-aligned), its head in the frame's dynslot, 0 on entry. Every return frees the chain. An exception that unwinds
   the frame without landing in it frees it too: the FDE of such a function names dynpers as its personality, which
   calls the function's own (its exception tables', if any) and, on the cleanup phase, when that one lets the
   exception pass, frees the chain it finds in the slot, at the frame's sp (what _Unwind_GetCFA gives a personality:
   the CFA of the frame below, sp at the call) plus dynslot, registered by the code's address. A longjmp over the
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

/* The frame, from sp up: the stack arguments of calls (outstk bytes), the argument registers' area (argarea: the
   integer ones, then the floating point ones, 8 bytes each), each temporary's slot (8 bytes from tbase), each phi's
   staging slot, the allocs, the aggregate buffers (xbase: aggregate parameters passed in registers, aggregate results
   of calls, copies of aggregates passed by reference), the exception
   and the selector a landing pad reads, the hidden result pointer, this thread's block of thread-local data, a
   variadic function's CFA, the head of the dynamic allocs' area (dynslot, see dynalloc), the address of this thread's
   flag of a landed exception (flagslot, see ehtest), the frame record (frecslot, see pbframe), a variadic function's
   register save area (va_list's: 6 integer registers, then 8 SSE ones of 16 bytes), a blit buffer. Where
   SLJIT_LOCALS_OFFSET is not 0 (AArch64), sljit's own x29 and x30 lie between the stack arguments (outdown bytes) and
   the rest, and all is SLJIT_LOCALS_OFFSET higher (sljit's SLJIT_MEM1(SLJIT_SP)): see qsl_spadj. */
/* a stack argument's place at a call: [sp + off] (SLJIT_MEM1(SLJIT_SP) is SLJIT_LOCALS_OFFSET above sp) */
#define OUTOFF(off) ((off) - SLJIT_LOCALS_OFFSET)
static sljit_sw outstk, outdown, argarea, tbase, phibase, allocbase, xbase, ehslot, retslot, tlsslot, cfaslot, dynslot,
                flagslot, frecslot, rsa, blitbuf, framesize;
static sljit_sw *allocs, xat;   /* each alloc's place, in the order of the code; the aggregate buffers' next */
static size_t nalloc, atalloc;
static int abipar;   /* the parameters (or the result) are beyond sljit's entry: read from the argument registers */
static int needtls;  /* thread-local symbols or env: this thread's block (qbemir.tls.base) on entry */
static int ndyn;     /* the dynamic allocs (dynamic()) */
/* The function calls __pathb_retaddr or __pathb_frameaddr (__builtin_return_address, __builtin_frame_address),
   qbemir's helpers that read the caller's frame pointer: the record at 0(fp) the caller's fp, at 8(fp) the return
   address, as MIR's and QBE's code keep it. Where the target has one (qsl_fprec >= 0: the frame pointer is sljit's
   SLJIT_S(qsl_fprec), x86-64's rbp is S4), such a function keeps one: the frame's 16 bytes at frecslot get fp as it
   was on entry and the return address (at CFA - 8, from the CFA, a constant patched as the stack arguments' is), and fp
   points to them for the whole body. The register allocator uses S0..S(qsl_fprec - 1) only, and the entry declares
   qsl_fprec + 1 saved registers: sljit's prologue saves fp and its returns restore it, and the FDE (read from the
   prologue) tells the unwinder where it is, so a landing pad gets it back too. A callee that walks the chain
   (__builtin_frame_address(1)) gets this function's record, then its caller's. When S(qsl_fprec) is one sljit's entry
   would give a parameter, the parameters are read as abipar's are. Elsewhere (qsl_fprec -1) such a function is MIR's. */
static int pbframe;
static int pbcalls, hasenvpar;   /* it calls one of the two; an env parameter (no on-stack replacement: osrok) */

/* exception tables: their kind (qbemir.c's ehkind: 1 C++, 2 eh.lp), the pads by index (padof: by block id, -1) */
static int ehkind, npads, *padof;
static Blk **pads;

#define A_INT qsl_hidreg   /* the hidden result pointer's argument register */
#define A_SSE qsl_nint
#define NAREG (qsl_nint + qsl_nfp)

int
qsl_aggclass(Loc *l, int ty)
{
	int inmem, off[4] = {0, 8, 16, 24};
	qmsl_typclass(ty, &inmem, &l->ncls, l->cls, off, &l->size, &l->align);
	for (int n = 0; n < 4; n++)
		l->poff[n] = off[n];
	l->agg = 1;
	return inmem;
}

/* a variadic function's named parameters: the integer registers they use, their stack size (x86-64 SysV's va_list) */
static int clsgp;
static sljit_sw clsstk;

static void
classify(Ins *a0, Ins *a1, int retmem, Loc *loc, sljit_sw *stk, int *nsse, int *va)
{
	qsl_classify(a0, a1, retmem, loc, stk, nsse, va, &clsgp, &clsstk);
}

/* the bytes of part n of an aggregate (its class's width, within the aggregate) */
static int64_t
partw(const Loc *l, int n)
{
	int64_t w = (int64_t)l->size - l->poff[n], c = l->cls[n] == Kw || l->cls[n] == Ks ? 4 : 8;
	return w > c ? c : w;
}

/* the size of a buffer for a copy of an aggregate (aligned beyond the frame's 16: room to align its address, bufat) */
static sljit_sw
copybuf(const Loc *l)
{
	return (sljit_sw)((l->size + 15) & -16) + (l->align > 16 ? (sljit_sw)l->align : 0);
}

/* the size of a call's aggregate result buffer (aligned beyond the frame's 16: room to align its address, bufat) */
static sljit_sw
aggbuf(int ty, Loc *l)
{
	qsl_aggclass(l, ty);
	return copybuf(l);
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
   them freed at the return. sp cannot move for them (the FDE's one rule, and the stack arguments at sp), so they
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
	pbcalls = hasenvpar = 0;
	if (f->vararg) {
		if (!qsl_vafn)
			return refuse("variadic%s", "");
		abipar = 1;
	}
	if (f->retty >= 0) {
		if (!qsl_abi)
			return refuse("aggregate result%s", "");
		retmem = qsl_aggclass(&l, f->retty);
		abipar = 1;
	}
	if (haseh(f)) {
		if (!qsl_abi)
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
		if ((i->op == Oparc || i->op == Opare) && !qsl_abi)
			return refuse("an aggregate or env parameter%s", "");
		npar++;
		if (i->op == Oparc || i->op == Opare)
			abipar = 1;
		needtls |= i->op == Opare;
		hasenvpar |= i->op == Opare;
	}
	if (npar > 4) {
		if (!qsl_abi)
			return refuse("more than 4 parameters%s", "");
		abipar = 1;
	}
	if (abipar) {   /* the aggregate parameters passed in registers: a buffer each */
		Loc *pl = xalloc((npar + 1) * sizeof *pl);
		sljit_sw stk;
		int ns, va;
		classify(f->start->ins, f->start->ins + npar, retmem, pl, &stk, &ns, &va);
		for (int n = 0; n < npar; n++)
			if (pl[n].agg && !pl[n].stk && !pl[n].byref)
				xsz += pl[n].ncls > 2 ? 32 : 16;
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
				/* __builtin_return_address and __builtin_frame_address: qbemir's helpers read the caller's
				   frame pointer, which such a function keeps where the target has a frame record (pbframe) */
				if (rtype(a->arg[0]) == RCon && f->con[a->arg[0].val].type == CAddr) {
					const char *nm = str(f->con[a->arg[0].val].sym.id);
					if (strcmp(nm, "__pathb_retaddr") == 0 || strcmp(nm, "__pathb_frameaddr") == 0) {
						if (qsl_fprec == -1)
							return refuse("a call of %s (it reads the frame pointer)", nm);
						pbframe = qsl_fprec >= 0;   /* (-2: sljit's frame has one) */
						pbcalls = 1;
					}
				}
				if (rtype(a->arg[1]) == RType)
					cplx = 1;
				if (n > 4)
					cplx = 1;
				if (cplx && !qsl_abi)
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
						rm = qsl_aggclass(&l, a->arg[1].val);
						xsz += sz;
					}
					classify(a0, a, rm, al, &stk, &ns, &va);
					for (Ins *x = a0; x < a; x++)   /* the copies of aggregates passed by reference */
						if (al[x - a0].byref) {
							if (copybuf(&al[x - a0]) > (1 << 20)) {
								free(al);
								return refuse("an aggregate argument beyond 1 MB%s", "");
							}
							xsz += copybuf(&al[x - a0]);
						}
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
				if (!qsl_valist)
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
	/* the frame record's register is one sljit's entry would give a parameter (qsl_fprec below the 4 it takes; riscv64's
	   s0 is S0): the parameters come from the argument registers instead (no aggregate among them, or abipar would be
	   set: no buffer to add) */
	if (pbframe && qsl_fprec < 4)
		abipar = 1;
	outdown = SLJIT_LOCALS_OFFSET ? (outstk + 15) & -16 : 0;   /* (see qsl_spadj) */
	argarea = SLJIT_LOCALS_OFFSET ? outdown : outstk;
	tbase = qsl_abi ? argarea + NAREG * 8 : 0;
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
static size_t njmps, cjmps;
static int retop;   /* the function's result: SLJIT_MOV, SLJIT_MOV32, SLJIT_MOV_F64 or SLJIT_MOV_F32; 0 for none */
static Blk *curblk;
static Ref *cxaddr, *cxexp;   /* by temporary: a cmpxchg0's address and expected value, for its cmpxchg1 */

/* the exception tables' call sites (the labels around each call) and the stubs to the pads */
typedef struct { struct sljit_label *a, *b; int pad; } CSite;
static CSite *csites;
static size_t ncsite, ccsite;
typedef struct { struct sljit_jump *j; struct sljit_label *back; int pad, pos; } Stub;
static Stub *stubs;
static size_t nstub, cstub;

typedef struct { sljit_s32 a; sljit_sw w; } Opd;

#define SP(off) ((Opd){SLJIT_MEM1(SLJIT_SP), (off)})

/* a temporary's home: its register (treg), or its slot */
static sljit_s32 *treg;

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

static sljit_s32 movop(int);

/* a block that ends with a compare which only its own jump reads: the jump goes on the flags */
static int fused(Blk *);

/* ---- registers ----

   One pass of linear scan over live intervals. Positions number the code in the IL's order of blocks: bstart[b] is
   block b's start, instruction k's operands are read at bstart[b] + 2 + 2k (ipos) and its result is written one later;
   the block's jump reads at jpos(b), and the phi copies on its edges write one later. The parameters are written at 1,
   entry calls are at EPOS.

   A temporary's interval goes from its definition to its last use, and to the end of every loop it is used in and
   defined before (a loop: the blocks from the target of a jump back to the jump). That covers all the places where its
   value is live when no block is dominated by a later one, which holds when each block is reached from the start by
   jumps forward only; otherwise (odd) every temporary keeps its register for the whole function. The IL need not be in
   SSA form: a temporary defined more than once, or used where its definition does not dominate (any), has an interval
   over all of its definitions and uses and every loop one of them is in, and is not joined to another.

   A phi and its arguments share a register when their intervals allow it (join): then the copy on the edge is nothing.
   A joined group (its temporaries linked by next, its data in its first one, root) is allocated as one interval, from
   the first to the last position of its members.

   Integer registers: the saved ones, and R3..R6 for an interval no call is in (the code keeps nothing else in them from
   one instruction to the next, except inside a call's sequence, where the arguments have been read). Floating point
   ones: FR4..FR14, none of which a call keeps: an interval with a call in it is stored in its slot before the call and
   loaded back after (fsave), and gets a register only when it weighs more than that. When the registers are taken, the
   lightest interval goes to its slot, for its whole length. The weight is that of its uses and definitions, 10 for each
   loop around them. A cast's operand and result keep their slots (the bits change class through memory). */
enum { EPOS = 2, NSCR = 4, NSEG = 12 };

/* Memory of one function's compilation: taken from a block kept from function to function (as large as the largest
   needed), so that a small function costs no malloc; not zeroed unless zero says so. */
typedef struct Chunk { struct Chunk *next; size_t used, size; char mem[] __attribute__((aligned(16))); } Chunk;
static Chunk *chunks;

static void
areset(void)
{
	size_t n = 0;
	if (chunks && !chunks->next) {
		chunks->used = 0;
		return;
	}
	for (Chunk *c = chunks, *x; c; c = x) {
		x = c->next;
		n += c->size;
		free(c);
	}
	chunks = 0;
	if (n < 1 << 15)
		n = 1 << 15;
	chunks = malloc(sizeof *chunks + n);
	if (!chunks)
		abort();
	*chunks = (Chunk){0, 0, n};
}

static void *
amem(size_t n, int zero)
{
	n = (n + 15) & -(size_t)16;
	if (chunks->used + n > chunks->size) {
		size_t k = n > 1 << 16 ? n : 1 << 16;
		Chunk *c = malloc(sizeof *c + k);
		if (!c)
			abort();
		*c = (Chunk){chunks, 0, k};
		chunks = c;
	}
	void *p = chunks->mem + chunks->used;
	chunks->used += n;
	return zero ? memset(p, 0, n) : p;
}

/* room for one more item in a list that keeps its memory from function to function */
#define MORE(a, n, cap) do { \
	if ((n) == (cap)) { \
		(cap) = (cap) ? 2 * (cap) : 64; \
		(a) = realloc((a), (cap) * sizeof *(a)); \
		if (!(a)) \
			abort(); \
	} } while (0)

typedef struct { int n, lo[NSEG], hi[NSEG]; } Segs;   /* a group's intervals, one by one */
typedef struct {
	int lo, hi, hb;         /* the interval; hi's block, by its place in the order */
	int db, any;            /* its definition's block; not one definition that dominates the uses */
	int nuse, root, next, tail, seg, hint, par;   /* par: an integer parameter in S(par - 1) on entry */
	int64_t w;
} Itv;
static Itv *itv;      /* by temporary, from Tmp0 */
static int *order, norder;   /* the temporaries as their definitions come */
static int *bstart;   /* by block id */
static int cpos;      /* the position of the code being emitted: which float registers a call must keep */
typedef struct { int t, lo, hi, isf; sljit_s32 reg; } Scr;
static Scr *scr;      /* the intervals in scratch registers (R3..R6, FR4..FR14), by their starts */
static int nscr, scrat, nact, act[16];

static int
jpos(Blk *b)
{
	return bstart[b->id] + 2 + 2 * (int)b->nins;
}

static int
ipos(Blk *b, Ins *i)
{
	return bstart[b->id] + 2 + 2 * (int)(i - b->ins);
}

static sljit_sw
tslot(int t)
{
	return tbase + (sljit_sw)t * 8;
}

/* a register of scr to its interval's slot, or back */
static void
scrmove(Scr *x, int back)
{
	sljit_s32 op = x->isf ? movop(fn->tmp[x->t].cls) : SLJIT_MOV;
	sljit_s32 d = back ? x->reg : SLJIT_MEM1(SLJIT_SP), s = back ? SLJIT_MEM1(SLJIT_SP) : x->reg;
	sljit_sw dw = back ? 0 : tslot(x->t), sw = back ? tslot(x->t) : 0;
	if (x->isf)
		sljit_emit_fop1(C, op, d, dw, s, sw);
	else
		sljit_emit_op1(C, op, d, dw, s, sw);
}

/* around a call at cpos: the float registers whose intervals it is in (no other scratch register's has one). The
   positions only grow from one call to the next, so act (one interval a register at most) is brought forward. */
static void
fsave(int back)
{
	int n = 0;
	for (int k = 0; k < nact; k++)
		if (scr[act[k]].hi > cpos)
			act[n++] = act[k];
	for (; scrat < nscr && scr[scrat].lo < cpos; scrat++)
		if (scr[scrat].isf && scr[scrat].hi > cpos)
			act[n++] = scrat;
	nact = n;
	for (int k = 0; k < n; k++)
		scrmove(&scr[act[k]], back);
}

/* around a call out of line that belongs to position pos: the scratch registers in use there (kinds: 1 integer, 2
   floating point), but tiering's count, which is loaded again */
static void
scrsave(int pos, int kinds, int back)
{
	for (int n = 0; n < nscr && scr[n].lo <= pos; n++)
		if (scr[n].t < fn->ntmp && scr[n].hi >= pos && (kinds & (scr[n].isf ? 2 : 1)))
			scrmove(&scr[n], back);
}

/* the dominator tree, by the blocks' places in the order: a block's number, and the last one below it */
static int *dompre, *domlast;

static void
use(Ref r, int pos, int hb, int64_t w)
{
	if (rtype(r) != RTmp || r.val < Tmp0)
		return;
	Itv *v = &itv[r.val];
	if (dompre && (!v->lo || dompre[hb] < dompre[v->db] || dompre[hb] > domlast[v->db]))
		v->any = 1;
	if (dompre && (!v->lo || pos < v->lo)) {   /* (read before any definition in the order) */
		v->lo = pos;
		v->db = hb;
	}
	if (v->hi < pos) {
		v->hi = pos;
		v->hb = hb;
	}
	v->nuse++;
	if (v->w >= 0)
		v->w += w;
}

static void
def(Ref r, int pos, int hb, int64_t w)
{
	if (rtype(r) != RTmp || r.val < Tmp0)
		return;
	Itv *v = &itv[r.val];
	if (v->lo)
		v->any = 1;
	else {
		order[norder++] = r.val;
		v->lo = pos;
		v->db = hb;
	}
	if (v->hi < pos) {
		v->hi = pos;
		v->hb = hb;
	}
	if (v->w >= 0)
		v->w += w;
}

/* The group of phi p takes in the group of a, its argument of an edge whose copy is at pos, when none of their intervals
   meet, but for that copy itself (which leaves a's value in the register) */
static void
join(Segs *sg, int p, int a, int pos)
{
	Segs one, *x, *y;

	p = itv[p].root;
	a = itv[a].root;
	if (p == a || itv[p].w < 0 || itv[a].w < 0 || itv[a].any || !itv[p].seg)
		return;
	x = &sg[itv[p].seg];
	if (itv[a].seg)
		y = &sg[itv[a].seg];
	else {
		one.n = 1;
		one.lo[0] = itv[a].lo;
		one.hi[0] = itv[a].hi;
		y = &one;
	}
	if (x->n + y->n > NSEG)
		return;
	for (int k = 0; k < x->n; k++)
		for (int m = 0; m < y->n; m++)
			if (x->lo[k] <= y->hi[m] && y->lo[m] <= x->hi[k] && !(x->lo[k] == pos && x->hi[k] == pos))
				return;
	for (int m = 0; m < y->n; m++) {
		x->lo[x->n] = y->lo[m];
		x->hi[x->n++] = y->hi[m];
	}
	for (int t = a; t; t = itv[t].next)
		itv[t].root = p;
	itv[itv[p].tail].next = a;
	itv[p].tail = itv[a].tail;
	if (itv[a].lo < itv[p].lo)
		itv[p].lo = itv[a].lo;
	if (itv[a].hi > itv[p].hi)
		itv[p].hi = itv[a].hi;
	itv[p].w += itv[a].w;
	itv[p].nuse += itv[a].nuse;
	itv[p].par |= itv[a].par;
}

/* the registers (treg, lcreg, scr) of f, whose first nint integer parameters arrive in S0..; ecall: a call on entry
   once the parameters are in place; assign 0: none. *nsaved, *nfloat: how many saved and floating point ones it uses. */
static void
regalloc(Fn *f, int npar, int nint, int ecall, int assign, int *nsaved, int *nfloat)
{
	static const int64_t pw[] = {1, 10, 100, 1000, 10000, 100000};
	int nb = 0, odd = 0, any = 0, ncall = 0, nseg = 1, maxpos, end, lc = f->ntmp;
	int nsmax = pbframe ? qsl_fprec : 6;   /* (S(qsl_fprec) is the frame pointer of pbframe) */
	Blk *b, **blk;
	int *lend, *lup, *in, *callp, *idom;
	int64_t *callw, *bw, lcw = 0, cw = 0;
	char *reach;
	Segs *sg = 0;
	size_t ni = 0, nphi = 0;

	*nsaved = nint;
	*nfloat = 0;
	nscr = scrat = nact = 0;
	bstart = amem((f->nblk + 1) * sizeof *bstart, 0);
	itv = (Itv *)amem((f->ntmp - Tmp0 + 1) * sizeof *itv, 1) - Tmp0;
	order = amem((f->ntmp + 1) * sizeof *order, 0);
	norder = 0;
	for (b = f->start, end = EPOS + 2; b; b = b->link, nb++) {
		bstart[b->id] = end;
		end = jpos(b) + 2;
		ni += b->nins + 1;
		for (Phi *p = b->phi; p; p = p->link)
			nphi++;
	}
	maxpos = end;
	if (!assign) {
		for (b = f->start; b; b = b->link) {   /* (cmp() asks for the uses) */
			for (Phi *p = b->phi; p; p = p->link)
				for (uint a = 0; a < p->narg; a++)
					use(p->arg[a], 0, 0, 0);
			for (Ins *i = b->ins; i < &b->ins[b->nins]; i++) {
				use(i->arg[0], 0, 0, 0);
				use(i->arg[1], 0, 0, 0);
			}
			use(b->jmp.arg, 0, 0, 0);
		}
		return;
	}
	blk = amem((nb + 1) * sizeof *blk, 0);
	lend = amem((nb + 1) * sizeof *lend, 0);   /* the last block of the loop whose first block is this one, or -1 */
	lup = amem((nb + 1) * sizeof *lup, 0);     /* the loop around it */
	in = amem((nb + 1) * sizeof *in, 0);       /* the innermost loop a block is in, by its first block, or -1 */
	bw = amem((nb + 1) * sizeof *bw, 0);
	idom = amem(4 * (nb + 1) * sizeof *idom, 1);
	reach = amem(nb + 1, 1);
	nb = 0;
	for (b = f->start; b; b = b->link) {
		lend[nb] = -1;
		blk[nb++] = b;
	}
	/* the jumps back; the blocks jumps forward reach; the dominators (again while a jump back changes one, which it does
	   only into the middle of a loop) */
	reach[0] = 1;
	for (int n = 0, again = 0; n < nb || again; n++) {
		if (n == nb)
			n = again = 0;
		if (!reach[n])
			continue;
		b = blk[n];
		Blk *s[3] = {b->s1, b->s2, !ehkind ? 0 : ehkind == 2 ? (b == f->eh_lp ? 0 : f->eh_lp) : b->ehmode == EhPad ? b->ehlp : 0};
		for (uint k = 0; k < 3 + b->ntab; k++) {
			Blk *t = k < 3 ? s[k] : b->tab[k - 3];
			if (!t)
				continue;
			int m = bpos[t->id];
			if (m <= n) {
				if (!reach[m]) {
					odd = 1;
					continue;
				}
				if (lend[m] < n)
					lend[m] = n;
			} else if (!reach[m]) {
				reach[m] = 1;
				idom[m] = n;
				continue;
			}
			int d = idom[m], e = n;
			while (d != e)
				if (d > e)
					d = idom[d];
				else
					e = idom[e];
			if (d != idom[m]) {
				again |= m <= n;
				idom[m] = d;
			}
		}
	}
	/* loops that overlap: the outer one ends with the inner one */
	for (int n = nb - 1, top = -1; n >= 0; n--)
		if (lend[n] >= 0) {
			for (; top >= 0 && top <= lend[n]; top = lup[top])
				if (lend[top] > lend[n])
					lend[n] = lend[top];
			lup[n] = top;
			top = n;
		}
	if (!odd) {
		int *pre = idom + nb + 1, *last = pre + nb + 1, *nx = last + nb + 1;
		for (int n = nb - 1; n > 0; n--)   /* (last: how many blocks are below) */
			last[idom[n]] += last[n] + 1;
		for (int n = 0; n < nb; n++) {   /* (nx: the next number for a block below this one) */
			if (n) {
				pre[n] = nx[idom[n]];
				nx[idom[n]] += last[n] + 1;
			}
			nx[n] = pre[n] + 1;
			last[n] += pre[n];
		}
		dompre = pre;
		domlast = last;
	}
	for (int n = 0, cur = -1, d = 0; n < nb; n++) {
		for (; cur >= 0 && lend[cur] < n; cur = lup[cur])
			d--;
		if (lend[n] >= 0) {
			lup[n] = cur;
			cur = n;
			d++;
		}
		in[n] = cur;
		bw[n] = pw[d > 5 ? 5 : d];
	}
	/* the calls' positions, and the weight of those before each (at most two for an instruction, and the entry's) */
	callp = amem((2 * ni + 4) * sizeof *callp, 0);
	callw = amem((2 * ni + 4) * sizeof *callw, 0);
#define ADDCALL(p, w) do { callp[ncall] = (p); callw[ncall++] = cw; cw += (w); } while (0)
	if (ecall)
		ADDCALL(EPOS, 1);
	for (int n = 0; n < nb; n++) {
		int64_t w = bw[n];
		int j, pos = bstart[blk[n]->id] + 2;
		b = blk[n];
		j = jpos(b);
		for (Phi *p = b->phi; p; p = p->link)
			def(p->to, pos - 1, n, w);
		Ins *i = b->ins, *e = &b->ins[b->nins];
		if (n == 0)
			for (int k = 0, m = 0; k < npar; k++, i++, pos += 2) {
				def(i->to, 1, 0, w);
				if (m < nint && i->cls != Ks && i->cls != Kd && rtype(i->to) == RTmp && i->to.val >= Tmp0)
					itv[i->to.val].par = ++m;
			}
		for (; i < e; i++, pos += 2) {
			if (isarg(i->op)) {   /* read at the call */
				Ins *c = i;
				int agg = 0, cp;
				for (; c->op != Ocall; c++)
					agg |= c->op == Oargc;
				cp = pos + 2 * (int)(c - i);
				for (; i < c; i++, pos += 2) {
					use(i->arg[0], cp, n, w);
					use(i->arg[1], cp, n, w);
				}
				if (agg)   /* (a big aggregate's copy is a call of its own, among the arguments) */
					ADDCALL(cp - 1, w);
			}
			switch (i->op) {
			case Ocall:
				ADDCALL(pos, w);
				use(i->arg[0], pos + 1, n, w);   /* (the address outlives the arguments' registers) */
				def(i->to, pos + 1, n, w);
				continue;
			case Ocmpxchg0:
				cxaddr[i->to.val] = i->arg[0];
				cxexp[i->to.val] = i->arg[1];
				continue;
			case Ocmpxchg1:
				use(cxaddr[i->arg[0].val], pos, n, w);
				use(cxexp[i->arg[0].val], pos, n, w);
				use(i->arg[1], pos, n, w);
				ADDCALL(pos, w);
				def(i->to, pos + 1, n, w);
				continue;
			case Oxadd:
				ADDCALL(pos, w);
				break;
			case Oblit0:
				if (rsval(i[1].arg[0]) > 64)
					ADDCALL(pos, w);
				break;
			case Oblit1: case Odbgloc: case Onop:
				continue;
			case Oalloc4: case Oalloc8: case Oalloc16:
				if (dynamic(b, i))
					ADDCALL(pos, w);
				break;
			case Ocast:
				if (rtype(i->arg[0]) == RTmp)
					itv[i->arg[0].val].w = -1;
				itv[i->to.val].w = -1;
				break;
			}
			use(i->arg[0], pos, n, w);
			use(i->arg[1], pos, n, w);
			def(i->to, pos + 1, n, w);
			if (rtype(i->arg[0]) == RTmp && rtype(i->to) == RTmp && i->to.val >= Tmp0)
				itv[i->to.val].hint = i->arg[0].val;
		}
		int rc = b->jmp.type == Jretc || (isret(b->jmp.type) && ndyn);   /* (calls before the return) */
		if (rc)
			ADDCALL(j, w);
		use(b->jmp.arg, rc ? j + 1 : j, n, w);
		if (loopend && loopend[b->id])
			lcw += 2 * w;   /* tiering's count at the loop ends (hotcheck): a load and a store each */
	}
#undef ADDCALL
	for (b = f->start; b; b = b->link)   /* (after every definition) */
		for (Phi *p = b->phi; p; p = p->link)
			for (uint a = 0; a < p->narg; a++) {
				int m = bpos[p->blk[a]->id];
				use(p->arg[a], jpos(p->blk[a]), m, bw[m]);
			}
	dompre = 0;
	callp[ncall] = INT_MAX;
	callw[ncall] = cw;
	for (int t = Tmp0; t < f->ntmp; t++) {
		Itv *v = &itv[t];
		v->root = v->tail = t;
		if (odd) {
			v->lo = v->lo == 1 ? 1 : EPOS + 1;
			v->hi = maxpos;
		} else if (v->any) {
			any = 1;
			int l = in[v->db], h = in[v->hb];
			for (; l >= 0; l = lup[l])
				if (v->lo > bstart[blk[l]->id])
					v->lo = bstart[blk[l]->id];
			for (; h >= 0; h = lup[h])
				if (v->hi <= jpos(blk[lend[h]]))
					v->hi = jpos(blk[lend[h]]) + 1;
		} else if (v->hi)
			for (int l = in[v->hb]; l >= 0 && bstart[blk[l]->id] > v->lo; l = lup[l])
				if (v->hi <= jpos(blk[lend[l]]))
					v->hi = jpos(blk[lend[l]]) + 1;
	}
	for (int n = 0; n < nb; n++)   /* a compare only its block's jump reads: no value is made (cmp) */
		if (fused(blk[n]))
			itv[blk[n]->jmp.arg.val].w = 0;
	if (nphi && !odd) {
		sg = amem((nphi + 1) * sizeof *sg, 0);
		for (int n = 0; n < nb; n++)
			for (Phi *p = blk[n]->phi; p; p = p->link) {
				Itv *v = &itv[p->to.val];
				Segs *x = &sg[nseg];
				if (p->narg < NSEG - 1 && !v->any)
					v->seg = nseg++;
				x->lo[0] = v->lo;
				x->hi[0] = v->hi;
				x->n = 1;
				for (uint a = 0; a < p->narg; a++) {
					int at = jpos(p->blk[a]) + 1;
					if (at < v->lo)
						v->lo = at;
					if (at > v->hi)
						v->hi = at;
					if (v->seg) {
						x->lo[x->n] = x->hi[x->n] = at;
						x->n++;
					}
				}
			}
		for (int n = nb - 1; n >= 0; n--)   /* (inner loops first, and in each the jump back first) */
			for (int fwd = 0; fwd < 2; fwd++)
				for (Phi *p = blk[n]->phi; p; p = p->link)
					for (uint a = 0; a < p->narg; a++)
						if ((bpos[p->blk[a]->id] < n) == fwd && rtype(p->arg[a]) == RTmp
						&& f->tmp[p->arg[a].val].cls == p->cls)
							join(sg, p->to.val, p->arg[a].val, jpos(p->blk[a]) + 1);
	}
	if (lcw > 1) {
		itv[lc].lo = EPOS + 1;
		itv[lc].hi = maxpos;
		itv[lc].w = lcw;
	}
	itv[lc].root = lc;
	/* the scan: the intervals by their starts, which is the order of the definitions, unless a phi's starts at an edge
	   before it */
	int icall = 0, usedf = 0, topS = nint, nroot = 0;
	int who[NSCR + 6] = {0}, till[NSCR + 6] = {0}, whof[11] = {0}, tillf[11] = {0};   /* by register: its interval, its end */
	if (nphi || any || odd) {
		int *head = amem((maxpos + 2) * sizeof *head, 1), *nxt = amem((f->ntmp + 1) * sizeof *nxt, 0);
		for (int t = f->ntmp; t >= Tmp0; t--)
			if (itv[t].root == t && itv[t].w > 1) {
				nxt[t] = head[itv[t].lo];
				head[itv[t].lo] = t;
				nroot++;
			}
		for (int at = 0, k = 0; k < nroot; at++)
			for (int t = head[at]; t; t = nxt[t])
				order[k++] = t;
	} else {
		int k = 0;
		order[norder] = 0;
		int c = lcw > 1 ? lc : 0, t;
		for (; k < norder && itv[order[k]].lo == 1; k++)
			if (itv[order[k]].w > 1)
				order[nroot++] = order[k];
		for (; k <= norder; k++) {   /* (the count's comes after the parameters) */
			t = order[k];
			if (c)
				order[nroot++] = c;
			c = t && itv[t].w > 1 ? t : 0;
		}
	}
	static const sljit_s32 scrreg[NSCR] = {SLJIT_R4, SLJIT_R5, SLJIT_R6, SLJIT_R3};
	for (int n = 0; n < nroot; n++) {
			int t = order[n];
			Itv *v = &itv[t];
			int isf = t != lc && (f->tmp[t].cls == Ks || f->tmp[t].cls == Kd);
			int h = v->hint ? treg[itv[v->hint].root] : 0, best = -1, vic = -1;
			while (callp[icall] <= v->lo)
				icall++;
			if (isf) {
				int l = icall, r = ncall;   /* the first call after it */
				while (l < r) {
					int m = (l + r) / 2;
					if (callp[m] < v->hi)
						l = m + 1;
					else
						r = m;
				}
				if (v->w <= 2 * (callw[l] - callw[icall]))
					continue;
				for (int k = 0; k < 11; k++) {
					if (tillf[k] < v->lo) {
						if (best < 0 || SLJIT_FR(4 + k) == h)
							best = k;
					} else if (vic < 0 || itv[whof[k]].w < itv[whof[vic]].w)
						vic = k;
				}
				if (best < 0) {
					if (itv[whof[vic]].w >= v->w)
						continue;
					treg[whof[vic]] = 0;
					best = vic;
				}
				whof[best] = t;
				tillf[best] = v->hi;
				treg[t] = SLJIT_FR(4 + best);
				if (best >= usedf)
					usedf = best + 1;
				continue;
			}
			for (int k = callp[icall] < v->hi ? NSCR : 0; k < NSCR + nsmax; k++) {
				int s = k - NSCR;
				/* (a parameter's move from its register on entry must not write another's) */
				if (v->par && s >= 0 && s < nint && s != v->par - 1)
					continue;
				if (s >= topS && v->w <= 2)   /* (a saved register more: a push and a pop) */
					break;
				if (till[k] < v->lo) {
					sljit_s32 r = s < 0 ? scrreg[k] : SLJIT_S(s);
					if (best < 0 || r == h || (v->par && s == v->par - 1))
						best = k;
					if (r == h)
						break;
				} else if (vic < 0 || itv[who[k]].w < itv[who[vic]].w)
					vic = k;
			}
			if (best < 0) {
				if (vic < 0 || itv[who[vic]].w >= v->w)
					continue;
				treg[who[vic]] = 0;
				best = vic;
			}
			who[best] = t;
			till[best] = v->hi;
			treg[t] = best < NSCR ? scrreg[best] : SLJIT_S(best - NSCR);
			if (best - NSCR >= topS)
				topS = best - NSCR + 1;
		}
	/* the scratch registers' intervals, by their starts, and the registers of the groups' members */
	scr = amem((nroot + 1) * sizeof *scr, 0);
	for (int n = 0; n < nroot; n++) {
			int t = order[n];
			int isf = t != lc && (f->tmp[t].cls == Ks || f->tmp[t].cls == Kd);
			if (treg[t] && (isf || (treg[t] >= SLJIT_R3 && treg[t] <= SLJIT_R6)))
				scr[nscr++] = (Scr){t, itv[t].lo, itv[t].hi, isf, treg[t]};
		}
	for (int t = Tmp0; t < f->ntmp; t++)
		treg[t] = treg[itv[t].root];
	lcreg = treg[lc];
	*nsaved = topS;
	*nfloat = usedf;
}

static int
fused(Blk *b)
{
	Ins *i = &b->ins[b->nins - 1];
	return b->jmp.type == Jjnz && b->nins && iscmpop(i->op) && rtype(b->jmp.arg) == RTmp && req(i->to, b->jmp.arg)
	       && itv[i->to.val].nuse == 1;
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

/* d = s, of class k (a floating point one from memory to memory through FR0) */
static void
movo(int k, Opd d, Opd s)
{
	if (k == Ks || k == Kd) {
		if (!SLJIT_IS_REG(s.a) && !SLJIT_IS_REG(d.a)) {
			sljit_emit_fop1(C, movop(k), SLJIT_FR0, 0, s.a, s.w);
			s = (Opd){SLJIT_FR0, 0};
		}
		sljit_emit_fop1(C, movop(k), d.a, d.w, s.a, s.w);
	} else
		sljit_emit_op1(C, movop(k), d.a, d.w, s.a, s.w);
}

/* dst = r, of class k */
static void
mov(int k, Opd d, Ref r)
{
	movo(k, d, k == Ks || k == Kd ? fop(r, k, SLJIT_FR0) : iop(r, SLJIT_R0));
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
		if (!SLJIT_IS_REG(a.a)) {
			sljit_emit_fop1(C, movop(ka), SLJIT_FR0, 0, a.a, a.w);
			a = (Opd){SLJIT_FR0, 0};
		}
		sljit_emit_fop1(C, SLJIT_CMP_F64 | (d ? 0 : SLJIT_32) | SLJIT_SET(t & ~1), a.a, a.w, b.a, b.w);
	}
	if (i != &curblk->ins[curblk->nins - 1] || !fused(curblk))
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

/* tiering: count down the function's SHot (on entry, and where a loop ends); at zero, tierhot out of line, then back
   here. Only R0 and the flags change; the scratch registers intervals are in (scr) are kept around tierhot.
   The entry decrements the count in memory. A loop end does too, unless regalloc gave the count a saved register
   (lcreg: when the loop ends weigh more than a temporary would in it): the entry then loads the count into it after
   its decrement, each loop end decrements the register, and each return stores it back. A decrement in memory is a
   load and a store on one word (a dependency chain from iteration to iteration); the register's is one instruction.
   The store back may undo decrements made meanwhile by calls of the function from this frame or by other threads;
   the count only needs to run out at some point. */
static struct { struct sljit_jump *j; struct sljit_label *back; int reload, pos; long osr; } *hots;
static size_t nhots, chots;
static int osrok;   /* on-stack replacement at this function's loop ends (qbesljit_osr) */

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

/* the call-target profile (qbesljit_prof): the function's indirect calls that record their target, in the IL's order */
static Ins *profins[QSL_NSITE];
static int nprofins;

/* before call i's arguments are loaded (R0 and R1 are free): when it is a recording site, its target against the
   site's. When they agree that is a constant, a compare and a branch. A call of another target is counted, and every
   PROFSWAP'th of them becomes the site's target (the count starts one short of that, so the first call's does): a
   site that calls one function nearly always ends up with it, whichever it called first, and one that calls several
   has many misses. Nothing is locked: a racing thread may lose a count or a target, and the profile's user tests
   the target it takes. */
static void
profsite(Ins *i)
{
	struct sljit_jump *same, *keep;
	sljit_sw off;
	Opd t;
	int k;

	for (k = 0; k < nprofins && profins[k] != i; k++)
		;
	if (k == nprofins)
		return;
	off = (sljit_sw)((char *)&curhot->site[k] - (char *)&curhot->count);
	t = iop(i->arg[0], SLJIT_R1);
	if (t.a == SLJIT_IMM || (t.a & SLJIT_MEM)) {   /* (a temporary in a register is compared where it is) */
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R1, 0, t.a, t.w);
		t = (Opd){SLJIT_R1, 0};
	}
	hotcount(SLJIT_R0);
	same = sljit_emit_cmp(C, SLJIT_EQUAL, SLJIT_MEM1(SLJIT_R0), off, t.a, t.w);
	sljit_emit_op2(C, SLJIT_ADD32, SLJIT_MEM1(SLJIT_R0), off + 8, SLJIT_MEM1(SLJIT_R0), off + 8, SLJIT_IMM, 1);
	sljit_emit_op2u(C, SLJIT_AND32 | SLJIT_SET_Z, SLJIT_MEM1(SLJIT_R0), off + 8, SLJIT_IMM, PROFSWAP - 1);
	keep = sljit_emit_jump(C, SLJIT_NOT_ZERO);
	sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_R0), off, t.a, t.w);
	sljit_set_label(same, sljit_emit_label(C));
	sljit_set_label(keep, sljit_emit_label(C));
}

/* a new function's sites: no target, and the first call's miss makes it one */
static void
profinit(SHot *h, int n)
{
	h->nsite = n;
	for (int k = 0; k < n; k++)
		h->site[k].miss = PROFSWAP - 1;
}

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
	MORE(hots, nhots, chots);
	hots[nhots].j = j;
	hots[nhots].reload = loop && lcreg;
	hots[nhots].pos = loop ? bstart[curblk->id] + 1 : EPOS;
	/* (a landing pad's first instructions read the landed exception, which a continuation does not have) */
	hots[nhots].osr = loop && osrok && curblk != fn->start && padof[curblk->id] < 0 ? bpos[curblk->id] + 1 : 0;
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

/* tierhot for qsl_hotcall (qbesljit-<arch>.c), which keeps the floating point scratch registers around it */
__attribute__((visibility("hidden"))) void
qbesljit_tierhot(void *h)
{
	tierhot(h);
}

/* the function the out-of-line count calls */
static sljit_sw
hotfn(void)
{
	return qsl_hotcall() ? SLJIT_FUNC_ADDR(qsl_hotcall()) : SLJIT_FUNC_ADDR(tierhot);
}

/* On-stack replacement, out of line at a loop end whose count ran out (hots[n].osr: its block's number + 1). The
   loop end's own code only notes its block, in the slot of temporary 0 (the slots below Tmp0 are no temporary's), and
   goes to the function's one copy of the rest (osrshared):
   every temporary that lives in a register goes to its frame slot, so that the slots (tbase + 8 a temporary) are the
   buffer a continuation reads (qbecont.h, QBECONT_BYTMP); osrhot gives the continuation, or 0: then back into the
   loop the block says, every register loaded again from its slot. The continuation's result is the function's:
   returned as it comes, in the result register, after the dynamic allocs are freed (they and the frame's slots were
   the continuation's to use until then). With exception tables the call is a call site without a landing pad: an
   exception that leaves the continuation, whose own pads have run what the function's would, passes through this
   frame. (One copy: a kernel with 7 loop ends was 3590 bytes with the stores at each, against 1145 without
   replacement.) */
static void ret(sljit_s32, sljit_s32, sljit_sw);
static struct sljit_jump **osrjmp;
static size_t nosrjmp, cosrjmp;

static void
osrcall(size_t n)
{
	sljit_set_label(hots[n].j, sljit_emit_label(C));
	sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), tslot(0), SLJIT_IMM, hots[n].osr - 1);
	MORE(osrjmp, nosrjmp, cosrjmp);
	osrjmp[nosrjmp++] = sljit_emit_jump(C, SLJIT_JUMP);
}

/* each temporary's register to its slot, or back */
static void
osrregs(int back)
{
	for (int t = Tmp0; t < fn->ntmp; t++)
		if (treg[t]) {
			int k = fn->tmp[t].cls;
			sljit_s32 d = back ? treg[t] : SLJIT_MEM1(SLJIT_SP), s = back ? SLJIT_MEM1(SLJIT_SP) : treg[t];
			sljit_sw dw = back ? 0 : tslot(t), sw = back ? tslot(t) : 0;
			if (k == Ks || k == Kd)
				sljit_emit_fop1(C, movop(k), d, dw, s, sw);
			else
				sljit_emit_op1(C, SLJIT_MOV, d, dw, s, sw);
		}
}

static void
osrshared(void)
{
	struct sljit_jump *none, *nodyn;
	struct sljit_label *a;
	sljit_s32 rt = retop == SLJIT_MOV32 ? SLJIT_ARG_TYPE_32 : retop == SLJIT_MOV ? SLJIT_ARG_TYPE_W
	               : retop == SLJIT_MOV_F32 ? SLJIT_ARG_TYPE_F32 : retop == SLJIT_MOV_F64 ? SLJIT_ARG_TYPE_F64
	               : SLJIT_ARG_TYPE_RET_VOID;
	int isf = retop == SLJIT_MOV_F32 || retop == SLJIT_MOV_F64;

	if (!nosrjmp)
		return;
	a = sljit_emit_label(C);
	for (size_t n = 0; n < nosrjmp; n++)
		sljit_set_label(osrjmp[n], a);
	nosrjmp = 0;
	osrregs(0);
	hotref(QSL_HOT, sljit_emit_const(C, SLJIT_MOV, SLJIT_R0, 0, (sljit_sw)(uintptr_t)curhot));
	sljit_emit_op1(C, SLJIT_MOV, SLJIT_R1, 0, SLJIT_MEM1(SLJIT_SP), tslot(0));
	hotref(QSL_OSRFN, sljit_emit_const(C, SLJIT_MOV, SLJIT_R4, 0, SLJIT_FUNC_ADDR(osrhot)));
	sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS2(P, P, W), SLJIT_R4, 0);
	none = sljit_emit_cmp(C, SLJIT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 0);
	sljit_emit_op1(C, SLJIT_MOV, SLJIT_R4, 0, SLJIT_R0, 0);
	sljit_get_local_base(C, SLJIT_R0, 0, tbase);
	a = sljit_emit_label(C);
	sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARG_RETURN(rt) | SLJIT_ARG_VALUE(SLJIT_ARG_TYPE_P, 1), SLJIT_R4, 0);
	if (ehkind) {
		MORE(csites, ncsite, ccsite);
		csites[ncsite++] = (CSite){a, sljit_emit_label(C), -1};
	}
	if (ndyn) {   /* (the result kept in a slot no temporary has, around dynfree) */
		if (isf)
			sljit_emit_fop1(C, retop, SLJIT_MEM1(SLJIT_SP), tslot(1), SLJIT_RETURN_FREG, 0);
		else if (retop)
			sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), tslot(1), SLJIT_RETURN_REG, 0);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_SP), dynslot);
		nodyn = sljit_emit_cmp(C, SLJIT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 0);
		hotref(QSL_DYNFREE, sljit_emit_const(C, SLJIT_MOV, SLJIT_R1, 0, SLJIT_FUNC_ADDR(dynfree)));
		sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS1V(P), SLJIT_R1, 0);
		sljit_set_label(nodyn, sljit_emit_label(C));
		if (isf)
			sljit_emit_fop1(C, retop, SLJIT_RETURN_FREG, 0, SLJIT_MEM1(SLJIT_SP), tslot(1));
		else if (retop)
			sljit_emit_op1(C, SLJIT_MOV, SLJIT_RETURN_REG, 0, SLJIT_MEM1(SLJIT_SP), tslot(1));
	}
	if (isf)
		ret(retop, SLJIT_RETURN_FREG, 0);
	else if (retop)
		ret(retop, SLJIT_RETURN_REG, 0);
	else
		ret(0, 0, 0);
	/* no continuation: the registers as they were (the slots have them all), the count, and back where it came from */
	sljit_set_label(none, sljit_emit_label(C));
	osrregs(1);
	if (lcreg) {
		hotcount(SLJIT_R0);
		sljit_emit_op1(C, SLJIT_MOV32, lcreg, 0, SLJIT_MEM1(SLJIT_R0), 0);
	}
	sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_SP), tslot(0));
	for (size_t n = 0, last = nhots; n < nhots; n++) {
		if (last == nhots)   /* (the last one asks nothing) */
			for (size_t m = 0; m < nhots; m++)
				if (hots[m].osr)
					last = m;
		if (n == last)
			sljit_set_label(sljit_emit_jump(C, SLJIT_JUMP), hots[n].back);
		else if (hots[n].osr)
			sljit_set_label(sljit_emit_cmp(C, SLJIT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, hots[n].osr - 1), hots[n].back);
	}
}

/* the argument profile (qbesljit_vals): the function's parameters that are sampled (bit k: parameter k; bit
   QSL_NARG + k: it is an l) and their temporaries */
static int sampmask;
static Ref samp[QSL_NARG];

/* (the entry's out-of-line code, before tierhot) the sampled parameters, which are where the entry left them, into
   the count's arg, and which into its entered */
static void
sampstore(void)
{
	hotcount(SLJIT_R0);
	for (int k = 0; k < QSL_NARG; k++)
		if (sampmask >> k & 1) {
			sljit_s32 op = sampmask >> (QSL_NARG + k) & 1 ? SLJIT_MOV : SLJIT_MOV32;
			sljit_sw off = (sljit_sw)((char *)&curhot->arg[k] - (char *)&curhot->count);
			Opd s = slot(samp[k]);
			if (s.a & SLJIT_MEM) {
				sljit_emit_op1(C, op, SLJIT_R1, 0, s.a, s.w);
				s = (Opd){SLJIT_R1, 0};
			}
			sljit_emit_op1(C, op, SLJIT_MEM1(SLJIT_R0), off, s.a, s.w);
		}
	sljit_emit_op1(C, SLJIT_MOV32, SLJIT_MEM1(SLJIT_R0), (sljit_sw)((char *)&curhot->entered - (char *)&curhot->count),
	               SLJIT_IMM, sampmask);
}

static void
hotcalls(void)
{
	for (size_t n = 0; n < nhots; n++) {
		int kinds = qsl_hotcall() ? 1 : 3;
		if (hots[n].osr) {
			osrcall(n);
			continue;
		}
		sljit_set_label(hots[n].j, sljit_emit_label(C));
		if (hots[n].pos == EPOS && sampmask && curhot->rearm)
			sampstore();
		scrsave(hots[n].pos, kinds, 0);
		/* (the addresses as patchable constants, so that the code cache can move the code: qbesljit_put) */
		hotref(QSL_HOT, sljit_emit_const(C, SLJIT_MOV, SLJIT_R0, 0, (sljit_sw)(uintptr_t)curhot));
		hotref(QSL_HOTFN, sljit_emit_const(C, SLJIT_MOV, SLJIT_R1, 0, (sljit_sw)hotfn()));
		sljit_emit_icall(C, SLJIT_CALL, SLJIT_ARGS1V(P), SLJIT_R1, 0);
		scrsave(hots[n].pos, kinds, 1);
		if (hots[n].reload) {
			hotcount(SLJIT_R0);
			sljit_emit_op1(C, SLJIT_MOV32, lcreg, 0, SLJIT_MEM1(SLJIT_R0), 0);
		}
		sljit_set_label(sljit_emit_jump(C, SLJIT_JUMP), hots[n].back);
	}
	osrshared();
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

/* argument register a (A_INT.., A_SSE..) from or to its slot of the area, as class k */
static void
xarg(int load, int a, int k)
{
	qsl_argreg(C, load, a, k, argarea + 8 * a);
}

/* this thread's flag of a landed exception (ehtest's mode 2) at its offset from the thread pointer (qsl_tpoff) */
static int32_t ehtlsoff;

/* the test: the target's load of the flag (qsl_tpload), a label just after it (the code cache finds the instructions
   qsl_tplen bytes before it and sets another process's offset there, qsl_tpset), the jump */
static struct sljit_jump *
tlsflagtest(void)
{
	qsl_tpload(C, ehtlsoff);
	SRef *r = newref("qbesljit.ehtls");   /* (the offset: another process's may differ, qbesljit_put sets it) */
	r->hot = QSL_EHTLS;
	r->l = sljit_emit_label(C);
	return qsl_tpjump(C);
}

/* the flag's offset from the thread pointer, and whether the target has one for it */
static int
tlsflagoff(void)
{
	return qsl_tpoff(qmsl_ehflag(), &ehtlsoff);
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
	MORE(csites, ncsite, ccsite);
	csites[ncsite++] = (CSite){csa, sljit_emit_label(C), cspad};
}

/* The test after a call with a landing pad (ehmode, chosen by qbesljit_fn):
   0  qbemir.eh.pending, the count of every thread's landed exceptions: a stub of its own for each call, which goes back
      after the call when the exception was another thread's;
   1  this thread's flag (qbemir.c's eh_has), through its address, which the function asks for on entry
      (qbemir.eh.flag) and keeps in flagslot: MIR's choice for a function with many such calls (qmsl_ehshared);
   2  the same flag at its fixed offset from the thread pointer (qsl_tpload; x86-64: cmp qword fs:[off], 0; riscv64:
      ld from tp): no call on entry.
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
	MORE(stubs, nstub, cstub);
	stubs[nstub].j = j;
	stubs[nstub].back = ehmode ? 0 : sljit_emit_label(C);
	stubs[nstub].pos = cpos + 1;
	stubs[nstub++].pad = cspad;
}

/* after the blocks: each stub takes this thread's exception (none: another thread's, back after the call, the
   scratch registers as they were) and its selector, then goes to the pad; with the flag, one per pad */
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
		if (!ehmode)   /* (with the call's result, stored already) */
			scrsave(stubs[n].pos, 3, 0);
		named("qbemir.eh.take", SLJIT_ARGS0(P));
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), ehslot, SLJIT_R0, 0);
		if (!ehmode) {
			struct sljit_jump *landed = sljit_emit_cmp(C, SLJIT_NOT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 0);
			scrsave(stubs[n].pos, 3, 1);
			sljit_set_label(sljit_emit_jump(C, SLJIT_JUMP), stubs[n].back);
			sljit_set_label(landed, sljit_emit_label(C));
		}
		named("qbemir.eh.sel", SLJIT_ARGS0(W));
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), ehslot + 8, SLJIT_R0, 0);
		scrsave(bstart[pads[stubs[n].pad]->id], 2, 1);   /* (as they were stored before the call) */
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

	profsite(i);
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

/* Any other call (see the top): the arguments into the frame's area (the stack ones at sp), then the registers loaded
   from it and the call (qsl_call: on x86-64 al for a variadic call and a call through r11); an aggregate result in a
   buffer of the frame (xbase), whose address is the result; an aggregate passed by reference copied to a buffer. */
static void
abicall(Ins *i, Ins *a0, Ins *a1)
{
	Loc *loc = xalloc((a1 - a0 + 1) * sizeof *loc), rl;
	sljit_sw stk, buf = 0;
	int nsse, va, retagg = rtype(i->arg[1]) == RType, retmem = 0, used[QSL_MAXAREG] = {0};

	profsite(i);
	if (retagg) {
		sljit_sw sz = aggbuf(i->arg[1].val, &rl);
		retmem = qsl_aggclass(&rl, i->arg[1].val);
		buf = xbase + xat;
		xat += sz;
	}
	classify(a0, a1, retmem, loc, &stk, &nsse, &va);
	cpos--;   /* (a big aggregate's copy is a call among the arguments: regalloc) */
	if (retmem) {   /* the hidden pointer: the buffer */
		bufat(SLJIT_R0, buf, rl.align);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), argarea + 8 * A_INT, SLJIT_R0, 0);
		used[A_INT] = Kl + 1;
	}
	for (Ins *a = a0; a < a1; a++) {
		Loc *l = &loc[a - a0];
		if (l->stk < 0)
			continue;
		if (l->byref) {   /* a copy, and its address as the argument */
			sljit_sw cb = xbase + xat;
			xat += copybuf(l);
			bufat(SLJIT_R0, cb, l->align);
			inreg(a->arg[1], SLJIT_R1);
			copyb(SLJIT_R0, 0, SLJIT_R1, 0, (int64_t)l->size);
			bufat(SLJIT_R0, cb, l->align);
			if (l->stk)
				sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), OUTOFF(l->off), SLJIT_R0, 0);
			else {
				sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), argarea + 8 * l->reg[0], SLJIT_R0, 0);
				used[l->reg[0]] = Kl + 1;
			}
			continue;
		}
		if (l->agg) {
			inreg(a->arg[1], SLJIT_R1);
			if (l->stk)
				copyb(SLJIT_SP, OUTOFF(l->off), SLJIT_R1, 0, (int64_t)l->size);
			else
				for (int n = 0; n < l->ncls; n++) {
					if (l->reg[n] < 0) {   /* (past the last register) */
						copyb(SLJIT_SP, OUTOFF(l->off), SLJIT_R1, l->poff[n], partw(l, n));
						continue;
					}
					copyb(SLJIT_SP, argarea + 8 * l->reg[n], SLJIT_R1, l->poff[n], partw(l, n));
					used[l->reg[n]] = l->cls[n] + 1;
				}
			continue;
		}
		sljit_sw at = l->stk ? OUTOFF(l->off) : argarea + 8 * l->reg[0];
		if (!l->stk)
			used[l->reg[0]] = a->cls + 1;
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
	cpos++;
	fsave(0);
	if (calledbycell(i->arg[0])) {
		cellref(&fn->con[i->arg[0].val], qsl_callreg);
		sljit_emit_op1(C, SLJIT_MOV, qsl_callreg, 0, SLJIT_MEM1(qsl_callreg), 0);
	} else
		inreg(i->arg[0], qsl_callreg);
	ehbefore(i);
	qsl_callpre(C);
	for (int r = 0; r < NAREG; r++)
		if (used[r])
			xarg(1, r, used[r] - 1);
	qsl_call(C, va, nsse);
	ehafter();
	if (retagg && !retmem) {   /* the result registers into the buffer */
		int ni = 0, nf = 0;
		for (int n = 0; n < rl.ncls; n++)
			if (rl.cls[n] == Ks || rl.cls[n] == Kd)
				qsl_retreg(C, 0, 1, nf++, rl.cls[n], buf + rl.poff[n]);
			else
				qsl_retreg(C, 0, 0, ni++, rl.cls[n], buf + rl.poff[n]);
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
		movo(k, d, mop(i->arg[0], SLJIT_R2));
		return;
	load:   /* (through a register: a narrow move to memory stores only its width) */
		a = mop(i->arg[0], SLJIT_R2);
		if (SLJIT_IS_REG(d.a)) {
			sljit_emit_op1(C, op | w, d.a, 0, a.a, a.w);
			return;
		}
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
		if (a.a != SLJIT_IMM && !SLJIT_IS_REG(a.a)) {
			sljit_emit_op1(C, op == SLJIT_MOV ? SLJIT_MOV : SLJIT_MOV32, SLJIT_R0, 0, a.a, a.w);
			a = (Opd){SLJIT_R0, 0};
		}
		sljit_emit_op1(C, op, b.a, b.w, a.a, a.w);
		return;
	case Ostores:
	case Ostored:
		k = i->op == Ostores ? Ks : Kd;
		b = mop(i->arg[1], SLJIT_R2);
		movo(k, b, fop(i->arg[0], k, SLJIT_FR0));
		return;
	case Oextsb: op = SLJIT_MOV_S8; goto ext;
	case Oextub: op = SLJIT_MOV_U8; goto ext;
	case Oextsh: op = SLJIT_MOV_S16; goto ext;
	case Oextuh: op = SLJIT_MOV_U16; goto ext;
	case Oextsw: op = SLJIT_MOV_S32; w = 0; goto ext;
	case Oextuw: op = SLJIT_MOV_U32; w = 0; goto ext;
	ext:
		a = iop(i->arg[0], SLJIT_R0);
		if (SLJIT_IS_REG(d.a)) {
			sljit_emit_op1(C, op | w, d.a, 0, a.a, a.w);
			return;
		}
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
		if (qsl_valist == 2) {   /* va_list: the next argument's 8-byte slot */
			sljit_emit_op1(C, SLJIT_MOV, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R1), 0);
			sljit_emit_op2(C, SLJIT_ADD, SLJIT_R0, 0, SLJIT_R2, 0, SLJIT_IMM, 8);
			sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_R1), 0, SLJIT_R0, 0);
			if (fl) {
				sljit_emit_fop1(C, movop(k), SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_R2), 0);
				sljit_emit_fop1(C, movop(k), d.a, d.w, SLJIT_FR0, 0);
			} else
				sljit_emit_op1(C, movop(k), d.a, d.w, SLJIT_MEM1(SLJIT_R2), 0);
			return;
		}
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
	MORE(jmps, njmps, cjmps);
	jmps[njmps].j = j;
	jmps[njmps++].to = b;
}

/* by block: its phis are written by its predecessors' edges directly, not through their staging slots (see the top) */
static char *direct;
enum { NCOPY = 32 };

/* phi p's copy of a leaves its register as it is */
static int
nocopy(Phi *p, Ref a)
{
	return rtype(a) == RTmp && treg[a.val] && treg[a.val] == treg[p->to.val] && fn->tmp[a.val].cls == p->cls;
}

/* whether the edge from b to s has copies to make */
static int
hascopies(Blk *b, Blk *s)
{
	for (Phi *p = s->phi; p; p = p->link)
		if (!direct[s->id] || !nocopy(p, phiarg(p, b)))
			return 1;
	return 0;
}

/* a copy's source is the place d, of class k (an integer and a floating point register may have the same number) */
typedef struct { Opd d, s; Ref r; int k, tmp; } Copy;

static int
reads(Copy *c, Opd d, int k)
{
	return c->tmp && c->s.a == d.a && c->s.w == d.w && (c->k == Ks || c->k == Kd) == (k == Ks || k == Kd);
}

/* the copies of an edge, all at once: one whose target another still reads waits for it; when all of them wait (a
   cycle), the value one of them would lose goes to R1 or FR1 first */
static void
phicopies(Blk *b, Blk *s)
{
	Copy c[NCOPY], x;
	int n = 0;

	if (!direct[s->id]) {
		for (Phi *p = s->phi; p; p = p->link)
			mov(p->cls, SP((sljit_sw)p->visit), phiarg(p, b));
		return;
	}
	for (Phi *p = s->phi; p; p = p->link) {
		x.r = phiarg(p, b);
		if (nocopy(p, x.r) || req(x.r, p->to))
			continue;
		x.k = p->cls;
		x.d = slot(p->to);
		x.tmp = rtype(x.r) == RTmp;
		x.s = x.tmp ? slot(x.r) : (Opd){0, 0};
		c[n++] = x;
	}
	while (n) {
		int done = 0;
		for (int i = 0; i < n; i++) {
			int wait = 0;
			for (int j = 0; j < n; j++)
				wait |= j != i && reads(&c[j], c[i].d, c[i].k);
			if (wait)
				continue;
			if (c[i].tmp)
				movo(c[i].k, c[i].d, c[i].s);
			else
				mov(c[i].k, c[i].d, c[i].r);
			c[i--] = c[--n];
			done = 1;
		}
		if (n && !done) {   /* (R1 and FR1 are free: a cycle broken before has been copied to its end) */
			Opd t = {c[0].k == Ks || c[0].k == Kd ? SLJIT_FR1 : SLJIT_R1, 0}, d = c[0].d;
			movo(c[0].k, t, d);
			for (int j = 0; j < n; j++)
				if (reads(&c[j], d, c[0].k))
					c[j].s = t;
		}
	}
}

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

/* the function's aggregate result: copied to the hidden pointer and that returned, or its parts in the result
   registers (rax, rdx, xmm0 and xmm1; a0, a1, fa0, fa1), from the argument area, for an sljit return that leaves them */
/* sljit_emit_return(_void), sp first back where the prologue left it (qsl_spadj) */
static void
ret(sljit_s32 op, sljit_s32 src, sljit_sw srcw)
{
	if (outdown) {
		if (op == SLJIT_MOV_F64 || op == SLJIT_MOV_F32) {
			sljit_emit_fop1(C, op, SLJIT_FR0, 0, src, srcw);
			src = SLJIT_FR0;
		} else if (op) {
			sljit_emit_op1(C, op, SLJIT_R0, 0, src, srcw);
			src = SLJIT_R0;
		}
		srcw = 0;
		qsl_spadj(C, outdown);
	}
	if (op)
		sljit_emit_return(C, op, src, srcw);
	else
		sljit_emit_return_void(C);
}

static void
retaggr(Ref r)
{
	Loc l;
	int inmem = qsl_aggclass(&l, fn->retty);

	inreg(r, SLJIT_R1);
	if (inmem) {
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_SP), retslot);
		copyb(SLJIT_R0, 0, SLJIT_R1, 0, (int64_t)l.size);
		hotret();
		dynret();
		ret(SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), retslot);
		return;
	}
	copyb(SLJIT_SP, argarea, SLJIT_R1, 0, (int64_t)l.size);
	hotret();
	dynret();
	for (int n = 0, ni = 0, nf = 0; n < l.ncls; n++)
		if (l.cls[n] == Ks || l.cls[n] == Kd)
			qsl_retreg(C, 1, 1, nf++, l.cls[n], argarea + l.poff[n]);
		else
			qsl_retreg(C, 1, 0, ni++, l.cls[n], argarea + l.poff[n]);
	ret(0, 0, 0);
}

static void
jump(Blk *b)
{
	Opd a;
	struct sljit_jump *j;
	Blk *s;
	int fuse;

	cpos = jpos(b);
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
		if (!hascopies(b, b->s1)) {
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
			ret(retop, SLJIT_FR0, 0);
		} else if (retop)
			ret(retop, SLJIT_IMM, 0);
		else
			ret(0, 0, 0);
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
			ret(retop, a.a, a.w);
		} else if (isretbh(b->jmp.type)) {
			a = iop(b->jmp.arg, SLJIT_R0);
			sljit_emit_op1(C, ext[b->jmp.type - Jretsb], SLJIT_R0, 0, a.a, a.w);
			ret(SLJIT_MOV32, SLJIT_R0, 0);
		} else {
			a = iop(b->jmp.arg, SLJIT_R0);
			ret(retop, a.a, a.w);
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

/* The parameters beyond sljit's entry (abipar; see the top): the argument registers into the area first, then each
   parameter from its register's slot or from the stack above the CFA, whose offset from sp is a constant patched once
   the prologue is known (*cfa); an aggregate passed in registers into a buffer (xbase), one passed by reference its
   address. */
static struct sljit_const *
abiparams(Fn *f, int npar)
{
	Loc *loc = xalloc((npar + 1) * sizeof *loc);
	sljit_sw stk;
	int nsse, va, retmem = 0, used[QSL_MAXAREG] = {0}, anystk = 0;
	struct sljit_const *cfa = 0;
	Ins *i0 = f->start->ins;

	if (f->retty >= 0) {
		Loc l;
		retmem = qsl_aggclass(&l, f->retty);
	}
	classify(i0, i0 + npar, retmem, loc, &stk, &nsse, &va);
	vagp = clsgp;
	vafp = nsse;
	vastk = clsstk;
	used[A_INT] = retmem;
	for (int n = 0; n < npar; n++) {
		anystk |= loc[n].stk > 0;
		if (!loc[n].stk) {
			for (int c = 0; c < loc[n].ncls; c++)
				if (loc[n].reg[c] >= 0)
					used[loc[n].reg[c]] = 1;
				else
					anystk = 1;   /* (an aggregate's part past the last register) */
		}
	}
	for (int r = 0; r < NAREG; r++)
		if (used[r])
			xarg(0, r, Kl);
	if (f->vararg)   /* the register save area: all of them */
		qsl_vasave(C, rsa);
	if (retmem) {
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_SP), argarea + 8 * A_INT);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), retslot, SLJIT_R0, 0);
	}
	if (needtls)   /* (the argument registers are in the area: a call may come) */
		tlsbase();
	if (anystk || f->vararg) {   /* R1: the CFA, where the stack arguments start */
		cfa = sljit_emit_const(C, SLJIT_MOV, SLJIT_R1, 0, 0);
		sljit_get_local_base(C, SLJIT_R0, 0, -SLJIT_LOCALS_OFFSET);   /* sp (as an ADD source, xzr on arm64) */
		sljit_emit_op2(C, SLJIT_ADD, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_R0, 0);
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
		if (l->agg && !l->byref) {
			if (l->stk)
				sljit_emit_op2(C, SLJIT_ADD, d.a, d.w, SLJIT_R1, 0, SLJIT_IMM, l->off);
			else {
				sljit_sw buf = xbase + xat;
				xat += l->ncls > 2 ? 32 : 16;
				for (int c = 0; c < l->ncls; c++) {
					if (l->reg[c] >= 0)
						sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_SP), argarea + 8 * l->reg[c]);
					else
						sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_R1), l->off);
					sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), buf + l->poff[c], SLJIT_R0, 0);
				}
				sljit_get_local_base(C, d.a, d.w, buf);
			}
			continue;
		}
		Opd s = l->stk ? (Opd){SLJIT_MEM1(SLJIT_R1), l->off} : SP(argarea + 8 * l->reg[0]);
		if (l->byref) {   /* the copy's address */
			sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, s.a, s.w);
			sljit_emit_op1(C, SLJIT_MOV, d.a, d.w, SLJIT_R0, 0);
			continue;
		}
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

/* the FDE of an sljit function (and its CIE, qbemir-<arch>.c's), with a personality and an LSDA when pers is not 0:
   from the end of the prologue (qsl_prologue), CFA = sp + its offset, each saved register in its slot */
static unsigned char *
frame(const unsigned char *p, size_t len, const QslPrologue *g, void *pers, void *lsda)
{
	size_t cie, fde;
	uint32_t n32;
	Bytes x = {0};

	cie = x.n;
	bu32(&x, 0);
	bu32(&x, 0);
	bbyte(&x, 1);
	bput(&x, pers ? "zPLR" : "zR", pers ? 5 : 3);
	qarch_cie(&x);   /* code and data alignment, the return address column */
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
	qarch_cie_rules(&x);   /* at the function's entry */
	while ((x.n - cie) % 8)
		bbyte(&x, 0);
	n32 = (uint32_t)(x.n - cie - 4);
	memcpy(x.b + cie, &n32, 4);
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
	/* the rows, by their offsets in the code: sp's changes inside the prologue (g->nsp) and then the CFA at its end,
	   each saved register from where it is saved (g->at[r]; 0: the prologue's end) */
	{
		size_t loc = 0;
		int sn = 0, rn = 0, fin = g->nsp > 0 && g->spcfa[g->nsp - 1] == g->cfa;
		for (;;) {
			size_t sa = sn < g->nsp ? g->spat[sn] : !fin ? g->len : SIZE_MAX;
			size_t ra = rn < g->n ? (g->at[rn] ? g->at[rn] : g->len) : SIZE_MAX, at = sa <= ra ? sa : ra;
			if (at == SIZE_MAX)
				break;
			if (at > loc) {
				size_t dl = at - loc;
				if (dl < 64)
					bbyte(&x, 0x40 | (unsigned)dl);   /* advance_loc */
				else if (dl < 256) {
					bbyte(&x, 0x02);   /* advance_loc1 */
					bbyte(&x, (unsigned)dl);
				} else {
					uint16_t d16 = (uint16_t)dl;
					bbyte(&x, 0x03);   /* advance_loc2 */
					bput(&x, &d16, 2);
				}
				loc = at;
			}
			if (sa <= ra) {
				int64_t v = sn < g->nsp ? g->spcfa[sn++] : (fin = 1, g->cfa);
				bbyte(&x, 0x0e); buleb(&x, (uint64_t)v);   /* def_cfa_offset */
				continue;
			}
			if (g->reg[rn] < 64)
				bbyte(&x, 0x80 | g->reg[rn]);   /* offset (factored by the data alignment, -8) */
			else {
				bbyte(&x, 0x05);   /* offset_extended */
				buleb(&x, (uint64_t)g->reg[rn]);
			}
			buleb(&x, (uint64_t)(-g->off[rn] / 8));
			rn++;
		}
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
	QslPrologue g;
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
		retop = qsl_aggclass(&l, f->retty) ? SLJIT_MOV : 0;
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
	areset();
	treg = amem((f->ntmp + 1) * sizeof *treg, 1);
	cxaddr = amem((f->ntmp + 1) * sizeof *cxaddr, 0);
	cxexp = amem((f->ntmp + 1) * sizeof *cxexp, 0);
	xat = 0;
	atalloc = 0;
	ncsite = nstub = 0;
	lcreg = 0;
	if (s->tier) {   /* tiering: loopend[b] when b jumps back (a loop's last block: it counts) */
		loopend = amem(f->nblk + 1, 0);
		for (b = f->start; b; b = b->link) {
			loopend[b->id] = (b->s1 && bpos[b->s1->id] <= bpos[b->id]) || (b->s2 && bpos[b->s2->id] <= bpos[b->id]);
			for (uint n = 0; n < b->ntab; n++)
				loopend[b->id] |= bpos[b->tab[n]->id] <= bpos[b->id];
		}
	}
	regalloc(f, npar, nint, (needtls && !abipar) || ehmode == 1, !getenv("QBEMIR_SLJIT_NOREG"), &nsaved, &nfloat);
	cpos = 0;
	sljit_emit_enter(C, 0, types, (3 + NSCR) | SLJIT_ENTER_FLOAT(4 + nfloat), pbframe ? qsl_fprec + 1 : nsaved,
	                 (sljit_s32)framesize);
	if (outdown)
		qsl_spadj(C, -outdown);
	if (abipar)
		cfa = abiparams(f, npar);
	else {   /* the parameters into their slots */
		int ni = 0, nf = 0;
		for (i = f->start->ins; i < &f->start->ins[npar]; i++) {
			Opd d = slot(i->to);
			if (i->cls == Ks || i->cls == Kd)
				sljit_emit_fop1(C, movop(i->cls), d.a, d.w, SLJIT_FR(nf++), 0);
			else {
				sljit_s32 t = SLJIT_IS_REG(d.a) ? d.a : SLJIT_R0;
				sljit_emit_op1(C, argext(i->op, i->cls), t, 0, SLJIT_S(ni++), 0);
				if (t != d.a)
					sljit_emit_op1(C, movop(i->cls), d.a, d.w, t, 0);
			}
		}
		cpos = EPOS;
		if (needtls)   /* (after the parameters: the call keeps no float register) */
			tlsbase();
	}
	if (pbframe) {   /* the frame record: fp on entry, the return address at CFA - 8; fp points to it */
		frcfa = sljit_emit_const(C, SLJIT_MOV, SLJIT_R1, 0, 0);
		sljit_emit_op2(C, SLJIT_ADD, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_SP, 0);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_R1), -8);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), frecslot + 8, SLJIT_R0, 0);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), frecslot, SLJIT_S(qsl_fprec), 0);
		sljit_get_local_base(C, SLJIT_S(qsl_fprec), 0, frecslot);
	}
	cpos = EPOS;
	if (ehmode == 1) {   /* this thread's flag of a landed exception */
		fsave(0);
		named("qbemir.eh.flag", SLJIT_ARGS0(P));
		fsave(1);
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), flagslot, SLJIT_R0, 0);
	}
	if (ndyn)   /* the dynamic allocs' area: none yet */
		sljit_emit_op1(C, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP), dynslot, SLJIT_IMM, 0);
	sf.dyn = ndyn > 0;
	sf.dynoff = dynslot + SLJIT_LOCALS_OFFSET;   /* (from sp: SLJIT_MEM1(SLJIT_SP) is that much above) */
	curhot = 0;
	osrok = s->tier && s->osr && !f->vararg && f->retty < 0 && !pbcalls && !hasenvpar && ehkind != 2;
	nprofins = 0;
	if (s->tier) {   /* tiering: count the entry; loopend[b] when b jumps back (a loop's last block) */
		for (b = f->start; b && s->prof; b = b->link)   /* the indirect calls that record their target */
			for (i = b->ins; i < &b->ins[b->nins]; i++)
				if (i->op == Ocall && rtype(i->arg[0]) == RTmp && nprofins < QSL_NSITE)
					profins[nprofins++] = i;
		curhot = xalloc(sizeof *curhot + (size_t)nprofins * sizeof curhot->site[0]);
		sampmask = 0;
		for (i = f->start->ins; i < &f->start->ins[f->start->nins] && ispar(i->op) && i - f->start->ins < QSL_NARG; i++)
			if (i->op == Opar && (i->cls == Kw || i->cls == Kl) && s->vals) {   /* the parameters sampled */
				int k = (int)(i - f->start->ins);
				sampmask |= 1 << k | (i->cls == Kl) << (QSL_NARG + k);
				samp[k] = i->to;
			}
		curhot->count = hotstart(s, curhot, sampmask);
		curhot->s = s;
		curhot->osr = osrok;
		profinit(curhot, nprofins);
		sf.hot = curhot;
		hotcheck(0);
	}
	lbl = amem(f->nblk * sizeof *lbl, 0);
	njmps = 0;
	{
		sljit_sw at = phibase;
		for (b = f->start; b; b = b->link)
			for (Phi *p = b->phi; p; p = p->link) {
				p->visit = (int)at;
				at += 8;
			}
	}
	/* a block's phis are written directly unless a jtab reaches it (its copies come before the jump) or they are very many */
	direct = amem(f->nblk + 1, 0);
	for (b = f->start; b; b = b->link) {
		int n = 0;
		for (Phi *p = b->phi; p; p = p->link)
			n++;
		direct[b->id] = n <= NCOPY;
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
			movo(p->cls, slot(p->to), SP((sljit_sw)p->visit));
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
				cpos = ipos(b, i);
				if (cplx || n > 4 || rtype(i->arg[1]) == RType)
					abicall(i, a0, i);
				else
					callop(i, a0, i);
				lastcmp = -1;
				continue;
			}
			cpos = ipos(b, i);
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
		sf.len = qsl_codesize(sljit_get_generated_code_size(C));
		sf.xoff = sljit_get_executable_offset(C);
		for (size_t r = 0; r < sf.nref; r++)
			sf.ref[r].at = sf.ref[r].call ? sljit_get_jump_addr(sf.ref[r].j)
			             : sf.ref[r].l ? sljit_get_label_addr(sf.ref[r].l) - qsl_tplen : sljit_get_const_addr(sf.ref[r].k);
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
	free(allocs);
	allocs = 0;
	free(loopblk);
	free(bpos);
	free(padof);
	free(pads);
	free(dlab);
	dlab = 0;
	ndlab = 0;
	loopend = 0;
	curhot = 0;
	memset(&g, 0, sizeof g);
	if (ok && !qsl_prologue(sf.code, sf.len, &g)) {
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
		sljit_set_const(cfaat, SLJIT_MOV, (sljit_sw)g.cfa, sf.xoff);
	if (frcfaat)   /* (and the return address, for the frame record) */
		sljit_set_const(frcfaat, SLJIT_MOV, (sljit_sw)g.cfa, sf.xoff);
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
	QslPrologue g;

	for (size_t r = 0; r < f->nref; r++)
		if (f->ref[r].tyid)
			ty[f->ref[r].tyid] = (uint64_t)(uintptr_t)f->ref[r].item->addr;
	e->lsda = qmsl_lsda(e->site, e->nsite, e->act, e->nact, e->types, ty, e->nty, e->spec, e->nspec);
	free(ty);
	memset(&g, 0, sizeof g);
	qsl_prologue(f->code, f->len, &g);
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
   if any, as "NAME [entry]" (a jump: the return address where the call put it) */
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
			len[k] = qsl_stubsize;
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
					v += qsl_stubto;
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
	QslPrologue g;
	int osr = 0;

	memset(&sf, 0, sizeof sf);
	if (!f->len || !qsl_prologue(f->code, f->len, &g) || (f->hot && !s->tier) || (f->ehkind && !qmsl_personality(f->ehkind)))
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
		osr |= y->kind == QSL_OSRFN;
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
		/* (its code may record call targets, at QSL_NSITE sites at most: how many is not saved) */
		sf.hot = xalloc(sizeof *sf.hot + QSL_NSITE * sizeof sf.hot->site[0]);
		sf.hot->count = hotstart(s, sf.hot, 0);   /* (no samples of its arguments: what its code stores is not saved) */
		sf.hot->s = s;
		sf.hot->osr = osr;
		profinit(sf.hot, QSL_NSITE);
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
	QslPrologue g = {0};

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
		case QSL_OSRFN: v = (sljit_uw)SLJIT_FUNC_ADDR(osrhot); break;
		case QSL_EHTLS:
			qsl_tpset((unsigned char *)x->at, ehtlsoff);
			continue;
		}
		if (x->tyid) {
			if (ty)
				ty[x->tyid] = val[r];
		} else if (x->cell) {   /* the stub's target word, or the reference's own (as qbesljit_link) */
			if (isstub(s, v))
				v += qsl_stubto;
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
	qsl_prologue(f->code, f->len, &g);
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
