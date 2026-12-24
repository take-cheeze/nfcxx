/* The IL reader (il.h): one pass over the text, a function's checks at its closing brace.

   A name (%t, @b, $g, :t) is looked up once, in one table for the unit, whose entry says which temporary and block it is
   in the function being read (by that function's number, so nothing is cleared between functions: Path B names the
   temporaries of every function alike) and which type of the unit. Everything is allocated from the Il's memory, the
   tables too, so an error, or a callback that leaves by longjmp, needs no cleaning up here.

   An error is recorded once (the first one) and turns the rest of the text into its end, so that every loop here stops;
   the functions that can fail return -1 then. There is no global state but the constant tables. */

#include <ctype.h>
#include <pthread.h>
#include <stdarg.h>

#include "il.h"

typedef unsigned char uchar;

/* ---- the operations' operand classes, by the instruction's class w, l, s, d ---- */
#define ROW(w, l, s, d) {[Kw] = w, [Kl] = l, [Ks] = s, [Kd] = d}
#define NO ROW(Kx, Kx, Kx, Kx)
#define B KBAD
#define SIG_NUM2   {ROW(Kw, Kl, Ks, Kd), ROW(Kw, Kl, Ks, Kd)}
#define SIG_NUM1   {ROW(Kw, Kl, Ks, Kd), NO}
#define SIG_INT2   {ROW(Kw, Kl, B, B), ROW(Kw, Kl, B, B)}
#define SIG_INT1   {ROW(Kw, Kl, B, B), NO}
#define SIG_SHIFT  {ROW(Kw, Kl, B, B), ROW(Kw, Kw, B, B)}
#define SIG_ATOMIC {ROW(Kl, Kl, B, B), ROW(Kw, Kl, B, B)}
#define SIG_CMPW   {ROW(Kw, Kw, B, B), ROW(Kw, Kw, B, B)}
#define SIG_CMPL   {ROW(Kl, Kl, B, B), ROW(Kl, Kl, B, B)}
#define SIG_CMPS   {ROW(Ks, Ks, B, B), ROW(Ks, Ks, B, B)}
#define SIG_CMPD   {ROW(Kd, Kd, B, B), ROW(Kd, Kd, B, B)}
#define SIG_STOREW {ROW(Kw, B, B, B), ROW(Kl, B, B, B)}   /* (what has no result is of class w) */
#define SIG_STOREL {ROW(Kl, B, B, B), ROW(Kl, B, B, B)}
#define SIG_STORES {ROW(Ks, B, B, B), ROW(Kl, B, B, B)}
#define SIG_STORED {ROW(Kd, B, B, B), ROW(Kl, B, B, B)}
#define SIG_LOADINT {ROW(Kl, Kl, B, B), NO}
#define SIG_LOAD   {ROW(Kl, Kl, Kl, Kl), NO}
#define SIG_EXTW   {ROW(Kw, Kw, B, B), NO}
#define SIG_EXTL   {ROW(B, Kw, B, B), NO}
#define SIG_EXTS   {ROW(B, B, B, Ks), NO}
#define SIG_TRUNCD {ROW(B, B, Kd, B), NO}
#define SIG_FROMS  {ROW(Ks, Ks, B, B), NO}
#define SIG_FROMD  {ROW(Kd, Kd, B, B), NO}
#define SIG_WTOF   {ROW(B, B, Kw, Kw), NO}
#define SIG_LTOF   {ROW(B, B, Kl, Kl), NO}
#define SIG_CAST   {ROW(Ks, Kd, Kw, Kl), NO}
#define SIG_ADDR   {ROW(Kl, B, B, B), NO}
#define SIG_EHREG  {ROW(B, Kx, B, B), NO}
#define SIG_DBGLOC {ROW(Kw, B, B, B), ROW(Kw, B, B, B)}
#define SIG_NONE   {NO, NO}
#define SIG_BLIT0  {ROW(Kl, B, B, B), ROW(Kl, B, B, B)}
#define SIG_BLIT1  {ROW(Kw, B, B, B), NO}
#define SIG_ARGW   {ROW(Kw, B, B, B), NO}
#define SIG_ARGC   {NO, ROW(Kl, Kl, B, B)}

const IlOp optab[NOp] = {
#define OP(name, sig) [O##name] = {#name, SIG_##sig},
	IL_OPS(OP, OP)
#undef OP
};
#undef B

/* ---- memory ---- */
struct IlMem {
	struct IlMem *next;
	size_t n;
	_Alignas(16) char b[];
};
enum { CHUNK = 64 << 10 };

static void *
mem(Il *il, size_t n)
{
	struct IlMem *m;
	size_t z;

	n = (n + 7) & ~(size_t)7;
	if (n <= il->left)
		return il->mem->b + il->mem->n - (il->left -= n) - n;
	z = n > CHUNK / 4 ? n : CHUNK - sizeof *m;
	if (!(m = malloc(sizeof *m + z))) {
		fprintf(stderr, "qbemir: out of memory\n");
		abort();
	}
	m->n = z;
	if (z == n && il->mem) {   /* a large one: behind the chunk in use, which has room left */
		m->next = il->mem->next;
		il->mem->next = m;
		return m->b;
	}
	m->next = il->mem;
	il->mem = m;
	il->left = z - n;
	return m->b;
}

static void *
zmem(Il *il, size_t n)
{
	return memset(mem(il, n), 0, n);
}

void
il_free(Il *il)
{
	struct IlMem *m;

	while ((m = il->mem)) {
		il->mem = m->next;
		free(m);
	}
	il->left = 0;
	il->typ = 0;
	il->ntyp = 0;
}

/* room for one more in the array v of n elements, *cap allocated (the old one stays, unused, in il's memory) */
#define GROW(il, v, n, cap) ((n) < (cap) ? (void)0 : (void)((v) = grow(il, v, n, &(cap), sizeof *(v))))
static void *
grow(Il *il, void *v, uint n, uint *cap, size_t sz)
{
	void *w;

	*cap = n < 8 ? 16 : 2 * n;
	w = mem(il, *cap * sz);
	return n ? memcpy(w, v, n * sz) : w;
}

static void *
dup(Il *il, const void *v, size_t n)
{
	return n ? memcpy(mem(il, n), v, n) : 0;
}

/* ---- tokens ---- */
enum {
	/* up to NIlOp: an operation */
	Tblit = NIlOp, Tcall, Tphi, Tjmp, Tjnz, Tjtab, Tret, Thlt, Tenv,
	Tehtype, Tehpad, Tehunwind, Tehnoexc, Tehspec, Tehspecpad, Tehnothrow,
	Texport, Tthread, Textern, Tcommon, Tfunc, Ttype, Tdata, Tsection, Talign, Tdbgfile,
	Tl, Tw, Th, Tb, Td, Ts, Tz, Tsb, Tub, Tsh, Tuh, Tdots,
	Nkw,
	/* with a value: P's num, flt and dbl, or s, len and hash */
	Tint = Nkw, Tflts, Tfltd, Ttmp, Tlbl, Tglo, Ttyp, Tstr,
	Tplus, Teq, Tcomma, Tlparen, Trparen, Tlbrace, Trbrace, Tnl, Teof,
	Ntok
};

