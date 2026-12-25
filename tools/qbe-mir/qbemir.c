/* qbemir: QBE IL to MIR, compiled to machine code in this process (docs/notes/qbe-mir.md).

   QBE's own parser (3rd/qbe parse.c, util.c, cfg.c, unchanged) reads the IL; each function and data definition is
   kept, then translated through MIR's API into one MIR module per unit. MIR's generator does register allocation and
   its own optimizations; QBE's passes do not run. Symbols the unit does not define are imports, resolved at link time
   by the other units' exports and then by dlsym in this process.

   The translation:
   - temporaries are MIR variables (i64, f or d by class); a w value lives in an i64 variable whose upper half is
     undefined, as MIR's 32-bit instructions leave it, and every w use reads only the lower half;
   - phis become copies: each phi has a staging variable written at the end of every predecessor and read at the start
     of its block, so no parallel-copy ordering is needed (MIR's coalescing removes most of the copies);
   - aggregates by value are classified by the target's C ABI (qbemir-<arch>.c: on x86-64 as QBE's amd64/sysv.c does),
     and passed as MIR's block arguments of the matching case (MIR_T_BLK + 1..4, or MIR_T_BLK in memory) or as their
     parts; an aggregate returned in registers is MIR's multiple results;
   - xadd and cmpxchg are calls of small helpers here (__atomic builtins);
   - QBE's blit is inline loads then stores up to 64 bytes, a call of memmove above.
   - exceptions: every function's code gets an .eh_frame entry, and a function with exception tables an LSDA, both
     registered with the unwinder when MIR makes the code (see "exceptions" below);
   - thread-local data is a block per thread and context, made from a template on the thread's first use and found
     through a helper call once per function; env arguments pass through a cell of this thread (see "thread-local data");
   - a data reference narrower than 8 bytes is written at link time, and refused there when the address does not fit.
   Refused with a message: a thread-local symbol no IL unit of the context defines (native TLS). */

#include <ctype.h>
#include <dlfcn.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>
#include <unwind.h>

#include "mir.h"
#include "mir-gen.h"
#include "c2mir.h"
#include "qbemir.h"
#include "qbemir-elf.h"
#include "qbesljit.h"
/* QBE after MIR: QBE's macros (R, die, ...) would change MIR's headers */
#include "all.h"
#include "qbemir-arch.h"
/* mmap's (MIR's mir-code-alloc.h, through mir.h, defines it as NULL) */
#undef MAP_FAILED
#define MAP_FAILED ((void *)-1)

/* ---- what QBE's main.c provides to parse.c, util.c and cfg.c (T: qbemir-<arch>.c) ---- */
char debug['Z'+1];
int pic;
void filluse(Fn *f) { (void)f; die_("qbemir", "filluse is not part of qbemir"); }   /* cfg.c's jthread, not called */

static jmp_buf *failjb;
static char failmsg[1024];

static void __attribute__((noreturn))
failv(const char *fmt, va_list ap)
{
	vsnprintf(failmsg, sizeof failmsg, fmt, ap);
	if (!failjb) {
		fprintf(stderr, "qbemir: %s\n", failmsg);
		abort();
	}
	longjmp(*failjb, 1);
}

static void __attribute__((noreturn))
fail(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	failv(fmt, ap);
}

/* QBE's errors: die_ (cfg.c; util.c keeps its own, renamed at build time, for its out-of-memory cases) and parse.c's
   err(), whose message and exit(1) parse-hooks.h sends here */
FILE *qbemir_parse_errf;
static char *parsemsg;
static size_t parsemsglen;

void
qbemir_parse_exit(int status)
{
	char *nl;
	(void)status;
	fflush(qbemir_parse_errf);
	fail("%s", (nl = strchr(parsemsg ? parsemsg : "", '\n')) ? (*nl = 0, parsemsg) : parsemsg ? parsemsg : "parse error");
}

void
die_(char *file, char *s, ...)
{
	va_list ap;
	(void)file;
	va_start(ap, s);
	failv(s, ap);
}

static void MIR_NO_RETURN
mirerr(MIR_error_type_t type, const char *fmt, ...)
{
	va_list ap;
	(void)type;
	va_start(ap, fmt);
	failv(fmt, ap);
}

/* ---- the context ---- */
/* a context's thread-local data as its code's qbemir.tls.base calls see it: each thread's block is a copy of tmpl (see
   "thread-local data") */
typedef struct QTls { size_t id; unsigned char *tmpl; size_t size, align; } QTls;

struct QbeMir {
	MIR_context_t ctx;
	int opt;
	int nunit;
	int linked;
	int broken;   /* a MIR error left a module or function open: the context cannot be used again */
	int c2mir;
	/* the IL units' exported definitions. They are not MIR exports: other units reach them through the resolver, by
	   address, as native code would (MIR links an export to its importers directly and may inline it there, which
	   breaks a caller whose prototype differs, as in QBE's tests' C drivers) */
	struct Export { char *name; MIR_item_t item; void *addr; } *exp;   /* addr: an over-aligned datum (item 0) */
	size_t nexp;
	/* Path B's `# pathb-startup .init_array|.fini_array PRIO SYM` lines: the constructors qbemir_init runs and the
	   destructors it registers (__cxa_atexit with dso), by priority and then in the order of the units */
	struct Startup { int fini, prio; size_t seq; MIR_item_t item; void *addr; } *st;   /* (addr: from the image) */
	size_t nst;
	/* the context's __dso_handle: the destructors of its code (.fini_array, C++ statics) are registered with it, so
	   that qbemir_fini runs them (__cxa_finalize) before qbemir_free frees the code. inited: qbemir_init has run;
	   finished: qbemir_fini has; keep: what the code imports that registers a handler qbemir_fini cannot run (atexit,
	   a thread_local destructor), which makes qbemir_fini refuse */
	char dso;
	int inited, finished;
	const char *keep;
	/* data aligned beyond 16 bytes, which MIR cannot place: qbemir allocates them, and their pointers are copied in
	   after linking from MIR ref data items that hold the same references */
	void **mem;
	size_t nmem;
	/* a pointer copied in after linking: to at, or into the data item in (a reference narrower than 8 bytes, w, is
	   checked to fit then; what names it for the message) */
	struct Patch { unsigned char *at; MIR_item_t ref, in; int w; char *what; } *pat;
	size_t npat;
	/* data that narrow references reach (see qbemir_add_il): in the low 2 GiB (MAP_32BIT), in pieces of lowmem */
	struct LowMem { unsigned char *p; size_t n, used; } *low;
	size_t nlow;
	/* thread-local data: the template, every thread-local datum's place in it, the pointers copied into it after
	   linking (at is an offset in the template) */
	QTls tls;
	struct TlsSym { char *name; size_t off; int export; } *tsym;
	size_t ntsym;
	struct Patch *tpat;
	size_t ntpat;
	/* exceptions: the functions with exception tables (by item, hashed), and the unwind tables registered */
	struct EhInfo *eh[256];
	void **frames, **lsdas;
	size_t nframes, nlsdas;
	/* the code cache (qbemir_cache): the key of the units added so far; every item by its number when linking began,
	   and the item's number by its address (open addressing); each function's saved code (struct CEnt) */
	char *cachedir;
	uint64_t key[2], keylen;
	MIR_item_t *ids;
	uint32_t nids, *idmap, idcap;
	struct CEnt { uint32_t fid; unsigned char *b; size_t n; } *cent;
	size_t ncent;
	int cdirty;
	size_t cloaded, cmade;
	/* the whole context's image in the cache file (qbemir-cache.c): with a cache, qbemir_add_il and qbemir_add_c only
	   keep each unit (pend) and qbemir_link parses them (nparsed) only when the file has no image of the context; img,
	   the image loaded in their place (no MIR module then). imghave: the file holds a valid image; noimg: none can be
	   made. memr: the data qbemir allocated (bigalloc), with its first bytes. tsave: the tiered functions' code saved
	   (a record each), tdirty when this process made one. */
	struct Pend { char *name, *text; size_t len; int c; } *pend;
	size_t npend, nparsed;
	int keydone, geninit;
	struct Img *img;
	int imghave, noimg;
	struct MemR { unsigned char *p, *init; size_t n, al; int low; } *memr;
	size_t nmemr;
	struct TSave { uint32_t unit, n; unsigned char *b; size_t len; } *tsave;
	size_t ntsave, ctiered;
	int tdirty;
	struct AMap *amap;   /* items by address (qbemir-cache.c's addrid) */
	size_t namap;
	/* GDB's JIT interface (qbemir-elf.c): the objects registered, one per function MIR made or per cache load */
	int gdb;
	void **gdbobj;
	size_t ngdbobj;
	/* line numbers for it: the units' dbgfile names (a function's lines are marks, MIR_new_mark_insn, whose id is its
	   file's number + 1 in the high half and its line in the low half; see "debuggers") */
	char **dfile;
	size_t ndfile;
	/* Path B's inline asm helpers (`# pathb-text` lines, qbemir-elf.c): the units' assembly text (each piece once),
	   and the object it was assembled and loaded into at link time */
	char *asmtext;
	size_t nasmtext;
	uint64_t *asmseen;
	size_t nasmseen;
	AsmObj *asmobj;
	struct QbeSljit *sl;   /* the sljit tier (qbesljit.c, qbemir_sljit): the functions it takes are compiled by sljit */
	/* tiering from sljit to MIR (see "tiering"): the count a function starts with (0: none); each unit with sljit
	   functions: its text, its symbols (by name: the items of its module), and once a function of it is hot, its
	   items (ilitems: [a, b) of each function, in order; fn 0 when they do not match its nfn functions) and the
	   text of its type definitions; each sljit function: its entry (stub), its unit and number there, its MIR code */
	long tierup;
	struct TUnit {
		char *text, *types;
		size_t len, ntypes, nfn;
		struct TSym { char *name; MIR_item_t item; int64_t tls; void *addr; } *sym;   /* (tls: its offset, or -1; addr
		                                                                                   in place of item: the image's) */
		size_t nsym;
		size_t (*fn)[2];
		int cut;
		size_t unitno;   /* the unit's number in the context */
		struct TFnInfo *pf;   /* (qbeprof.c) its functions' names and sizes, and their numbers sorted by name */
		uint32_t *pfidx;
	} *tunit;
	size_t ntunit;
	struct Tier { void *entry; size_t unit, n; void *code; int tried; } *tier;
	size_t ntier, ntiered;
	int tierbroken;
	double tierms;
	/* the profile's part in a tier-up (qbeprof.c): tierinl, the size of a callee inlined whatever its count (0: no
	   inlining); the calls inlined and the functions that had some */
	int tierinl;
	size_t ninlined, ninlfn;
	int tierdev;   /* indirect calls test for the target the sljit code saw (0: no call-target profile) */
	size_t ndevirt;
	int tierval;   /* a version for the values the sljit code saw its arguments have (0: no argument profile) */
	size_t nvalver;
	/* tiering in the background (qbemir_tierbg): the helper thread, the hot functions it has to make (their entries,
	   in order), and its lock and wake-up */
	int tierbg, bgstarted, bgstop;
	pthread_t bgthread;
	pthread_mutex_t bglock;
	pthread_cond_t bgcond;
	void **bgq;
	size_t nbgq, bgat;
	struct QmOsr *osr;   /* on-stack replacement (qbemir-osr.c) */
	char err[1024];
};

/* on-stack replacement (qbemir-osr.c): MIR is making a continuation, which the code cache does not keep */
static int osrmaking;
static int osron(QbeMir *);
static void osrinit(QbeMir *), osrsl(QbeMir *), osrfree(QbeMir *);
static size_t contdirs(const char *, size_t);

/* QBE's parser and the translator keep global state, and MIR's generator one state per context: one unit added, one
   link and (with tiering) one function generated at a time in the process, whichever thread asks (see "tiering") */
static pthread_mutex_t qlock = PTHREAD_MUTEX_INITIALIZER;

/* tiering: the count an sljit function starts with, of its entries and loop iterations (QBEMIR_TIERUP) */
#define TIERUP 100000

static QbeMir *linking;   /* the context qbemir_link is linking (resolve's exports) */
static QbeMir *adding;    /* the context qbemir_add_il is adding a unit to */

/* the import name of memory qbemir allocated: resolve answers it with the address itself */
#define MEM_PREFIX "qbemir.mem."

