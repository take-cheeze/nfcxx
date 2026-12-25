/* qbesljit: qbemir's sljit baseline tier (docs/notes/qbe-mir.md, "sljit tier"). Internal to qbemir.c.

   A function of QBE's parsed IL that sljit can take (qbesljit.c says which) is compiled straight to machine code by
   sljit (3rd/sljit), every temporary in a stack slot: no optimization, and no MIR function for it. Its references
   to symbols (data, functions, its own unit's included) are left as patchable constants and calls, bound to MIR
   items by name while the unit's module is written and patched with their addresses once MIR_link has given them.
   MIR's code reaches an sljit function by its address (an import qbemir answers with it). With tiering
   (qbesljit_tier) that address is a stub, which qbemir points at MIR's code for the function once it is hot. */
#ifndef QBESLJIT_H
#define QBESLJIT_H

#include <stddef.h>
#include <stdint.h>

typedef struct QbeSljit QbeSljit;
typedef struct Fn Fn;
typedef struct Blk Blk;
typedef struct { uint64_t start, len, lp, act; } QmslSite;

QbeSljit *qbesljit_new(void);
void qbesljit_free(QbeSljit *);
/* f's machine code, or 0 when sljit does not take f (QBEMIR_SLJIT_DEBUG in the environment prints why) */
void *qbesljit_fn(QbeSljit *, Fn *f);
/* The symbols the functions compiled since the last bind refer to: item(name) is the MIR item of each name as the IL
   spells it (a MIR_item_t; an import, or a forward of a definition of the unit); tlsoff(name, &item) the offset of a
   thread-local symbol in qbemir's block of thread-local data (qbemir.tls.base), or 0 and an item whose address is the
   offset. */
void qbesljit_bind(QbeSljit *, void *(*item)(const char *name), int64_t (*tlsoff)(const char *name, void **item));
/* Forget the functions compiled since the last bind (their unit failed). */
void qbesljit_drop(QbeSljit *);
/* After MIR_link: each reference patched with its item's address. */
void qbesljit_link(QbeSljit *);
/* A function by name (the IL's spelling, without $), or 0. */
void *qbesljit_sym(QbeSljit *, const char *name);
/* With QBEMIR_SLJIT_FORCE in the environment (a test of the tier's coverage), why the last qbesljit_fn refused its
   function, which the caller makes an error; 0 otherwise. */
const char *qbesljit_forced(QbeSljit *);
/* Tiering, set before the first qbesljit_fn (count 0: none). Each function's code then counts down from count, once
   on entry and once at the end of each loop iteration; when the count runs out, hot(arg, entry) is called in that
   thread, and the code it returns, if not 0, takes every later entry. An entry (qbesljit_fn's result, qbesljit_sym)
   is then a stub that jumps to the function's current code. Frames already running keep running the sljit code,
   which is never freed before qbesljit_free (nor its unwind tables). */
void qbesljit_tier(QbeSljit *, long count, void *(*hot)(void *arg, void *entry), void *arg);
/* Every later entry of the function whose entry (stub) is entry runs code (hot() having returned 0 for it: tiering in
   the background). */
void qbesljit_retarget(QbeSljit *, void *entry, void *code);
/* On-stack replacement (docs/notes/qbe-mir.md, "On-stack replacement"), with tiering, set before the first
   qbesljit_fn (osr 0: none). When the count runs out at the end of a loop (not on entry), the code stores every
   temporary it keeps in a register to its frame slot and calls osr(arg, entry, blk, &again) with qbesljit_tier's arg,
   blk the number of the block it stands at the start of, in the IL's order. A result that is not 0 is the function's
   continuation at that block (qbecont.h, QBECONT_BYTMP): the frame calls it with the address of its temporaries'
   slots and returns what it returns. At 0 the frame goes on in sljit's code, and asks again after another count
   when *again was set (the continuation may be made by then). The function's own tier-up (hot) is left to its next
   entry, unless eager is set: then it is asked for at once too. A function is left out when it is variadic, returns an
   aggregate, has an env parameter or an eh.lp landing pad, or calls __pathb_retaddr or __pathb_frameaddr; a block when it is a landing pad. */