static const char *const tokname[Ntok] = {
#define OP(name, sig) [O##name] = #name,
#define OP1(name, sig)
	IL_OPS(OP, OP1)
#undef OP
#undef OP1
	[Tblit] = "blit", [Tcall] = "call", [Tphi] = "phi", [Tjmp] = "jmp", [Tjnz] = "jnz", [Tjtab] = "jtab", [Tret] = "ret",
	[Thlt] = "hlt", [Tenv] = "env", [Tehtype] = "ehtype", [Tehpad] = "ehpad", [Tehunwind] = "ehunwind",
	[Tehnoexc] = "ehnoexcept", [Tehspec] = "ehspec", [Tehspecpad] = "ehspecpad", [Tehnothrow] = "ehnothrow",
	[Texport] = "export", [Tthread] = "thread", [Textern] = "extern", [Tcommon] = "common", [Tfunc] = "function",
	[Ttype] = "type", [Tdata] = "data", [Tsection] = "section", [Talign] = "align", [Tdbgfile] = "dbgfile",
	[Tl] = "l", [Tw] = "w", [Th] = "h", [Tb] = "b", [Td] = "d", [Ts] = "s", [Tz] = "z",
	[Tsb] = "sb", [Tub] = "ub", [Tsh] = "sh", [Tuh] = "uh", [Tdots] = "...",
	/* (these are not words, only named in messages) */
	[Tint] = "an integer", [Tflts] = "a float", [Tfltd] = "a double", [Ttmp] = "a temporary", [Tlbl] = "a label",
	[Tglo] = "a symbol", [Ttyp] = "a type", [Tstr] = "a string", [Tplus] = "+", [Teq] = "=", [Tcomma] = ",",
	[Tlparen] = "(", [Trparen] = ")", [Tlbrace] = "{", [Trbrace] = "}", [Tnl] = "the end of the line",
	[Teof] = "the end of the file",
};

/* words that are another one's operation */
static const struct { const char *s; int t; } alias[] = {
	{"loadw", Oloadsw}, {"loadl", Oload}, {"loads", Oload}, {"loadd", Oload}, {"alloc1", Oalloc4}, {"alloc2", Oalloc4},
};

/* a character of a name; HASH1 folds it into the name's hash */
static const uchar idch[256] = {
	['a' ... 'z'] = 1, ['A' ... 'Z'] = 1, ['0' ... '9'] = 1, ['$'] = 1, ['.'] = 1, ['_'] = 1,
};
#define HASH1(h, c) ((h) * 17 + (c))
#define SPREAD(h) ((h) * 0x9e3779b1u >> 16)   /* its bits for a table's index */

/* the words, by hash (open addressing), made once */
enum { KWTAB = 1024 };
static struct Word { const char *s; int t; } kwtab[KWTAB];

static void
kwadd(const char *s, int t)
{
	uint h = 0, i;

	for (const char *p = s; *p; p++)
		h = HASH1(h, (uchar)*p);
	for (i = SPREAD(h) % KWTAB; kwtab[i].s; i = (i + 1) % KWTAB)
		;
	kwtab[i] = (struct Word){s, t};
}

static void
kwinit(void)
{
	for (int t = Oxxx + 1; t < Nkw; t++)
		kwadd(tokname[t], t);
	for (size_t a = 0; a < sizeof alias / sizeof alias[0]; a++)
		kwadd(alias[a].s, alias[a].t);
}

/* ---- the reader's state ---- */
typedef struct Name Name;
struct Name {
	uint tfn, tmp;   /* the temporary of that name in function number tfn */
	uint bfn;
	Blk *blk;        /* the block, in function number bfn */
	int typ;         /* the type's number + 1 */
	uint len;
	char s[];
};

typedef struct {
	Il *il;
	const uchar *p, *e;   /* the text not read yet; *e is 0 */
	int line, tline;      /* of p, and of the token */
	int bad;
	/* the token, not consumed yet */
	int tok;
	int64_t num;
	float flt;
	double dbl;
	const uchar *s;
	uint len, hash;
	/* the unit's names */
	struct NameSlot { uint hash; Name *n; } *name;
	uint nname, namecap;
	uint typcap;
	/* the function */
	Fn *fn;
	uint fno;
	int rcls;
	Blk *b, **blink;
	Phi **plink;
	Ins *ins;             /* the block's instructions so far */
	uint nins, inscap;
	Tmp *tmp;
	uint ntmp, tmpcap;
	Con *con;
	uint ncon, concap;
	struct ConSlot { uint fno, con; } *conh;
	uint conhcap;
	uint ehtycap;
	/* the line's list: a phi's arguments and blocks, a jtab's table, an eh line's ids */
	Ref *arg;
	Blk **blk;
	int *id;
	char **sym;
	uint argcap, blkcap, idcap, symcap;
} P;

static int __attribute__((format(printf, 2, 3)))
err(P *p, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (!p->bad) {
		n = snprintf(p->il->err, sizeof p->il->err, "line %d: ", p->tline);
		if (n >= 0 && (size_t)n < sizeof p->il->err) {
			va_start(ap, fmt);
			vsnprintf(p->il->err + n, sizeof p->il->err - n, fmt, ap);
			va_end(ap);
		}
	}
	p->bad = 1;
	p->p = p->e;
	p->tok = Teof;
	return -1;
}

/* s_ or d_ and a number (p at the number), as strtof and strtod read it */
static int
lexflt(P *p, const uchar *s, int dbl)
{
	char buf[128], *end;
	size_t n = 0;

	while (isspace(*s))
		s++;
	for (; isalnum(*s) || *s == '.' || ((*s == '+' || *s == '-') && (n == 0 || strchr("eEpP", buf[n-1]))); s++) {
		if (n == sizeof buf - 1)
			return err(p, "invalid floating point constant"), Teof;
		buf[n++] = *s;
	}
	buf[n] = 0;
	if (dbl)
		p->dbl = strtod(buf, &end);
	else
		p->flt = strtof(buf, &end);
	if (n == 0 || *end)
		return err(p, "invalid floating point constant %s", buf), Teof;
	p->p = s;
	return dbl ? Tfltd : Tflts;
}

/* a quoted string at s, with its quotes, as token t */
static int
lexstr(P *p, const uchar *s, int t)
{
	uint h = 0;

	p->s = s++;
	for (; *s != '"'; s++) {
		if (*s == '\\')
			s++;
		if (s >= p->e)
			return err(p, "unterminated string"), Teof;
	}
	p->p = ++s;
	p->len = s - p->s;
	if (t == Tglo)
		for (s = p->s; s < p->p; s++)
			h = HASH1(h, *s);
	p->hash = h;
	return t;
}

