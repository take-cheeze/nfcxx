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
/* Functions compiled, functions refused, and the time spent in qbesljit_fn (ms). */
void qbesljit_stats(QbeSljit *, size_t *made, size_t *refused, double *ms);
/* GDB's JIT interface (qbemir-elf.h), set before qbesljit_link: each qbesljit_link registers the functions it linked,
   with their unwind tables and their tier-up stubs ("NAME [entry]"), as one object; qbesljit_free removes them. */
void qbesljit_gdb(QbeSljit *, int on);
/* the source file (the IL's dbgfile) of the functions qbesljit_fn makes next, or 0: their dbgloc lines become the line
   table GDB gets (a label at each), as MIR's marks do for MIR's code */
void qbesljit_srcfile(QbeSljit *, const char *file);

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
typedef struct { uint64_t start, len, lp, act; } QmslSite;
void qmsl_ehacts(Fn *f, Blk **pads, int npads, int *padact, unsigned char **act, size_t *nact, unsigned char **spec,
                 size_t *nspec, int *types, int *nty);
unsigned char *qmsl_lsda(QmslSite *v, size_t nv, const unsigned char *act, size_t nact, int types, const uint64_t *ty,
                         int nty, const unsigned char *spec, size_t nspec);

#endif
