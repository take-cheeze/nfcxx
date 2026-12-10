/* qbesljit: qbemir's sljit baseline tier (docs/notes/qbe-mir.md, "sljit tier"). Internal to qbemir.c.

   A function of QBE's parsed IL that sljit can take (qbesljit.c says which) is compiled straight to machine code by
   sljit (3rd/sljit), every temporary in a stack slot: no optimization, and no MIR function for it. Its references
   to symbols (data, functions, its own unit's included) are left as patchable constants and calls, bound to MIR
   items by name while the unit's module is written and patched with their addresses once MIR_link has given them.
   MIR's code reaches an sljit function by its address (an import qbemir answers with it). */
#ifndef QBESLJIT_H
#define QBESLJIT_H

#include <stddef.h>

typedef struct QbeSljit QbeSljit;
typedef struct Fn Fn;

QbeSljit *qbesljit_new(void);
void qbesljit_free(QbeSljit *);
/* f's machine code, or 0 when sljit does not take f (QBEMIR_SLJIT_DEBUG in the environment prints why) */
void *qbesljit_fn(QbeSljit *, Fn *f);
/* The symbols the functions compiled since the last bind refer to: item(name) is the MIR item of each name as the IL
   spells it (a MIR_item_t; an import, or a forward of a definition of the unit). */
void qbesljit_bind(QbeSljit *, void *(*item)(const char *name));
/* Forget the functions compiled since the last bind (their unit failed). */
void qbesljit_drop(QbeSljit *);
/* After MIR_link: each reference patched with its item's address. */
void qbesljit_link(QbeSljit *);
/* A function by name (the IL's spelling, without $), or 0. */
void *qbesljit_sym(QbeSljit *, const char *name);
/* Functions compiled, functions refused, and the time spent in qbesljit_fn (ms). */
void qbesljit_stats(QbeSljit *, size_t *made, size_t *refused, double *ms);

#endif