static int
lex(P *p)
{
	const uchar *s = p->p, *a;
	uint64_t n;
	uint h, i;
	int t, neg;

	while (*s == ' ' || *s == '\t')
		s++;
	p->tline = p->line;
	switch (*s) {
	case 0:
		if (s < p->e)
			break;
		p->p = s;
		return Teof;
	case '#':
		if (!(s = memchr(s, '\n', p->e - s))) {
			p->p = p->e;
			return Tnl;
		}
		/* fall through */
	case '\n':
		p->line++;
		p->p = s + 1;
		return Tnl;
	case ',': p->p = s + 1; return Tcomma;
	case '(': p->p = s + 1; return Tlparen;
	case ')': p->p = s + 1; return Trparen;
	case '{': p->p = s + 1; return Tlbrace;
	case '}': p->p = s + 1; return Trbrace;
	case '=': p->p = s + 1; return Teq;
	case '+': p->p = s + 1; return Tplus;
	case '%': t = Ttmp; s++; goto Name;
	case '@': t = Tlbl; s++; goto Name;
	case ':': t = Ttyp; s++; goto Name;
	case '$':
		t = Tglo;
		if (*++s == '"')
			return lexstr(p, s, t);
	Name:
		if (idch[*s] && !isdigit(*s) && *s != '$')
			goto Word;
		break;
	case '"':
		return lexstr(p, s, Tstr);
	case '-':
	case '0' ... '9':
		neg = *s == '-';
		s += neg;
		if (!isdigit(*s))
			return err(p, "integer expected after -"), Teof;
		for (n = 0; isdigit(*s); s++)
			n = 10 * n + (*s - '0');
		p->num = (int64_t)(neg ? -n : n);
		p->p = s;
		return Tint;
	case 's':
	case 'd':
		if (s[1] == '_')
			return lexflt(p, s + 2, *s == 'd');
		/* fall through */
	case '.':
	case '_':
	case 'a' ... 'c':
	case 'e' ... 'r':
	case 't' ... 'z':
	case 'A' ... 'Z':
		t = 0;
	Word:
		a = s;
		h = *s++;
		while (idch[*s]) {
			h = HASH1(h, *s);
			s++;
		}
		p->s = a;
		p->len = s - a;
		p->hash = h;
		p->p = s;
		if (t)
			return t;
		for (i = SPREAD(h) % KWTAB; kwtab[i].s; i = (i + 1) % KWTAB)
			if (strncmp(kwtab[i].s, (const char *)a, s - a) == 0 && !kwtab[i].s[s - a])
				return kwtab[i].t;
		return err(p, "unknown keyword %.*s", (int)(s - a), a), Teof;
	}
	return err(p, isprint(*s) ? "invalid character %c" : "invalid character \\%03o", *s), Teof;
}

static inline void
adv(P *p)
{
	p->tok = lex(p);
}

/* skip ends of lines, where one may come in the middle of a definition */
static inline void
nl(P *p)
{
	while (p->tok == Tnl)
		adv(p);
}

static inline void
advnl(P *p)
{
	adv(p);
	nl(p);
}

static int
unexpected(P *p, const char *what)
{
	return err(p, "%s expected, got %s", what, tokname[p->tok]);
}

/* token t, and past it */
static inline int
want(P *p, int t)
{
	if (p->tok != t)
		return unexpected(p, tokname[t]);
	adv(p);
	return 0;
}

/* the token's string, in il's memory */
static char *
tokstr(P *p)
{
	char *s = mem(p->il, p->len + 1);

	memcpy(s, p->s, p->len);
	s[p->len] = 0;
	return s;
}

/* the token's name (of any kind) in the unit's table */
static Name *
name(P *p)
{
	struct NameSlot *old = p->name, *s;
	uint i, m, cap = p->namecap;
	Name *n;

	if (p->nname >= cap / 2) {
		p->namecap = cap ? 4 * cap : 256;
		p->name = zmem(p->il, p->namecap * sizeof *p->name);
		m = p->namecap - 1;
		for (s = old; s < old + cap; s++)
			if (s->n) {
				for (i = SPREAD(s->hash) ^ s->hash; p->name[i & m].n; i++)
					;
				p->name[i & m] = *s;
			}
	}
	m = p->namecap - 1;
	for (i = SPREAD(p->hash) ^ p->hash; (n = (s = &p->name[i & m])->n); i++)
		if (s->hash == p->hash && n->len == p->len && memcmp(n->s, p->s, p->len) == 0)
			return n;
	n = mem(p->il, sizeof *n + p->len + 1);
	*n = (Name){.len = p->len};
	memcpy(n->s, p->s, p->len);
	n->s[p->len] = 0;
	*s = (struct NameSlot){p->hash, n};
	p->nname++;
	return n;
}

/* ---- a function's operands and blocks ---- */
static Ref
tmpref(P *p)
{
	Name *n = name(p);

	if (n->tfn != p->fno) {
		GROW(p->il, p->tmp, p->ntmp, p->tmpcap);
		p->tmp[p->ntmp] = (Tmp){n->s, Kx};
		n->tfn = p->fno;
		n->tmp = p->ntmp++;
	}
	return TMP(n->tmp);
}

static Blk *
blkref(P *p)
{
	Name *n = name(p);

	if (n->bfn != p->fno) {
		n->bfn = p->fno;
		n->blk = zmem(p->il, sizeof *n->blk);
		n->blk->id = p->fn->nblk++;
		n->blk->name = n->s;
	}
	return n->blk;
}

static inline uint
conhash(const Con *c)
{
	return (((uint64_t)c->bits.i ^ (uintptr_t)c->sym.name) * 0x9e3779b97f4a7c15u) >> 40;
}

/* the constant c of the function, one for all its uses */
static Ref
conref(P *p, const Con *c)
{
	struct ConSlot *s;
	const Con *d;
	uint i, m;

	if (p->ncon >= p->conhcap / 2) {
		p->conhcap = p->conhcap ? 4 * p->conhcap : 128;
		p->conh = zmem(p->il, p->conhcap * sizeof *p->conh);
		m = p->conhcap - 1;
		for (uint n = 0; n < p->ncon; n++) {
			for (i = conhash(&p->con[n]); p->conh[i & m].fno == p->fno; i++)
				;
			p->conh[i & m] = (struct ConSlot){p->fno, n};
		}
	}
	m = p->conhcap - 1;
	for (i = conhash(c); (s = &p->conh[i & m])->fno == p->fno; i++) {
		d = &p->con[s->con];
		if (d->bits.i == c->bits.i && d->sym.name == c->sym.name && d->sym.type == c->sym.type && d->flt == c->flt)
			return CON(s->con);
	}
	GROW(p->il, p->con, p->ncon, p->concap);
	p->con[p->ncon] = *c;
	*s = (struct ConSlot){p->fno, p->ncon};
	return CON(p->ncon++);
}