/* ---- run-time helpers the translated code calls ---- */
static int32_t rt_xadd_w(int32_t *p, int32_t v) { return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST); }
static int64_t rt_xadd_l(int64_t *p, int64_t v) { return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST); }
static int32_t rt_cas_w(int32_t *p, int32_t e, int32_t d)
{
	__atomic_compare_exchange_n(p, &e, d, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	return e;
}
static int64_t rt_cas_l(int64_t *p, int64_t e, int64_t d)
{
	__atomic_compare_exchange_n(p, &e, d, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	return e;
}

/* Path B's helpers (scripts/pathb-ssa-build's ASM_HELPERS, appended to its assembly as weak functions): the same here,
   after the units' own definitions. */
static void pb_nop(void) {}
static void pb_fence(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
static void pb_check(int cond, int code) { (void)code; if (cond) abort(); }
static uint64_t pb_rdtsc(void) { return qarch_rdtsc(); }

/* __builtin_return_address(0), __builtin_frame_address(0) and a global register variable on the stack pointer: Path
   B's __pathb_retaddr, __pathb_frameaddr and __pathb_sp, qarch_pbframe (the same instructions as Path B's assembly
   helpers on x86-64). The first two read the caller's frame pointer, which MIR keeps: a function that calls them is
   not a leaf, so it has a frame, and with the code hook set MIR keeps the frame pointer in every function with a frame
   (x86-64: its prologue, mov %rbp,-8(%rsp); lea -8(%rsp),%rbp, makes the frame record that push %rbp; mov %rsp,%rbp
   makes: the caller's rbp at 0(%rbp), the return address at 8(%rbp); riscv64: s0 is the frame's sp, the caller's s0
   at 0(s0) and ra at 8(s0)). A function that calls them is not inlined by MIR's link (see pbframefn), and the sljit
   tier refuses it (its frame pointer is not one). __pathb_sp is the caller's stack pointer at the call, in any code. */
static const char *const pbframenames[3] = {"__pathb_retaddr", "__pathb_frameaddr", "__pathb_sp"};

/* ---- exceptions ----
   MIR writes no unwind information, so qbemir does, when MIR's generator has made a function (MIR_gen_set_code_hook,
   the code-hook branch of take-cheeze/mir): an .eh_frame CIE and FDE for the function, registered with __register_frame. The
   hook makes every function with a frame keep the frame pointer, so one rule holds at all its calls (qarch_fde_rules;
   on x86-64: CFA = rbp + 16, rbp at CFA - 16, and each callee-saved register where the prologue put it).

   A function with exception tables also gets an LSDA in the Itanium C++ ABI's format, as QBE's emitter writes it
   (3rd/qbe emit.c ehtabend): its call sites, action chains, typeinfos and exception specifications, so libstdc++'s
   own __gxx_personality_v0 decides where an exception goes. A call site's range is the code of its call insn, which
   the hook reports by the insn's prototype (each call has its own). Such calls are made through a register, so MIR's
   link does not inline their callee out of the LSDA's reach, nor a callee with exception tables (its pads with it).
   The landing is not a block of MIR's code: MIR knows
   nothing of an edge from a call to a pad, and its register allocation would not hold there. The personality is
   wrapped (pers_gxx, pers_gcc); when it installs a landing pad, the wrapper keeps the exception pointer and the
   selector for this thread and resumes the frame at the call's own return address instead, as if the call returned.
   After each call with a landing pad the translated code tests whether an exception landed, and on that rare path
   branches out of line to the pad's dispatch, which takes the exception and the selector, then to the pad, whose
   ehptr and ehsel read them: a real edge that MIR's allocator sees. The test is one of two:
   - in a function with few such calls, eh_pending, a global count of the exceptions landed and not taken in any
     thread: each call then has a block of its own that takes this thread's exception, if there is one, and goes on
     after the call if not (another thread's);
   - in a function with many (EHSHARED or more), this thread's eh_has, through its address, which the function asks
     for once on entry (MIR's code cannot reach thread-local data itself): exact, so every call of one pad branches
     to the pad's dispatch directly. The function's code has a block and an edge fewer for every call, which halves
     MIR's time on a large C++ function, for a call on each entry, which a small one called often would feel. Callee-saved registers and the stack are what the unwinder restored, as at a
   return. */
extern void __register_frame(void *);
extern void __deregister_frame(void *);

static long eh_pending;   /* landed exceptions not yet taken, in all threads */
static __thread void *eh_ptr;
static __thread uintptr_t eh_sel;
static __thread long eh_has __attribute__((tls_model("initial-exec")));   /* this thread's landed exception not taken */

static void *
rt_eh_take(void)
{
	if (!eh_has)
		return 0;
	eh_has = 0;
	__atomic_sub_fetch(&eh_pending, 1, __ATOMIC_RELAXED);
	return eh_ptr;
}

static long *rt_eh_flag(void) { return &eh_has; }

/* for qbesljit.c: this thread's eh_has (initial-exec: at the same offset from the thread pointer in every thread), and
   the number of calls with a landing pad from which a function tests it rather than eh_pending (EHSHARED, or
   QBEMIR_EHSHARED in the environment) */
long *qmsl_ehflag(void) { return &eh_has; }

#define EHSHARED 16    /* (QBEMIR_EHSHARED in the environment: another threshold, for tests) */
int
qmsl_ehshared(void)
{
	static int min = -1;
	if (min < 0)
		min = getenv("QBEMIR_EHSHARED") && *getenv("QBEMIR_EHSHARED") ? atoi(getenv("QBEMIR_EHSHARED")) : EHSHARED;
	return min;
}

static int64_t rt_eh_sel(void) { return (int64_t)eh_sel; }

typedef _Unwind_Reason_Code (*Pers)(int, _Unwind_Action, _Unwind_Exception_Class, struct _Unwind_Exception *,
                                    struct _Unwind_Context *);
static Pers gxxpers, gccpers;   /* libstdc++'s __gxx_personality_v0, libgcc's __gcc_personality_v0 (eh.lp) */

static _Unwind_Reason_Code
landat(Pers real, int v, _Unwind_Action a, _Unwind_Exception_Class c, struct _Unwind_Exception *ue,
       struct _Unwind_Context *uc)
{
	_Unwind_Ptr ip = _Unwind_GetIP(uc);
	static int dbg = -1;
	if (dbg < 0)
		dbg = getenv("QBEMIR_EHDEBUG") != 0;
	if (dbg)
		fprintf(stderr, "qbemir eh: personality at %#jx, actions %d, region %#jx\n", (uintmax_t)ip, (int)a,
		        (uintmax_t)_Unwind_GetRegionStart(uc));
	_Unwind_Reason_Code r = real(v, a, c, ue, uc);
	if (dbg)
		fprintf(stderr, "qbemir eh: -> %d\n", (int)r);

	if (r == _URC_INSTALL_CONTEXT) {
		eh_ptr = (void *)_Unwind_GetGR(uc, __builtin_eh_return_data_regno(0));
		eh_sel = _Unwind_GetGR(uc, __builtin_eh_return_data_regno(1));
		eh_has = 1;
		__atomic_add_fetch(&eh_pending, 1, __ATOMIC_RELAXED);
		_Unwind_SetIP(uc, ip);
	}
	return r;
}

static _Unwind_Reason_Code
pers_gxx(int v, _Unwind_Action a, _Unwind_Exception_Class c, struct _Unwind_Exception *ue, struct _Unwind_Context *uc)
{
	return landat(gxxpers, v, a, c, ue, uc);
}

static _Unwind_Reason_Code
pers_gcc(int v, _Unwind_Action a, _Unwind_Exception_Class c, struct _Unwind_Exception *ue, struct _Unwind_Context *uc)
{
	return landat(gccpers, v, a, c, ue, uc);
}

/* the personality of a function with exception tables of kind 1 (C++) or 2 (eh.lp), for qbesljit.c's unwind tables
   (the same landing as MIR's code): 0 when the process has no such personality */
void *
qmsl_personality(int kind)
{
	if (kind == 1)
		return gxxpers || (gxxpers = (Pers)dlsym(RTLD_DEFAULT, "__gxx_personality_v0")) ? (void *)pers_gxx : 0;
	return gccpers || (gccpers = (Pers)dlsym(RTLD_DEFAULT, "__gcc_personality_v0")) ? (void *)pers_gcc : 0;
}

/* ---- thread-local data ----
   MIR's code cannot address thread-local storage (no %fs), so the `thread` data of a context's IL units is laid out
   in one template (QbeMir.tls: a 16-byte header, then each datum at its alignment, in the order of the units), and each
   thread gets its own copy of it, a block, on its first use. A function that refers to thread-local data asks for this
   thread's block once on entry (qbemir.tls.base, given the context's QTls); a thread-local symbol is then the block
   plus its offset: a constant for the unit's own data, an import that resolve answers with the offset for another
   unit's. tlsv, this thread's blocks by context id, is reached with initial-exec TLS, so the common path of the call is
   a load and a test. A pthread key's destructor frees the blocks when the thread exits, which is after the C++
   thread_local destructors (__cxa_thread_atexit) have run on them; the main thread's live until the process ends.

   The header's first word points at this thread's env cell, tlsv.env: QBE's env argument goes in rax, which MIR's
   calls cannot set or read, so a call with an env argument stores it in the cell just before the call, and a function
   with an env parameter reads the cell on entry, before anything can call other IL code. One cell for all contexts,
   so a call between two contexts' code passes it as well. */
static __thread struct TlsVec { void **b; size_t n; int64_t env; } tlsv __attribute__((tls_model("initial-exec")));
static pthread_key_t tlskey;
static pthread_once_t tlsonce = PTHREAD_ONCE_INIT;
static size_t tlsids;   /* the contexts made so far: each has its own id, never used again */
#define TLS_HEADER 16

static void
tlsexit(void *p)
{
	(void)p;
	for (size_t n = 0; n < tlsv.n; n++)
		free(tlsv.b[n]);
	free(tlsv.b);
	tlsv.b = 0;
	tlsv.n = 0;   /* a later key destructor that uses the data again gets new blocks, freed on the next round */
}

static void
tlskeyinit(void)
{
	if (pthread_key_create(&tlskey, tlsexit) != 0)
		abort();
}

static void *
tlsnew(QTls *t)
{
	unsigned char *p;
	size_t sz = (t->size + t->align - 1) / t->align * t->align;

	if (t->id >= tlsv.n) {
		size_t n = t->id + 1 > 2 * tlsv.n ? t->id + 1 : 2 * tlsv.n;
		void **b = realloc(tlsv.b, n * sizeof *b);
		if (!b)
			abort();
		memset(b + tlsv.n, 0, (n - tlsv.n) * sizeof *b);
		tlsv.b = b;
		tlsv.n = n;
	}
	if (!(p = aligned_alloc(t->align, sz)))
		abort();
	memcpy(p, t->tmpl, t->size);
	*(int64_t **)p = &tlsv.env;
	pthread_once(&tlsonce, tlskeyinit);
	pthread_setspecific(tlskey, &tlsv);   /* not null: tlsexit runs when the thread exits */
	tlsv.b[t->id] = p;
	return p;
}

static void *
rt_tls_base(QTls *t)
{
	if (t->id < tlsv.n && tlsv.b[t->id])
		return tlsv.b[t->id];
	return tlsnew(t);
}

/* the linker's __dso_handle (a module's identity for __cxa_atexit, which C++ static destructors register with): each
   context has its own (QbeMir.dso, resolve); this one is for code linked outside any context */
static char dso_handle;

/* what code can import that registers a handler with no module identity, or one per thread (a thread_local object's
   destructor, run when its thread exits): __cxa_finalize cannot run them early, so a context whose code imports one is
   never finished (qbemir_fini) */
static const char *const keepsyms[] = {
	"atexit", "on_exit", "at_quick_exit", "__cxa_thread_atexit", "__cxa_thread_atexit_impl", "pthread_atfork",
};
extern int __cxa_atexit(void (*)(void *), void *, void *);
extern void __cxa_finalize(void *);

static struct { const char *name; void *addr; } rtsyms[] = {
	{"__dso_handle", (void *)&dso_handle},
	{"qbemir.eh.pending", (void *)&eh_pending},
	{"qbemir.eh.flag", (void *)rt_eh_flag},
	{"qbemir.eh.take", (void *)rt_eh_take},
	{"qbemir.eh.sel", (void *)rt_eh_sel},
	{"qbemir.tls.base", (void *)rt_tls_base},
	{"__pathb_barrier", (void *)pb_nop},
	{"__pathb_escape", (void *)pb_nop},
	{"__pathb_vasink_w", (void *)pb_nop},
	{"__pathb_vasink_l", (void *)pb_nop},
	{"__pathb_vasink_s", (void *)pb_nop},
	{"__pathb_vasink_d", (void *)pb_nop},
	{"__pathb_fence", (void *)pb_fence},
	{"__pathb_rdtsc", (void *)pb_rdtsc},
	{"pathb_check", (void *)pb_check},
	{"qbemir.xadd.w", (void *)rt_xadd_w},
	{"qbemir.xadd.l", (void *)rt_xadd_l},
	{"qbemir.cas.w", (void *)rt_cas_w},
	{"qbemir.cas.l", (void *)rt_cas_l},
};

static void *findsym(QbeMir *, const char *);

/* the address of a unit's import: an IL import is named with IMPORT_PREFIX, so that MIR never binds it to another
   module's definition itself (see struct QbeMir); a C unit's import has the plain name */
#define IMPORT_PREFIX "qbemir.ext."

/* another unit's thread-local symbol: an import whose address is the symbol's offset in the block (never 0: the
   header comes first) */
#define TLSOFF_PREFIX "qbemir.tlsoff."

static struct TlsSym *tlsfind(QbeMir *, const char *, int);

static void *
resolve(const char *name)
{
	void *p;
	struct TlsSym *t;
	if (strncmp(name, MEM_PREFIX, strlen(MEM_PREFIX)) == 0)
		return (void *)(uintptr_t)strtoull(name + strlen(MEM_PREFIX), 0, 16);
	if (strncmp(name, TLSOFF_PREFIX, strlen(TLSOFF_PREFIX)) == 0) {
		if (!linking || !(t = tlsfind(linking, name + strlen(TLSOFF_PREFIX), 1)))
			fail("thread-local $%s is not defined by an IL unit (thread-local data of native code is not supported)",
			     name + strlen(TLSOFF_PREFIX));
		return (void *)(uintptr_t)t->off;
	}
	if (strncmp(name, IMPORT_PREFIX, strlen(IMPORT_PREFIX)) == 0)
		name += strlen(IMPORT_PREFIX);
	if (linking && strcmp(name, "qbemir.tls.desc") == 0)
		return &linking->tls;
	if (linking && (p = findsym(linking, name)))
		return p;
	if (linking && linking->asmobj && (p = asmobj_sym(linking->asmobj, name)))
		return p;
	if (linking && strcmp(name, "__dso_handle") == 0)
		return &linking->dso;
	if (linking && !linking->keep)
		for (size_t n = 0; n < sizeof keepsyms / sizeof keepsyms[0]; n++)
			if (strcmp(name, keepsyms[n]) == 0)
				linking->keep = keepsyms[n];
	for (size_t n = 0; n < sizeof rtsyms / sizeof rtsyms[0]; n++)
		if (strcmp(rtsyms[n].name, name) == 0)
			return rtsyms[n].addr;
	for (int n = 0; n < 3; n++)
		if (strcmp(pbframenames[n], name) == 0 && qarch_pbframe[n])
			return qarch_pbframe[n];
	if ((p = dlsym(RTLD_DEFAULT, name)))
		return p;
	fail("undefined symbol %s", name);
}


/* a function's exception tables, kept until MIR makes its code (codehook) */
typedef struct EhInfo {
	MIR_item_t func;
	int kind;                      /* ehkind */
	struct ESite { MIR_item_t proto; int pad; } *site;   /* each call site: its call's prototype, its pad */
	size_t nsite;
	int *padact;                   /* by pad: 1 + the offset of its action chain, 0 for none (a cleanup) */
	unsigned char *act, *spec;     /* the action table; the specification lists after the types */
	size_t nact, nspec;
	MIR_item_t *ty;                /* type id t (1..nty-1): a ref data item holding the typeinfo's address; 0 catch (...) */
	int nty, types;                /* types: the LSDA has a types table */
	struct EhInfo *next;
} EhInfo;

static size_t
ulebsize(uint64_t v)
{
	size_t n = 1;
	while (v >>= 7)
		n++;
	return n;
}

static EhInfo **
ehslot(QbeMir *q, MIR_item_t f)
{
	EhInfo **e = &q->eh[((uintptr_t)f >> 4) & 255];
	while (*e && (*e)->func != f)
		e = &(*e)->next;
	return e;
}

typedef QmslSite CallSite;

static int
cscmp(const void *a, const void *b)
{
	const CallSite *x = a, *y = b;
	return x->start < y->start ? -1 : x->start > y->start;
}

/* an LSDA from its parts: the call sites (sorted here), the action table, the typeinfos' addresses by type id
   (1..nty-1) when the LSDA has a types table, and the specification lists after it. Shared with qbesljit.c. */
unsigned char *
qmsl_lsda(QmslSite *v, size_t nv, const unsigned char *act, size_t nact, int types, const uint64_t *ty, int nty,
          const unsigned char *spec, size_t nspec)
{
	Bytes cs = {0}, l = {0};

	qsort(v, nv, sizeof *v, cscmp);
	for (size_t n = 0; n < nv; n++) {
		buleb(&cs, v[n].start);
		buleb(&cs, v[n].len);
		buleb(&cs, v[n].lp);
		buleb(&cs, v[n].act);
	}
	bbyte(&l, 0xff);   /* no LPStart: the pads are offsets from the function */
	if (types) {
		bbyte(&l, 0x00);   /* types: absolute pointers */
		buleb(&l, 1 + ulebsize(cs.n) + cs.n + nact + 8 * (size_t)(nty - 1));
	} else
		bbyte(&l, 0xff);
	bbyte(&l, 0x01);   /* call sites: uleb128 */
	buleb(&l, cs.n);
	bput(&l, cs.b, cs.n);
	bput(&l, act, nact);
	if (types) {
		for (int t = nty - 1; t >= 1; t--)   /* type id t is the t-th entry before the types' base */
			bu64(&l, ty[t]);
		bput(&l, spec, nspec);
	}
	free(cs.b);
	return l.b;
}

static int
escmp(const void *a, const void *b)
{
	const struct ESite *x = a, *y = b;
	return x->proto < y->proto ? -1 : x->proto > y->proto;
}

/* the LSDA of a function whose code MIR has made: each call insn of a call site, by its prototype, is one entry (MIR
   may have dropped a call as dead, or made two of one) */
static unsigned char *
mklsda(MIR_context_t c, EhInfo *e, uint8_t *code, size_t len, const MIR_gen_frame_t *fr)
{
	CallSite *v = calloc(fr->ncalls + 1, sizeof *v);
	size_t nv = 0;

	(void)len;
	qsort(e->site, e->nsite, sizeof *e->site, escmp);
	for (size_t n = 0; n < fr->ncalls; n++) {
		struct ESite key = {fr->calls[n].proto, 0}, *st;
		st = bsearch(&key, e->site, e->nsite, sizeof *e->site, escmp);
		if (!st)
			continue;   /* a call the LSDA does not list: an exception leaving it calls std::terminate */
		v[nv].start = fr->calls[n].start;
		v[nv].len = fr->calls[n].end - fr->calls[n].start;
		v[nv].lp = st->pad >= 0 ? fr->calls[n].end : 0;   /* any address but 0: landat resumes at the return */
		v[nv].act = st->pad >= 0 ? (uint64_t)e->padact[st->pad] : 0;
		nv++;
	}
	if (getenv("QBEMIR_EHDEBUG")) {
		fprintf(stderr, "qbemir eh: %s at %p+%zu, %zu sites, %zu calls listed\n", MIR_item_name(c, e->func),
		        (void *)code, len, e->nsite, nv);
		for (int t = 1; t < e->nty; t++) {
			Dl_info di = {0};
			void *a = e->ty[t] ? *(void **)e->ty[t]->addr : 0;
			dladdr(a, &di);
			fprintf(stderr, "  type %d %p %s\n", t, a, di.dli_sname ? di.dli_sname : "?");
		}
	}
	uint64_t *ty = calloc((size_t)e->nty + 1, sizeof *ty);
	for (int t = 1; t < e->nty; t++)
		ty[t] = e->ty[t] ? *(uint64_t *)e->ty[t]->addr : 0;
	unsigned char *l = qmsl_lsda(v, nv, e->act, e->nact, e->types, ty, e->nty, e->spec, e->nspec);
	free(ty);
	free(v);
	return l;
}

static void unwind2(QbeMir *, uint8_t *, size_t, const MIR_gen_frame_t *, unsigned char *, int);

/* a function's code is in place: its unwind tables, registered before the code can run */
static void
unwind(QbeMir *q, MIR_item_t f, uint8_t *code, size_t len, const MIR_gen_frame_t *fr)
{
	EhInfo *e = *ehslot(q, f);

	if (!fr->fp_p && !e)
		return;   /* no frame: a leaf, never in a stack the unwinder walks */
	unwind2(q, code, len, fr, e ? mklsda(q->ctx, e, code, len, fr) : 0, e ? e->kind : 0);
}

/* the same, with the LSDA made (of a function with exception tables of kind 1 or 2), or 0 */
static void
unwind2(QbeMir *q, uint8_t *code, size_t len, const MIR_gen_frame_t *fr, unsigned char *lsda, int kind)
{
	Bytes x = {0};
	size_t cie, fde;
	uint32_t n32;

	if (!fr->fp_p && !lsda)
		return;
	/* the CIE */
	cie = x.n;
	bu32(&x, 0);
	bu32(&x, 0);   /* a CIE */
	bbyte(&x, 1);
	bput(&x, lsda ? "zPLR" : "zR", lsda ? 5 : 3);
	qarch_cie(&x);   /* code and data alignment, the return address column */
	if (lsda) {
		void *p = kind == 1 ? (void *)pers_gxx : (void *)pers_gcc;
		buleb(&x, 11);
		bbyte(&x, 0x00);   /* the personality: an absolute pointer */
		bu64(&x, (uint64_t)(uintptr_t)p);
		bbyte(&x, 0x00);   /* the LSDA pointers: absolute */
		bbyte(&x, 0x00);   /* the FDE's addresses: absolute */
	} else {
		buleb(&x, 1);
		bbyte(&x, 0x00);
	}
	qarch_cie_rules(&x);   /* at the function's entry */
	while ((x.n - cie) % 8)
		bbyte(&x, 0);
	n32 = (uint32_t)(x.n - cie - 4);
	memcpy(x.b + cie, &n32, 4);
	/* the FDE */
	fde = x.n;
	bu32(&x, 0);
	bu32(&x, (uint32_t)(x.n - cie));   /* the CIE, back from this field */
	bu64(&x, (uint64_t)(uintptr_t)code);
	bu64(&x, len);
	if (lsda) {
		buleb(&x, 8);
		bu64(&x, (uint64_t)(uintptr_t)lsda);
	} else
		buleb(&x, 0);
	if (fr->fp_p)   /* after the prologue (no call comes before it), from the frame pointer */
		qarch_fde_rules(&x, fr);
	while ((x.n - fde) % 8)
		bbyte(&x, 0);
	n32 = (uint32_t)(x.n - fde - 4);
	memcpy(x.b + fde, &n32, 4);
	bu32(&x, 0);   /* the end of the list */
	__register_frame(x.b);
	q->frames = realloc(q->frames, (q->nframes + 1) * sizeof *q->frames);
	q->frames[q->nframes++] = x.b;
	if (lsda) {
		q->lsdas = realloc(q->lsdas, (q->nlsdas + 1) * sizeof *q->lsdas);
		q->lsdas[q->nlsdas++] = lsda;
	}
}

/* ---- the code cache ----
   MIR's code, made relocatable (MIR_gen_set_relocatable), is saved with its relocations and frame by function, in one
   file named by a hash of everything that went into it: the units' text in order, the optimization level and this
   build. Adding the same units again finds the file; qbemir_link then puts the saved code in place of MIR's code
   generation (the units are still translated and linked: the code refers to their data and to other functions by
   their MIR items). Items are known by their number in the context's modules once MIR_link has made its own (the same
   units make the same); an import MIR makes while generating code (its helpers, mir.*) by name.
   The directory is kept within a bound (cachetrim): each save deletes the least recently used files beyond it. */

/* for the directory's housekeeping (cachetrim), kept with the code that uses them */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>

static void *xrealloc(void *, size_t);

#define CACHE_MAGIC "qbemir-code-cache 2\n"
#ifndef QBEMIR_BUILD
#define QBEMIR_BUILD __DATE__ " " __TIME__
#endif

/* the cache key: two multiplicative hashes of the units' text, 8 bytes at a time (a byte at a time was a tenth of the
   translation of a large unit). Only with a cache: qbemir_cache comes before the first unit. */
static void
keymix(QbeMir *q, uint64_t w)
{
	q->key[0] = (q->key[0] ^ w) * 0x100000001b3ull;
	q->key[0] ^= q->key[0] >> 32;
	q->key[1] = (q->key[1] + w + 1) * 0x9e3779b97f4a7c15ull;
	q->key[1] ^= q->key[1] >> 29;
}

static void
keyadd(QbeMir *q, const void *p, size_t n)
{
	const unsigned char *b = p;
	uint64_t w = 0;
	size_t i;

	if (!q->cachedir)
		return;
	keymix(q, n);
	for (i = 0; i + 8 <= n; i += 8) {
		memcpy(&w, b + i, 8);
		keymix(q, w);
	}
	if (i < n) {
		w = 0;
		memcpy(&w, b + i, n - i);
		keymix(q, w);
	}
	q->keylen += n;
}

static uint32_t
idhash(MIR_item_t it, uint32_t cap)
{
	return (uint32_t)(((uintptr_t)it >> 4) * 0x9e3779b1u) & (cap - 1);
}

/* number every item of every module, once MIR_link has made its own (lazily: no code yet). The items MIR makes while
   it generates code are its helpers' imports and prototypes */
static void
numberitems(QbeMir *q)
{
	DLIST(MIR_module_t) *l = MIR_get_module_list(q->ctx);
	uint32_t n = 0;
	for (MIR_module_t m = DLIST_HEAD(MIR_module_t, *l); m; m = DLIST_NEXT(MIR_module_t, m))
		for (MIR_item_t it = DLIST_HEAD(MIR_item_t, m->items); it; it = DLIST_NEXT(MIR_item_t, it))
			n++;
	q->nids = n;
	q->ids = xrealloc(0, (n + 1) * sizeof *q->ids);
	for (q->idcap = 16; q->idcap < 2 * n + 2; q->idcap *= 2)
		;
	q->idmap = xrealloc(0, q->idcap * sizeof *q->idmap);
	memset(q->idmap, 0xff, q->idcap * sizeof *q->idmap);
	n = 0;
	for (MIR_module_t m = DLIST_HEAD(MIR_module_t, *l); m; m = DLIST_NEXT(MIR_module_t, m))
		for (MIR_item_t it = DLIST_HEAD(MIR_item_t, m->items); it; it = DLIST_NEXT(MIR_item_t, it)) {
			uint32_t h = idhash(it, q->idcap);
			while (q->idmap[h] != UINT32_MAX)
				h = (h + 1) & (q->idcap - 1);
			q->idmap[h] = n;
			q->ids[n++] = it;
		}
}

static uint32_t
idof(QbeMir *q, MIR_item_t it)
{
	if (!q->idmap)
		return UINT32_MAX;
	for (uint32_t h = idhash(it, q->idcap); q->idmap[h] != UINT32_MAX; h = (h + 1) & (q->idcap - 1))
		if (q->ids[q->idmap[h]] == it)
			return q->idmap[h];
	return UINT32_MAX;
}

static void
bstr(Bytes *x, const char *s)
{
	size_t n = strlen(s);
	bu32(x, (uint32_t)n);
	bput(x, s, n);
}

/* MIR has made a function's code: keep it for the cache when it can be put elsewhere */
static void
cachesave1(QbeMir *q, MIR_item_t f, uint8_t *code, size_t len, const MIR_gen_frame_t *fr)
{
	Bytes x = {0};
	uint32_t fid = idof(q, f);

	if (!fr->reloc_ok_p || fid == UINT32_MAX) {
		if (getenv("QBEMIR_CACHEDEBUG"))
			fprintf(stderr, "qbemir cache: %s not saved (%s)\n", MIR_item_name(q->ctx, f),
			        fid == UINT32_MAX ? "made after linking began" : "not relocatable");
		return;
	}
	bu32(&x, fid);
	bu64(&x, len);
	bput(&x, code, len);
	bbyte(&x, (unsigned)fr->fp_p);
	bu64(&x, (uint64_t)fr->cfa_off);
	bbyte(&x, (unsigned)fr->nsaved);
	for (int r = 0; r < fr->nsaved; r++) {
		bbyte(&x, (unsigned)fr->saved_reg[r]);
		bu64(&x, (uint64_t)fr->saved_off[r]);
	}
	bu64(&x, fr->ncalls);
	for (size_t n = 0; n < fr->ncalls; n++) {
		bu32(&x, idof(q, fr->calls[n].proto));   /* UINT32_MAX: one of MIR's own helpers, never a call site */
		bu64(&x, fr->calls[n].start);
		bu64(&x, fr->calls[n].end);
	}
	bu64(&x, fr->nrels);
	for (size_t n = 0; n < fr->nrels; n++) {
		const MIR_gen_reloc_t *r = &fr->rels[n];
		bbyte(&x, r->kind);
		bu64(&x, r->offset);
		bu64(&x, r->slot);
		bu64(&x, (uint64_t)r->addend);
		if (!r->item) {
			bbyte(&x, 0);
			continue;
		}
		uint32_t id = idof(q, r->item);
		if (id != UINT32_MAX) {
			bbyte(&x, 1);
			bu32(&x, id);
		} else if (r->item->item_type == MIR_import_item) {
			bbyte(&x, 2);
			bstr(&x, MIR_item_name(q->ctx, r->item));
		} else {
			free(x.b);   /* an item made after linking began, not an import: not known in another process */
			if (getenv("QBEMIR_CACHEDEBUG"))
				fprintf(stderr, "qbemir cache: %s not saved (it refers to %s)\n", MIR_item_name(q->ctx, f),
				        MIR_item_name(q->ctx, r->item));
			return;
		}
	}
	q->cent = xrealloc(q->cent, (q->ncent + 1) * sizeof *q->cent);
	q->cent[q->ncent++] = (struct CEnt){fid, x.b, x.n};
	q->cdirty = 1;
	q->cmade++;
}

static void
cachepath(QbeMir *q, char *path, size_t n)
{
	snprintf(path, n, "%s/%016llx%016llx.qmc", q->cachedir, (unsigned long long)q->key[0],
	         (unsigned long long)q->key[1]);
}

/* the key, finished: what the units do not hold */
static void
keyfinish(QbeMir *q)
{
	char s[256];
	const char *eh = getenv("QBEMIR_EHSHARED");
	/* (the sljit tier's code counts for tiering or not, whatever the count; QBEMIR_EHSHARED changes MIR's code) */
	/* (what the profile does at a tier-up changes the tiered code the file holds: qbeprof.c) */
	int n = snprintf(s, sizeof s, "|opt %d|%s|%s|%llu|tier %d%s|eh %s|prof %d %d %d", q->opt, QBEMIR_BUILD, CACHE_MAGIC,
	                 (unsigned long long)q->keylen, q->sl && q->tierup ? 1 : 0,
	                 q->sl && q->tierup && osron(q) ? "|osr" : "", eh ? eh : "",
	                 q->sl && q->tierup ? q->tierinl : 0, q->sl && q->tierup ? q->tierdev : 0,
	                 q->sl && q->tierup ? q->tierval : 0);
	keyadd(q, s, (size_t)n);
}

/* a cache file section's checksum: FNV-1a's step on 8 bytes at a time (a byte at a time was half of a warm load) */
static uint64_t
fnv(uint64_t h, const void *p, size_t n)
{
	const unsigned char *b = p;
	uint64_t w;
	size_t i;

	for (i = 0; i + 8 <= n; i += 8) {
		memcpy(&w, b + i, 8);
		h = (h ^ w) * 0x100000001b3ull;
		h ^= h >> 32;
	}
	for (; i < n; i++)
		h = (h ^ b[i]) * 0x100000001b3ull;
	return h;
}

/* ---- the cache directory's bound ----
   Nothing else deletes a cache file, and every distinct input, every optimization level and every qbemir build (the
   key holds a hash of the build) adds one: another build's files are never read again. So the directory is kept
   within QBEMIR_CACHE_MAX bytes (default 256 MiB), least recently used first: a file's mtime is when it was written or
   last loaded (cacheload refreshes it, at most once an hour so that a hit is not a write every run). The bound is
   checked after each save, which is rare (only when something was compiled), by one readdir and a stat per file. */

#define CACHE_MAX_DEFAULT (256ull << 20)
#define CACHE_TOUCH_AGE 3600      /* seconds: a hit older than this refreshes the file's mtime */
#define CACHE_TMP_AGE (24*3600)   /* seconds: a temporary file this old is a writer that died */

static const char hexdig[] = "0123456789abcdef";

/* QBEMIR_CACHE_MAX: bytes, with an optional K, M or G (binary); 0 for no bound. Anything else: the default */
static uint64_t
cachemax(void)
{
	const char *s = getenv("QBEMIR_CACHE_MAX");
	char *e;
	unsigned long long v;

	if (!s || !*s)
		return CACHE_MAX_DEFAULT;
	errno = 0;
	v = strtoull(s, &e, 10);
	if (errno || e == s)
		return CACHE_MAX_DEFAULT;
	switch (*e) {
	case 'k': case 'K': v <<= 10; e++; break;
	case 'm': case 'M': v <<= 20; e++; break;
	case 'g': case 'G': v <<= 30; e++; break;
	}
	if (*e)
		return CACHE_MAX_DEFAULT;
	return v ? v : UINT64_MAX;
}

typedef struct { char name[40]; uint64_t size; struct timespec mt; } CFile;

static int
cfileolder(const void *a, const void *b)
{
	const CFile *x = a, *y = b;
	if (x->mt.tv_sec != y->mt.tv_sec)
		return x->mt.tv_sec < y->mt.tv_sec ? -1 : 1;
	if (x->mt.tv_nsec != y->mt.tv_nsec)
		return x->mt.tv_nsec < y->mt.tv_nsec ? -1 : 1;
	return strcmp(x->name, y->name);
}

/* Keep dir's cache files within max bytes: past it, delete the least recently used down to 3/4 of max, so that the
   next few saves do not each delete again. keep (a file name, or 0) is never deleted: the file this process has just
   written. Only the cache's own names are touched (32 hex digits and .qmc, and qbemir_cache_save's temporary
   .qmc.PID.tmp); any other file is left alone and not counted. Other processes may load, write or delete the same files
   at the same time: a file gone meanwhile is not an error, and a temporary file is deleted only once it is a day old
   (younger, it is being written, and counts). 0, or -1 when dir cannot be read. */
static int
cachetrim(const char *dir, uint64_t max, const char *keep)
{
	DIR *d;
	struct dirent *de;
	CFile *fl = 0;
	size_t nf = 0, cap = 0;
	uint64_t total = 0;
	time_t now = time(0);
	int fd;

	if (!(d = opendir(dir)))
		return -1;
	fd = dirfd(d);
	while ((de = readdir(d))) {
		const char *nm = de->d_name, *p;
		struct stat st;
		size_t k;

		if (strspn(nm, hexdig) != 32 || strncmp(nm + 32, ".qmc", 4) != 0)
			continue;
		if (nm[36] == '.') {   /* a temporary file? */
			p = nm + 37;
			k = strspn(p, "0123456789");
			if (k == 0 || strcmp(p + k, ".tmp") != 0)
				continue;
		} else if (nm[36])
			continue;
		if (fstatat(fd, nm, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode))
			continue;
		if (nm[36]) {
			if (now - st.st_mtime > CACHE_TMP_AGE)
				unlinkat(fd, nm, 0);
			else
				total += (uint64_t)st.st_size;
			continue;
		}
		if (nf == cap) {
			cap = cap ? 2 * cap : 64;
			fl = xrealloc(fl, cap * sizeof *fl);
		}
		memcpy(fl[nf].name, nm, 37);
		fl[nf].size = (uint64_t)st.st_size;
		fl[nf].mt = st.st_mtim;
		total += fl[nf].size;
		nf++;
	}
	if (total > max) {
		qsort(fl, nf, sizeof *fl, cfileolder);
		for (size_t i = 0; i < nf && total > max / 4 * 3; i++) {
			if (keep && strcmp(fl[i].name, keep) == 0)
				continue;
			if (unlinkat(fd, fl[i].name, 0) == 0 || errno == ENOENT)
				total -= fl[i].size;
		}
		if (getenv("QBEMIR_CACHEDEBUG"))
			fprintf(stderr, "qbemir cache: %s trimmed to %llu bytes\n", dir, (unsigned long long)total);
	}
	closedir(d);
	free(fl);
	return 0;
}

int
qbemir_cache_trim(const char *dir, unsigned long long max)
{
	return cachetrim(dir, max ? (uint64_t)max : cachemax(), 0);
}

typedef struct { const unsigned char *p, *e; int bad; } Rd;

static void
rd(Rd *r, void *v, size_t n)
{
	if ((size_t)(r->e - r->p) < n) {
		r->bad = 1;
		memset(v, 0, n);
		return;
	}
	memcpy(v, r->p, n);
	r->p += n;
}
static uint8_t rd8(Rd *r) { uint8_t v; rd(r, &v, 1); return v; }
static uint32_t rd32(Rd *r) { uint32_t v; rd(r, &v, 4); return v; }
static uint64_t rd64(Rd *r) { uint64_t v; rd(r, &v, 8); return v; }

/* a saved function, read: the address each relocation refers to, or 0 when one cannot be known (the function is then
   compiled as if it were not saved) */
typedef struct {
	MIR_item_t f;
	const unsigned char *code;
	size_t len, at;
	MIR_gen_frame_t fr;
	struct LRel { int kind; size_t off, slot; int64_t add; uint64_t s; } *rel;
	size_t nrel;
} Loaded;

static int
readent(QbeMir *q, Rd *r, Loaded *ld)
{
	uint32_t fid = rd32(r);
	memset(ld, 0, sizeof *ld);
	ld->len = rd64(r);
	if (r->bad || (size_t)(r->e - r->p) < ld->len)
		return r->bad = 1, 0;
	ld->code = r->p;
	r->p += ld->len;
	ld->fr.fp_p = rd8(r);
	ld->fr.cfa_off = (long long)rd64(r);
	ld->fr.nsaved = rd8(r);
	if (ld->fr.nsaved > (int)(sizeof ld->fr.saved_reg / sizeof ld->fr.saved_reg[0]))
		return r->bad = 1, 0;
	for (int i = 0; i < ld->fr.nsaved; i++) {
		ld->fr.saved_reg[i] = rd8(r);
		ld->fr.saved_off[i] = (long long)rd64(r);
	}
	ld->fr.ncalls = rd64(r);
	if (r->bad || ld->fr.ncalls > ld->len)
		return r->bad = 1, 0;
	ld->fr.calls = xrealloc(0, (ld->fr.ncalls + 1) * sizeof *ld->fr.calls);
	for (size_t i = 0; i < ld->fr.ncalls; i++) {
		uint32_t pid = rd32(r);
		ld->fr.calls[i].proto = pid < q->nids ? q->ids[pid] : 0;
		ld->fr.calls[i].start = rd64(r);
		ld->fr.calls[i].end = rd64(r);
	}
	ld->nrel = rd64(r);
	if (r->bad || ld->nrel > ld->len)
		return r->bad = 1, 0;
	ld->rel = xrealloc(0, (ld->nrel + 1) * sizeof *ld->rel);
	int ok = fid < q->nids && q->ids[fid]->item_type == MIR_func_item && !q->ids[fid]->u.func->machine_code;
	for (size_t i = 0; i < ld->nrel; i++) {
		struct LRel *x = &ld->rel[i];
		x->kind = rd8(r);
		x->off = rd64(r);
		x->slot = rd64(r);
		x->add = (int64_t)rd64(r);
		x->s = 0;
		switch (rd8(r)) {
		case 0:
			break;
		case 1: {
			uint32_t id = rd32(r);
			MIR_item_t it = id < q->nids ? q->ids[id] : 0;
			/* as MIR's get_ref_value: a constant of MIR's own (a reserved name) is its data */
			if (it && it->item_type == MIR_data_item && it->u.data->name
			    && _MIR_reserved_ref_name_p(q->ctx, it->u.data->name))
				x->s = (uint64_t)(uintptr_t)it->u.data->u.els;
			else if (it)
				x->s = (uint64_t)(uintptr_t)it->addr;
			else
				ok = 0;
			break;
		}
		case 2: {
			uint32_t n = rd32(r);
			char nm[512];
			if (r->bad || n >= sizeof nm || (size_t)(r->e - r->p) < n)
				return r->bad = 1, 0;
			memcpy(nm, r->p, n);
			nm[n] = 0;
			r->p += n;
			void *a = strncmp(nm, "mir.", 4) == 0 ? MIR_gen_builtin_addr(q->ctx, nm) : 0;
			if (!a) {
				jmp_buf jb, *old = failjb;   /* resolve fails (longjmp) on an undefined symbol */
				failjb = &jb;
				linking = q;
				if (!setjmp(jb))
					a = resolve(nm);
				linking = 0;
				failjb = old;
			}
			x->s = (uint64_t)(uintptr_t)a;
			ok &= a != 0;
			break;
		}
		default:
			return r->bad = 1, 0;
		}
		size_t need = x->kind <= MIR_GEN_RELOC_MOVW64 ? qarch_relsize(x->kind) : 0;
		int call = x->kind == MIR_GEN_RELOC_CALL || x->kind == MIR_GEN_RELOC_JMP;
		if (!need || x->off + need > ld->len || (call && x->slot + 8 > ld->len))
			return r->bad = 1, 0;
	}
	if (r->bad || !ok)
		return 0;
	ld->f = q->ids[fid];
	return 1;
}

static void
patch(uint8_t *buf, uint8_t *at, const Loaded *ld)
{
	uint64_t base = (uint64_t)(uintptr_t)at;
	for (size_t i = 0; i < ld->nrel; i++) {
		const struct LRel *x = &ld->rel[i];
		uint64_t v;
		switch (x->kind) {
		case MIR_GEN_RELOC_ABS64:
			v = x->s + (uint64_t)x->add;
			memcpy(buf + x->off, &v, 8);
			break;
		case MIR_GEN_RELOC_SELF64:
			v = base + (uint64_t)x->add;
			memcpy(buf + x->off, &v, 8);
			break;
		default:   /* a call or jmp (x86-64: through the slot or direct), a movz/movk address (AArch64) */
			qarch_patchcall(buf, base, x->kind, x->off, x->slot,
			                x->kind == MIR_GEN_RELOC_MOVW64 ? x->s + (uint64_t)x->add : x->s);
		}
	}
}

/* ---- GDB's JIT interface (qbemir-elf.c): each function's name for a debugger's backtrace and breakpoints, when
   q->gdb (QBEMIR_GDB=1, a debugger tracing the process, or qbemir_gdb) ---- */
static void
gdbkeep(QbeMir *q, void *obj)
{
	if (!obj)
		return;
	q->gdbobj = xrealloc(q->gdbobj, (q->ngdbobj + 1) * sizeof *q->gdbobj);
	q->gdbobj[q->ngdbobj++] = obj;
}

/* the code address of unwind()'s entries: its FDE's first field after the CIE */
static uint8_t *
framepc(const unsigned char *x)
{
	uint32_t cie;
	uint64_t pc;
	memcpy(&cie, x, 4);
	memcpy(&pc, x + 4 + cie + 8, 8);
	return (uint8_t *)(uintptr_t)pc;
}

/* the functions a cache load put in place: one object for all of them (a debugger reads each object it is told of).
   Their unwind tables are q->frames from f0 on, in the same order, for the functions that have a frame. */
static void
gdbloaded(QbeMir *q, uint8_t *base, const Loaded *ld, size_t n, size_t f0)
{
	const char **nm = xrealloc(0, n * sizeof *nm);
	uint8_t **code = xrealloc(0, n * sizeof *code);
	size_t *len = xrealloc(0, n * sizeof *len);
	const unsigned char **fr = xrealloc(0, n * sizeof *fr);
	for (size_t i = 0; i < n; i++) {
		nm[i] = MIR_item_name(q->ctx, ld[i].f);
		code[i] = base + ld[i].at;
		len[i] = ld[i].len;
		fr[i] = f0 < q->nframes && framepc(q->frames[f0]) == code[i] ? q->frames[f0++] : 0;
	}
	gdbkeep(q, qbemir_gdb_add(n, nm, code, len, fr));
	free(nm);
	free(code);
	free(len);
	free(fr);
}

void
qbemir_gdb(QbeMir *q, int on)
{
	q->gdb = on;
}

static void cacheload(QbeMir *);
/* (qbemir-cache.c) */
static int cachesave(QbeMir *);
static struct Tier *tiercur;   /* the tiered function MIR is making (tiermake) */
static void tiersave1(QbeMir *, MIR_item_t, uint8_t *, size_t, const MIR_gen_frame_t *);
static int imgload(QbeMir *);
static void *imglookup(QbeMir *, const char *, int);
static void imgfree(QbeMir *);

/* MIR has made a function's code */
static void
codehook(MIR_context_t c, MIR_item_t f, uint8_t *code, size_t len, const MIR_gen_frame_t *fr, void *data)
{
	QbeMir *q = data;
	(void)c;
	if (q->cachedir && tiercur)   /* a tiered function: saved by its sljit function's unit and number */
		tiersave1(q, f, code, len, fr);
	else if (q->cachedir && !osrmaking)
		cachesave1(q, f, code, len, fr);
	size_t f0 = q->nframes;
	unwind(q, f, code, len, fr);
	if (q->gdb) {
		const char *nm = MIR_item_name(c, f);
		const unsigned char *x = q->nframes > f0 ? q->frames[f0] : 0;
		/* the line table: a row per mark that reached the code, the last of those at one offset */
		QbemirGdbLine *ln = fr->nmarks ? xrealloc(0, fr->nmarks * sizeof *ln) : 0;
		size_t nln = 0;
		for (size_t k = 0; k < fr->nmarks; k++) {
			uint64_t id = fr->marks[k].id;
			if ((id >> 32) == 0 || (id >> 32) > q->ndfile || fr->marks[k].offset >= len)
				continue;
			if (nln && ln[nln - 1].addr == (uintptr_t)code + fr->marks[k].offset)
				nln--;
			ln[nln++] = (QbemirGdbLine){(uintptr_t)code + fr->marks[k].offset, (uint32_t)(id >> 32) - 1, (uint32_t)id};
		}
		QbemirGdbExtra ex = {.files = (const char *const *)q->dfile, .nfile = q->ndfile, .lines = ln, .nline = nln};
		gdbkeep(q, qbemir_gdb_addx(1, &nm, &code, &len, &x, nln ? &ex : 0));
		free(ln);
	}
}

/* MIR's generator, set up once: at link, or at a tier-up of a context loaded from the cache's image */
static void
geninit(QbeMir *q)
{
	if (q->geninit)
		return;
	q->geninit = 1;
	MIR_gen_init(q->ctx);
	MIR_gen_set_optimize_level(q->ctx, q->opt);
	MIR_gen_set_code_hook(q->ctx, codehook, q);
	if (q->cachedir)
		MIR_gen_set_relocatable(q->ctx, 1);
}

/* ---- the unit being collected (QBE's parser calls back with each definition) ---- */
typedef struct { size_t off; char *sym; int64_t add; int w; } Rel;   /* w: the reference's width, 8, 4, 2 or 1 */
typedef struct {
	char *name;
	Lnk lnk;
	unsigned char *b;
	size_t n, cap;
	Rel *rel;
	size_t nrel;
	unsigned char *big;   /* an over-aligned datum's memory (bigalloc), or one in low memory */
	int low;              /* a narrow reference of the unit refers to it: placed in the low 2 GiB */
} DatRec;

static DatRec *dats;
static size_t ndat;
static Fn **fns;
static size_t nfn;
static uint32_t *fnfile;   /* each function's dbgfile: its number in the context's dfile + 1, or 0 */
static uint32_t curfile;   /* the parser's last dbgfile, as fnfile has it */
static Typ *typs;     /* a copy of QBE's typ[] (parse() frees its own at the end of the unit) */
static int ntyps;

static void *
xrealloc(void *p, size_t n)
{
	p = realloc(p, n ? n : 1);
	if (!p)
		fail("out of memory");
	return p;
}

/* a global's name as the IL spells it, without the quotes of $"..." (and their escapes) */
static char *
symname(char *s)
{
	char *r, *q;
	size_t n;

	n = strlen(s);
	if (s[0] != '"')
		return strdup(s);
	r = q = xrealloc(0, n);
	for (s++; *s && *s != '"'; s++) {
		if (*s == '\\' && s[1])
			s++;
		*q++ = *s;
	}
	*q = 0;
	return r;
}

static void
datput(DatRec *d, const void *p, size_t n)
{
	if (d->n + n > d->cap) {
		d->cap = (d->n + n) * 2 + 16;
		d->b = xrealloc(d->b, d->cap);
	}
	if (p)
		memcpy(d->b + d->n, p, n);
	else
		memset(d->b + d->n, 0, n);
	d->n += n;
}

/* the bytes of a GAS string literal "..." */
static void
datstr(DatRec *d, char *s)
{
	unsigned char c;
	int n, v;

	for (s++; *s && *s != '"'; s++) {
		c = *s;
		if (c == '\\') {
			s++;
			switch (*s) {
			case 'n': c = '\n'; break;
			case 't': c = '\t'; break;
			case 'r': c = '\r'; break;
			case 'b': c = '\b'; break;
			case 'f': c = '\f'; break;
			case 'v': c = '\v'; break;
			case 'x':
				for (v = 0, n = 0; n < 2 && isxdigit((unsigned char)s[1]); n++, s++)
					v = v*16 + (isdigit((unsigned char)s[1]) ? s[1]-'0' : (tolower((unsigned char)s[1])-'a'+10));
				c = v;
				break;
			default:
				if (*s >= '0' && *s <= '7') {
					for (v = 0, n = 0; n < 3 && *s >= '0' && *s <= '7'; n++, s++)
						v = v*8 + (*s - '0');
					s--;
					c = v;
				} else
					c = *s;
			}
		}
		datput(d, &c, 1);
	}
}

static void
ondata(Dat *d)
{
	DatRec *r;
	uint64_t v;
	size_t w;

	if (d->type == DStart) {
		dats = xrealloc(dats, (ndat+1) * sizeof dats[0]);
		r = &dats[ndat++];
		memset(r, 0, sizeof *r);
		r->name = symname(d->name);
		r->lnk = *d->lnk;
		return;
	}
	r = &dats[ndat-1];
	switch (d->type) {
	case DEnd:
		return;
	case DZ:
		datput(r, 0, d->u.num);
		return;
	case DB: w = 1; break;
	case DH: w = 2; break;
	case DW: w = 4; break;
	case DL: w = 8; break;
	default: fail("unknown data item");
	}
	if (d->isstr) {
		if (w != 1)
			fail("$%s: a string in a data item wider than b", r->name);
		datstr(r, d->u.str);
	} else if (d->isref) {
		/* a narrower one is the address truncated (R_X86_64_32 and the like): written at link, if it fits */
		r->rel = xrealloc(r->rel, (r->nrel+1) * sizeof r->rel[0]);
		r->rel[r->nrel++] = (Rel){r->n, symname(d->u.ref.name), d->u.ref.off, (int)w};
		datput(r, 0, w);
	} else {
		v = d->u.num;   /* floats are stored through the same union: their bits */
		datput(r, &v, w);   /* little endian */
	}
}

/* keep typ[0..max] (types refer only to earlier ones) */
static void
keeptyp(int max)
{
	Typ *t;
	int n;

	if (max < ntyps)
		return;
	typs = xrealloc(typs, (max+1) * sizeof typs[0]);
	for (n = ntyps; n <= max; n++) {
		t = &typs[n];
		*t = typ[n];
		t->name = strdup(typ[n].name);
		if (typ[n].nunion) {
			t->fields = xrealloc(0, typ[n].nunion * sizeof typ[n].fields[0]);
			memcpy(t->fields, typ[n].fields, typ[n].nunion * sizeof typ[n].fields[0]);
		} else
			t->fields = 0;
	}
	ntyps = max + 1;
}

static void
onfunc(Fn *fn)
{
	Blk *b;
	Ins *i;
	int max, n;

	max = fn->retty;
	for (b = fn->start; b; b = b->link)
		for (i = b->ins; i < &b->ins[b->nins]; i++)
			for (n = 0; n < 2; n++)
				if (rtype(i->arg[n]) == RType && (int)i->arg[n].val > max)
					max = i->arg[n].val;
	keeptyp(max);
	fns = xrealloc(fns, (nfn+1) * sizeof fns[0]);
	fnfile = xrealloc(fnfile, (nfn+1) * sizeof fnfile[0]);
	fnfile[nfn] = curfile;
	fns[nfn++] = fn;   /* QBE's function pools are not freed until the unit is done */
}

/* `dbgfile "NAME"`: the source file of the functions after it, for their line numbers (only when the context
   registers its code with a debugger) */
static void
ondbgfile(char *f)
{
	QbeMir *q = adding;
	size_t n;

	curfile = 0;
	if (!q || !q->gdb)
		return;
	size_t l = strlen(f);
	char *nm = l >= 2 && f[0] == '"' && f[l - 1] == '"' ? strndup(f + 1, l - 2) : strdup(f);   /* (QBE keeps the quotes) */
	f = nm;
	for (n = 0; n < q->ndfile && strcmp(q->dfile[n], f) != 0; n++)
		;
	if (n == q->ndfile) {
		q->dfile = xrealloc(q->dfile, (n + 1) * sizeof *q->dfile);
		q->dfile[q->ndfile++] = nm;
	} else
		free(nm);
	curfile = (uint32_t)n + 1;
}

/* ---- the C ABI class of an aggregate (qbemir-<arch>.c: on x86-64, QBE's amd64/sysv.c) ---- */
static void
typclass(AClass *a, int ty)
{
	if (ty < 0 || ty >= ntyps)
		fail("unknown aggregate type %d", ty);
	qarch_typclass(a, typs, &typs[ty]);
}

/* the class of aggregate type ty, for qbesljit.c (its parser's types are gone by then: this file keeps them) */
void
qmsl_typclass(int ty, int *inmem, int *ncls, int cls[QARCH_MAXCLS], int off[QARCH_MAXCLS], uint64_t *size,
              uint64_t *align)
{
	AClass a;
	typclass(&a, ty);
	*inmem = a.inmem;
	*ncls = a.ncls;
	for (int n = 0; n < QARCH_MAXCLS; n++) {
		cls[n] = a.cls[n];
		off[n] = a.off[n];
	}
	*size = a.size;
	*align = a.align;
}

/* MIR's block case for an aggregate argument (MIR_T_UNDEF: its parts as scalar arguments); gp and fp count the
   argument registers used so far */
static MIR_type_t
blktype(AClass *a, int *gp, int *fp, int va)
{
	return qarch_blktype(a, gp, fp, va);
}

/* the memory type of an aggregate's part of class k, and its type as a scalar argument */
static MIR_type_t partmem(int k) { return k == Kw ? MIR_T_I32 : k == Ks ? MIR_T_F : k == Kd ? MIR_T_D : MIR_T_I64; }

/* ---- the module being written ---- */
static MIR_context_t ctx;
/* tls: -1, or a thread-local symbol: its offset in the block (the unit's own datum, no item), TLS_IMPORT (another
   unit's: item is the import resolved to its offset) */
typedef struct Sym1 { char *name; MIR_item_t item; Fn *fn; int pbframe; int64_t tls; struct Sym1 *next; } Sym1;   /* pbframe: fn calls pbframesym */
#define TLS_IMPORT (-2)
static Sym1 *symtab[1024];
static int nproto;

static unsigned
shash(const char *s)
{
	unsigned h = 2166136261u;
	for (; *s; s++)
		h = (h ^ (unsigned char)*s) * 16777619u;
	return h % (sizeof symtab / sizeof symtab[0]);
}

static Sym1 *
symfind(const char *name)
{
	for (Sym1 *s = symtab[shash(name)]; s; s = s->next)
		if (strcmp(s->name, name) == 0)
			return s;
	return 0;
}

static void
symset(const char *name, MIR_item_t item)
{
	Sym1 *s = symfind(name);
	unsigned h;

	if (!s) {
		s = xrealloc(0, sizeof *s);
		s->name = strdup(name);
		s->fn = 0;
		s->pbframe = 0;
		s->tls = -1;
		h = shash(name);
		s->next = symtab[h];
		symtab[h] = s;
	}
	s->item = item;
}

static void
symclear(void)
{
	Sym1 *s, *t;
	for (size_t n = 0; n < sizeof symtab / sizeof symtab[0]; n++) {
		for (s = symtab[n]; s; s = t) {
			t = s->next;
			free(s->name);
			free(s);
		}
		symtab[n] = 0;
	}
}

/* tiering: the unit of the function being made again for MIR (its symbols are its unit's, by address) */
static struct TUnit *tierunit;

static int
tsymcmp(const void *a, const void *b)
{
	return strcmp(((const struct TSym *)a)->name, ((const struct TSym *)b)->name);
}

/* the item of a global: a definition of the unit (its forward), or an import */
static MIR_item_t
itemof(const char *name)
{
	Sym1 *s = symfind(name);
	MIR_item_t it;

	char *pre;

	if (s && s->tls != -1)
		fail("$%s is thread-local data, referred to without thread", name);
	if (s)
		return s->item;
	if (tierunit) {   /* tiering: a symbol of the function's unit, by its address there */
		struct TSym k = {(char *)name, 0, 0, 0}, *t = bsearch(&k, tierunit->sym, tierunit->nsym, sizeof k, tsymcmp);
		if (t && t->tls >= 0)
			fail("$%s is thread-local data, referred to without thread", name);
		if (t) {
			char nm[64];
			void *a = t->item ? t->item->addr : t->addr;
			snprintf(nm, sizeof nm, MEM_PREFIX "%jx", (uintmax_t)(uintptr_t)a);
			it = MIR_new_import(ctx, nm);
			symset(name, it);
			return it;
		}
	}
	pre = xrealloc(0, strlen(IMPORT_PREFIX) + strlen(name) + 1);
	strcpy(pre, IMPORT_PREFIX);
	strcat(pre, name);
	it = MIR_new_import(ctx, pre);
	free(pre);
	symset(name, it);
	return it;
}

/* the item a direct call of a global goes to: itemof's, except in a tier-up for a function of the unit that is tiered
   already, whose call goes to its MIR code and not through its stub. Only the call: the function's address is its
   stub's whoever takes it (pointers to it compare equal, in code of either tier). */
static MIR_item_t
callitemof(const char *name)
{
	MIR_item_t it = itemof(name);
	struct TSym k = {(char *)name, 0, 0, 0}, *t;
	char key[80], nm[64];
	void *a, *code = 0;
	Sym1 *s;

	if (!tierunit || !adding || !(t = bsearch(&k, tierunit->sym, tierunit->nsym, sizeof k, tsymcmp)))
		return it;
	a = t->item ? t->item->addr : t->addr;
	for (size_t n = 0; n < adding->ntier && !code; n++)
		if (adding->tier[n].entry == a)
			code = adding->tier[n].code;
	if (!code)
		return it;
	snprintf(key, sizeof key, "\1call %jx", (uintmax_t)(uintptr_t)code);   /* (no symbol's name) */
	if ((s = symfind(key)))
		return s->item;
	snprintf(nm, sizeof nm, MEM_PREFIX "%jx", (uintmax_t)(uintptr_t)code);
	it = MIR_new_import(ctx, nm);
	symset(key, it);
	return it;
}

/* ---- the function being written ---- */
static Fn *fn;
static MIR_item_t fitem;
static MIR_reg_t *treg;
static MIR_insn_t *blbl;
static MIR_insn_t anchor;
static MIR_reg_t scratch;
static int nreg;
static Ref *cxaddr, *cxexp;   /* cmpxchg0's address and expected value, by the pair's temporary */
static MIR_reg_t tlsb;        /* this thread's block of thread-local data, asked for on entry (see "thread-local data") */
static uint32_t fnline;       /* the function's dbgfile (fnfile) when its dbgloc lines become marks, else 0 */

/* the function's exception tables (see "exceptions"): ehkind 1 for the C++ tables (ehtype, ehpad, ehunwind, ...), 2 for
   a cleanup landing pad (eh.lp); the pads by index (padof: by block id, -1), each with its dispatch label; the call
   sites; ehp and ehs, the exception and the selector the pads read; ehflag, this thread's eh_has */
static int ehkind;
static Blk *curblk;
static Blk **pads;
static int npads, *padof;
static MIR_insn_t *padin;
typedef struct { MIR_item_t proto; MIR_insn_t chk, cont; int pad; } Site;
static Site *sites;
static size_t nsites;
static MIR_reg_t ehp, ehs, ehflag;
static int ehshared;   /* the test of this thread's eh_has, and each pad's dispatch shared (see "exceptions") */

static MIR_type_t
kty(int k)
{
	return k == Ks ? MIR_T_F : k == Kd ? MIR_T_D : MIR_T_I64;
}

/* a register's name: c, then n in decimal (snprintf was a fifth of making a register) */
static const char *
regname(char *b, char c, unsigned n)
{
	char d[16];
	int k = 0, j = 1;

	do
		d[k++] = '0' + n % 10;
	while (n /= 10);
	b[0] = c;
	while (k)
		b[j++] = d[--k];
	b[j] = 0;
	return b;
}

static MIR_reg_t
newreg(MIR_type_t t)
{
	char nm[32];
	return MIR_new_func_reg(ctx, fitem->u.func, t, regname(nm, 'x', ++nreg));
}

static MIR_reg_t
tmpreg(int t)
{
	char nm[32];

	if (t < Tmp0)
		fail("@%s: register %d in the IL", fn->name, t);
	if (!treg[t]) {
		treg[t] = MIR_new_func_reg(ctx, fitem->u.func, kty(fn->tmp[t].cls), regname(nm, 'q', t));
	}
	return treg[t];
}

static void
emit_(MIR_insn_code_t c, size_t n, MIR_op_t *ops)
{
	MIR_append_insn(ctx, fitem, MIR_new_insn_arr(ctx, c, n, ops));
}
#define EMIT(c, ...) do { MIR_op_t ops_[] = {__VA_ARGS__}; emit_(c, sizeof ops_ / sizeof ops_[0], ops_); } while (0)

/* an allocation made once on entry (call results, the cast slot) */
static MIR_reg_t
entryalloc(uint64_t size, uint64_t align)
{
	MIR_reg_t r = newreg(MIR_T_I64);
	int64_t sz = (int64_t)((size + 15) & -16);

	if (align > 16)
		sz += align;
	MIR_insert_insn_before(ctx, fitem, anchor,
		MIR_new_insn(ctx, MIR_ALLOCA, MIR_new_reg_op(ctx, r), MIR_new_int_op(ctx, sz)));
	if (align > 16) {   /* MIR's alloca gives 16 */
		MIR_insert_insn_before(ctx, fitem, anchor, MIR_new_insn(ctx, MIR_ADD, MIR_new_reg_op(ctx, r),
			MIR_new_reg_op(ctx, r), MIR_new_int_op(ctx, (int64_t)align - 1)));
		MIR_insert_insn_before(ctx, fitem, anchor, MIR_new_insn(ctx, MIR_AND, MIR_new_reg_op(ctx, r),
			MIR_new_reg_op(ctx, r), MIR_new_int_op(ctx, -(int64_t)align)));
	}
	return r;
}

static MIR_op_t RG(MIR_reg_t r) { return MIR_new_reg_op(ctx, r); }
static MIR_op_t IM(int64_t v) { return MIR_new_int_op(ctx, v); }
static MIR_op_t MM(MIR_type_t t, int64_t disp, MIR_reg_t base) { return MIR_new_mem_op(ctx, t, disp, base, 0, 1); }

static MIR_insn_code_t
movk(int k)
{
	return k == Ks ? MIR_FMOV : k == Kd ? MIR_DMOV : MIR_MOV;
}

static MIR_insn_code_t
movt(MIR_type_t t)
{
	return t == MIR_T_F ? MIR_FMOV : t == MIR_T_D ? MIR_DMOV : MIR_MOV;
}

static Con *
conof(Ref r)
{
	return &fn->con[r.val];
}

/* a thread-local symbol (`thread $x`, or `extern thread`: the same here) as the IL spells it: the unit's own (tls, its
   offset), or an import of another unit's offset made on its first use */
static Sym1 *
tlslook(const char *raw, const char *fname)
{
	char *nm = symname((char *)raw), *pre;
	Sym1 *s = symfind(nm);

	if (!s && tierunit) {   /* tiering: thread-local data of the function's unit, at its offset in the block */
		struct TSym k = {nm, 0, 0, 0}, *t = bsearch(&k, tierunit->sym, tierunit->nsym, sizeof k, tsymcmp);
		if (t && t->tls >= 0) {
			symset(nm, 0);
			s = symfind(nm);
			s->tls = t->tls;
		}
	}
	if (!s) {
		pre = xrealloc(0, strlen(TLSOFF_PREFIX) + strlen(nm) + 1);
		strcpy(pre, TLSOFF_PREFIX);
		strcat(pre, nm);
		symset(nm, MIR_new_import(ctx, pre));
		free(pre);
		s = symfind(nm);
		s->tls = TLS_IMPORT;
	} else if (s->tls == -1)
		fail("@%s: $%s is referred to as thread-local data, and is not", fname, nm);
	free(nm);
	return s;
}

static Sym1 *
tlssym(Con *c)
{
	Sym1 *s = tlslook(str(c->sym.id), fn->name);
	if (!tlsb)
		fail("@%s: thread-local data without the block", fn->name);
	return s;
}

static MIR_reg_t
symaddr(Con *c)
{
	MIR_reg_t r;
	char *nm;

	if (c->sym.type & SThr) {   /* the block plus the offset */
		Sym1 *s = tlssym(c);
		r = newreg(MIR_T_I64);
		if (s->tls >= 0)
			EMIT(MIR_ADD, RG(r), RG(tlsb), IM(s->tls + c->bits.i));
		else {
			EMIT(MIR_MOV, RG(r), MIR_new_ref_op(ctx, s->item));
			EMIT(MIR_ADD, RG(r), RG(r), RG(tlsb));
			if (c->bits.i)
				EMIT(MIR_ADD, RG(r), RG(r), IM(c->bits.i));
		}
		return r;
	}
	nm = symname(str(c->sym.id));
	r = newreg(MIR_T_I64);
	EMIT(MIR_MOV, RG(r), MIR_new_ref_op(ctx, itemof(nm)));
	free(nm);
	if (c->bits.i)
		EMIT(MIR_ADD, RG(r), RG(r), IM(c->bits.i));
	return r;
}

/* an operand of class k */
static MIR_op_t
opnd(Ref r, int k)
{
	Con *c;
	union { int64_t i; double d; float s; uint32_t w; } u;

	switch (rtype(r)) {
	case RTmp:
		return RG(tmpreg(r.val));
	case RCon:
		c = conof(r);
		if (c->type == CAddr)
			return RG(symaddr(c));
		if (c->type == CUndef)
			return k == Ks ? MIR_new_float_op(ctx, 0) : k == Kd ? MIR_new_double_op(ctx, 0) : IM(0);
		if (k == Ks) {
			if (c->flt == 1)
				return MIR_new_float_op(ctx, c->bits.s);
			if (c->flt == 2)
				return MIR_new_float_op(ctx, (float)c->bits.d);
			u.w = (uint32_t)c->bits.i;
			return MIR_new_float_op(ctx, u.s);
		}
		if (k == Kd) {
			if (c->flt == 2)
				return MIR_new_double_op(ctx, c->bits.d);
			if (c->flt == 1)
				return MIR_new_double_op(ctx, c->bits.s);
			u.i = c->bits.i;
			return MIR_new_double_op(ctx, u.d);
		}
		return IM(c->bits.i);
	default:
		fail("@%s: unexpected operand kind %d", fn->name, rtype(r));
	}
}

/* a register holding an address */
static MIR_reg_t
addrreg(Ref r)
{
	MIR_reg_t t;
	if (rtype(r) == RTmp)
		return tmpreg(r.val);
	if (rtype(r) == RCon && conof(r)->type == CAddr)
		return symaddr(conof(r));
	t = newreg(MIR_T_I64);
	EMIT(MIR_MOV, RG(t), opnd(r, Kl));
	return t;
}

static MIR_op_t
memat(MIR_type_t t, Ref r)
{
	Con *c;
	if (rtype(r) == RCon) {
		c = conof(r);
		if (c->type == CBits) {   /* in a register: MIR's GVN fails on a memory operand without a base */
			MIR_reg_t b = newreg(MIR_T_I64);
			EMIT(MIR_MOV, RG(b), IM(c->bits.i));
			return MM(t, 0, b);
		}
		if (c->type == CAddr) {
			Con c1 = *c;
			int64_t off = c1.bits.i;
			Sym1 *s;
			if ((c->sym.type & SThr) && (s = tlssym(c))->tls >= 0)   /* the unit's own: a displacement from the block */
				return MM(t, s->tls + off, tlsb);
			c1.bits.i = 0;
			return MM(t, off, symaddr(&c1));
		}
	}
	return MM(t, 0, addrreg(r));
}

static void
copybytes(MIR_reg_t dst, MIR_reg_t src, uint64_t n)
{
	static const struct { int w; MIR_type_t t; } chunk[] = {{8, MIR_T_I64}, {4, MIR_T_U32}, {2, MIR_T_U16}, {1, MIR_T_U8}};
	MIR_reg_t tmp[64];
	int64_t off[64];
	MIR_type_t ty[64];
	int nt = 0;
	uint64_t o = 0;

	if (n > 64) {
		MIR_var_t args[3] = {{MIR_T_P, "d", 0}, {MIR_T_P, "s", 0}, {MIR_T_I64, "n", 0}};
		MIR_type_t rt = MIR_T_P;
		char nm[32];
		MIR_reg_t res = newreg(MIR_T_I64);
		snprintf(nm, sizeof nm, "qp.%d", ++nproto);
		MIR_item_t p = MIR_new_proto_arr(ctx, nm, 1, &rt, 3, args);
		EMIT(MIR_CALL, MIR_new_ref_op(ctx, p), MIR_new_ref_op(ctx, itemof("memmove")), RG(res), RG(dst), RG(src),
		     IM((int64_t)n));
		return;
	}
	/* every load before the first store: the regions may overlap */
	for (int c = 0; c < 4; c++)
		for (; n - o >= (uint64_t)chunk[c].w; o += chunk[c].w) {
			tmp[nt] = newreg(MIR_T_I64);
			off[nt] = o;
			ty[nt] = chunk[c].t;
			EMIT(MIR_MOV, RG(tmp[nt]), MM(ty[nt], o, src));
			nt++;
		}
	for (int k = 0; k < nt; k++)
		EMIT(MIR_MOV, MM(ty[k], off[k], dst), RG(tmp[k]));
}

/* the unit's prototypes, by signature: a call that is not a call site of the exception tables (see "exceptions") shares
   one with every other call of its signature (a prototype is an item of the module, each with a hash table of its own
   in MIR, about 2,400 instructions to make) */
typedef struct PSig {
	struct PSig *next;
	MIR_item_t item;
	int vararg;
	size_t nres, nargs;
	MIR_type_t res[QARCH_MAXCLS];
	MIR_var_t args[];
} PSig;
static PSig *psigs[512];

static unsigned
psighash(int vararg, size_t nres, MIR_type_t *res, size_t nargs, MIR_var_t *args)
{
	uint64_t h = (uint64_t)vararg * 31 + nres * 7 + nargs;
	for (size_t n = 0; n < nres; n++)
		h = (h ^ res[n]) * 0x100000001b3ull;
	for (size_t n = 0; n < nargs; n++)
		h = (h ^ args[n].type ^ (uint64_t)args[n].size << 8 ^ (uint64_t)(unsigned char)args[n].name[0] << 40)
		    * 0x100000001b3ull;
	return (unsigned)(h ^ h >> 32) % (sizeof psigs / sizeof psigs[0]);
}

static MIR_item_t
newproto(int vararg, size_t nres, MIR_type_t *res, size_t nargs, MIR_var_t *args)
{
	char nm[32];
	snprintf(nm, sizeof nm, "qp.%d", ++nproto);
	if (vararg)
		return MIR_new_vararg_proto_arr(ctx, nm, nres, res, nargs, args);
	return MIR_new_proto_arr(ctx, nm, nres, res, nargs, args);
}

static MIR_item_t
proto(int vararg, size_t nres, MIR_type_t *res, size_t nargs, MIR_var_t *args)
{
	unsigned h = psighash(vararg, nres, res, nargs, args);
	PSig *p;
	size_t n;

	for (p = psigs[h]; p; p = p->next) {
		if (p->vararg != vararg || p->nres != nres || p->nargs != nargs)
			continue;
		for (n = 0; n < nres && p->res[n] == res[n]; n++)
			;
		if (n < nres)
			continue;
		for (n = 0; n < nargs; n++)
			if (p->args[n].type != args[n].type || p->args[n].size != args[n].size
			|| strcmp(p->args[n].name, args[n].name) != 0)
				break;
		if (n == nargs)
			return p->item;
	}
	if (nres > 2)
		return newproto(vararg, nres, res, nargs, args);
	p = xrealloc(0, sizeof *p + nargs * sizeof p->args[0]);
	p->item = newproto(vararg, nres, res, nargs, args);
	p->vararg = vararg;
	p->nres = nres;
	p->nargs = nargs;
	if (nres)
		memcpy(p->res, res, nres * sizeof res[0]);
	if (nargs)
		memcpy(p->args, args, nargs * sizeof args[0]);   /* the names are string literals */
	p->next = psigs[h];
	psigs[h] = p;
	return p->item;
}

static void
psigclear(void)
{
	for (size_t n = 0; n < sizeof psigs / sizeof psigs[0]; n++)
		while (psigs[n]) {
			PSig *p = psigs[n];
			psigs[n] = p->next;
			free(p);
		}
}

/* a call of a run-time helper: res (or 0) = name(a, b[, c]) */
static void
helpercall(const char *name, int k, MIR_reg_t res, int nargs, MIR_op_t *argv)
{
	MIR_var_t args[3] = {{MIR_T_P, "a", 0}, {k == Kw ? MIR_T_I32 : MIR_T_I64, "b", 0}, {k == Kw ? MIR_T_I32 : MIR_T_I64, "c", 0}};
	MIR_type_t rt = k == Kw ? MIR_T_I32 : MIR_T_I64;
	MIR_op_t ops[6];
	MIR_item_t p = proto(0, 1, &rt, nargs, args);
	int n = 0;

	ops[n++] = MIR_new_ref_op(ctx, p);
	ops[n++] = MIR_new_ref_op(ctx, itemof(name));
	ops[n++] = RG(res);
	for (int a = 0; a < nargs; a++)
		ops[n++] = argv[a];
	emit_(MIR_CALL, n, ops);
}

static MIR_type_t
argty(int op, int k)
{
	switch (op) {
	case Oargsb: case Oparsb: return MIR_T_I8;
	case Oargub: case Oparub: return MIR_T_U8;
	case Oargsh: case Oparsh: return MIR_T_I16;
	case Oarguh: case Oparuh: return MIR_T_U16;
	}
	return k == Kw ? MIR_T_I32 : k == Kl ? MIR_T_I64 : k == Ks ? MIR_T_F : MIR_T_D;
}

/* the results of a function that returns no aggregate: their number (rt, at most 1); -1 for an aggregate */
static int
fnres(Fn *f, MIR_type_t *rt)
{
	static const MIR_type_t r[] = {MIR_T_I32, MIR_T_I64, MIR_T_F, MIR_T_D, MIR_T_I8, MIR_T_U8, MIR_T_I16, MIR_T_U16};

	if (f->retty >= 0)
		return -1;
	for (Blk *b = f->start; b; b = b->link)   /* the first return (the IL's returns of a function agree) */
		if (isret(b->jmp.type) && b->jmp.type != Jret0 && b->jmp.type != Jretc) {
			rt[0] = r[b->jmp.type - Jretw];
			return 1;
		}
	return 0;
}

/* a function of the unit called by name: MIR binds the call to it (and may inline it), so the call's results follow
   the definition, whatever the IL's call says (QBE lets a call take a value its callee does not return) */
static Fn *
calleefn(Ref r, int *pbframe)
{
	Con *c;
	Sym1 *s;
	char *nm;

	*pbframe = 0;
	if (rtype(r) != RCon || (c = conof(r))->type != CAddr || c->bits.i || (c->sym.type & SThr))
		return 0;
	nm = symname(str(c->sym.id));
	s = symfind(nm);
	free(nm);
	if (s && s->fn)
		*pbframe = s->pbframe;
	return s ? s->fn : 0;
}

/* Path B's helpers that read the frame of the function that calls them (see pbframenames) */
static int
pbframesym(const char *s)
{
	return strncmp(s, "__pathb_", 8) == 0
	    && (strcmp(s + 8, "retaddr") == 0 || strcmp(s + 8, "frameaddr") == 0 || strcmp(s + 8, "sp") == 0);
}

/* a function that calls one: MIR's link must not inline it into its callers, whose frame the helper would read */
static int
pbframefn(Fn *f)
{
	for (Blk *b = f->start; b; b = b->link)
		for (Ins *i = b->ins; i < &b->ins[b->nins]; i++)
			if (i->op == Ocall && rtype(i->arg[0]) == RCon) {
				Con *c = &f->con[i->arg[0].val];
				if (c->type == CAddr && !c->bits.i && pbframesym(str(c->sym.id)))
					return 1;
			}
	return 0;
}

/* a function with exception tables (ehsetup's kinds) */
static int
fnhaseh(Fn *f)
{
	return (f->ehtab && (f->nehpad || f->ehnoexc || f->nehspec)) || f->eh_lp;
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

#include "qbeprof.c"   /* the profile's part in a tier-up: inlining (one translation unit with this file) */

/* the call site of a call of curblk, as QBE's emitter makes it (emit.c ehcsbegin): *entry when the LSDA lists it (a
   call it does not list makes the personality call std::terminate); the landing pad's index, or -1 for none */
static int
callsite(Ins *i, int *entry)
{
	*entry = 0;
	if (ehkind == 2) {
		*entry = curblk != fn->eh_lp;
		return *entry ? 0 : -1;
	}
	if (ehkind != 1 || nothrowcall(i))
		return -1;
	switch (curblk->ehmode) {
	case EhPad:
		*entry = 1;
		return padof[curblk->ehlp->id];
	case EhTerm:
		return -1;
	default:
		*entry = !fn->ehnoexc;
		return -1;
	}
}

static void
call(Ins *i, Ins *a0, Ins *a1)
{
	MIR_type_t rt[QARCH_MAXCLS];
	MIR_var_t *vars;
	MIR_op_t *ops;
	MIR_reg_t res[QARCH_MAXCLS], buf = 0;
	MIR_op_t env;
	AClass ac, rc;   /* an aggregate argument's class, the aggregate result's */
	Ins *a;
	int nres = 0, nvar = 0, nop = 0, vararg = 0, gp = 0, fp = 0, aggr = 0, inmem = 0, cn, filled = 0, hasenv = 0;
	Fn *cf;
	int cfpb;

	if (devsplit(i, a0, a1))   /* an indirect call with a likely target: twice, under a test (qbeprof.c) */
		return;
	cf = calleefn(i->arg[0], &cfpb);
	InlCopy *inl = cf ? 0 : inlcallee(i, a0, a1);   /* a tier-up's copy of the callee, to inline (qbeprof.c) */
	if (inl)
		cf = inl->fn;
	vars = xrealloc(0, (QARCH_MAXCLS * (a1 - a0) + 2) * sizeof vars[0]);   /* (an aggregate may be parts) */
	ops = xrealloc(0, (QARCH_MAXCLS * (a1 - a0) + 2 + 2 + QARCH_MAXCLS) * sizeof ops[0]);
	nop = 2;   /* the proto and the callee go first */
	if (rtype(i->arg[1]) == RType) {
		aggr = 1;
		typclass(&rc, i->arg[1].val);
		inmem = rc.inmem;
		buf = entryalloc(rc.size + 16, rc.align);
		if (inmem) {
			vars[nvar++] = (MIR_var_t){MIR_T_RBLK, "r", rc.size};
			ops[nop++] = MIR_new_mem_op(ctx, MIR_T_RBLK, rc.size, buf, 0, 1);
			gp++;
		} else
			for (int n = 0; n < rc.ncls; n++) {
				rt[nres] = kty(rc.cls[n]);
				res[nres] = newreg(rt[nres]);
				ops[nop++] = RG(res[nres]);
				nres++;
			}
	} else if (cf && (cn = fnres(cf, rt)) >= 0) {
		if (cn && !req(i->to, R) && kty(i->cls) == (rt[0] == MIR_T_F ? MIR_T_F : rt[0] == MIR_T_D ? MIR_T_D : MIR_T_I64)) {
			ops[nop++] = RG(tmpreg(i->to.val));
			filled = 1;
		} else if (cn)
			ops[nop++] = RG(newreg(rt[0] == MIR_T_F || rt[0] == MIR_T_D ? rt[0] : MIR_T_I64));
		nres = cn;
	} else if (!req(i->to, R)) {
		rt[0] = argty(Oarg, i->cls);
		ops[nop++] = RG(tmpreg(i->to.val));
		nres = 1;
		filled = 1;
	}
	for (a = a0; a < a1; a++) {
		MIR_type_t t;
		switch (a->op) {
		case Oargv:
			vararg = 1;
			continue;
		case Oarge:   /* to this thread's env cell, just before the call (see "thread-local data") */
			env = opnd(a->arg[0], Kl);
			hasenv = 1;
			continue;
		case Oargc:
			typclass(&ac, a->arg[0].val);
			t = blktype(&ac, &gp, &fp, vararg);
			if (t == MIR_T_UNDEF) {   /* its parts, as scalars */
				MIR_reg_t at = addrreg(a->arg[1]);
				for (int n = 0; n < ac.ncls; n++) {
					MIR_type_t pt = partmem(ac.cls[n]);
					if (!vararg)
						vars[nvar++] = (MIR_var_t){pt, "a", 0};
					ops[nop++] = MM(pt, ac.off[n], at);
				}
				continue;
			}
			if (!vararg)
				vars[nvar++] = (MIR_var_t){t, "a", ac.size};
			ops[nop++] = MIR_new_mem_op(ctx, t, ac.size, addrreg(a->arg[1]), 0, 1);
			continue;
		default:
			t = argty(a->op, a->cls);
			if (t == MIR_T_F || t == MIR_T_D)
				fp++;
			else
				gp++;
			if (!vararg)
				vars[nvar++] = (MIR_var_t){t, "a", 0};
			ops[nop++] = opnd(a->arg[0], a->cls);
		}
	}
	int entry, pad = callsite(i, &entry);
	/* a call site's prototype is its own: the code hook reports its call by it */
	ops[0] = MIR_new_ref_op(ctx, (entry ? newproto : proto)(vararg, nres, rt, nvar, vars));
	if (rtype(i->arg[0]) == RCon && conof(i->arg[0])->type == CAddr && conof(i->arg[0])->bits.i == 0
	&& !(conof(i->arg[0])->sym.type & SThr)) {
		char *s = symname(str(conof(i->arg[0])->sym.id));
		ops[1] = MIR_new_ref_op(ctx, callitemof(s));
		free(s);
	} else
		ops[1] = opnd(i->arg[0], Kl);
	Site *st = 0;
	if (inl && !entry)
		ops[1] = inluse(inl);
	else {
		inl = 0;
		if (devname)   /* the direct side of a split indirect call */
			ops[1] = MIR_new_ref_op(ctx, callitemof(devname));
	}
	if (entry) {
		sites = xrealloc(sites, (nsites + 1) * sizeof *sites);
		st = &sites[nsites++];
		memset(st, 0, sizeof *st);
		st->pad = pad;
		st->proto = ops[0].u.ref;
	}
	/* not inlined by MIR's link (a direct call of a small function may be): a call site's callee would leave its LSDA,
	   and a callee with exception tables its own pads; a callee of a frame helper (pbframefn) would read this frame */
	if ((entry || (cf && (fnhaseh(cf) || cfpb))) && ops[1].mode == MIR_OP_REF) {
		MIR_reg_t fr = newreg(MIR_T_I64);
		EMIT(MIR_MOV, RG(fr), ops[1]);
		ops[1] = RG(fr);
	}
	if (hasenv) {
		MIR_reg_t cell = newreg(MIR_T_I64);
		EMIT(MIR_MOV, RG(cell), MM(MIR_T_I64, 0, tlsb));
		EMIT(MIR_MOV, MM(MIR_T_I64, 0, cell), env);
	}
	emit_(inl ? MIR_INLAY : MIR_CALL, nop, ops);
	if (st) {
		if (pad >= 0) {   /* an exception landed (rare): to the pad's dispatch, out of line */
			MIR_reg_t pr = newreg(MIR_T_I64);
			if (!padin[pad])
				padin[pad] = MIR_new_label(ctx);
			if (ehshared) {   /* this thread's */
				EMIT(MIR_MOV, RG(pr), MM(MIR_T_I64, 0, ehflag));
				EMIT(MIR_BT, MIR_new_label_op(ctx, padin[pad]), RG(pr));
			} else {   /* any thread's: this call's own block takes this thread's, if any */
				st->chk = MIR_new_label(ctx);
				st->cont = MIR_new_label(ctx);
				EMIT(MIR_MOV, RG(pr), MIR_new_ref_op(ctx, itemof("qbemir.eh.pending")));
				EMIT(MIR_MOV, RG(pr), MM(MIR_T_I64, 0, pr));
				EMIT(MIR_BT, MIR_new_label_op(ctx, st->chk), RG(pr));
				MIR_append_insn(ctx, fitem, st->cont);
			}
		}
	}
	if (!aggr && !filled && !req(i->to, R))   /* a value the callee does not return: undefined in QBE, 0 here */
		EMIT(movk(i->cls), RG(tmpreg(i->to.val)), i->cls == Ks ? MIR_new_float_op(ctx, 0) : i->cls == Kd ? MIR_new_double_op(ctx, 0) : IM(0));
	if (aggr) {
		for (int n = 0; n < nres; n++)
			EMIT(movt(rt[n]), MM(partmem(rc.cls[n]), rc.off[n], buf), RG(res[n]));
		if (!req(i->to, R))
			EMIT(MIR_MOV, RG(tmpreg(i->to.val)), RG(buf));
	}
	free(vars);
	free(ops);
}

static const MIR_insn_code_t cmpi[2][10] = {
	{MIR_EQS, MIR_NES, MIR_GES, MIR_GTS, MIR_LES, MIR_LTS, MIR_UGES, MIR_UGTS, MIR_ULES, MIR_ULTS},
	{MIR_EQ, MIR_NE, MIR_GE, MIR_GT, MIR_LE, MIR_LT, MIR_UGE, MIR_UGT, MIR_ULE, MIR_ULT},
};
static const MIR_insn_code_t cmpf[2][6] = {
	{MIR_FEQ, MIR_FGE, MIR_FGT, MIR_FLE, MIR_FLT, MIR_FNE},
	{MIR_DEQ, MIR_DGE, MIR_DGT, MIR_DLE, MIR_DLT, MIR_DNE},
};

/* a binary operation: [w, l, s, d] */
static void
bin(Ins *i, int w, int l, int s, int d)
{
	int c = i->cls == Kw ? w : i->cls == Kl ? l : i->cls == Ks ? s : d;
	int k1 = (i->op == Osar || i->op == Oshr || i->op == Oshl) ? Kw : i->cls;
	if (c < 0)
		fail("@%s: %s of class %c", fn->name, optab[i->op].name, "wlsd"[i->cls]);
	EMIT((MIR_insn_code_t)c, RG(tmpreg(i->to.val)), opnd(i->arg[0], i->cls), opnd(i->arg[1], k1));
}

/* float (k = Ks or Kd) to unsigned 64-bit */
static void
ftou64(MIR_reg_t to, MIR_op_t x, int k)
{
	MIR_insn_t big = MIR_new_label(ctx), end = MIR_new_label(ctx);
	MIR_reg_t f = newreg(kty(k)), t = newreg(kty(k));
	int s = k == Ks;

	EMIT(s ? MIR_FMOV : MIR_DMOV, RG(f), x);
	EMIT(s ? MIR_FBGE : MIR_DBGE, MIR_new_label_op(ctx, big), RG(f),
	     s ? MIR_new_float_op(ctx, 9223372036854775808.0f) : MIR_new_double_op(ctx, 9223372036854775808.0));
	EMIT(s ? MIR_F2I : MIR_D2I, RG(to), RG(f));
	EMIT(MIR_JMP, MIR_new_label_op(ctx, end));
	MIR_append_insn(ctx, fitem, big);
	EMIT(s ? MIR_FSUB : MIR_DSUB, RG(t), RG(f),
	     s ? MIR_new_float_op(ctx, 9223372036854775808.0f) : MIR_new_double_op(ctx, 9223372036854775808.0));
	EMIT(s ? MIR_F2I : MIR_D2I, RG(to), RG(t));
	EMIT(MIR_XOR, RG(to), RG(to), IM(INT64_MIN));
	MIR_append_insn(ctx, fitem, end);
}

static void
instr(Ins *i)
{
	MIR_reg_t to = 0;
	int k = i->cls, ka;

	if (rtype(i->to) == RTmp)
		to = tmpreg(i->to.val);
	switch (i->op) {
	case Oadd: bin(i, MIR_ADDS, MIR_ADD, MIR_FADD, MIR_DADD); return;
	case Osub: bin(i, MIR_SUBS, MIR_SUB, MIR_FSUB, MIR_DSUB); return;
	case Omul: bin(i, MIR_MULS, MIR_MUL, MIR_FMUL, MIR_DMUL); return;
	case Odiv: bin(i, MIR_DIVS, MIR_DIV, MIR_FDIV, MIR_DDIV); return;
	case Orem: bin(i, MIR_MODS, MIR_MOD, -1, -1); return;
	case Oudiv: bin(i, MIR_UDIVS, MIR_UDIV, -1, -1); return;
	case Ourem: bin(i, MIR_UMODS, MIR_UMOD, -1, -1); return;
	case Oand: bin(i, MIR_ANDS, MIR_AND, -1, -1); return;
	case Oor: bin(i, MIR_ORS, MIR_OR, -1, -1); return;
	case Oxor: bin(i, MIR_XORS, MIR_XOR, -1, -1); return;
	case Osar: bin(i, MIR_RSHS, MIR_RSH, -1, -1); return;
	case Oshr: bin(i, MIR_URSHS, MIR_URSH, -1, -1); return;
	case Oshl: bin(i, MIR_LSHS, MIR_LSH, -1, -1); return;
	case Oneg:
		EMIT(k == Kw ? MIR_NEGS : k == Kl ? MIR_NEG : k == Ks ? MIR_FNEG : MIR_DNEG, RG(to), opnd(i->arg[0], k));
		return;
	case Ocopy:
		EMIT(movk(k), RG(to), opnd(i->arg[0], k));
		return;
	case Oloadsb: EMIT(MIR_MOV, RG(to), memat(MIR_T_I8, i->arg[0])); return;
	case Oloadub: EMIT(MIR_MOV, RG(to), memat(MIR_T_U8, i->arg[0])); return;
	case Oloadsh: EMIT(MIR_MOV, RG(to), memat(MIR_T_I16, i->arg[0])); return;
	case Oloaduh: EMIT(MIR_MOV, RG(to), memat(MIR_T_U16, i->arg[0])); return;
	case Oloadsw: EMIT(MIR_MOV, RG(to), memat(MIR_T_I32, i->arg[0])); return;
	case Oloaduw: EMIT(MIR_MOV, RG(to), memat(MIR_T_U32, i->arg[0])); return;
	case Oload:
		EMIT(movk(k), RG(to), memat(k == Kw ? MIR_T_I32 : kty(k), i->arg[0]));
		return;
	case Ostoreb: EMIT(MIR_MOV, memat(MIR_T_U8, i->arg[1]), opnd(i->arg[0], Kw)); return;
	case Ostoreh: EMIT(MIR_MOV, memat(MIR_T_U16, i->arg[1]), opnd(i->arg[0], Kw)); return;
	case Ostorew: EMIT(MIR_MOV, memat(MIR_T_U32, i->arg[1]), opnd(i->arg[0], Kw)); return;
	case Ostorel: EMIT(MIR_MOV, memat(MIR_T_I64, i->arg[1]), opnd(i->arg[0], Kl)); return;
	case Ostores: EMIT(MIR_FMOV, memat(MIR_T_F, i->arg[1]), opnd(i->arg[0], Ks)); return;
	case Ostored: EMIT(MIR_DMOV, memat(MIR_T_D, i->arg[1]), opnd(i->arg[0], Kd)); return;
	case Oextsb: EMIT(MIR_EXT8, RG(to), opnd(i->arg[0], Kw)); return;
	case Oextub: EMIT(MIR_UEXT8, RG(to), opnd(i->arg[0], Kw)); return;
	case Oextsh: EMIT(MIR_EXT16, RG(to), opnd(i->arg[0], Kw)); return;
	case Oextuh: EMIT(MIR_UEXT16, RG(to), opnd(i->arg[0], Kw)); return;
	case Oextsw: EMIT(MIR_EXT32, RG(to), opnd(i->arg[0], Kw)); return;
	case Oextuw: EMIT(MIR_UEXT32, RG(to), opnd(i->arg[0], Kw)); return;
	case Oexts: EMIT(MIR_F2D, RG(to), opnd(i->arg[0], Ks)); return;
	case Otruncd: EMIT(MIR_D2F, RG(to), opnd(i->arg[0], Kd)); return;
	case Ostosi: EMIT(MIR_F2I, RG(to), opnd(i->arg[0], Ks)); return;
	case Odtosi: EMIT(MIR_D2I, RG(to), opnd(i->arg[0], Kd)); return;
	case Ostoui:
	case Odtoui:
		ka = i->op == Ostoui ? Ks : Kd;
		if (k == Kw)   /* below 2^32: the signed conversion's lower half */
			EMIT(ka == Ks ? MIR_F2I : MIR_D2I, RG(to), opnd(i->arg[0], ka));
		else
			ftou64(to, opnd(i->arg[0], ka), ka);
		return;
	case Oswtof:
	case Ouwtof: {
		MIR_reg_t t = newreg(MIR_T_I64);
		EMIT(i->op == Oswtof ? MIR_EXT32 : MIR_UEXT32, RG(t), opnd(i->arg[0], Kw));
		EMIT(k == Ks ? MIR_I2F : MIR_I2D, RG(to), RG(t));
		return;
	}
	case Osltof: EMIT(k == Ks ? MIR_I2F : MIR_I2D, RG(to), opnd(i->arg[0], Kl)); return;
	case Oultof: EMIT(k == Ks ? MIR_UI2F : MIR_UI2D, RG(to), opnd(i->arg[0], Kl)); return;
	case Ocast: {
		static const int from[4] = {[Kw] = Ks, [Kl] = Kd, [Ks] = Kw, [Kd] = Kl};
		static const MIR_type_t mt[4] = {[Kw] = MIR_T_I32, [Kl] = MIR_T_I64, [Ks] = MIR_T_F, [Kd] = MIR_T_D};
		if (!scratch)
			scratch = entryalloc(16, 16);
		EMIT(movk(from[k]), MM(mt[from[k]], 0, scratch), opnd(i->arg[0], from[k]));
		EMIT(movk(k), RG(to), MM(mt[k], 0, scratch));
		return;
	}
	case Oalloc4: case Oalloc8: case Oalloc16:
		EMIT(MIR_ALLOCA, RG(to), opnd(i->arg[0], Kl));
		return;
	case Ovastart:
		EMIT(MIR_VA_START, RG(addrreg(i->arg[0])));
		return;
	case Ovaarg: {
		MIR_reg_t p = newreg(MIR_T_I64);
		MIR_type_t t = k == Kw ? MIR_T_I32 : kty(k);
		EMIT(MIR_VA_ARG, RG(p), RG(addrreg(i->arg[0])), MM(t, 0, 0));
		EMIT(movk(k), RG(to), MM(t, 0, p));
		return;
	}
	case Oxadd: {
		MIR_op_t a[2] = {RG(addrreg(i->arg[0])), opnd(i->arg[1], k)};
		helpercall(k == Kw ? "qbemir.xadd.w" : "qbemir.xadd.l", k, to, 2, a);
		return;
	}
	case Ocmpxchg0:
		if (rtype(i->to) != RTmp)
			fail("@%s: cmpxchg0 without a pair", fn->name);
		cxaddr[i->to.val] = i->arg[0];
		cxexp[i->to.val] = i->arg[1];
		return;
	case Ocmpxchg1: {
		Ref p = i->arg[0];
		if (rtype(p) != RTmp || req(cxaddr[p.val], R))
			fail("@%s: cmpxchg1 without its cmpxchg0", fn->name);
		MIR_op_t a[3] = {RG(addrreg(cxaddr[p.val])), opnd(cxexp[p.val], k), opnd(i->arg[1], k)};
		helpercall(k == Kw ? "qbemir.cas.w" : "qbemir.cas.l", k, to, 3, a);
		return;
	}
	case Odbgloc:   /* a line's mark, for a debugger's line table (see "debuggers"); nothing otherwise */
		if (fnline && i->arg[0].val > 0)
			MIR_append_insn(ctx, fitem, MIR_new_mark_insn(ctx, (uint64_t)fnline << 32 | (uint32_t)i->arg[0].val));
		return;
	case Onop:
		return;
	case Oehptr:
	case Oehsel:
		/* (a landing pad's: what its dispatch took, see "exceptions") */
		if (!ehkind)
			fail("@%s: ehptr or ehsel without exception tables", fn->name);
		EMIT(MIR_MOV, RG(to), RG(i->op == Oehptr ? ehp : ehs));
		return;
	}
	if (i->op >= Ocmpw && i->op <= Ocmpl1) {
		int l = i->op >= Ocmpl, c = i->op - (l ? Ocmpl : Ocmpw);
		ka = l ? Kl : Kw;
		EMIT(cmpi[l][c], RG(to), opnd(i->arg[0], ka), opnd(i->arg[1], ka));
		return;
	}
	if (i->op >= Ocmps && i->op <= Ocmpd1) {
		int d = i->op >= Ocmpd, c = i->op - (d ? Ocmpd : Ocmps);
		ka = d ? Kd : Ks;
		if (c < 6) {
			EMIT(cmpf[d][c], RG(to), opnd(i->arg[0], ka), opnd(i->arg[1], ka));
			return;
		}
		/* co (ordered) and cuo: x == x && y == y, and its negation */
		MIR_reg_t a = newreg(MIR_T_I64), b = newreg(MIR_T_I64);
		MIR_op_t x = opnd(i->arg[0], ka), y = opnd(i->arg[1], ka);
		EMIT(cmpf[d][0], RG(a), x, x);
		EMIT(cmpf[d][0], RG(b), y, y);
		EMIT(MIR_AND, RG(to), RG(a), RG(b));
		if (c == 7)
			EMIT(MIR_XOR, RG(to), RG(to), IM(1));
		return;
	}
	fail("@%s: instruction %s is not supported", fn->name, optab[i->op].name);
}

/* the staging copies of the phis of S for an edge from b */
static void
phicopies(Blk *b, Blk *s)
{
	for (Phi *p = s->phi; p; p = p->link)
		EMIT(movk(p->cls), RG((MIR_reg_t)p->visit), opnd(phiarg(p, b), p->cls));
}

static void
retaggr(Ref r)
{
	AClass ac;
	MIR_reg_t src = addrreg(r);
	MIR_op_t ops[QARCH_MAXCLS];
	int n;

	typclass(&ac, fn->retty);
	if (ac.inmem) {
		copybytes(MIR_reg(ctx, "ret.addr", fitem->u.func), src, ac.size);
		emit_(MIR_RET, 0, ops);
		return;
	}
	for (n = 0; n < ac.ncls; n++) {
		MIR_type_t t = kty(ac.cls[n]);
		MIR_reg_t v = newreg(t);
		EMIT(movt(t), RG(v), MM(partmem(ac.cls[n]), ac.off[n], src));
		ops[n] = RG(v);
	}
	emit_(MIR_RET, n, ops);
}

static void
jump(Blk *b)
{
	MIR_op_t op;
	int k;

	/* staging copies for every successor (each once) */
	if (b->s1)
		phicopies(b, b->s1);
	if (b->s2 && b->s2 != b->s1)
		phicopies(b, b->s2);
	for (uint n = 0; n < b->ntab; n++)
		phicopies(b, b->tab[n]);
	switch (b->jmp.type) {
	case Jjmp:
		EMIT(MIR_JMP, MIR_new_label_op(ctx, blbl[b->s1->id]));
		return;
	case Jjnz:
		EMIT(MIR_BTS, MIR_new_label_op(ctx, blbl[b->s1->id]), opnd(b->jmp.arg, Kw));
		EMIT(MIR_JMP, MIR_new_label_op(ctx, blbl[b->s2->id]));
		return;
	case Jjtab: {
		MIR_reg_t x = newreg(MIR_T_I64);
		MIR_op_t *ops = xrealloc(0, (b->ntab + 1) * sizeof ops[0]);
		k = rtype(b->jmp.arg) == RTmp ? fn->tmp[b->jmp.arg.val].cls : Kl;
		EMIT(k == Kw ? MIR_UEXT32 : MIR_MOV, RG(x), opnd(b->jmp.arg, k == Kw ? Kw : Kl));
		EMIT(MIR_UBGE, MIR_new_label_op(ctx, blbl[b->s1->id]), RG(x), IM(b->ntab));
		ops[0] = RG(x);
		for (uint n = 0; n < b->ntab; n++)
			ops[n+1] = MIR_new_label_op(ctx, blbl[b->tab[n]->id]);
		emit_(MIR_SWITCH, b->ntab + 1, ops);
		free(ops);
		return;
	}
	case Jhlt: {
		MIR_item_t p = proto(0, 0, 0, 0, 0);
		EMIT(MIR_CALL, MIR_new_ref_op(ctx, p), MIR_new_ref_op(ctx, itemof("abort")));
		return;
	}
	case Jret0:
		emit_(MIR_RET, 0, &op);
		return;
	case Jretc:
		retaggr(b->jmp.arg);
		return;
	default:
		if (isret(b->jmp.type)) {
			static const int rk[] = {Kw, Kl, Ks, Kd, Kw, Kw, Kw, Kw};
			op = opnd(b->jmp.arg, rk[b->jmp.type - Jretw]);
			emit_(MIR_RET, 1, &op);
			return;
		}
		fail("@%s: jump %d is not supported", fn->name, b->jmp.type);
	}
}

/* the function's exception tables (see "exceptions"): which kind, its pads */
static void
ehsetup(Fn *f)
{
	ehkind = 0;
	npads = 0;
	nsites = 0;
	padof = xrealloc(padof, f->nblk * sizeof *padof);
	for (uint n = 0; n < f->nblk; n++)
		padof[n] = -1;
	if (f->ehtab && (f->nehpad || f->ehnoexc || f->nehspec)) {
		ehkind = 1;
		if (!gxxpers && !(gxxpers = (Pers)dlsym(RTLD_DEFAULT, "__gxx_personality_v0")))
			fail("@%s: exception tables need libstdc++'s __gxx_personality_v0 in the process", fn->name);
		pads = xrealloc(pads, (f->nehpad + 1) * sizeof *pads);
		for (uint k = 0; k < f->nehpad; k++) {
			pads[npads] = f->ehpads[k];
			padof[f->ehpads[k]->id] = npads++;
		}
	} else if (f->eh_lp) {
		ehkind = 2;
		if (!gccpers && !(gccpers = (Pers)dlsym(RTLD_DEFAULT, "__gcc_personality_v0")))
			fail("@%s: a landing pad needs libgcc's __gcc_personality_v0 in the process", fn->name);
		pads = xrealloc(pads, sizeof *pads);
		pads[0] = f->eh_lp;
		padof[f->eh_lp->id] = 0;
		npads = 1;
	}
	if (!ehkind)
		return;
	ehp = newreg(MIR_T_I64);
	ehs = newreg(MIR_T_I64);
	ehflag = newreg(MIR_T_I64);
	padin = xrealloc(padin, (npads + 1) * sizeof *padin);
	for (int k = 0; k < npads; k++)
		padin[k] = 0;
}

/* after the blocks: each call's own test target (take this thread's exception, if it is one, then to the pad's
   dispatch), and each pad's dispatch (the exception, when not taken yet, and the selector, then the pad) */
static void
ehdispatch(void)
{
	MIR_type_t rt = MIR_T_I64;

	for (size_t n = 0; n < nsites; n++) {
		Site *st = &sites[n];
		if (!st->chk)
			continue;
		MIR_append_insn(ctx, fitem, st->chk);
		EMIT(MIR_CALL, MIR_new_ref_op(ctx, proto(0, 1, &rt, 0, 0)), MIR_new_ref_op(ctx, itemof("qbemir.eh.take")), RG(ehp));
		EMIT(MIR_BF, MIR_new_label_op(ctx, st->cont), RG(ehp));
		EMIT(MIR_JMP, MIR_new_label_op(ctx, padin[st->pad]));
	}
	for (int k = 0; k < npads; k++) {
		if (!padin[k])
			continue;
		MIR_append_insn(ctx, fitem, padin[k]);
		if (ehshared)
			EMIT(MIR_CALL, MIR_new_ref_op(ctx, proto(0, 1, &rt, 0, 0)), MIR_new_ref_op(ctx, itemof("qbemir.eh.take")), RG(ehp));
		EMIT(MIR_CALL, MIR_new_ref_op(ctx, proto(0, 1, &rt, 0, 0)), MIR_new_ref_op(ctx, itemof("qbemir.eh.sel")), RG(ehs));
		EMIT(MIR_JMP, MIR_new_label_op(ctx, blbl[pads[k]->id]));
	}
}

/* the static parts of the LSDA of f, a function with C++ exception tables, for its pads[0..npads) (QBE's emit.c
   ehtabend): padact[k] is 1 + the offset of pad k's action chain, 0 for none (a cleanup); the action table, the
   specification lists (after the types), whether the LSDA has a types table and its count of type ids (+1). Shared
   with qbesljit.c. */
void
qmsl_ehacts(Fn *f, Blk **pads, int npads, int *padact, unsigned char **acts, size_t *nacts, unsigned char **specs,
            size_t *nspecs, int *types, int *nty)
{
	Bytes act = {0}, spec = {0};
	size_t **specoff;
	int anyspec = f->nehspec != 0;
	/* the specification lists after the types' base: the function's at 0, then each pad's own */
	specoff = calloc(npads + 1, sizeof *specoff);
	if (f->nehspec) {
		for (uint t = 0; t < f->nehspec; t++)
			buleb(&spec, (uint64_t)f->ehspec[t]);
		buleb(&spec, 0);
	}
	for (int k = 0; k < npads; k++) {
		Blk *lp = pads[k];
		anyspec |= lp->nehspecs != 0;
		specoff[k] = calloc(lp->nehspecs + 1, sizeof **specoff);
		for (uint j = 0; j < lp->nehspecs; j++) {
			specoff[k][j] = spec.n;
			for (uint t = 0; t < lp->ehspecs[j].n; t++)
				buleb(&spec, (uint64_t)lp->ehspecs[j].ids[t]);
			buleb(&spec, 0);
		}
	}
	/* the action chains: the clauses (type ids, or a filter: the negative of its list's offset, less 1), the
	   function's filter when the pad has no list of its own, then the cleanup; each record's next is 1 when
	   another follows */
	for (int k = 0; k < npads; k++) {
		Blk *lp = pads[k];
		int nrec, rec = 0;
		if (!lp->nehact && !(lp->nehspecs || f->nehspec))
			continue;
		padact[k] = (int)act.n + 1;
		nrec = (int)lp->nehact + (lp->nehspecs == 0 && f->nehspec ? 1 : 0) + (lp->ehclean ? 1 : 0);
		for (uint t = 0; t < lp->nehact; t++) {
			if (lp->ehact[t] < 0)
				bsleb(&act, -(int64_t)specoff[k][-lp->ehact[t] - 1] - 1);
			else
				bsleb(&act, lp->ehact[t]);
			bsleb(&act, ++rec < nrec ? 1 : 0);
		}
		if (lp->nehspecs == 0 && f->nehspec) {
			bsleb(&act, -1);
			bsleb(&act, ++rec < nrec ? 1 : 0);
		}
		if (lp->ehclean) {
			bsleb(&act, 0);
			bsleb(&act, 0);
		}
	}
	for (int k = 0; k < npads; k++)
		free(specoff[k]);
	free(specoff);
	*types = f->nehty > 1 || anyspec;
	*nty = f->nehty > 1 ? (int)f->nehty : 1;
	*acts = act.b;
	*nacts = act.n;
	*specs = spec.b;
	*nspecs = spec.n;
}

/* the function's EhInfo, for codehook: the call sites' labels as lref data, and the LSDA's static parts (QBE's emit.c
   ehtabend: the action chains, the typeinfos, the specification lists) */
static void
ehrecord(Fn *f)
{
	EhInfo *e;

	if (!ehkind)
		return;
	e = calloc(1, sizeof *e);
	if (!e)
		fail("out of memory");
	e->func = fitem;
	e->kind = ehkind;
	e->site = xrealloc(0, (nsites + 1) * sizeof *e->site);
	for (size_t n = 0; n < nsites; n++) {
		e->site[n].proto = sites[n].proto;
		e->site[n].pad = sites[n].pad;
	}
	e->nsite = nsites;
	e->padact = calloc(npads + 1, sizeof *e->padact);
	if (ehkind == 1) {
		qmsl_ehacts(f, pads, npads, e->padact, &e->act, &e->nact, &e->spec, &e->nspec, &e->types, &e->nty);
		e->ty = calloc((size_t)e->nty + 1, sizeof *e->ty);
		for (int t = 1; t < e->nty; t++)
			if (f->ehty[t]) {
				char *s = symname(f->ehty[t]);
				e->ty[t] = MIR_new_ref_data(ctx, NULL, itemof(s), 0);
				free(s);
			}
	}
	EhInfo **slot = ehslot(adding, fitem);
	e->next = *slot;
	*slot = e;
}

/* the blocks to translate: those reached from the start, through jumps and the landing pads of call sites. A block
   nothing reaches (a pad no call unwinds to) is left out: MIR's SSA construction fails on a block with no
   predecessor that uses a variable */
static char *
reachable(Fn *f)
{
	char *r = calloc(f->nblk + 1, 1);
	Blk **st = xrealloc(0, (f->nblk + 1) * sizeof *st), *b;
	int n = 0, entry, pad;

	if (!r)
		fail("out of memory");
	st[n++] = f->start;
	r[f->start->id] = 1;
#define PUSH(x) do { Blk *x_ = (x); if (x_ && !r[x_->id]) { r[x_->id] = 1; st[n++] = x_; } } while (0)
	while (n) {
		b = st[--n];
		PUSH(b->s1);
		PUSH(b->s2);
		for (uint t = 0; t < b->ntab; t++)
			PUSH(b->tab[t]);
		curblk = b;
		for (Ins *i = b->ins; i < &b->ins[b->nins]; i++)
			if (i->op == Ocall && (pad = callsite(i, &entry)) >= 0 && entry)
				PUSH(pads[pad]);
	}
#undef PUSH
	free(st);
	return r;
}

/* whether a function needs this thread's block: a thread-local symbol among its constants, an env parameter or
   argument */
static int
needtls(Fn *f)
{
	for (int n = 0; n < f->ncon; n++)
		if (f->con[n].type == CAddr && (f->con[n].sym.type & SThr))
			return 1;
	for (Blk *b = f->start; b; b = b->link)
		for (Ins *i = b->ins; i < &b->ins[b->nins]; i++)
			if (i->op == Opare || i->op == Oarge)
				return 1;
	return 0;
}

/* whether r is a thread-local symbol (this thread's block is needed to make its address) */
static int
thrref(Fn *f, Ref r)
{
	return rtype(r) == RCon && f->con[r.val].type == CAddr && (f->con[r.val].sym.type & SThr);
}

/* where a function asks for this thread's block (qbemir.tls.base): the nearest common dominator of the blocks that use
   it, moved out of loops, so that a path that does not touch thread-local data does not pay the call. 0: nowhere;
   f->start: on entry (an env parameter is read there, before any other IL code can run). The uses: a thread-local
   symbol among an instruction's arguments, a jump's, or a successor's phi argument from the block (its copy is made
   at the end of the block), and a call with an env argument. Loops are natural loops (a back edge to a block that
   dominates its source); an edge that goes back in depth-first order to a block that does not dominate its source (an
   irreducible loop) puts the call on entry. */
static Blk *
tlswhere(Fn *f, const char *reach)
{
	int nb = f->nblk, nuse = 0, nrpo = 0, n, changed;
	Blk **byid, *b, *d;

	if (!needtls(f))
		return 0;
	for (b = f->start; b; b = b->link)
		for (Ins *i = b->ins; i < &b->ins[b->nins]; i++)
			if (i->op == Opare)
				return f->start;
	byid = xrealloc(0, (nb + 1) * sizeof *byid);
	int *use = calloc(nb + 1, sizeof *use), *rpo = xrealloc(0, (nb + 1) * sizeof *rpo),
	    *ord = xrealloc(0, (nb + 1) * sizeof *ord), *idom = xrealloc(0, (nb + 1) * sizeof *idom),
	    *nsucc = calloc(nb + 1, sizeof *nsucc), **succ = calloc(nb + 1, sizeof *succ), *st = xrealloc(0, (nb + 1) * sizeof *st),
	    *sti = calloc(nb + 1, sizeof *sti), *npred = calloc(nb + 1, sizeof *npred), **pred = calloc(nb + 1, sizeof *pred),
	    *inloop = calloc(nb + 1, sizeof *inloop);
	if (!use || !nsucc || !succ || !sti || !npred || !pred || !inloop)
		fail("out of memory");
	for (n = 0; n <= nb; n++)
		ord[n] = idom[n] = -1;
	/* the edges (reachable's: jumps, a jump table's, a call's landing pad) and the uses */
	for (b = f->start; b; b = b->link) {
		byid[b->id] = b;
		if (!reach[b->id])
			continue;
		Blk *s[2] = {b->s1, b->s2};
		int entry, pad;
#define EDGE(x) do { Blk *x_ = (x); if (x_) { succ[b->id] = xrealloc(succ[b->id], (nsucc[b->id] + 1) * sizeof **succ); \
		succ[b->id][nsucc[b->id]++] = x_->id; } } while (0)
		for (int k = 0; k < 2; k++) {
			EDGE(s[k]);
			if (s[k])
				for (Phi *p = s[k]->phi; p; p = p->link)
					for (uint a = 0; a < p->narg; a++)
						if (p->blk[a] == b && thrref(f, p->arg[a]))
							use[b->id] = 1;
		}
		for (uint t = 0; t < b->ntab; t++)
			EDGE(b->tab[t]);
		if (thrref(f, b->jmp.arg))
			use[b->id] = 1;
		curblk = b;
		for (Ins *i = b->ins; i < &b->ins[b->nins]; i++) {
			if (i->op == Oarge || thrref(f, i->arg[0]) || thrref(f, i->arg[1]))
				use[b->id] = 1;
			if (i->op == Ocall && (pad = callsite(i, &entry)) >= 0 && entry)
				EDGE(pads[pad]);
		}
#undef EDGE
		nuse += use[b->id];
	}
	d = 0;
	if (!nuse)   /* (in unreachable blocks only) */
		goto out;
	d = f->start;
	/* depth-first order from the entry (iterative), then dominators (Cooper, Harvey and Kennedy) in reverse postorder */
	n = 0;
	st[n++] = f->start->id;
	ord[f->start->id] = -2;   /* on the stack */
	while (n) {
		int v = st[n - 1];
		if (sti[v] < nsucc[v]) {
			int w = succ[v][sti[v]++];
			if (ord[w] == -1) {
				ord[w] = -2;
				st[n++] = w;
			}
			continue;
		}
		n--;
		rpo[nrpo++] = v;   /* postorder, reversed below */
	}
	for (int k = 0; k < nrpo / 2; k++) {
		int t = rpo[k];
		rpo[k] = rpo[nrpo - 1 - k];
		rpo[nrpo - 1 - k] = t;
	}
	for (int k = 0; k < nrpo; k++)
		ord[rpo[k]] = k;
	for (int k = 0; k < nrpo; k++)
		for (int e = 0; e < nsucc[rpo[k]]; e++) {
			int w = succ[rpo[k]][e];
			pred[w] = xrealloc(pred[w], (npred[w] + 1) * sizeof **pred);
			pred[w][npred[w]++] = rpo[k];
		}
	idom[f->start->id] = f->start->id;
	do {
		changed = 0;
		for (int k = 1; k < nrpo; k++) {
			int v = rpo[k], nd = -1;
			for (int e = 0; e < npred[v]; e++) {
				int p = pred[v][e];
				if (idom[p] < 0)
					continue;
				if (nd < 0) {
					nd = p;
					continue;
				}
				int x = p, y = nd;
				while (x != y) {
					while (ord[x] > ord[y])
						x = idom[x];
					while (ord[y] > ord[x])
						y = idom[y];
				}
				nd = x;
			}
			if (nd >= 0 && idom[v] != nd) {
				idom[v] = nd;
				changed = 1;
			}
		}
	} while (changed);
	/* the loops: for each back edge u -> h, the blocks that reach u without passing h */
	for (int k = 0; k < nrpo; k++) {
		int u = rpo[k];
		for (int e = 0; e < nsucc[u]; e++) {
			int h = succ[u][e], x, top;
			if (ord[h] > ord[u])
				continue;
			for (x = u; x != h && x != idom[x]; x = idom[x])
				;
			if (x != h)   /* irreducible: on entry */
				goto out;
			char *seen = calloc(nb + 1, 1);
			if (!seen)
				fail("out of memory");
			inloop[h] = seen[h] = 1;
			top = 0;
			if (!seen[u]) {
				seen[u] = 1;
				st[top++] = u;
			}
			while (top) {
				int v = st[--top];
				inloop[v] = 1;
				for (int p = 0; p < npred[v]; p++)
					if (!seen[pred[v][p]]) {
						seen[pred[v][p]] = 1;
						st[top++] = pred[v][p];
					}
			}
			free(seen);
		}
	}
	/* the nearest common dominator of the uses, then out of every loop it is in */
	int c = -1;
	for (int k = 0; k < nrpo; k++) {
		int v = rpo[k];
		if (!use[v])
			continue;
		if (c < 0) {
			c = v;
			continue;
		}
		int x = v, y = c;
		while (x != y) {
			while (ord[x] > ord[y])
				x = idom[x];
			while (ord[y] > ord[x])
				y = idom[y];
		}
		c = x;
	}
	while (inloop[c] && c != f->start->id)
		c = idom[c];
	d = byid[c];
out:
	for (n = 0; n <= nb; n++) {
		free(succ[n]);
		free(pred[n]);
	}
	free(byid); free(use); free(rpo); free(ord); free(idom); free(nsucc); free(succ); free(st); free(sti);
	free(npred); free(pred); free(inloop);
	return d;
}

/* the call of qbemir.tls.base into tlsb */
static void
tlscall(void)
{
	MIR_type_t rt = MIR_T_P;
	MIR_var_t arg = {MIR_T_P, "t", 0};
	EMIT(MIR_CALL, MIR_new_ref_op(ctx, proto(0, 1, &rt, 1, &arg)), MIR_new_ref_op(ctx, itemof("qbemir.tls.base")),
	     RG(tlsb), MIR_new_ref_op(ctx, itemof("qbemir.tls.desc")));
}

static MIR_item_t
function(Fn *f)
{
	MIR_type_t rt[QARCH_MAXCLS];
	MIR_var_t *vars;
	MIR_reg_t *parreg;
	AClass ac;
	Blk *b;
	Ins *i, *a0;
	char *name, nm[32];
	int nres = 0, nvar = 0, gp = 0, fp = 0, npar = 0;

	fn = f;
	name = symname(f->name);
	fnline = 0;
	for (size_t k = 0; k < nfn; k++)
		if (fns[k] == f)
			fnline = fnfile[k];
	if (inlmaking)   /* a tier-up's copy of a callee (qbeprof.c): only inlined, under a name of its own */
		name = inlname(name), fnline = 0;
	/* results: the first return found (the IL's returns of a function agree) */
	if (f->retty >= 0) {
		typclass(&ac, f->retty);
		if (!ac.inmem)
			for (int n = 0; n < ac.ncls; n++)
				rt[nres++] = kty(ac.cls[n]);
	} else
		nres = fnres(f, rt);
	for (i = f->start->ins; i < &f->start->ins[f->start->nins] && ispar(i->op); i++)
		npar++;
	vars = xrealloc(0, (2 * npar + 1) * sizeof vars[0]);
	char (*pname)[16] = xrealloc(0, (2 * npar + 1) * sizeof pname[0]);   /* a%d, and a%d.1 for an aggregate's part */
	char *parts = xrealloc(0, npar + 1);   /* by parameter: 0, or the aggregate's parts passed as scalars */
	if (f->retty >= 0 && ac.inmem) {
		vars[nvar++] = (MIR_var_t){MIR_T_RBLK, "ret.addr", ac.size};
		gp++;
	}
	for (i = f->start->ins; i < &f->start->ins[npar]; i++) {
		int np = (int)(i - f->start->ins);
		snprintf(pname[np], 16, "a%d", np);
		MIR_var_t v = {0, pname[np], 0};
		parts[np] = 0;
		if (i->op == Opare)   /* not a MIR parameter: read from this thread's env cell on entry */
			continue;
		if (i->op == Oparc) {
			AClass pc;
			typclass(&pc, i->arg[0].val);
			v.type = blktype(&pc, &gp, &fp, 0);
			v.size = pc.size;
			if (v.type == MIR_T_UNDEF) {   /* its parts, as scalars: a%d, a%d.1 */
				parts[np] = (char)pc.ncls;
				snprintf(pname[npar + np], 16, "a%d.1", np);
				for (int n = 0; n < pc.ncls; n++)
					vars[nvar++] = (MIR_var_t){partmem(pc.cls[n]), n ? pname[npar + np] : pname[np], 0};
				continue;
			}
		} else {
			v.type = argty(i->op, i->cls);
			if (v.type == MIR_T_F || v.type == MIR_T_D)
				fp++;
			else
				gp++;
		}
		vars[nvar++] = v;
	}
	fitem = f->vararg ? MIR_new_vararg_func_arr(ctx, name, nres, rt, nvar, vars)
	                  : MIR_new_func_arr(ctx, name, nres, rt, nvar, vars);
	treg = xrealloc(0, f->ntmp * sizeof treg[0]);
	memset(treg, 0, f->ntmp * sizeof treg[0]);
	cxaddr = xrealloc(0, f->ntmp * sizeof cxaddr[0]);
	cxexp = xrealloc(0, f->ntmp * sizeof cxexp[0]);
	for (int t = 0; t < f->ntmp; t++)
		cxaddr[t] = cxexp[t] = R;
	nreg = 0;
	scratch = 0;
	blbl = xrealloc(0, f->nblk * sizeof blbl[0]);
	ehsetup(f);
	char *reach = reachable(f);
	for (b = f->start; b; b = b->link) {
		blbl[b->id] = MIR_new_label(ctx);
		for (Phi *p = b->phi; p; p = p->link)
			p->visit = (int)newreg(kty(p->cls));
	}
	/* this thread's block of thread-local data, for the function's thread-local symbols and its env parameter or
	   arguments: asked for once, on entry or in the block tlswhere picks (see "thread-local data") */
	tlsb = 0;
	Blk *tlsat = tlswhere(f, reach);
	if (needtls(f))
		tlsb = newreg(MIR_T_I64);
	if (tlsat == f->start)
		tlscall();
	/* the parameters into their temporaries */
	parreg = 0;
	(void)parreg;
	for (i = f->start->ins; i < &f->start->ins[npar]; i++) {
		if (i->op == Opare) {
			MIR_reg_t cell = newreg(MIR_T_I64);
			EMIT(MIR_MOV, RG(cell), MM(MIR_T_I64, 0, tlsb));
			EMIT(MIR_MOV, RG(tmpreg(i->to.val)), MM(MIR_T_I64, 0, cell));
			continue;
		}
		int np = (int)(i - f->start->ins);
		if (parts[np]) {   /* the aggregate's parts into a buffer of its own, which the temporary points at */
			AClass pc;
			typclass(&pc, i->arg[0].val);
			MIR_reg_t buf = newreg(MIR_T_I64);
			EMIT(MIR_ALLOCA, RG(buf), IM((int64_t)((pc.size + 15) & -16)));   /* (16-aligned: parts are 16 bytes at most) */
			for (int n = 0; n < pc.ncls; n++) {
				MIR_reg_t a = MIR_reg(ctx, n ? pname[npar + np] : pname[np], fitem->u.func);
				EMIT(movt(partmem(pc.cls[n])), MM(pc.cls[n] == Kw ? MIR_T_U32 : partmem(pc.cls[n]), pc.off[n], buf), RG(a));
			}
			EMIT(MIR_MOV, RG(tmpreg(i->to.val)), RG(buf));
			continue;
		}
		MIR_reg_t a = MIR_reg(ctx, pname[np], fitem->u.func);
		EMIT(i->op == Opar ? movk(i->cls) : MIR_MOV, RG(tmpreg(i->to.val)), specarg(np, RG(a)));
	}
	specentry(f, nres, rt);   /* a tier-up's version for its arguments' values (qbeprof.c) */
	ehshared = 0;
	if (ehkind && npads) {   /* the calls with a landing pad: how to test after them */
		int min = qmsl_ehshared(), n = 0, entry;
		for (b = f->start; b && n < min; b = b->link) {
			if (!reach[b->id])
				continue;
			curblk = b;
			for (i = b->ins; i < &b->ins[b->nins]; i++)
				n += i->op == Ocall && callsite(i, &entry) >= 0;
		}
		ehshared = n >= min;
	}
	if (ehshared) {   /* the address of this thread's eh_has, for the test after each call with a pad */
		MIR_type_t rt = MIR_T_I64;
		EMIT(MIR_CALL, MIR_new_ref_op(ctx, proto(0, 1, &rt, 0, 0)), MIR_new_ref_op(ctx, itemof("qbemir.eh.flag")),
		     RG(ehflag));
	}
	anchor = MIR_new_label(ctx);
	MIR_append_insn(ctx, fitem, anchor);
	for (b = f->start; b; b = b->link) {
		if (!reach[b->id])
			continue;
		curblk = b;
		MIR_append_insn(ctx, fitem, blbl[b->id]);
		for (Phi *p = b->phi; p; p = p->link)
			EMIT(movk(p->cls), RG(tmpreg(p->to.val)), RG((MIR_reg_t)p->visit));
		if (tlsat && b == tlsat && b != f->start)
			tlscall();
		i = b->ins;
		if (b == f->start)
			i += npar;
		for (; i < &b->ins[b->nins]; i++) {
			if (isarg(i->op)) {
				for (a0 = i; i < &b->ins[b->nins] && i->op != Ocall; i++)
					;
				if (i == &b->ins[b->nins])
					fail("@%s: arguments without a call", name);
				call(i, a0, i);
				continue;
			}
			if (i->op == Ocall) {
				call(i, i, i);
				continue;
			}
			if (i->op == Oblit0) {
				if (i+1 == &b->ins[b->nins] || i[1].op != Oblit1)
					fail("@%s: blit0 without blit1", name);
				MIR_reg_t s = addrreg(i->arg[0]), d = addrreg(i->arg[1]);
				copybytes(d, s, rsval(i[1].arg[0]));
				i++;
				continue;
			}
			instr(i);
		}
		jump(b);
	}
	ehdispatch();
	MIR_finish_func(ctx);
	ehrecord(f);
	free(reach);
	(void)nm;
	free(vars);
	free(pname);
	free(parts);
	free(treg);
	free(cxaddr);
	free(cxexp);
	free(blbl);
	free(name);
	return fitem;
}

/* a datum aligned beyond what MIR gives its data: allocated here, reached through an import that resolve answers with
   its address (bigalloc, before anything refers to it); each pointer in it comes from an anonymous MIR ref data item,
   copied in when qbemir_link is done (bigfill) */
static int
isbig(DatRec *d)
{
	return (d->lnk.align > 16 || d->low) && !d->lnk.thread;
}

/* n bytes of fresh memory in the low 2 GiB, or MAP_FAILED. x86-64 Linux has MAP_32BIT; elsewhere (riscv64) try
   address hints from 256 MiB up and keep the first mapping the kernel places where it was asked to. */
static void *
lowmap(size_t n)
{
	int fl = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_32BIT
	return mmap(0, n, PROT_READ | PROT_WRITE, fl | MAP_32BIT, -1, 0);
#else
	for (uintptr_t h = (uintptr_t)1 << 28; h + n <= (uintptr_t)1 << 31; h += (uintptr_t)1 << 24) {
		void *p = mmap((void *)h, n, PROT_READ | PROT_WRITE, fl, -1, 0);
		if (p == MAP_FAILED)
			return p;
		if ((uintptr_t)p + n <= (uintptr_t)1 << 31)
			return p;
		munmap(p, n);
	}
	return MAP_FAILED;
#endif
}

/* memory in the low 2 GiB, for the data that narrow references reach (as a non-PIE program's data would be): pieces
   of 64 KiB or more, freed with the context */
static unsigned char *
lowalloc(QbeMir *q, DatRec *d, size_t al, size_t sz)
{
	struct LowMem *m = q->nlow ? &q->low[q->nlow - 1] : 0;
	size_t at = 0;

	if (m)
		at = (((uintptr_t)m->p + m->used + al - 1) & -(uintptr_t)al) - (uintptr_t)m->p;
	if (!m || at + sz > m->n) {
		size_t n = sz + al > 65536 ? (sz + al + 4095) & -(size_t)4096 : 65536;
		void *p = lowmap(n);
		if (p == MAP_FAILED)
			fail("$%s: no memory in the low 2 GiB", d->name);
		q->low = xrealloc(q->low, (q->nlow + 1) * sizeof *q->low);
		m = &q->low[q->nlow++];
		*m = (struct LowMem){p, n, 0};
		at = (((uintptr_t)p + al - 1) & -(uintptr_t)al) - (uintptr_t)p;
	}
	m->used = at + sz;
	return m->p + at;
}

static MIR_item_t
bigalloc(DatRec *d)
{
	QbeMir *q = adding;
	size_t al = (size_t)d->lnk.align, sz = (d->n + al - 1) / al * al;
	char nm[64];

	if (al & (al - 1))
		fail("$%s: alignment %zu is not a power of two", d->name, al);
	if (!sz)
		sz = al;
	if (d->low)
		d->big = lowalloc(q, d, al, sz);
	else {
		d->big = aligned_alloc(al, sz);
		if (!d->big)
			fail("$%s: out of memory", d->name);
		q->mem = xrealloc(q->mem, (q->nmem + 1) * sizeof *q->mem);
		q->mem[q->nmem++] = d->big;
	}
	memset(d->big, 0, sz);
	memcpy(d->big, d->b, d->n);
	if (q->cachedir) {   /* for the cache's image: the datum as it starts (the program may change it) */
		struct MemR *m;
		q->memr = xrealloc(q->memr, (q->nmemr + 1) * sizeof *q->memr);
		m = &q->memr[q->nmemr++];
		*m = (struct MemR){d->big, xrealloc(0, sz), sz, al, d->low};
		memcpy(m->init, d->big, sz);
	}
	snprintf(nm, sizeof nm, MEM_PREFIX "%jx", (uintmax_t)(uintptr_t)d->big);
	return MIR_new_import(ctx, nm);
}

/* a reference of datum d (rel r) to copy in after linking: to at, or into the data item in; tls, into the template */
static void
addpatch(DatRec *d, size_t r, unsigned char *at, MIR_item_t in, int tls)
{
	QbeMir *q = adding;
	struct Patch **pp = tls ? &q->tpat : &q->pat;
	size_t *np = tls ? &q->ntpat : &q->npat;
	Rel *x = &d->rel[r];
	char *what = 0;

	if (x->w < 8) {
		what = xrealloc(0, strlen(d->name) + strlen(x->sym) + 16);
		sprintf(what, "$%s (to $%s)", d->name, x->sym);
	}
	*pp = xrealloc(*pp, (*np + 1) * sizeof **pp);
	(*pp)[(*np)++] = (struct Patch){at, MIR_new_ref_data(ctx, NULL, itemof(x->sym), x->add), in, x->w, what};
}

static void
bigfill(DatRec *d)
{
	for (size_t r = 0; r < d->nrel; r++)
		addpatch(d, r, d->big + d->rel[r].off, 0, 0);
}

/* a reference copied into place after linking; a narrow one only when the address fits, as a linker checks
   R_X86_64_32 (unsigned) and R_X86_64_16 and _8 (either) */
static void
patchat(struct Patch *p, unsigned char *at)
{
	uint64_t v;
	int bits = 8 * p->w;

	memcpy(&v, p->ref->addr, 8);
	if (p->w < 8 && (v >> bits) != 0 && (p->w == 4 || (int64_t)v >> (bits - 1) != -1))
		fail("%s: a %d-byte reference to an address that does not fit (%#jx)", p->what, p->w, (uintmax_t)v);
	memcpy(at, &v, (size_t)p->w);   /* the low bytes: little endian */
}

static MIR_item_t
datum(DatRec *d)
{
	size_t at = 0;
	int first = 1;
	MIR_item_t it = 0, x, *narrow = 0;

	if (d->nrel == 0) {
		size_t z;
		for (z = 0; z < d->n && d->b[z] == 0; z++)
			;
		if (z == d->n)
			return MIR_new_bss(ctx, d->name, d->n ? d->n : 1);
	}
	/* every symbol the datum refers to is named first: an import item made between its pieces would end the section
	   MIR lays them out in (anonymous data items continue the named one before them only while nothing comes between) */
	for (size_t r = 0; r < d->nrel; r++)
		itemof(d->rel[r].sym);
	for (size_t r = 0; r <= d->nrel; r++) {
		size_t end = r < d->nrel ? d->rel[r].off : d->n;
		if (end > at) {
			x = MIR_new_data(ctx, first ? d->name : NULL, MIR_T_U8, end - at, d->b + at);
			if (first)
				it = x;
			first = 0;
		}
		if (r < d->nrel) {
			if (d->rel[r].w == 8)
				x = MIR_new_ref_data(ctx, first ? d->name : NULL, itemof(d->rel[r].sym), d->rel[r].add);
			else {   /* zeros until linked (patchat): the ref data items it is copied from come after the datum */
				x = MIR_new_data(ctx, first ? d->name : NULL, MIR_T_U8, (size_t)d->rel[r].w, d->b + end);
				narrow = xrealloc(narrow, d->nrel * sizeof *narrow);
				narrow[r] = x;
			}
			if (first)
				it = x;
			first = 0;
			at = end + (size_t)d->rel[r].w;
		}
	}
	if (first)   /* empty */
		it = MIR_new_bss(ctx, d->name, 1);
	for (size_t r = 0; narrow && r < d->nrel; r++)
		if (d->rel[r].w < 8)
			addpatch(d, r, 0, narrow[r], 0);
	free(narrow);
	return it;
}

/* a thread-local datum's place in the context's template (see "thread-local data"): its offset, at its alignment,
   and its bytes; the references in it are copied in after linking (tlsrefs) */
static void
tlsplace(QbeMir *q, DatRec *d)
{
	QTls *t = &q->tls;
	size_t al = d->lnk.align > 0 ? (size_t)d->lnk.align : 1, off, n = d->n ? d->n : 1;

	if (al & (al - 1))
		fail("$%s: alignment %zu is not a power of two", d->name, al);
	off = (t->size + al - 1) / al * al;
	t->tmpl = xrealloc(t->tmpl, off + n);
	memset(t->tmpl + t->size, 0, off + n - t->size);
	memcpy(t->tmpl + off, d->b, d->n);
	t->size = off + n;
	if (al > t->align)
		t->align = al;
	symset(d->name, 0);
	symfind(d->name)->tls = (int64_t)off;
	q->tsym = xrealloc(q->tsym, (q->ntsym + 1) * sizeof *q->tsym);
	q->tsym[q->ntsym++] = (struct TlsSym){strdup(d->name), off, d->lnk.export};
}

static void
tlsrefs(DatRec *d)
{
	size_t off = (size_t)symfind(d->name)->tls;
	for (size_t r = 0; r < d->nrel; r++)
		addpatch(d, r, (unsigned char *)(uintptr_t)(off + d->rel[r].off), 0, 1);
}

/* a thread-local symbol of the context by name: an exported one, or (exported 0) any, the last unit's first */
static struct TlsSym *
tlsfind(QbeMir *q, const char *name, int exported)
{
	for (size_t n = q->ntsym; n-- > 0;)
		if ((q->tsym[n].export || !exported) && strcmp(q->tsym[n].name, name) == 0)
			return &q->tsym[n];
	return 0;
}

static void
unitclear(void)
{
	for (size_t n = 0; n < ndat; n++) {
		free(dats[n].name);
		free(dats[n].b);
		for (size_t r = 0; r < dats[n].nrel; r++)
			free(dats[n].rel[r].sym);
		free(dats[n].rel);
	}
	free(dats);
	dats = 0;
	ndat = 0;
	free(fns);
	fns = 0;
	free(fnfile);
	fnfile = 0;
	curfile = 0;
	nfn = 0;
	for (int n = 0; n < ntyps; n++) {
		free(typs[n].name);
		free(typs[n].fields);
	}
	free(typs);
	typs = 0;
	ntyps = 0;
	symclear();
	psigclear();
	freeall();
}

QbeMir *
qbemir_new(int opt)
{
	QbeMir *q = calloc(1, sizeof *q);
	if (!q)
		return 0;
	q->ctx = MIR_init();
	if (!q->ctx) {
		free(q);
		return 0;
	}
	MIR_set_error_func(q->ctx, mirerr);
	q->opt = opt;
	q->tls.id = __atomic_fetch_add(&tlsids, 1, __ATOMIC_RELAXED);
	q->tls.size = q->tls.align = TLS_HEADER;
	q->tls.tmpl = calloc(1, TLS_HEADER);
	q->gdb = qbemir_gdb_wanted();
	q->tierup = getenv("QBEMIR_TIERUP") && *getenv("QBEMIR_TIERUP") ? atol(getenv("QBEMIR_TIERUP")) : TIERUP;
	if (q->tierup < 0)
		q->tierup = 0;
	q->tierbg = getenv("QBEMIR_TIERBG") && atoi(getenv("QBEMIR_TIERBG")) > 0;
	osrinit(q);
	q->tierinl = getenv("QBEMIR_TIERINLINE") && *getenv("QBEMIR_TIERINLINE") ? atoi(getenv("QBEMIR_TIERINLINE")) : TIERINLINE;
	if (q->tierinl < 0)
		q->tierinl = 0;
	q->tierdev = !(getenv("QBEMIR_TIERDEVIRT") && *getenv("QBEMIR_TIERDEVIRT")) || atoi(getenv("QBEMIR_TIERDEVIRT")) > 0;
	q->tierval = getenv("QBEMIR_TIERVALUES") && atoi(getenv("QBEMIR_TIERVALUES")) > 0;   /* (off by default: see the note) */
	if (getenv("QBEMIR_TIER") && strcmp(getenv("QBEMIR_TIER"), "sljit") == 0)
		qbemir_sljit(q, 1);
	return q;
}

int
qbemir_tierup(QbeMir *q, long count)
{
	if (q->linked || q->nunit || count < 0)
		return -1;
	q->tierup = count;
	return 0;
}

int
qbemir_tierbg(QbeMir *q, int on)
{
	if (q->linked || q->nunit)
		return -1;
	q->tierbg = on;
	return 0;
}

void
qbemir_tier_stats(QbeMir *q, size_t *tiered, double *ms)
{
	pthread_mutex_lock(&qlock);
	*tiered = q->ntiered;
	*ms = q->tierms;
	pthread_mutex_unlock(&qlock);
}

int
qbemir_sljit(QbeMir *q, int on)
{
	if (q->linked || q->nunit)
		return -1;
	if (on && !q->sl && !(q->sl = qbesljit_new()))
		return -1;
	osrsl(q);
	if (on) {
		qbesljit_prof(q->sl, q->tierdev);
		qbesljit_vals(q->sl, q->tierval);
	}
	if (!on) {
		qbesljit_free(q->sl);
		q->sl = 0;
	}
	return 0;
}

void
qbemir_sljit_stats(QbeMir *q, size_t *made, size_t *refused, double *ms)
{
	*made = *refused = 0;
	*ms = 0;
	if (q->sl)
		qbesljit_stats(q->sl, made, refused, ms);
}

int
qbemir_cache(QbeMir *q, const char *dir)
{
	if (q->linked || q->nunit)
		return -1;
	free(q->cachedir);
	q->cachedir = dir ? strdup(dir) : 0;
	return 0;
}

void
qbemir_cache_stats(QbeMir *q, size_t *loaded, size_t *made)
{
	*loaded = q->cloaded;
	*made = q->cmade;
}

const char *
qbemir_error(QbeMir *q)
{
	return q->err;
}

static int
seterr(QbeMir *q, const char *unit)
{
	snprintf(q->err, sizeof q->err, "%.200s: %.800s", unit, failmsg);
	return -1;
}

static void
addexport(QbeMir *q, char *name, MIR_item_t it, void *addr)
{
	q->exp = xrealloc(q->exp, (q->nexp+1) * sizeof q->exp[0]);
	q->exp[q->nexp++] = (struct Export){name, it, addr};
}

/* the unit's `# pathb-startup SECTION PRIO SYM` comments (scripts/pathb-ssa-build puts them in the IL; native builds
   turn them into .init_array/.fini_array entries); fit holds the item of each of the unit's functions */
static void
startups(QbeMir *q, const char *text, size_t len, MIR_item_t *fit)
{
	static const char key[] = "# pathb-startup ";
	const char *p = text, *e = text + len, *nl;
	char sect[32], sym[512];
	int prio;

	for (; p < e; p = nl + 1) {
		size_t l, n;
		nl = memchr(p, '\n', e - p);
		if (!nl)
			nl = e;
		l = nl - p;
		if (l < sizeof key - 1 || memcmp(p, key, sizeof key - 1) != 0 || l >= 600)
			continue;
		char line[600];
		memcpy(line, p, l);
		line[l] = 0;
		if (sscanf(line + sizeof key - 1, "%31s %d %511s", sect, &prio, sym) != 3)
			continue;
		if (strcmp(sect, ".init_array") != 0 && strcmp(sect, ".fini_array") != 0)
			die("startup section %s is not supported", sect);
		for (n = 0; n < nfn; n++) {
			char *s = symname(fns[n]->name);
			int eq = strcmp(s, sym) == 0;
			free(s);
			if (eq)
				break;
		}
		if (n == nfn)
			die("startup function %s is not defined in the unit", sym);
		q->st = xrealloc(q->st, (q->nst + 1) * sizeof *q->st);
		q->st[q->nst++] = (struct Startup){sect[1] == 'f', prio, q->nst, fit[n]};
	}
}

/* ---- Path B's inline asm (docs/notes/inline-asm.md): each asm statement is a call of a helper whose assembly text
   is a `# pathb-text BASE64` comment of the IL (scripts/pathb-ssa-build appends it to the .s). The units' texts are
   gathered here, each distinct one once (two units with the same asm have the same weak helper), and qbemir_link has
   them assembled and loaded (qbemir-elf.c) before MIR links: the IL's calls of the helpers resolve to them. ---- */
static size_t
unbase64(const char *s, size_t n, char *out)
{
	uint32_t acc = 0;
	int bits = 0;
	size_t o = 0;
	for (size_t i = 0; i < n && s[i] != '='; i++) {
		const char *c = strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/", s[i]);
		if (!c || !s[i])
			continue;
		acc = acc << 6 | (uint32_t)(c - "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/");
		if ((bits += 6) >= 8) {
			bits -= 8;
			out[o++] = (char)(acc >> bits);
		}
	}
	return o;
}

static void
asmtexts(QbeMir *q, const char *text, size_t len)
{
	static const char key[] = "# pathb-text ";
	const char *p = text, *e = text + len, *nl;

	for (; p < e; p = nl + 1) {
		char *t;
		size_t n, seen;
		nl = memchr(p, '\n', e - p);
		if (!nl)
			nl = e;
		if ((t = qarch_markerasm(p, (size_t)(nl - p), &n)))   /* (AArch64's class-result entries and thunks) */
			;
		else if ((size_t)(nl - p) < sizeof key - 1 || memcmp(p, key, sizeof key - 1) != 0)
			continue;
		else {
			const char *b = p + sizeof key - 1;
			t = xrealloc(0, (size_t)(nl - b) / 4 * 3 + 4);
			n = unbase64(b, (size_t)(nl - b), t);
		}
		uint64_t h = 0xcbf29ce484222325ull;
		for (size_t i = 0; i < n; i++)
			h = (h ^ (unsigned char)t[i]) * 0x100000001b3ull;
		for (seen = 0; seen < q->nasmseen && q->asmseen[seen] != h; seen++)
			;
		if (seen == q->nasmseen) {
			q->asmseen = xrealloc(q->asmseen, (q->nasmseen + 1) * sizeof *q->asmseen);
			q->asmseen[q->nasmseen++] = h;
			q->asmtext = xrealloc(q->asmtext, q->nasmtext + n + 1);
			memcpy(q->asmtext + q->nasmtext, t, n);
			q->nasmtext += n;
			if (n && t[n - 1] != '\n')
				q->asmtext[q->nasmtext++] = '\n';
		}
		free(t);
	}
}

static void *lookup(QbeMir *, const char *, int);

/* a symbol the asm text names: any unit's definition, a local one too (an asm operand on a static object) */
static void *
asmlook(void *q, const char *name)
{
	return lookup(q, name, 2);
}

/* the sljit tier: the MIR item of a symbol an sljit function refers to (qbesljit_bind) */
static void *
slitem(const char *raw)
{
	char *s = symname((char *)raw);
	MIR_item_t it = itemof(s);
	free(s);
	return it;
}

/* the sljit tier: the offset of a thread-local symbol in the block, or 0 and *item, an import resolved to it */
static int64_t
sltls(const char *raw, void **item)
{
	Sym1 *s = tlslook(raw, "sljit");
	*item = s->tls >= 0 ? 0 : s->item;
	return s->tls >= 0 ? s->tls : 0;
}

/* ---- tiering: sljit's hot functions made again by MIR ----
   With tiering (QBEMIR_TIERUP, qbemir_tierup; on by default with the sljit tier), an sljit function's code counts its
   entries and loop iterations (qbesljit_tier) and calls tierhot when they reach the count. The function is then
   translated again, from its own IL text, into a MIR module of its own, and MIR makes its code at the context's level;
   the function's stub, which every caller enters through (MIR's code by an import of the stub's address, sljit's code
   by its patched calls, qbemir_sym by the export), then jumps there. The sljit function makes no MIR function when its
   unit is added, which keeps the start as cheap as sljit alone: its unit's text is kept instead, with the unit's
   symbols, by name, as items of its module, and cut into items (ilitems: each function's text, and the type
   definitions) when one of its functions is first hot.
   The new module refers to the unit's definitions, local ones included, by their addresses (imports named with
   MEM_PREFIX), and to everything else as the unit did (imports by name). A call of another function of the unit
   is then a call of an import, not one MIR binds or inlines.

   Threads: tierhot runs in the thread whose count ran out, under qlock, which every translation, link and code
   generation of a tiered context takes (the lazy interface is lazyiface, not MIR's, whose lock is MIR's own): one
   function at a time, and a function another thread made meanwhile is not made again. */

/* a top-level item of IL text: [a, b), and its kind: 'f' (function), 't' (type), 'd' (data) */
typedef struct { size_t a, b; int kind; } IlItem;

/* the unit's items: each ends at a closing brace at depth 0 and starts where the one before ended (with what lies
   between: linkage, comments, dbgfile); comments and strings are skipped */
static IlItem *
ilitems(const char *t, size_t len, size_t *nitem)
{
	IlItem *v = 0;
	size_t nv = 0, start = 0;
	int depth = 0, kind = 0;

	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char)t[i];
		if (c == '#') {
			while (i + 1 < len && t[i + 1] != '\n')
				i++;
		} else if (c == '"') {
			for (i++; i < len && t[i] != '"'; i++)
				if (t[i] == '\\')
					i++;
		} else if (isalpha(c)) {
			size_t e = i;
			while (e < len && (isalnum((unsigned char)t[e]) || t[e] == '_' || t[e] == '.'))
				e++;
			if (depth == 0 && !kind && (i == 0 || !strchr("$%@:", t[i - 1]))) {
				if (e - i == 8 && memcmp(t + i, "function", 8) == 0)
					kind = 'f';
				else if (e - i == 4 && memcmp(t + i, "type", 4) == 0)
					kind = 't';
				else if (e - i == 4 && memcmp(t + i, "data", 4) == 0)
					kind = 'd';
			}
			i = e - 1;
		} else if (c == '{')
			depth++;
		else if (c == '}' && depth > 0 && --depth == 0) {
			v = xrealloc(v, (nv + 1) * sizeof *v);
			v[nv++] = (IlItem){start, i + 1, kind};
			start = i + 1;
			kind = 0;
		}
	}
	*nitem = nv;
	return v;
}

