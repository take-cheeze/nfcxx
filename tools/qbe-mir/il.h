/* The IL as qbemir's translators see it, and its reader (il-parse.c; docs/notes/qbe-mir.md, "The reader").

   The IL is QBE's (https://c9x.me/compile/doc/il.html) with what Path B adds to it: exception tables (ehtype, ehpad,
   ...), jtab, xadd and cmpxchg, volatile loads. il_parse reads a unit and calls back with each definition; what it
   made lives in the Il until il_free. A function comes checked: its jumps go to blocks it has, each phi has one
   argument per predecessor, every operand is there and of the class its instruction takes.

   Pointers are of class l: qbemir's targets are all 64-bit. */
#ifndef QBEMIR_IL_H
#define QBEMIR_IL_H

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned int uint;
typedef struct Blk Blk;
typedef struct Fn Fn;

/* ---- classes ---- */
enum {
	Kx = -1,   /* none yet (a temporary not defined), or no operand (IlOp) */
	Kw,
	Kl,
	Ks,
	Kd,
	Ksb,       /* narrow arguments, parameters and results: in the order of Oargsb, Oparsb and Jretsb */
	Kub,
	Ksh,
	Kuh,
	Kc,        /* an aggregate */
	K0,        /* a function without a result */
};

/* ---- operations ----
   OP(name, the operand classes: a SIG_, in il-parse.c), in the order the translators' tables have the comparisons, and
   with parameters and arguments in the same order as each other. First those the IL names; from OP1 on, those the
   reader makes of other syntax (call, blit, arguments and parameters). */
#define IL_OPS(OP, OP1) \
	OP(add, NUM2) OP(sub, NUM2) OP(neg, NUM1) OP(div, NUM2) OP(mul, NUM2) \
	OP(rem, INT2) OP(udiv, INT2) OP(urem, INT2) OP(and, INT2) OP(or, INT2) OP(xor, INT2) \
	OP(sar, SHIFT) OP(shr, SHIFT) OP(shl, SHIFT) \
	/* atomics: xadd ADDR, ADDEND gives the old value; so does cmpxchg1 PAIR, DESIRED of the pair cmpxchg0 ADDR, EXPECTED */ \
	OP(xadd, ATOMIC) OP(cmpxchg0, ATOMIC) OP(cmpxchg1, INT2) \
	OP(ceqw, CMPW) OP(cnew, CMPW) OP(csgew, CMPW) OP(csgtw, CMPW) OP(cslew, CMPW) \
	OP(csltw, CMPW) OP(cugew, CMPW) OP(cugtw, CMPW) OP(culew, CMPW) OP(cultw, CMPW) \
	OP(ceql, CMPL) OP(cnel, CMPL) OP(csgel, CMPL) OP(csgtl, CMPL) OP(cslel, CMPL) \
	OP(csltl, CMPL) OP(cugel, CMPL) OP(cugtl, CMPL) OP(culel, CMPL) OP(cultl, CMPL) \
	OP(ceqs, CMPS) OP(cges, CMPS) OP(cgts, CMPS) OP(cles, CMPS) \
	OP(clts, CMPS) OP(cnes, CMPS) OP(cos, CMPS) OP(cuos, CMPS) \
	OP(ceqd, CMPD) OP(cged, CMPD) OP(cgtd, CMPD) OP(cled, CMPD) \
	OP(cltd, CMPD) OP(cned, CMPD) OP(cod, CMPD) OP(cuod, CMPD) \
	OP(storeb, STOREW) OP(storeh, STOREW) OP(storew, STOREW) OP(storel, STOREL) OP(stores, STORES) OP(stored, STORED) \
	OP(loadsb, LOADINT) OP(loadub, LOADINT) OP(loadsh, LOADINT) OP(loaduh, LOADINT) \
	OP(loadsw, LOADINT) OP(loaduw, LOADINT) OP(load, LOAD) \
	/* volatile loads: made once, in their place, also when the value is not used. In the order of the loads */ \
	OP(vloadsb, LOADINT) OP(vloadub, LOADINT) OP(vloadsh, LOADINT) OP(vloaduh, LOADINT) \
	OP(vloadsw, LOADINT) OP(vloaduw, LOADINT) OP(vload, LOAD) \
	OP(extsb, EXTW) OP(extub, EXTW) OP(extsh, EXTW) OP(extuh, EXTW) OP(extsw, EXTL) OP(extuw, EXTL) \
	OP(exts, EXTS) OP(truncd, TRUNCD) OP(stosi, FROMS) OP(stoui, FROMS) OP(dtosi, FROMD) OP(dtoui, FROMD) \
	OP(swtof, WTOF) OP(uwtof, WTOF) OP(sltof, LTOF) OP(ultof, LTOF) OP(cast, CAST) \
	OP(alloc4, INT1) OP(alloc8, INT1) OP(alloc16, INT1) \
	OP(vaarg, LOAD) OP(vastart, ADDR) OP(copy, NUM1) \
	OP(ehptr, EHREG) OP(ehsel, EHREG)   /* a landing pad's exception and selector */ \
	OP(dbgloc, DBGLOC) \
	OP1(nop, NONE) OP1(blit0, BLIT0) OP1(blit1, BLIT1) \
	OP1(par, NONE) OP1(parsb, NONE) OP1(parub, NONE) OP1(parsh, NONE) OP1(paruh, NONE) OP1(parc, NONE) OP1(pare, NONE) \
	OP1(arg, NUM1) OP1(argsb, ARGW) OP1(argub, ARGW) OP1(argsh, ARGW) OP1(arguh, ARGW) OP1(argc, ARGC) OP1(arge, INT1) \
	OP1(argv, NONE) OP1(call, LOAD)