/* an operand: a temporary, a number, or [extern] [thread] $sym */
static int
operand(P *p, Ref *r)
{
	Con c = {.type = CBits};

	switch (p->tok) {
	case Ttmp:
		*r = tmpref(p);
		adv(p);
		return 0;
	case Tint:
		c.bits.i = p->num;
		break;
	case Tflts:
		c.bits.s = p->flt;
		c.flt = 1;
		break;
	case Tfltd:
		c.bits.d = p->dbl;
		c.flt = 2;
		break;
	default:
		for (; p->tok == Textern || p->tok == Tthread; adv(p))
			c.sym.type |= p->tok == Textern ? SExt : SThr;
		if (p->tok != Tglo)
			return unexpected(p, "an operand");
		c.type = CAddr;
		c.sym.name = name(p)->s;
	}
	*r = conref(p, &c);
	adv(p);
	return 0;
}

/* a class, or an aggregate type (Kc and its number) */
static int
class(P *p, int *ty)
{
	int k;

	switch (p->tok) {
	case Tw: k = Kw; break;
	case Tl: k = Kl; break;
	case Ts: k = Ks; break;
	case Td: k = Kd; break;
	case Tsb: k = Ksb; break;
	case Tub: k = Kub; break;
	case Tsh: k = Ksh; break;
	case Tuh: k = Kuh; break;
	case Ttyp:
		k = Kc;
		if ((*ty = name(p)->typ - 1) < 0)
			return err(p, "undefined type :%.*s", (int)p->len, p->s);
		break;
	default:
		return unexpected(p, "a class");
	}
	adv(p);
	return k;
}

static inline Ins *
insadd(P *p, int op, int k, Ref to, Ref a, Ref b)
{
	GROW(p->il, p->ins, p->nins, p->inscap);
	p->ins[p->nins] = (Ins){op, k, to, {a, b}};
	return &p->ins[p->nins++];
}

/* (CLASS NAME, env NAME, ...): a call's arguments, or a function's parameters (*vararg: the list ends with ...) */
static int
arglist(P *p, int call, char *vararg)
{
	int k, ty, env = 0;
	char dots = 0;
	Ref r;

	if (want(p, Tlparen))
		return -1;
	while (p->tok != Trparen) {
		if (dots && !call)
			return err(p, "no parameters allowed after ...");
		if (p->tok == Tdots) {
			if (dots)
				return err(p, "only one ... allowed");
			dots = 1;
			if (call)
				insadd(p, Oargv, Kw, R, R, R);
			adv(p);
		} else {
			if (p->tok == Tenv) {
				if (env)
					return err(p, "only one environment allowed");
				env = 1;
				adv(p);
				k = K0;
			} else if ((k = class(p, &ty)) < 0)
				return -1;
			if (!call && p->tok != Ttmp)
				return unexpected(p, "a parameter's name");
			if (operand(p, &r))
				return -1;
			if (k == K0)
				call ? insadd(p, Oarge, Kl, R, r, R) : insadd(p, Opare, Kl, r, R, R);
			else if (k == Kc)
				call ? insadd(p, Oargc, Kl, R, TYPE(ty), r) : insadd(p, Oparc, Kl, r, TYPE(ty), R);
			else if (k >= Ksb)
				call ? insadd(p, Oargsb + (k - Ksb), Kw, R, r, R) : insadd(p, Oparsb + (k - Ksb), Kw, r, R, R);
			else
				call ? insadd(p, Oarg, k, R, r, R) : insadd(p, Opar, k, r, R, R);
		}
		if (p->tok != Trparen && want(p, Tcomma))
			return -1;
	}
	adv(p);
	if (vararg)
		*vararg = dots;
	return 0;
}

/* ---- exception tables ----
     ehtype ID $sym | ehtype ID 0   type ID (from 1) of the function's catch clauses: its typeinfo, 0 for catch (...)
     ehnoexcept                     an exception that leaves a call without a landing pad calls std::terminate
     ehspec ID...                   the function's dynamic exception specification: the types it allows. Every landing
                                    pad's action chain ends with its filter, unless the pad has specifications of its own
     ehpad CLEANUP ID...            this block is a landing pad: its action chain in order, and 1 when it runs cleanups
                                    too. An ID is a catch clause's type, or -K, the filter of the pad's specification K
     ehunwind @pad | ehunwind 0     the calls of this block unwind to @pad, or call std::terminate
     ehspecpad @pad K ID...         specification K (from 1) of the landing pad's own
     ehnothrow $sym...              these callees let no exception out */

/* the integers left on the line, into p->id: their number. No one is 0, or below 1 unless neg */
static int
ids(P *p, int neg)
{
	uint n;

	for (n = 0; p->tok == Tint; n++, adv(p)) {
		if (p->num == 0 || (p->num < 0 && !neg) || p->num != (int)p->num)
			return err(p, "type id expected, got %jd", (intmax_t)p->num);
		GROW(p->il, p->id, n, p->idcap);
		p->id[n] = p->num;
	}
	return p->tok == Tnl ? (int)n : unexpected(p, "type id");
}