/* a unit's sljit functions, for tiering (slcode[n]: function n's entry, or 0): its text is kept, to be cut into
   items when one of them is hot (tiercut) */
static void
tierunitadd(QbeMir *q, const char *text, size_t len, void **slcode, int un)
{
	struct TUnit u = {0};
	size_t any = 0;

	for (size_t n = 0; n < nfn; n++)
		any += slcode[n] != 0;
	if (!any)
		return;
	u.text = xrealloc(0, len);
	memcpy(u.text, text, len);
	u.len = len;
	u.nfn = nfn;
	u.unitno = (size_t)un;
	for (size_t n = 0; n < nfn; n++)
		if (slcode[n]) {
			q->tier = xrealloc(q->tier, (q->ntier + 1) * sizeof *q->tier);
			q->tier[q->ntier++] = (struct Tier){slcode[n], q->ntunit, n, 0, 0};
		}
	if (q->tierinl || q->tierdev || q->tierval)
		profunit(&u);
	q->tunit = xrealloc(q->tunit, (q->ntunit + 1) * sizeof *q->tunit);
	q->tunit[q->ntunit++] = u;   /* (its symbols once the module is made: tiersyms) */
}

/* the unit's symbols, by name: its items, and its own thread-local data by offset in the block (item 0) */
static void
tiersyms(struct TUnit *u)
{
	size_t n = 0;
	for (size_t h = 0; h < sizeof symtab / sizeof symtab[0]; h++)
		for (Sym1 *s = symtab[h]; s; s = s->next)
			n += (s->tls == -1 && s->item) || s->tls >= 0;
	u->sym = xrealloc(0, (n + 1) * sizeof *u->sym);
	for (size_t h = 0; h < sizeof symtab / sizeof symtab[0]; h++)
		for (Sym1 *s = symtab[h]; s; s = s->next)
			if ((s->tls == -1 && s->item) || s->tls >= 0) {
				u->sym[u->nsym].name = strdup(s->name);
				u->sym[u->nsym].item = s->tls >= 0 ? 0 : s->item;
				u->sym[u->nsym].addr = 0;
				u->sym[u->nsym++].tls = s->tls >= 0 ? s->tls : -1;
			}
	qsort(u->sym, u->nsym, sizeof *u->sym, tsymcmp);
}

