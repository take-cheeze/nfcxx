/* qbecont: continuation functions of QBE IL (docs/notes/qbe-mir.md, "On-stack replacement"). Internal to qbemir.

   For a function f and a block B of it, the continuation of f at B is a function of its own, made from f's parsed IL:
   its body is what f does from B's first instruction on (after B's phis), its one parameter is a buffer that holds the
   temporaries live there, and it returns what f returns. A frame of f that stands at B's start can call it with its
   live values and return the result: that is on-stack replacement when the frame is the sljit tier's and the
   continuation MIR's (qbemir-osr.c), and a mid-function exit when the frame is a specialized copy of f whose guard
   failed (qbecont_exit). No stack map is needed: what the frame has to hand over is named by QBE's own liveness
   (live.c's filllive), and f's stack slots stay where they are, in the calling frame, which outlives the call (an
   alloc's result is a temporary like any other, so their addresses are handed over as values). */
#ifndef QBECONT_H
#define QBECONT_H

#include <stddef.h>

/* (all.h's) */
typedef struct Fn Fn;
typedef struct Blk Blk;
typedef struct Ref Ref;

/* a temporary live at the continuation's start: its name in f, its class (Kw, Kl, Ks, Kd) and its place in the buffer */
typedef struct {
	const char *name;   /* (f's: QBE's pool) */
	int tmp;            /* its number in f */
	int cls;
	long off;
} QbeContLive;

typedef struct {
	QbeContLive *live;  /* (malloc: qbecont_free) */
	size_t nlive;
	long size;          /* the buffer's size in bytes (8 a temporary) */
	int ret;            /* f's return: the jump type of its returns (Jretw.., Jret0) */
} QbeCont;

/* where a live temporary is in the buffer: at 8 times its number in f (the sljit tier's frame keeps its temporaries'
   slots so, qbesljit.c's tslot), or the live ones only, one after another in the order of their numbers */
enum { QBECONT_BYTMP, QBECONT_DENSE };

/* Block number n of f in the IL's order (0: the start), or 0. */
Blk *qbecont_blkat(Fn *f, long n);
/* The block of f named name (without @), or 0. */
Blk *qbecont_blknamed(Fn *f, const char *name);
/* A copy of f that shares nothing with it but names and tables no pass writes (QBE's pool: as long as f lives). */
Fn *qbecont_clone(Fn *f);
/* Make f the continuation of f at b, named name: a function `name(l buffer)` of f's result. f is changed in place
   (clone it first to keep it). On success 0, and *c describes the buffer; otherwise why not (a static string), and f
   is unchanged except that fillcfg has renumbered its blocks. Refused: a variadic function, an aggregate result, an
   env parameter, an eh.lp landing pad, a use of __pathb_retaddr, __pathb_frameaddr or __pathb_sp, b the start block
   or a landing pad, a landing pad with phis, a read of the landed exception (ehptr, ehsel) reachable from b without
   a landing, and landing pads in IL that is not in SSA form (live.c counts a pad's values live at the end of the
   calling block). */
const char *qbecont_make(Fn *f, Blk *b, int layout, const char *name, QbeCont *c);
/* In spec, a specialized copy of a function f, make the edge from block from to block to (a guard's failing side) a
   mid-function exit to the continuation c of f named name: a new block that stores the live temporaries in a buffer
   of its own, calls name(buffer) and returns its result. val(arg, spec, l) gives the value in spec of f's live
   temporary l (a Ref of spec; a constant is fine), or says with a Ref of type RType that there is none; with val 0
   it is the temporary of spec with the same name. The caller promises that at the end of from, spec has done exactly
   what f has done when it reaches the continuation's block (nothing of that block yet). 0, or why not (a static
   string; spec is unchanged then). */
const char *qbecont_exit(Fn *spec, Blk *from, Blk *to, const char *name, const QbeCont *c,
                         Ref (*val)(void *arg, Fn *spec, const QbeContLive *l), void *arg);
void qbecont_free(QbeCont *c);

#endif