static int
ehline(P *p, int t)
{
	Fn *f = p->fn;
	Blk *b = p->b;
	int n;
	uint k, cap;

	if (t != Tehnothrow)
		f->ehtab = 1;
	switch (t) {
	case Tehtype:
		if (p->tok != Tint || p->num < 1 || p->num > 1 << 24)
			return unexpected(p, "type id");
		k = p->num;
		while (k >= p->ehtycap) {
			cap = p->ehtycap;
			f->ehty = grow(p->il, f->ehty, cap, &p->ehtycap, sizeof *f->ehty);
			memset(f->ehty + cap, 0, (p->ehtycap - cap) * sizeof *f->ehty);
		}
		if (k >= f->nehty)
			f->nehty = k + 1;
		adv(p);
		if (p->tok == Tglo)
			f->ehty[k] = name(p)->s;
		else if (p->tok != Tint || p->num != 0)
			return unexpected(p, "typeinfo symbol or 0");
		adv(p);
		break;
	case Tehnoexc:
		f->ehnoexc = 1;
		break;
	case Tehspec:   /* (a second line adds to the first) */
		if ((n = ids(p, 0)) < 0)
			return -1;
		if (n == 0)
			return unexpected(p, "type id");
		int *spec = mem(p->il, (f->nehspec + n) * sizeof *spec);
		if (f->nehspec)
			memcpy(spec, f->ehspec, f->nehspec * sizeof *spec);
		memcpy(spec + f->nehspec, p->id, n * sizeof *spec);
		f->ehspec = spec;
		f->nehspec += n;
		break;
	case Tehpad:
		if (b == f->start)
			return err(p, "the start block cannot be a landing pad");
		if (b->ehpad)
			return err(p, "@%s: ehpad given twice", b->name);
		if (p->tok != Tint || (p->num != 0 && p->num != 1))
			return unexpected(p, "cleanup flag (0 or 1)");
		b->ehpad = 1;
		b->ehclean = p->num;
		b->ehmode = EhTerm;   /* a call of the pad (a destructor) that throws calls std::terminate */
		adv(p);
		if ((n = ids(p, 1)) < 0)
			return -1;
		b->ehact = dup(p->il, p->id, n * sizeof *p->id);
		b->nehact = n;
		break;
	case Tehunwind:
		b->ehlp = 0;
		b->ehmode = EhTerm;
		if (p->tok == Tlbl) {
			b->ehlp = blkref(p);
			b->ehmode = EhPad;
		} else if (p->tok != Tint || p->num != 0)
			return unexpected(p, "landing pad or 0");
		adv(p);
		break;
	case Tehspecpad:
		if (p->tok != Tlbl)
			return unexpected(p, "landing pad");
		b = blkref(p);
		adv(p);
		if (p->tok != Tint || p->num < 1 || p->num > 1 << 24)
			return unexpected(p, "the list's number (from 1)");
		k = p->num;
		adv(p);
		if (k > b->nehspecs) {
			struct EhList *l = zmem(p->il, k * sizeof *l);
			if (b->nehspecs)
				memcpy(l, b->ehspecs, b->nehspecs * sizeof *l);
			b->ehspecs = l;
			b->nehspecs = k;
		}
		if (b->ehspecs[k-1].ids)
			return err(p, "@%s: ehspecpad %u given twice", b->name, k);
		if ((n = ids(p, 0)) < 0)
			return -1;
		b->ehspecs[k-1].n = n;   /* (none: throw()) */
		b->ehspecs[k-1].ids = memcpy(mem(p->il, (n + 1) * sizeof *p->id), n ? p->id : &n, n * sizeof *p->id);
		break;
	case Tehnothrow:
		for (k = 0; p->tok == Tglo; k++, adv(p)) {
			GROW(p->il, p->sym, k, p->symcap);
			p->sym[k] = name(p)->s;
		}
		if (k) {
			char **v = mem(p->il, (f->nehnothrow + k) * sizeof *v);
			if (f->nehnothrow)
				memcpy(v, f->ehnothrow, f->nehnothrow * sizeof *v);
			memcpy(v + f->nehnothrow, p->sym, k * sizeof *v);
			f->ehnothrow = v;
			f->nehnothrow += k;
		}
		break;
	}
	return want(p, Tnl);
}

static int
ehcheck(P *p)
{
	Fn *f = p->fn;
	Blk *b;
	uint n, t, cap = 0;

	for (b = f->start; b; b = b->link)
		if (strcmp(b->name, "eh.lp") == 0)   /* (a name is one block's) */
			f->eh_lp = b;
	if (!f->ehtab)
		return 0;
	if (f->eh_lp)
		return err(p, "$%s: eh.lp and exception table lines together", f->name);
	for (n = 0; n < f->nehspec; n++)
		if ((uint)f->ehspec[n] >= f->nehty)
			return err(p, "ehspec: unknown type id %d", f->ehspec[n]);
	for (b = f->start; b; b = b->link) {
		if (b->nehspecs && !b->ehpad)
			return err(p, "@%s has an ehspecpad list, but is not a landing pad", b->name);
		for (n = 0; n < b->nehspecs; n++) {
			if (!b->ehspecs[n].ids)
				return err(p, "@%s: ehspecpad %u missing (lists are numbered from 1)", b->name, n + 1);
			for (t = 0; t < b->ehspecs[n].n; t++)
				if ((uint)b->ehspecs[n].ids[t] >= f->nehty)
					return err(p, "@%s: ehspecpad: unknown type id %d", b->name, b->ehspecs[n].ids[t]);
		}
		for (n = 0; n < b->nehact; n++) {
			if (b->ehact[n] < 0 && -(int64_t)b->ehact[n] > b->nehspecs)
				return err(p, "@%s: ehspecpad %d unknown", b->name, -b->ehact[n]);
			if (b->ehact[n] >= 0 && (uint)b->ehact[n] >= f->nehty)
				return err(p, "@%s: unknown type id %d", b->name, b->ehact[n]);
		}
		if (b->ehpad) {
			GROW(p->il, f->ehpads, f->nehpad, cap);
			f->ehpads[f->nehpad++] = b;
		}
		if (b->ehmode == EhPad && !b->ehlp->ehpad)
			return err(p, "@%s unwinds to @%s, which is not a landing pad", b->name, b->ehlp->name);
		for (n = 0; n < b->ntab + 2; n++) {
			Blk *s = n < b->ntab ? b->tab[n] : n == b->ntab ? b->s1 : b->s2;
			if (s && s->ehpad)
				return err(p, "@%s jumps to a landing pad", b->name);
		}
	}
	return 0;
}

/* ---- a function's lines ---- */
/* where a line stands: before a label (or the end), among a block's phis, or after one of its instructions */
enum { AtLabel, AtPhi, AtIns, AtEnd };

static void
closeblk(P *p)
{
	p->b->ins = dup(p->il, p->ins, p->nins * sizeof *p->ins);
	p->b->nins = p->nins;
	p->nins = 0;
	p->blink = &p->b->link;
}

/* a jump's target, @label */
static Blk *
target(P *p)
{
	Blk *b;

	if (p->tok != Tlbl) {
		unexpected(p, "a label");
		return 0;
	}
	b = blkref(p);
	if (b == p->fn->start) {
		err(p, "invalid jump to the start block");
		return 0;
	}
	adv(p);
	return b;
}

static int
jump(P *p, int t)
{
	Blk *b = p->b, *s;
	uint n;

	switch (t) {
	case Tret:
		b->jmp.type = Jret0;
		if (p->tok != Tnl && p->rcls != K0) {
			b->jmp.type = Jretw + p->rcls;
			if (operand(p, &b->jmp.arg))
				return -1;
		}
		break;
	case Thlt:
		b->jmp.type = Jhlt;
		break;
	case Tjmp:
		b->jmp.type = Jjmp;
		if (!(b->s1 = target(p)))
			return -1;
		break;
	case Tjnz:
		b->jmp.type = Jjnz;
		if (operand(p, &b->jmp.arg) || want(p, Tcomma) || !(b->s1 = target(p)) || want(p, Tcomma) || !(b->s2 = target(p)))
			return -1;
		break;
	case Tjtab:   /* jtab %index, @default, @target0, @target1, ... */
		b->jmp.type = Jjtab;
		if (operand(p, &b->jmp.arg) || want(p, Tcomma) || !(b->s1 = target(p)))
			return -1;
		for (n = 0; p->tok == Tcomma; n++) {
			adv(p);
			if (!(s = target(p)))
				return -1;
			GROW(p->il, p->blk, n, p->blkcap);
			p->blk[n] = s;
			if (s == b->s1)
				return err(p, "invalid jtab target");
			for (uint m = 0; m < n; m++)
				if (p->blk[m] == s)
					return err(p, "repeated jtab target");
		}
		if (n == 0)
			return err(p, "jtab without a table");
		b->tab = dup(p->il, p->blk, n * sizeof *b->tab);
		b->ntab = n;
		break;
	}
	closeblk(p);
	return want(p, Tnl) ? -1 : AtLabel;
}