enum {
	Oxxx,
#define OP(name, sig) O##name,
	IL_OPS(OP, OP)
#undef OP
	NOp,
	NIlOp = Onop,   /* below: the operations the IL names */
	Ocmpw = Oceqw,
	Ocmpl = Oceql,
	Ocmpl1 = Ocultl,
	Ocmps = Oceqs,
	Ocmpd = Oceqd,
	Ocmpd1 = Ocuod,
};

typedef struct {
	const char *name;
	signed char arg[2][4];   /* operand n's class by the instruction's: Kx none, KBAD the instruction has no such class */
} IlOp;
enum { KBAD = -2 };
extern const IlOp optab[NOp];

static inline int isstore(int o) { return Ostoreb <= o && o <= Ostored; }
static inline int isvload(int o) { return Ovloadsb <= o && o <= Ovload; }
static inline int ispar(int o) { return Opar <= o && o <= Opare; }
static inline int isarg(int o) { return Oarg <= o && o <= Oargv; }

/* how a block ends; the returns in the order of the classes */
enum {
	Jxxx,
	Jretw,
	Jretl,
	Jrets,
	Jretd,
	Jretsb,
	Jretub,
	Jretsh,
	Jretuh,
	Jretc,
	Jret0,
	Jjmp,
	Jjnz,
	Jjtab,
	Jhlt,
};
static inline int isret(int j) { return Jretw <= j && j <= Jret0; }
static inline int isretbh(int j) { return Jretsb <= j && j <= Jretuh; }

/* ---- operands ---- */
enum { RTmp, RCon, RInt, RType };
typedef struct {
	uint type : 3;
	uint val : 29;
} Ref;
enum { Tmp0 = 1 };   /* the first temporary: number 0 is R, no operand */

#define R        ((Ref){RTmp, 0})
#define TMP(x)   ((Ref){RTmp, (x)})
#define CON(x)   ((Ref){RCon, (x)})
#define TYPE(x)  ((Ref){RType, (x)})
#define INT(x)   ((Ref){RInt, (x) & 0x1fffffff})

static inline int req(Ref a, Ref b) { return a.type == b.type && a.val == b.val; }
/* the kind of r, or -1 for R */
static inline int rtype(Ref r) { return r.type == RTmp && r.val == 0 ? -1 : (int)r.type; }
/* an RInt's value */
static inline int rsval(Ref r) { return (int)(r.val ^ 0x10000000) - 0x10000000; }

typedef struct {
	char *name;   /* (without the %) */
	short cls;
} Tmp;

enum { SThr = 1, SExt = 2 };   /* `thread` and `extern` before a symbol */
typedef struct {
	enum { CBits, CAddr } type;
	struct {
		int type;     /* SThr | SExt */
		char *name;   /* as the IL spells it, without the $. The Il has each name once: the same symbol, the same pointer */
	} sym;
	union {
		int64_t i;
		double d;
		float s;
	} bits;
	char flt;   /* the constant is written s_ (1) or d_ (2) */
} Con;

/* ---- functions ---- */
typedef struct {
	uint op : 30;
	uint cls : 2;
	Ref to;
	Ref arg[2];
} Ins;