void qbesljit_osr(QbeSljit *, void *(*osr)(void *arg, void *entry, long blk, int *again), int eager);
/* How much of its count the function whose entry (stub) is entry has used, in thousandths (1000: it ran out; 0 for
   an entry that is not a counting function's). The count is read as it is in memory (a loop's may be in a register). */
int qbesljit_used(QbeSljit *, void *entry);
/* The call-target profile (with tiering; set before the first qbesljit_fn): on, a function's code records at each of
   its first QSL_NSITE indirect calls (a call of a temporary; numbered in the IL's order of blocks and instructions)
   a target it calls and how many calls went elsewhere (every 16th of those becomes the target, so a site that calls
   one function nearly always holds that one). qbesljit_sites gives them for the function whose entry (stub) is entry:
   the number of sites (0: none), and each site's target (0: not run yet) and misses. Neither is exact (the code
   does not lock), so a user must test the target it acts on. */
enum { QSL_NSITE = 16 };
void qbesljit_prof(QbeSljit *, int on);
int qbesljit_sites(QbeSljit *, void *entry, void *target[QSL_NSITE], uint32_t miss[QSL_NSITE]);
/* The argument profile (with tiering; set before the first qbesljit_fn): on, a function whose first QSL_NARG
   parameters include plain integers (w or l) samples them at QSL_NSAMP entries before it is hot: the count runs out
   a little early, the out-of-line code of an entry stores them, and the count is set again for the next sample
   (nothing is added to the code that runs every call; when the count runs out in a loop it is 1 until the next
   entry, for 256 loop ends at most). qbesljit_argvals gives, for the function whose entry (stub) is entry, the
   parameters (bit k: parameter k) that had one value in all QSL_NSAMP samples, the value (val[k]; a w's low half)
   and which are l (*wide); 0 when fewer samples were taken (loops too long between entries) or tiering's count is
   below 16. Not exact under threads: a user must test the value it acts on. */
enum { QSL_NARG = 4, QSL_NSAMP = 4 };
void qbesljit_vals(QbeSljit *, int on);
int qbesljit_argvals(QbeSljit *, void *entry, int64_t val[QSL_NARG], int *wide);
/* Functions compiled, functions refused, and the time spent in qbesljit_fn (ms). */
void qbesljit_stats(QbeSljit *, size_t *made, size_t *refused, double *ms);
/* GDB's JIT interface (qbemir-elf.h), set before qbesljit_link: each qbesljit_link registers the functions it linked,
   with their unwind tables and their tier-up stubs ("NAME [entry]"), as one object; qbesljit_free removes them. */
void qbesljit_gdb(QbeSljit *, int on);
/* the source file (the IL's dbgfile) of the functions qbesljit_fn makes next, or 0: their dbgloc lines become the line
   table GDB gets (a label at each), as MIR's marks do for MIR's code */
void qbesljit_srcfile(QbeSljit *, const char *file);

/* ---- the code cache (qbemir-cache.c): a function's code saved, and loaded in another process ----
   A function's code and the places in it that hold an address: a symbol's (a patched constant or call, the symbol's
   MIR item plus off; a thread-local one's offset in the block, item 0 or the import resolved to another unit's
   offset), a call cell's (QSL_CELL: the symbol's address, made the callee's stub's word or a cell of the reference),
   an LSDA typeinfo's (tyid: only bound), or qbesljit's own (QSL_HOTCOUNT, QSL_HOT, QSL_HOTFN: the count, its SHot and
   the out-of-line helper, which qbesljit_put makes anew; QSL_DYNALLOC, QSL_DYNFREE: the dynamic allocs' helpers; QSL_OSRFN: on-stack replacement's;
   QSL_EHTLS: the 4-byte offset of this thread's EH flag from fs, which another process may have elsewhere). The exception tables' static parts are those
   qbesljit_link made the LSDA of. */