/* an instruction's operands, up to two (r) or blit's three, separated by commas: their number */
static int
operands(P *p, Ref *r, int max)
{
	int n = 0;

	while (p->tok != Tnl) {
		if (n && want(p, Tcomma))
			return -1;
		if (n == max)
			return err(p, "too many operands");
		if (operand(p, &r[n++]))
			return -1;
	}
	adv(p);
	return n;
}

static int
philine(P *p, int at, Ref to, int k)
{
	Phi *phi;
	uint n;

	if (at != AtPhi || p->b == p->fn->start)
		return err(p, "unexpected phi instruction");
	for (n = 0; p->tok != Tnl; n++) {
		if (n && want(p, Tcomma))
			return -1;
		if (p->tok != Tlbl)
			return unexpected(p, "a label");
		GROW(p->il, p->blk, n, p->blkcap);
		GROW(p->il, p->arg, n, p->argcap);
		p->blk[n] = blkref(p);
		adv(p);
		if (operand(p, &p->arg[n]))
			return -1;
	}
	adv(p);
	phi = mem(p->il, sizeof *phi);
	*phi = (Phi){.to = to, .cls = k, .narg = n};
	phi->arg = dup(p->il, p->arg, n * sizeof *phi->arg);
	phi->blk = dup(p->il, p->blk, n * sizeof *phi->blk);
	*p->plink = phi;
	p->plink = &phi->link;
	return AtPhi;
}

/* one line of a function: where the next one stands, or -1 */
static int
line(P *p, int at)
{
	Ref to = R, r[3] = {R, R, R};
	int t, k = Kw, ty = 0;
	Blk *b;

	nl(p);
	t = p->tok;
	if (at == AtLabel && t != Tlbl && t != Trbrace)
		return unexpected(p, "a label or }");
	switch (t) {
	case Trbrace:
		return AtEnd;
	case Tlbl:
		b = blkref(p);
		if (p->b && p->b->jmp.type == Jxxx) {   /* the block before falls through */
			closeblk(p);
			p->b->jmp.type = Jjmp;
			p->b->s1 = b;
		}
		if (b->jmp.type != Jxxx)
			return err(p, "multiple definitions of block @%s", b->name);
		*p->blink = b;
		p->b = b;
		p->plink = &b->phi;
		adv(p);
		return want(p, Tnl) ? -1 : AtPhi;
	case Tret: case Tjmp: case Tjnz: case Tjtab: case Thlt:
		adv(p);
		return jump(p, t);
	case Tehtype: case Tehpad: case Tehunwind: case Tehnoexc: case Tehspec: case Tehspecpad: case Tehnothrow:
		adv(p);
		return ehline(p, t) ? -1 : AtIns;
	case Odbgloc:   /* dbgloc LINE [, COLUMN] */
		for (int n = 0; n < 2; n++) {
			r[n] = INT(0);
			if (n == 1 && p->tok != Tcomma)
				break;
			adv(p);
			if (p->tok != Tint)
				return unexpected(p, n ? "a column number" : "a line number");
			r[n] = INT(p->num);
			if (r[n].val != p->num)
				return err(p, "%s number too big", n ? "column" : "line");
			adv(p);
		}
		insadd(p, t, Kw, R, r[0], r[1]);
		return want(p, Tnl) ? -1 : AtIns;
	case Ttmp:
		to = tmpref(p);
		adv(p);
		if (want(p, Teq) || (k = class(p, &ty)) < 0)
			return -1;
		t = p->tok;
		if (isstore(t) || t == Ovastart || t == Tblit || t == Odbgloc)
			return err(p, "%s has no result", tokname[t]);
		break;
	default:
		if (!isstore(t) && t != Tblit && t != Tcall && t != Ovastart)
			return unexpected(p, "a label, an instruction or a jump");
	}
	adv(p);
	if (t == Tcall) {
		if (operand(p, &r[0]) || arglist(p, 1, 0))
			return -1;
		if (k == Kc) {
			k = Kl;
			r[1] = TYPE(ty);
		} else if (k >= Ksb)
			k = Kw;
		insadd(p, Ocall, k, to, r[0], r[1]);
		return want(p, Tnl) ? -1 : AtIns;
	}
	if (k >= Ksb)
		return err(p, "size class must be w, l, s, or d");
	if (t == Tphi)
		return philine(p, at, to, k);
	if (t == Tblit) {
		if (operands(p, r, 3) < 0)
			return -1;
		const Con *c = rtype(r[2]) == RCon ? &p->con[r[2].val] : 0;
		if (!c || c->type != CBits || c->bits.i < 0 || c->bits.i >= 1 << 28)
			return err(p, "invalid blit size");
		insadd(p, Oblit0, Kw, R, r[0], r[1]);
		insadd(p, Oblit1, Kw, R, INT(c->bits.i), R);
		return AtIns;
	}
	if (t >= NIlOp)
		return err(p, "invalid instruction %s", tokname[t]);
	if ((t == Oalloc4 || t == Oalloc8 || t == Oalloc16) && k != Kl)
		return err(p, "alloc result must be of class l (a pointer)");
	if (t == Ovastart && !p->fn->vararg)
		return err(p, "cannot use vastart in non-variadic function");
	if (operands(p, r, 2) < 0)
		return -1;
	insadd(p, t, k, to, r[0], r[1]);
	return AtIns;
}

/* ---- a function's checks ---- */
/* whether r can be an operand of class k (a w operand may be an l temporary: its lower half) */
static inline int
usable(const Fn *f, Ref r, int k)
{
	int c;

	if (r.type != RTmp || r.val == 0)
		return 1;
	c = f->tmp[r.val].cls;
	return c == k || (c == Kl && k == Kw);
}