/* the unit's functions' texts and its type definitions (u->fn 0 when its items do not match its functions) */
static void
tiercut(struct TUnit *u)
{
	size_t ni, nf = 0;
	IlItem *it;

	if (u->cut)
		return;
	u->cut = 1;
	it = ilitems(u->text, u->len, &ni);
	for (size_t n = 0; n < ni; n++)
		nf += it[n].kind == 'f';
	if (nf == u->nfn) {
		u->fn = xrealloc(0, (nf + 1) * sizeof *u->fn);
		nf = 0;
		for (size_t n = 0; n < ni; n++)
			if (it[n].kind == 'f') {
				u->fn[nf][0] = it[n].a;
				u->fn[nf++][1] = it[n].b;
			} else if (it[n].kind == 't') {
				u->types = xrealloc(u->types, u->ntypes + (it[n].b - it[n].a) + 1);
				memcpy(u->types + u->ntypes, u->text + it[n].a, it[n].b - it[n].a);
				u->ntypes += it[n].b - it[n].a;
				u->types[u->ntypes++] = '\n';
			}
	}
	free(it);
}

static void
tierfree(QbeMir *q, size_t ntier, size_t ntunit)
{
	q->ntier = ntier;
	for (size_t n = ntunit; n < q->ntunit; n++) {
		for (size_t k = 0; k < q->tunit[n].nsym; k++)
			free(q->tunit[n].sym[k].name);
		free(q->tunit[n].sym);
		free(q->tunit[n].types);
		free(q->tunit[n].text);
		free(q->tunit[n].fn);
		proffree(&q->tunit[n]);
	}
	q->ntunit = ntunit;
}