typedef struct Phi Phi;
struct Phi {
	Ref to;
	short cls;
	int visit;   /* (the translators') */
	uint narg;
	Ref *arg;
	Blk **blk;
	Phi *link;
};

/* where an exception thrown by a call of the block goes: out of the function (or to std::terminate when it is
   ehnoexcept), to the landing pad ehlp, or to std::terminate */
enum { EhDefault, EhPad, EhTerm };

struct Blk {
	Phi *phi;
	Ins *ins;
	uint nins;
	struct {
		short type;
		Ref arg;
	} jmp;
	Blk *s1, *s2;
	Blk **tab;   /* jtab: jmp.arg below ntab goes to tab[it], else to s1 (s2 is 0) */
	uint ntab;
	Blk *link;   /* the next block */
	uint id;     /* 0 to nblk - 1 */
	char *name;
	/* exception tables: ehpad says the block is a landing pad, whose action chain is ehact: type ids, and -K for the filter
	   of its own exception specification K (ehspecs[K-1]); ehclean, that it also runs cleanups */
	Blk *ehlp;
	char ehmode;
	char ehpad;
	char ehclean;
	int *ehact;
	uint nehact;
	struct EhList {
		int *ids;
		uint n;
	} *ehspecs;
	uint nehspecs;
};

typedef struct {
	char export;
	char thread;
	int align;
	char *sec;     /* the section's name, with its quotes, or 0 */
} Lnk;

struct Fn {
	char *name;
	Lnk lnk;
	Blk *start;
	uint nblk;
	Tmp *tmp;      /* from Tmp0 */
	int ntmp;
	Con *con;
	int ncon;
	int retty;     /* the aggregate it returns (Il.typ), or -1 */
	char vararg;
	/* exception tables. ehtab: the function has some (an eh... line); ehnoexc: what leaves a call without a landing pad
	   calls std::terminate; ehty[id]: type id's typeinfo symbol, 0 for a catch-all (ids start at 1); ehspec: the type ids
	   of its dynamic exception specification; ehnothrow: callees that let no exception out (names as in Con.sym);
	   ehpads: its landing pads */
	char ehtab;
	char ehnoexc;
	char **ehty;
	uint nehty;
	int *ehspec;
	uint nehspec;
	char **ehnothrow;
	uint nehnothrow;
	Blk **ehpads;
	uint nehpad;
	Blk *eh_lp;    /* or, without them, the landing pad of all its calls: a block named eh.lp */
};

/* p's argument from b, a predecessor of its block */
static inline Ref
phiarg(const Phi *p, const Blk *b)
{
	uint n;

	for (n = 0; p->blk[n] != b; n++)
		assert(n + 1 < p->narg);
	return p->arg[n];
}

/* ---- types and data ---- */
enum { NField = 32 };   /* the members kept of a struct (what a C ABI classifies is shorter: larger ones go in memory) */
typedef struct {
	enum { FEnd, Fb, Fh, Fw, Fl, Fs, Fd, FPad, FTyp } type;
	uint len;   /* its size, or for FTyp its number in Il.typ */
} Field;
typedef struct {
	char *name;
	char isdark;    /* only a size and an alignment */
	char isunion;
	int align;      /* log2 */
	uint64_t size;
	uint nunion;    /* the alternatives of a union; 1 for a struct, 0 for a dark type */
	Field (*fields)[NField + 1];   /* each ends with FEnd */
} Typ;

/* A data definition comes as a DStart (name, lnk), its items, and a DEnd */
typedef struct {
	enum { DStart, DEnd, DB, DH, DW, DL, DZ } type;
	char *name;
	Lnk *lnk;
	char isref;
	char isstr;
	union {
		int64_t num;
		double fltd;
		float flts;
		char *str;   /* with its quotes and escapes */
		struct {
			char *name;
			int64_t off;
		} ref;
	} u;
} Dat;

/* ---- the reader ---- */
typedef struct Il {
	Typ *typ;           /* the unit's types; a type refers only to earlier ones */
	int ntyp;
	char err[1024];     /* il_parse's error: "line N: what" */
	struct IlMem *mem;  /* what il_free frees: everything the reader made */
	size_t left;
} Il;

/* Read a unit into il (zeroed, or freed by il_free): 0, or -1 with il->err set. The callbacks get each `dbgfile`'s name
   (with its quotes, and only for the call), data item and function; they may leave il_parse by longjmp. */
int il_parse(Il *il, const char *text, size_t len, void (*dbgfile)(char *), void (*data)(Dat *), void (*func)(Fn *));
void il_free(Il *il);

#endif