/* each phi has one argument for each predecessor of its block, of its class */
static int
phicheck(P *p)
{
	Fn *f = p->fn;
	struct Edge { Blk *from; struct Edge *next; } **pred, *e;
	uint *ispred, *seen, nphi = 0, n, np, d;
	Blk *b, *s;
	Phi *h;

	for (b = f->start; b && !b->phi; b = b->link)
		;
	if (!b)
		return 0;
	pred = zmem(p->il, f->nblk * sizeof *pred);
	ispred = zmem(p->il, f->nblk * sizeof *ispred);   /* the block (id + 1) it was last a predecessor of */
	seen = zmem(p->il, f->nblk * sizeof *seen);       /* the phi it was last seen in */
	for (b = f->start; b; b = b->link)
		for (n = 0; n < b->ntab + 2; n++) {
			s = n < b->ntab ? b->tab[n] : n == b->ntab ? b->s1 : b->s2;
			if (s && s->phi) {
				e = mem(p->il, sizeof *e);
				*e = (struct Edge){b, pred[s->id]};
				pred[s->id] = e;
			}
		}
	for (b = f->start; b; b = b->link) {
		if (!b->phi)
			continue;
		np = 0;
		for (e = pred[b->id]; e; e = e->next)
			if (ispred[e->from->id] != b->id + 1) {
				ispred[e->from->id] = b->id + 1;
				np++;
			}
		for (h = b->phi; h; h = h->link) {
			const char *nm = f->tmp[h->to.val].name;
			nphi++;
			for (n = 0; n < h->narg; n++) {
				d = h->blk[n]->id;
				if (seen[d] == nphi)
					return err(p, "multiple entries for @%s in phi %%%s", h->blk[n]->name, nm);
				seen[d] = nphi;
				if (!usable(f, h->arg[n], f->tmp[h->to.val].cls))
					return err(p, "invalid type for operand %%%s in phi %%%s", f->tmp[h->arg[n].val].name, nm);
				if (ispred[d] != b->id + 1)
					return err(p, "predecessors not matched in phi %%%s", nm);
			}
			if (h->narg != np)
				return err(p, "predecessors not matched in phi %%%s", nm);
		}
	}
	return 0;
}

static int
typecheck(P *p)
{
	Fn *f = p->fn;
	Blk *b;
	Phi *h;
	Ins *i, *e;
	short *c;
	int k, j;

	for (b = f->start; b; b = b->link) {
		for (h = b->phi; h; h = h->link)
			f->tmp[h->to.val].cls = h->cls;
		for (i = b->ins, e = i + b->nins; i < e; i++) {
			if (i->to.val == 0)
				continue;
			/* a temporary assigned both as w and as l is a w */
			c = &f->tmp[i->to.val].cls;
			if (*c == Kx)
				*c = i->cls;
			else if (*c != (short)i->cls) {
				if (*c > Kl || i->cls > Kl)
					return err(p, "temporary %%%s is assigned with multiple types", f->tmp[i->to.val].name);
				*c = Kw;
			}
		}
		if ((b->s1 && b->s1->jmp.type == Jxxx) || (b->s2 && b->s2->jmp.type == Jxxx))
			return err(p, "block @%s is used undefined", (b->s1->jmp.type == Jxxx ? b->s1 : b->s2)->name);
		for (uint n = 0; n < b->ntab; n++)
			if (b->tab[n]->jmp.type == Jxxx)
				return err(p, "block @%s is used undefined", b->tab[n]->name);
	}
	if (phicheck(p))
		return -1;
	for (b = f->start; b; b = b->link) {
		for (i = b->ins, e = i + b->nins; i < e; i++)
			for (int n = 0; n < 2; n++) {
				Ref r = i->arg[n];
				k = optab[i->op].arg[n][i->cls];
				if (k == KBAD)
					return err(p, "invalid instruction type in %s", optab[i->op].name);
				if (r.type == RType)
					continue;
				if (req(r, R) != (k == Kx))
					return err(p, k == Kx ? "no %s operand expected in %s" : "missing %s operand in %s",
					           n ? "second" : "first", optab[i->op].name);
				if (!usable(f, r, k))
					return err(p, "invalid type for %s operand %%%s in %s", n ? "second" : "first",
					           f->tmp[r.val].name, optab[i->op].name);
			}
		j = b->jmp.type;
		k = j == Jjnz ? Kw : j == Jretc ? Kl : isretbh(j) ? Kw : j - Jretw;
		if ((j == Jjnz || (isret(j) && j != Jret0)) && !usable(f, b->jmp.arg, k))
			return err(p, "invalid type for jump argument %%%s in block @%s", f->tmp[b->jmp.arg.val].name, b->name);
	}
	return 0;
}

static Fn *
function(P *p, const Lnk *lnk)
{
	Fn *f = zmem(p->il, sizeof *f);
	int at;

	p->fn = f;
	p->fno++;
	p->b = 0;
	p->blink = &f->start;
	p->nins = 0;
	p->ntmp = 0;
	GROW(p->il, p->tmp, p->ntmp, p->tmpcap);
	p->tmp[p->ntmp++] = (Tmp){0, Kx};   /* (R's place, below Tmp0) */
	p->ncon = 0;
	p->ehtycap = 0;
	f->lnk = *lnk;
	f->retty = -1;
	p->rcls = K0;
	if (p->tok != Tglo && (p->rcls = class(p, &f->retty)) < 0)
		return 0;
	if (p->tok != Tglo) {
		unexpected(p, "the function's name");
		return 0;
	}
	f->name = name(p)->s;
	adv(p);
	if (arglist(p, 0, &f->vararg))
		return 0;
	nl(p);
	if (want(p, Tlbrace))
		return 0;
	for (at = AtLabel; at != AtEnd; )
		if ((at = line(p, at)) < 0)
			return 0;
	if (!p->b || p->b->jmp.type == Jxxx) {
		err(p, p->b ? "last block misses jump" : "empty function");
		return 0;
	}
	f->ntmp = p->ntmp;
	f->tmp = dup(p->il, p->tmp, p->ntmp * sizeof *p->tmp);
	f->ncon = p->ncon;
	f->con = dup(p->il, p->con, p->ncon * sizeof *p->con);
	if (ehcheck(p) || typecheck(p))
		return 0;
	adv(p);   /* (past the }: an error above names its line) */
	return f;
}

/* ---- types ---- */
/* the members of a struct or of one alternative of a union, after its {, into fld and t's size and alignment */
static int
members(P *p, Field *fld, Typ *t)
{
	uint64_t size = 0, s, count;
	int n = 0, al = t->align < 0 ? 0 : t->align, a, type;
	uint len;

	while (p->tok != Trbrace) {
		switch (p->tok) {
		case Tb: type = Fb; a = 0; break;
		case Th: type = Fh; a = 1; break;
		case Tw: type = Fw; a = 2; break;
		case Ts: type = Fs; a = 2; break;
		case Tl: type = Fl; a = 3; break;
		case Td: type = Fd; a = 3; break;
		case Ttyp: type = FTyp; a = 0; break;
		default: return unexpected(p, "a member's type");
		}
		s = (uint64_t)1 << a;
		len = s;
		if (type == FTyp) {
			int ty = name(p)->typ - 1;
			if (ty < 0)
				return err(p, "undefined type :%.*s", (int)p->len, p->s);
			s = p->il->typ[ty].size;
			a = p->il->typ[ty].align < 0 ? 0 : p->il->typ[ty].align;
			len = ty;
		}
		if (a > al)
			al = a;
		uint64_t pad = -size & (((uint64_t)1 << a) - 1);
		if (pad && n < NField)
			fld[n++] = (Field){FPad, pad};
		advnl(p);
		count = 1;
		if (p->tok == Tint) {
			if (p->num < 0)
				return err(p, "invalid member count");
			count = p->num;
			advnl(p);
		}
		size += pad + count * s;
		for (; count > 0 && n < NField; count--)
			fld[n++] = (Field){type, len};
		if (p->tok != Tcomma)
			break;
		advnl(p);
	}
	if (p->tok != Trbrace)
		return unexpected(p, ", or }");
	fld[n] = (Field){FEnd, 0};
	if (size < t->size)
		size = t->size;
	t->size = (size + ((uint64_t)1 << al) - 1) & -((uint64_t)1 << al);
	t->align = al;
	advnl(p);
	return 0;
}