enum { QSL_SYM, QSL_CALL, QSL_TYPE, QSL_CELL, QSL_HOTCOUNT, QSL_HOT, QSL_HOTFN, QSL_DYNALLOC, QSL_DYNFREE, QSL_EHTLS, QSL_OSRFN };
typedef struct {
	size_t at;          /* offset in the code of the place sljit_set_const / sljit_set_jump_addr patch */
	int kind, tyid;
	int64_t off;
	void *item;         /* (a MIR_item_t; 0 for none) */
} QslRef;
typedef struct {
	const char *name;
	const unsigned char *code;
	size_t len;
	int hot;            /* the code counts for tiering (and its entry is a stub) */
	int dyn;            /* dynamic allocs: their area's slot at dynoff from the CFA (the FDE's personality is dynpers) */
	int64_t dynoff;
	QslRef *ref;
	size_t nref;
	int ehkind;         /* 0: no exception tables */
	QmslSite *site;     /* (offsets in the code) */
	size_t nsite;
	const unsigned char *act, *spec;
	size_t nact, nspec;
	int types, nty;
} QslFn;
/* the number of functions, and function n (its ref is allocated: free it); 0 when it is not linked */
size_t qbesljit_count(QbeSljit *);
int qbesljit_get(QbeSljit *, size_t n, QslFn *);
void *qbesljit_entry(QbeSljit *, size_t n);
/* Load a function saved by qbesljit_get: its code copied into executable memory and, when f->hot, a stub and a count
   made (with qbesljit_tier's count and hot()). Returns its index; qbesljit_entry gives its entry (the stub) at once.
   Then qbesljit_putlink patches its references with val[r] (each ref's value: a symbol's address plus off, a
   typeinfo's address for QSL_TYPE; ignored for tiering's own) and registers its unwind tables; qbesljit_putdone
   ends the load (GDB's JIT interface: the functions in one object), or qbesljit_drop forgets them all. -1 on
   failure. */
long qbesljit_put(QbeSljit *, const QslFn *f);
void qbesljit_putlink(QbeSljit *, size_t n, const uint64_t *val);
void qbesljit_putdone(QbeSljit *);

/* From qbemir.c, which keeps what they need (the unit's aggregate types, the personality wrappers): */
/* the C ABI class of aggregate type ty (qbemir-arch.h's AClass: on x86-64 QBE's amd64/sysv.c): in memory, or ncls
   parts, part n of class cls[n] at offset off[n] */
void qmsl_typclass(int ty, int *inmem, int *ncls, int cls[4], int off[4], uint64_t *size, uint64_t *align);
/* the personality for exception tables of kind 1 (C++: ehtype, ehpad, ...) or 2 (an eh.lp cleanup pad), which lands
   at the call's return address (qbemir.c, "exceptions"); 0 when the process has none */
void *qmsl_personality(int kind);
/* this thread's flag of a landed exception not yet taken (thread-local, initial-exec), and the number of calls with a
   landing pad from which a function tests it rather than the count of every thread's (qbemir.c, "exceptions") */
long *qmsl_ehflag(void);
int qmsl_ehshared(void);
/* the static parts of an LSDA (kind 1), and an LSDA from its parts (the call sites are sorted) */
void qmsl_ehacts(Fn *f, Blk **pads, int npads, int *padact, unsigned char **act, size_t *nact, unsigned char **spec,
                 size_t *nspec, int *types, int *nty);
unsigned char *qmsl_lsda(QmslSite *v, size_t nv, const unsigned char *act, size_t nact, int types, const uint64_t *ty,
                         int nty, const unsigned char *spec, size_t nspec);

#endif