static void noiface(MIR_context_t c, MIR_item_t it) { (void)c; (void)it; }

/* the lazy interface of a tiered context, or one with a cache: MIR's, under qlock (a function another thread made
   meanwhile, or qbemir_cache_save, is not made again) */
static void *
lazygen(MIR_context_t c, MIR_item_t it)
{
	void *code;
	pthread_mutex_lock(&qlock);
	if (!it->u.func->machine_code)
		MIR_gen(c, it);
	code = it->u.func->machine_code;
	pthread_mutex_unlock(&qlock);
	return code;
}

static void
lazyiface(MIR_context_t c, MIR_item_t it)
{
	if (it)
		_MIR_redirect_thunk(c, it->addr, _MIR_get_wrapper(c, it, lazygen));
}

static double
msnow(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* (under qlock) the MIR code of a tiered function, or 0 */
static void *
tiermake(QbeMir *q, struct Tier *t)
{
	jmp_buf jb, *old = failjb;
	FILE *volatile f = 0;
	char *volatile buf = 0;
	volatile int stage = 0;   /* 1: MIR's context holds the module */
	struct TUnit *u = &q->tunit[t->unit];
	double t0 = msnow();
	char mname[32];
	MIR_item_t it;
	void *code;

	ctx = q->ctx;
	adding = q;
	failjb = &jb;
	if (setjmp(jb)) {
		failjb = old;
		if (f)
			fclose(f);
		if (qbemir_parse_errf)
			fclose(qbemir_parse_errf);
		qbemir_parse_errf = 0;
		free(parsemsg);
		parsemsg = 0;
		unitclear();
		tierunit = 0;
		linking = 0;
		free(buf);
		tiercur = 0;
		inlend(q, 0);
		if (stage)   /* a module not finished, or not linked: no more modules in this context */
			q->tierbroken = 1;
		if (getenv("QBEMIR_TIERDEBUG"))
			fprintf(stderr, "qbemir tier: not made: %s\n", failmsg);
		return 0;
	}
	tiercut(u);
	if (!u->fn)
		fail("the unit's text does not cut into its functions");
	geninit(q);   /* (a context loaded from the cache's image has no generator yet) */
	size_t a = u->fn[t->n][0], len = u->fn[t->n][1] - a;
	buf = xrealloc(0, u->ntypes + len + 1);
	if (u->ntypes)
		memcpy(buf, u->types, u->ntypes);
	memcpy(buf + u->ntypes, u->text + a, len);
	f = fmemopen(buf, u->ntypes + len, "r");
	if (!f)
		fail("fmemopen failed");
	qbemir_parse_errf = open_memstream(&parsemsg, &parsemsglen);
	parse(f, "tier", ondbgfile, ondata, onfunc);
	fclose(f);
	f = 0;
	fclose(qbemir_parse_errf);
	qbemir_parse_errf = 0;
	free(parsemsg);
	parsemsg = 0;
	if (nfn != 1 || ndat)
		fail("%zu functions and %zu data in a function's text", nfn, ndat);
	if (q->tierinl || q->tierdev || q->tierval)   /* with the callees worth inlining (qbeprof.c) */
		inlpick(q, u, t, (char *volatile *)&buf);
	snprintf(mname, sizeof mname, "tier%zu", (size_t)(t - q->tier));
	stage = 1;
	MIR_module_t m = MIR_new_module(ctx, mname);
	tierunit = u;
	inlcopies(q);
	it = function(fns[0]);
	tierunit = 0;
	MIR_finish_module(ctx);
	MIR_load_module(ctx, m);
	linking = q;
	MIR_link(ctx, noiface, resolve);
	linking = 0;
	stage = 0;
	tiercur = t;
	MIR_gen(ctx, it);
	tiercur = 0;
	code = it->u.func->machine_code;
	inlend(q, 1);
	unitclear();
	free(buf);
	failjb = old;
	q->ntiered++;
	q->tierms += msnow() - t0;
	if (getenv("QBEMIR_TIERDEBUG"))
		fprintf(stderr, "qbemir tier: $%s: MIR's code at %p (%.3f ms)\n", MIR_item_name(ctx, it), code, msnow() - t0);
	return code;
}

static int tierbgadd(QbeMir *, void *);

/* an sljit function is hot (qbesljit_tier): its MIR code, made now unless it was (or queued for the helper thread:
   0 for now) */
static void *
tierhot(void *arg, void *entry)
{
	QbeMir *q = arg;
	struct Tier *t = 0;
	void *code;

	if (q->tierbg && tierbgadd(q, entry))
		return 0;
	pthread_mutex_lock(&qlock);
	for (size_t n = 0; n < q->ntier && !t; n++)
		if (q->tier[n].entry == entry)
			t = &q->tier[n];
	if (t && !t->tried && !q->tierbroken) {
		t->tried = 1;
		t->code = tiermake(q, t);
	}
	code = t ? t->code : 0;
	pthread_mutex_unlock(&qlock);
	return code;
}

/* Tiering in the background (qbemir_tierbg): tierhot queues the function's entry under the queue's own lock and
   returns at once, its thread going on in sljit's code (it does not wait for qlock, which a tier-up in progress holds
   for as long as MIR takes). The context's helper thread takes the queue in order and makes each function's MIR code
   under qlock as tierhot would (serialized as before with every unit added, link, lazy generation and other
   tier-up), then points the function's stub at it (qbesljit_retarget). qbemir_free stops the thread, after the
   function it is making, if any (the others stay sljit's). */
static void *
tierbgrun(void *arg)
{
	QbeMir *q = arg;

	for (;;) {
		pthread_mutex_lock(&q->bglock);
		while (q->bgat == q->nbgq && !q->bgstop)
			pthread_cond_wait(&q->bgcond, &q->bglock);
		void *entry = q->bgstop ? 0 : q->bgq[q->bgat++];
		pthread_mutex_unlock(&q->bglock);
		if (!entry)
			return 0;
		pthread_mutex_lock(&qlock);
		for (size_t n = 0; n < q->ntier; n++) {
			struct Tier *t = &q->tier[n];
			if (t->entry != entry)
				continue;
			if (!t->tried && !q->tierbroken) {
				t->tried = 1;
				if ((t->code = tiermake(q, t)))
					qbesljit_retarget(q->sl, t->entry, t->code);
			}
			break;
		}
		pthread_mutex_unlock(&qlock);
	}
}

/* entry queued for the helper thread, started on the first; 0 when it cannot start (tierhot makes it then) */
static int
tierbgadd(QbeMir *q, void *entry)
{
	static pthread_mutex_t start = PTHREAD_MUTEX_INITIALIZER;
	int ok = 1;

	pthread_mutex_lock(&start);
	if (!__atomic_load_n(&q->bgstarted, __ATOMIC_ACQUIRE)) {
		ok = 0;
		if (!pthread_mutex_init(&q->bglock, 0)) {
			if (!pthread_cond_init(&q->bgcond, 0)) {
				if (!pthread_create(&q->bgthread, 0, tierbgrun, q))
					ok = 1;
				else
					pthread_cond_destroy(&q->bgcond);
			}
			if (!ok)
				pthread_mutex_destroy(&q->bglock);
		}
		if (ok)
			__atomic_store_n(&q->bgstarted, 1, __ATOMIC_RELEASE);
	}
	pthread_mutex_unlock(&start);
	if (!ok)
		return 0;
	pthread_mutex_lock(&q->bglock);
	q->bgq = xrealloc(q->bgq, (q->nbgq + 1) * sizeof *q->bgq);
	q->bgq[q->nbgq++] = entry;
	pthread_cond_signal(&q->bgcond);
	pthread_mutex_unlock(&q->bglock);
	return 1;
}

static int addil(QbeMir *, const char *, const char *, size_t, int);
static int addc(QbeMir *, const char *, const char *, size_t, int);

/* with a cache, a unit is only kept (and its text hashed into the key): qbemir_link parses the units when the cache
   file has no image of the whole context (qbemir-cache.c) */
static int
pendadd(QbeMir *q, const char *unit, const char *text, size_t len, int c)
{
	struct Pend *p;

	if (q->broken || q->linked) {
		snprintf(q->err, sizeof q->err, "%s: the context %s", unit, q->linked ? "is linked" : "is broken");
		return -1;
	}
	if (c)
		keyadd(q, "|c|", 3);
	else
		keyadd(q, q->sl ? "|il-sljit|" : "|il|", q->sl ? 10 : 4);
	keyadd(q, text, len);
	q->pend = xrealloc(q->pend, (q->npend + 1) * sizeof *q->pend);
	p = &q->pend[q->npend++];
	p->name = strdup(unit);
	p->text = xrealloc(0, len + 1);
	memcpy(p->text, text, len);
	p->text[len] = 0;
	p->len = len;
	p->c = c;
	q->nunit++;
	return 0;
}

/* the units kept: parsed and translated now, in their order (under qlock) */
static int
replay(QbeMir *q)
{
	int r = 0;
	for (size_t n = 0; n < q->npend && !r; n++) {
		struct Pend *p = &q->pend[n];
		r = p->c ? addc(q, p->name, p->text, p->len, (int)n) : addil(q, p->name, p->text, p->len, (int)n);
	}
	for (size_t n = 0; n < q->npend; n++) {
		free(q->pend[n].name);
		free(q->pend[n].text);
	}
	free(q->pend);
	q->pend = 0;
	q->npend = 0;
	return r;
}

int
qbemir_add_il(QbeMir *q, const char *unit, const char *text, size_t len)
{
	pthread_mutex_lock(&qlock);
	int r = q->cachedir ? pendadd(q, unit, text, len, 0) : addil(q, unit, text, len, q->nunit++);
	pthread_mutex_unlock(&qlock);
	return r;
}

#include "qbemir-osr.c"

/* a unit of IL, number un of the context */
static int
addil(QbeMir *q, const char *unit, const char *text, size_t len, int un)
{
	jmp_buf jb, *old = failjb;
	size_t ntier0 = q->ntier, ntunit0 = q->ntunit;
	void **volatile slcode = 0;   /* the sljit tier: each function's code, or 0 for MIR's */
	FILE *volatile f;
	char uname[32];
	volatile int inmodule = 0;

	if (q->broken || q->linked) {
		snprintf(q->err, sizeof q->err, "%s: the context %s", unit, q->linked ? "is linked" : "is broken");
		return -1;
	}
	f = fmemopen((void *)text, len, "r");
	if (!f) {
		snprintf(q->err, sizeof q->err, "%s: fmemopen failed", unit);
		return -1;
	}
	ctx = q->ctx;
	failjb = &jb;
	qbemir_parse_errf = open_memstream(&parsemsg, &parsemsglen);
	if (setjmp(jb)) {
		failjb = old;
		if (f)
			fclose(f);
		if (qbemir_parse_errf)
			fclose(qbemir_parse_errf);
		qbemir_parse_errf = 0;
		free(parsemsg);
		parsemsg = 0;
		unitclear();
		if (q->sl)
			qbesljit_drop(q->sl);
		tierfree(q, ntier0, ntunit0);
		free(slcode);
		if (inmodule)
			q->broken = 1;
		return seterr(q, unit);
	}
	snprintf(uname, sizeof uname, "u%d", un);
	q->nparsed++;
	adding = q;
	parse(f, (char *)unit, ondbgfile, ondata, onfunc);
	fclose(f);
	f = 0;
	fclose(qbemir_parse_errf);
	qbemir_parse_errf = 0;
	free(parsemsg);
	parsemsg = 0;
	size_t ndirs = contdirs(text, len);   /* (continuation directives: qbemir-osr.c) */
	if (q->sl) {   /* the functions sljit takes: compiled now, so that MIR's code can import them by address */
		slcode = xrealloc(0, (nfn + 1) * sizeof *slcode);
		if (q->tierup)
			qbesljit_tier(q->sl, q->tierup, tierhot, q);
		for (size_t n = 0; n < nfn; n++) {
			const char *why;
			qbesljit_srcfile(q->sl, q->gdb && fnfile[n] ? q->dfile[fnfile[n] - 1] : 0);
			slcode[n] = qbesljit_fn(q->sl, fns[n]);
			if (!slcode[n] && (why = qbesljit_forced(q->sl)))
				fail("@%s: the sljit tier refuses it (QBEMIR_SLJIT_FORCE): %s", fns[n]->name, why);
		}
		if (q->tierup && !ndirs)
			tierunitadd(q, text, len, slcode, un);
	}
	inmodule = 1;
	MIR_module_t m = MIR_new_module(ctx, uname);
	/* the unit's data that its narrow references reach: in low memory, where the addresses fit */
	for (size_t n = 0; n < ndat; n++)
		for (size_t r = 0; r < dats[n].nrel; r++)
			if (dats[n].rel[r].w < 8)
				for (size_t k = 0; k < ndat; k++)
					if (!dats[k].lnk.thread && strcmp(dats[k].name, dats[n].rel[r].sym) == 0)
						dats[k].low = 1;
	/* every definition is known by name before its first reference; thread-local data has a place in the template */
	for (size_t n = 0; n < ndat; n++)
		if (dats[n].lnk.thread)
			tlsplace(q, &dats[n]);
		else
			symset(dats[n].name, isbig(&dats[n]) ? bigalloc(&dats[n]) : MIR_new_forward(ctx, dats[n].name));
	for (size_t n = 0; n < nfn; n++) {
		char *s = symname(fns[n]->name);
		char nm[64];
		if (slcode && slcode[n])
			snprintf(nm, sizeof nm, MEM_PREFIX "%jx", (uintmax_t)(uintptr_t)slcode[n]);
		symset(s, slcode && slcode[n] ? MIR_new_import(ctx, nm) : MIR_new_forward(ctx, s));
		symfind(s)->fn = fns[n];
		symfind(s)->pbframe = pbframefn(fns[n]);
		free(s);
	}
	for (size_t n = 0; n < ndat; n++) {
		if (dats[n].lnk.thread) {
			tlsrefs(&dats[n]);
			continue;
		}
		if (isbig(&dats[n])) {
			bigfill(&dats[n]);
			if (dats[n].lnk.export)
				addexport(q, strdup(dats[n].name), 0, dats[n].big);
			continue;
		}
		MIR_item_t it = datum(&dats[n]);
		if (dats[n].lnk.export)
			addexport(q, strdup(dats[n].name), it, 0);
	}
	if (q->sl)
		qbesljit_bind(q->sl, slitem, sltls);
	MIR_item_t *fit = xrealloc(0, (nfn + 1) * sizeof *fit);
	for (size_t n = 0; n < nfn; n++) {
		void *sl = slcode ? slcode[n] : 0;
		char *s = sl ? symname(fns[n]->name) : 0;
		MIR_item_t it = sl ? symfind(s)->item : function(fns[n]);
		free(s);
		fit[n] = it;
		if (fns[n]->lnk.export)
			addexport(q, symname(fns[n]->name), sl ? 0 : it, sl);
	}
	free(slcode);
	slcode = 0;
	startups(q, text, len, fit);
	asmtexts(q, text, len);
	free(fit);
	MIR_finish_module(ctx);
	MIR_load_module(ctx, m);
	inmodule = 0;
	if (q->ntunit > ntunit0)
		tiersyms(&q->tunit[q->ntunit - 1]);
	failjb = old;
	unitclear();
	return 0;
}

typedef struct { const char *p, *e; } Src;

static int
srcgetc(void *d)
{
	Src *s = d;
	return s->p < s->e ? (unsigned char)*s->p++ : EOF;
}

int
qbemir_add_c(QbeMir *q, const char *unit, const char *text, size_t len)
{
	pthread_mutex_lock(&qlock);
	int r = q->cachedir ? pendadd(q, unit, text, len, 1) : addc(q, unit, text, len, q->nunit++);
	pthread_mutex_unlock(&qlock);
	return r;
}

static int
addc(QbeMir *q, const char *unit, const char *text, size_t len, int un)
{
	struct c2mir_options o;
	Src s = {text, text + len};
	MIR_module_t m, last;
	DLIST(MIR_module_t) *l;

	if (q->broken || q->linked) {
		snprintf(q->err, sizeof q->err, "%s: the context %s", unit, q->linked ? "is linked" : "is broken");
		return -1;
	}
	if (!q->c2mir) {
		c2mir_init(q->ctx);
		q->c2mir = 1;
	}
	q->nparsed++;
	l = MIR_get_module_list(q->ctx);
	last = DLIST_TAIL(MIR_module_t, *l);
	memset(&o, 0, sizeof o);
	o.message_file = stderr;
	o.module_num = un;
	if (!c2mir_compile(q->ctx, &o, srcgetc, &s, unit, NULL)) {
		snprintf(q->err, sizeof q->err, "%s: c2mir failed", unit);
		return -1;
	}
	for (m = last ? DLIST_NEXT(MIR_module_t, last) : DLIST_HEAD(MIR_module_t, *l); m; m = DLIST_NEXT(MIR_module_t, m))
		MIR_load_module(q->ctx, m);
	return 0;
}

static int link1(QbeMir *, int);

int
qbemir_link(QbeMir *q, int lazy)
{
	pthread_mutex_lock(&qlock);
	int r = link1(q, lazy);
	pthread_mutex_unlock(&qlock);
	return r;
}

static int
link1(QbeMir *q, int lazy)
{
	jmp_buf jb, *old = failjb;
	int tiered;   /* (lazy generation under qlock: see "tiering") */

	if (q->broken || q->linked) {
		snprintf(q->err, sizeof q->err, "link: the context %s", q->linked ? "is linked" : "is broken");
		return -1;
	}
	if (q->cachedir && !q->keydone) {
		keyfinish(q);
		q->keydone = 1;
	}
	/* a cache file with the image of the whole context: nothing to parse, translate or compile (qbemir-cache.c) */
	if (q->npend && imgload(q)) {
		replay(q);   /* (parses nothing: npend is 0 after imgload) */
		q->linked = 1;
		return 0;
	}
	if (replay(q)) {   /* the units kept, parsed now */
		q->broken = 1;
		return -1;
	}
	tiered = q->sl && q->ntier;
	/* line numbers for a debugger: all the code made now, so that a breakpoint by line finds its line in a function
	   not called yet (a debugger takes the next line it knows of in the file, in a function made already) */
	if (q->gdb && q->ndfile)
		lazy = 0;
	failjb = &jb;
	if (setjmp(jb)) {
		failjb = old;
		linking = 0;
		q->broken = 1;
		return seterr(q, "link");
	}
	geninit(q);
	if (q->nasmtext) {
		char err[sizeof q->err];
		if (!(q->asmobj = asmobj_load(q->asmtext, q->nasmtext, q->cachedir, asmlook, q, q->gdb, err, sizeof err)))
			fail("%s", err);
	}
	linking = q;
	/* with a cache, the code it has is put in place first: link lazily, then compile the rest if asked */
	/* (with a cache, lazily generated code goes through lazyiface too: qbemir_cache_save generates the functions
	   not called yet, under qlock) */
	MIR_link(q->ctx, lazy || q->cachedir ? tiered || q->cachedir ? lazyiface : MIR_set_lazy_gen_interface
	                                     : MIR_set_gen_interface, resolve);
	linking = 0;
	if (q->sl) {   /* the sljit tier's references to symbols, now that MIR_link has their addresses */
		qbesljit_gdb(q->sl, q->gdb);
		qbesljit_link(q->sl);
	}
	if (q->cachedir) {
		numberitems(q);   /* after MIR_link, which makes items of its own (.lc constants), before any code */
		cacheload(q);
		if (!lazy) {
			DLIST(MIR_module_t) *l = MIR_get_module_list(q->ctx);
			for (MIR_module_t m = DLIST_HEAD(MIR_module_t, *l); m; m = DLIST_NEXT(MIR_module_t, m))
				for (MIR_item_t it = DLIST_HEAD(MIR_item_t, m->items); it; it = DLIST_NEXT(MIR_item_t, it))
					if (it->item_type == MIR_func_item && !it->u.func->machine_code)
						MIR_gen(q->ctx, it);
		}
	}
	for (size_t n = 0; n < q->npat; n++)
		patchat(&q->pat[n], q->pat[n].at ? q->pat[n].at : (unsigned char *)q->pat[n].in->addr);
	for (size_t n = 0; n < q->ntpat; n++)   /* the template is complete before any code runs */
		patchat(&q->tpat[n], q->tls.tmpl + (uintptr_t)q->tpat[n].at);
	for (size_t n = 0; n < q->nst; n++)
		q->st[n].addr = q->st[n].item->addr;
	q->linked = 1;
	failjb = old;
	if (q->cachedir && !lazy)   /* eager: the file is written at link, before any code runs */
		cachesave(q);
	return 0;
}

/* a definition other units may use: an IL unit's export, or a C unit's exported function or data (pass 0); with
   pass 1 also a local definition of any unit */
static void *
lookup(QbeMir *q, const char *name, int passes)
{
	DLIST(MIR_module_t) *l = MIR_get_module_list(q->ctx);
	const char *n;

	for (size_t e = q->nexp; e-- > 0;)
		if (strcmp(q->exp[e].name, name) == 0)
			return q->exp[e].item ? q->exp[e].item->addr : q->exp[e].addr;
	if (q->img)   /* loaded from the cache's image: no MIR module */
		return imglookup(q, name, passes);
	/* (not MIR_get_global_item: it stops at an anonymous item) */
	for (int pass = 0; pass < passes; pass++)
		for (MIR_module_t m = DLIST_HEAD(MIR_module_t, *l); m; m = DLIST_NEXT(MIR_module_t, m))
			for (MIR_item_t it = DLIST_HEAD(MIR_item_t, m->items); it; it = DLIST_NEXT(MIR_item_t, it)) {
				switch (it->item_type) {
				case MIR_func_item: case MIR_data_item: case MIR_ref_data_item: case MIR_lref_data_item:
				case MIR_expr_data_item: case MIR_bss_item:
					break;
				default:
					continue;
				}
				if ((pass == 0 && !it->export_p) || !(n = MIR_item_name(q->ctx, it)) || strcmp(n, name) != 0)
					continue;
				return it->addr;
			}
	return 0;
}

static void *
findsym(QbeMir *q, const char *name)
{
	return lookup(q, name, 1);
}

/* a thread-local symbol is the calling thread's (as dlsym gives it) */
void *
qbemir_sym(QbeMir *q, const char *name)
{
	struct TlsSym *t = q->linked ? tlsfind(q, name, 1) : 0;
	if (!t && q->linked)
		t = tlsfind(q, name, 0);
	if (t)
		return (unsigned char *)rt_tls_base(&q->tls) + t->off;
	void *p = lookup(q, name, 2);
	return p || !q->sl ? p : qbesljit_sym(q->sl, name);
}

static int
stcmp(const void *a, const void *b)
{
	const struct Startup *x = a, *y = b;
	if (x->prio != y->prio)
		return x->prio < y->prio ? -1 : 1;
	return x->seq < y->seq ? -1 : x->seq > y->seq;
}

void
qbemir_init(QbeMir *q)
{
	/* ascending priority, then unit order, as the native .init_array; destructors run in the reverse of that order,
	   as .fini_array does, and after anything registered later (the constructors' own destructors first). With the
	   context's dso handle: at exit, or by qbemir_fini (a function of no argument called with one, as glibc's atexit
	   does) */
	q->inited = 1;
	qsort(q->st, q->nst, sizeof *q->st, stcmp);
	for (size_t n = 0; n < q->nst; n++)
		if (q->st[n].fini)
			__cxa_atexit((void (*)(void *))q->st[n].addr, 0, &q->dso);
	for (size_t n = 0; n < q->nst; n++)
		if (!q->st[n].fini)
			((void (*)(void))q->st[n].addr)();
}

void
qbemir_dump(QbeMir *q, FILE *f)
{
	pthread_mutex_lock(&qlock);
	if (q->npend && replay(q))   /* (units a cache kept: parsed now) */
		fprintf(f, "qbemir: %s\n", q->err);
	pthread_mutex_unlock(&qlock);
	MIR_output(q->ctx, f);
}

int
qbemir_fini(QbeMir *q)
{
	if (!q->inited || q->finished)
		return 0;
	if (q->keep) {
		snprintf(q->err, sizeof q->err, "the code imports %s: a handler it registers cannot be run before exit", q->keep);
		return -1;
	}
	q->finished = 1;
	__cxa_finalize(&q->dso);
	return 0;
}

void
qbemir_free(QbeMir *q)
{
	if (!q)
		return;
	if (q->inited && !q->finished)   /* not finishable: its handlers would run freed code at exit, so it stays */
		if (qbemir_fini(q) != 0)
			return;
	if (q->bgstarted) {   /* the helper thread of tiering in the background: stopped first */
		pthread_mutex_lock(&q->bglock);
		q->bgstop = 1;
		pthread_cond_signal(&q->bgcond);
		pthread_mutex_unlock(&q->bglock);
		pthread_join(q->bgthread, 0);
		pthread_cond_destroy(&q->bgcond);
		pthread_mutex_destroy(&q->bglock);
	}
	free(q->bgq);
	osrfree(q);
	for (size_t n = 0; n < q->ngdbobj; n++)   /* before the code goes */
		qbemir_gdb_remove(q->gdbobj[n]);
	free(q->gdbobj);
	for (size_t n = 0; n < q->ndfile; n++)
		free(q->dfile[n]);
	free(q->dfile);
	if (q->c2mir)
		c2mir_finish(q->ctx);
	if (q->geninit)
		MIR_gen_finish(q->ctx);
	if (!q->broken)
		MIR_finish(q->ctx);
	for (size_t e = 0; e < q->nexp; e++)
		free(q->exp[e].name);
	free(q->exp);
	free(q->st);
	free(q->cachedir);
	free(q->ids);
	free(q->idmap);
	for (size_t n = 0; n < q->ncent; n++)
		free(q->cent[n].b);
	free(q->cent);
	for (size_t n = 0; n < q->nframes; n++) {
		__deregister_frame(q->frames[n]);
		free(q->frames[n]);
	}
	free(q->frames);
	for (size_t n = 0; n < q->nlsdas; n++)
		free(q->lsdas[n]);
	free(q->lsdas);
	for (int h = 0; h < 256; h++)
		for (EhInfo *e = q->eh[h], *nx; e; e = nx) {
			nx = e->next;
			free(e->site);
			free(e->padact);
			free(e->act);
			free(e->spec);
			free(e->ty);
			free(e);
		}
	for (size_t n = 0; n < q->nmem; n++)
		free(q->mem[n]);
	free(q->mem);
	for (size_t n = 0; n < q->npat; n++)
		free(q->pat[n].what);
	free(q->pat);
	for (size_t n = 0; n < q->ntpat; n++)
		free(q->tpat[n].what);
	free(q->tpat);
	for (size_t n = 0; n < q->nlow; n++)
		munmap(q->low[n].p, q->low[n].n);
	free(q->low);
	for (size_t n = 0; n < q->ntsym; n++)
		free(q->tsym[n].name);
	free(q->tsym);
	if (q->tls.id < tlsv.n) {   /* this thread's block (other threads free theirs when they exit) */
		free(tlsv.b[q->tls.id]);
		tlsv.b[q->tls.id] = 0;
	}
	free(q->tls.tmpl);
	asmobj_free(q->asmobj);
	free(q->asmtext);
	free(q->asmseen);
	qbesljit_free(q->sl);
	tierfree(q, 0, 0);
	free(q->tier);
	free(q->tunit);
	imgfree(q);
	for (size_t n = 0; n < q->npend; n++) {
		free(q->pend[n].name);
		free(q->pend[n].text);
	}
	free(q->pend);
	for (size_t n = 0; n < q->nmemr; n++)
		free(q->memr[n].init);
	free(q->memr);
	for (size_t n = 0; n < q->ntsave; n++)
		free(q->tsave[n].b);
	free(q->tsave);
	free(q);
}

#include "qbemir-cache.c"   /* the code cache's file and the context's image (one translation unit with this file) */