/* type :NAME = [align N] { members } | { { members } { members } ... } | { SIZE } */
static int
typedefn(P *p)
{
	Typ t = {.align = -1};
	Name *n;
	uint cap = 0;

	nl(p);
	if (p->tok != Ttyp)
		return unexpected(p, "the type's name");
	n = name(p);
	t.name = n->s;
	advnl(p);
	if (want(p, Teq))
		return -1;
	nl(p);
	if (p->tok == Talign) {
		advnl(p);
		if (p->tok != Tint || p->num < 0 || p->num > 1 << 29)
			return unexpected(p, "alignment");
		for (t.align = 0; p->num /= 2; t.align++)
			;
		advnl(p);
	}
	if (want(p, Tlbrace))
		return -1;
	nl(p);
	if (p->tok == Tint) {
		t.isdark = 1;
		t.size = p->num;
		if (t.align < 0)
			return err(p, "dark types need alignment");
		advnl(p);
		if (want(p, Trbrace))
			return -1;
	} else if (p->tok == Tlbrace) {
		t.isunion = 1;
		do {
			if (want(p, Tlbrace))
				return -1;
			nl(p);
			GROW(p->il, t.fields, t.nunion, cap);
			if (members(p, t.fields[t.nunion++], &t))
				return -1;
		} while (p->tok != Trbrace);
		adv(p);
	} else {
		t.fields = mem(p->il, sizeof *t.fields);
		t.nunion = 1;
		if (members(p, *t.fields, &t))
			return -1;
	}
	GROW(p->il, p->il->typ, (uint)p->il->ntyp, p->typcap);
	p->il->typ[p->il->ntyp++] = t;
	n->typ = p->il->ntyp;   /* (from here on: a type does not refer to itself) */
	return 0;
}

/* ---- data ---- */
/* data $NAME = [align N] { b 1 2, w $sym+4, z 100, ... } */
static int
datadefn(P *p, Lnk *lnk, void data(Dat *))
{
	Dat d = {.type = DStart, .lnk = lnk};

	nl(p);
	if (p->tok != Tglo)
		return unexpected(p, "the data's name");
	d.name = name(p)->s;
	advnl(p);
	if (want(p, Teq))
		return -1;
	nl(p);
	lnk->align = 8;
	if (p->tok == Talign) {
		advnl(p);
		/* up to 2^29, the largest #[repr(align)] of Rust */
		if (p->tok != Tint || p->num <= 0 || p->num > 1 << 29 || (p->num & (p->num - 1)) != 0)
			return err(p, "invalid alignment");
		lnk->align = p->num;
		advnl(p);
	}
	if (want(p, Tlbrace))
		return -1;
	data(&d);
	for (nl(p); p->tok != Trbrace; nl(p)) {
		switch (p->tok) {
		case Tb: d.type = DB; break;
		case Th: d.type = DH; break;
		case Tw: case Ts: d.type = DW; break;
		case Tl: case Td: d.type = DL; break;
		case Tz: d.type = DZ; break;
		default: return unexpected(p, "a data item's size");
		}
		advnl(p);
		do {
			d.isref = d.isstr = 0;
			memset(&d.u, 0, sizeof d.u);
			switch (p->tok) {
			case Tint: d.u.num = p->num; break;
			case Tflts: d.u.flts = p->flt; break;
			case Tfltd: d.u.fltd = p->dbl; break;
			case Tstr:
				d.isstr = 1;
				d.u.str = tokstr(p);
				break;
			case Tglo:
				d.isref = 1;
				d.u.ref.name = name(p)->s;
				break;
			default: return unexpected(p, "a constant");
			}
			adv(p);
			if (d.isref && p->tok == Tplus) {
				adv(p);
				if (p->tok != Tint)
					return unexpected(p, "an offset");
				d.u.ref.off = p->num;
				adv(p);
			}
			data(&d);
			nl(p);
		} while (p->tok == Tint || p->tok == Tflts || p->tok == Tfltd || p->tok == Tstr || p->tok == Tglo);
		if (p->tok == Tcomma)
			adv(p);
		else if (p->tok != Trbrace)
			return unexpected(p, ", or }");
	}
	adv(p);
	d.type = DEnd;
	data(&d);
	return 0;
}

/* ---- a unit ---- */
/* export, thread, common and section "NAME" ["FLAGS"], before a function or data: whether there was one */
static int
linkage(P *p, Lnk *l)
{
	int any = 0;

	for (nl(p);; any = 1, nl(p))
		switch (p->tok) {
		case Texport: l->export = 1; adv(p); break;
		case Tthread: l->thread = 1; adv(p); break;
		case Tcommon: adv(p); break;   /* (each definition has its own place here) */
		case Tsection:
			if (l->sec)
				return err(p, "only one section allowed");
			adv(p);
			if (p->tok != Tstr)
				return unexpected(p, "the section's name");
			l->sec = tokstr(p);
			adv(p);
			if (p->tok == Tstr)   /* its flags: no use for them here */
				adv(p);
			break;
		default:
			return any;
		}
}

int
il_parse(Il *il, const char *text, size_t len, void dbgfile(char *), void data(Dat *), void func(Fn *))
{
	static pthread_once_t once = PTHREAD_ONCE_INIT;
	P st = {.il = il, .line = 1}, *p = &st;
	uchar *s;
	Fn *f;
	int any;

	pthread_once(&once, kwinit);
	il->err[0] = 0;
	s = mem(il, len + 1);   /* a copy that ends with a 0, where the scans stop */
	memcpy(s, text, len);
	s[len] = 0;
	p->p = s;
	p->e = s + len;
	adv(p);
	while (!p->bad) {
		Lnk l = {0};
		if ((any = linkage(p, &l)) < 0)
			break;
		switch (p->tok) {
		case Tfunc:
			if (l.thread) {
				err(p, "only data may have thread linkage");
				break;
			}
			l.align = 16;
			adv(p);
			if ((f = function(p, &l)))
				func(f);
			break;
		case Tdata:
			adv(p);
			datadefn(p, &l, data);
			break;
		default:
			if (any)
				err(p, "only data and function have linkage");
			else if (p->tok == Teof)
				return p->bad ? -1 : 0;
			else if (p->tok == Ttype) {
				adv(p);
				typedefn(p);
			} else if (p->tok == Tdbgfile) {
				adv(p);
				if (p->tok != Tstr)
					unexpected(p, "the file's name");
				else {
					dbgfile(tokstr(p));
					adv(p);
				}
			} else
				unexpected(p, "a definition");
		}
	}
	return -1;
}
