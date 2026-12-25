/* qbemir-osr.c: on-stack replacement from the sljit tier into MIR's code, and the continuation directives. A part of
   qbemir.c (which includes it: it uses the translator's and the tiering's own state), kept in a file of its own.
   docs/notes/qbe-mir.md, "On-stack replacement"; the IL transformation is qbecont.c.

   With QBEMIR_OSR=1 (qbemir_osr), an sljit function whose count runs out at the end of a loop asks, besides its own
   tier-up, for its continuation at that block (qbesljit_osr): osrhot makes it once per function and block, from the
   function's IL text as tiermake does (parsed again, qbecont_make, translated into a MIR module of its own, MIR_gen),
   and the frame calls it with the address of its temporaries' slots and returns its result. So the rest of that call
   runs MIR's code, where it would have stayed in sljit's until the function returned.

   Threads: osrhot runs under qlock, as every translation and generation of a tiered context; a continuation another
   thread made is found, not made again. With tiering in the background the hot thread does not wait for qlock: when
   the helper thread holds it, the frame goes on and asks again after another count. */
#include "qbecont.h"

struct QmOsr {
	int on;
	struct OsrEnt { void *entry; long blk; void *code; } *ent;   /* each one asked for: its code, or 0 (refused) */
	size_t nent;
	size_t made, refused, entered;
	double ms;
};

static void *osrhot(void *, void *, long, int *);

static int
osron(QbeMir *q)
{
	return q->osr->on;
}

static void
osrinit(QbeMir *q)
{
	q->osr = calloc(1, sizeof *q->osr);
	if (!q->osr)
		abort();
	q->osr->on = getenv("QBEMIR_OSR") && atoi(getenv("QBEMIR_OSR")) > 0 ? atoi(getenv("QBEMIR_OSR")) : 0;
}

/* (the sljit tier is made, or the switch has changed) */
static void
osrsl(QbeMir *q)
{
	if (q->sl)
		qbesljit_osr(q->sl, q->osr->on ? osrhot : 0, q->osr->on > 1);
}

static void
osrfree(QbeMir *q)
{
	if (q->osr)
		free(q->osr->ent);
	free(q->osr);
	q->osr = 0;
}

int
qbemir_osr(QbeMir *q, int on)
{
	if (q->linked || q->nunit)
		return -1;
	q->osr->on = on > 0 ? on : 0;
	osrsl(q);
	return 0;
}

void
qbemir_osr_stats(QbeMir *q, size_t *made, size_t *refused, size_t *entered, double *ms)
{
	pthread_mutex_lock(&qlock);
	*made = q->osr->made;
	*refused = q->osr->refused;
	*entered = q->osr->entered;
	*ms = q->osr->ms;
	pthread_mutex_unlock(&qlock);
}

/* (under qlock) MIR's code of the continuation of tiered function t at its block number blk, or 0: refused
   (qbecont_make says why; QBEMIR_TIERDEBUG prints it), or not made (as tiermake) */
static void *
osrmake(QbeMir *q, struct Tier *t, long blk)
{
	jmp_buf jb, *old = failjb;
	FILE *volatile f = 0;
	char *volatile buf = 0;
	char *volatile name = 0;
	volatile int stage = 0;   /* 1: MIR's context holds the module */
	struct TUnit *u = &q->tunit[t->unit];
	double t0 = msnow();
	char mname[32];
	const char *why;
	QbeCont c;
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
		osrmaking = 0;
		free(buf);
		free(name);
		inlend(q, 0);
		if (stage)   /* a module not finished, or not linked: no more modules in this context */
			q->tierbroken = 1;
		if (getenv("QBEMIR_TIERDEBUG"))
			fprintf(stderr, "qbemir osr: not made: %s\n", failmsg);
		q->osr->refused++;
		return 0;
	}
	tiercut(u);
	if (!u->fn)
		fail("the unit's text does not cut into its functions");
	geninit(q);
	size_t a = u->fn[t->n][0], len = u->fn[t->n][1] - a;
	buf = xrealloc(0, u->ntypes + len + 1);
	if (u->ntypes)
		memcpy(buf, u->types, u->ntypes);
	memcpy(buf + u->ntypes, u->text + a, len);
	f = fmemopen(buf, u->ntypes + len, "r");
	if (!f)
		fail("fmemopen failed");
	qbemir_parse_errf = open_memstream(&parsemsg, &parsemsglen);
	parse(f, "osr", ondbgfile, ondata, onfunc);
	fclose(f);
	f = 0;
	fclose(qbemir_parse_errf);
	qbemir_parse_errf = 0;
	free(parsemsg);
	parsemsg = 0;
	if (nfn != 1 || ndat)
		fail("%zu functions and %zu data in a function's text", nfn, ndat);
	/* what the profile gives a tier-up (qbeprof.c) goes to the continuation too: the callees worth inlining and the
	   indirect calls' targets. Not a version for the arguments' values: the continuation's parameter is the frame. */
	if (q->tierinl || q->tierdev) {
		int val = q->tierval;
		q->tierval = 0;
		inlpick(q, u, t, (char *volatile *)&buf);
		q->tierval = val;
	}
	name = xrealloc(0, strlen(fns[0]->name) + 32);
	sprintf(name, "%s.osr.%ld", fns[0]->name, blk);
	if (name[0] == '"') {   /* (a quoted name: the suffix inside the quotes) */
		char *e = strrchr(name, '"');
		memmove(e, e + 1, strlen(e + 1) + 1);
		strcat(name, "\"");
	}
	why = qbecont_make(fns[0], qbecont_blkat(fns[0], blk), QBECONT_BYTMP, name, &c);
	if (why) {
		if (getenv("QBEMIR_TIERDEBUG"))
			fprintf(stderr, "qbemir osr: $%s at block %ld: refused: %s\n", fns[0]->name, blk, why);
		inlend(q, 0);
		unitclear();
		free(buf);
		free(name);
		failjb = old;
		q->osr->refused++;
		return 0;
	}
	size_t nlive = c.nlive;
	qbecont_free(&c);   /* (the buffer is the sljit frame's slots, by temporary) */
	snprintf(mname, sizeof mname, "osr%zu", q->osr->nent);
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
	osrmaking = 1;   /* (the code hook: not a function of the code cache) */
	MIR_gen(ctx, it);
	osrmaking = 0;
	code = it->u.func->machine_code;
	inlend(q, 1);
	unitclear();
	free(buf);
	free(name);
	failjb = old;
	q->osr->made++;
	q->osr->ms += msnow() - t0;
	if (getenv("QBEMIR_TIERDEBUG"))
		fprintf(stderr, "qbemir osr: $%s: MIR's code at %p, %zu live (%.3f ms)\n", MIR_item_name(ctx, it), code, nlive,
		        msnow() - t0);
	return code;
}

/* an sljit frame's count ran out at the end of a loop, at the start of block blk of the function whose entry is entry
   (qbesljit_osr): the continuation's code, made now unless it was; 0 when there is none */
static void *
osrhot(void *arg, void *entry, long blk, int *again)
{
	QbeMir *q = arg;
	struct QmOsr *o = q->osr;
	struct OsrEnt *e = 0;
	void *code;

	if (!q->tierbg)
		pthread_mutex_lock(&qlock);
	else if (pthread_mutex_trylock(&qlock)) {
		*again = 1;
		return 0;
	}
	for (size_t n = 0; n < o->nent && !e; n++)
		if (o->ent[n].entry == entry && o->ent[n].blk == blk)
			e = &o->ent[n];
	if (!e) {
		struct Tier *t = 0;
		for (size_t n = 0; n < q->ntier && !t; n++)
			if (q->tier[n].entry == entry)
				t = &q->tier[n];
		code = t && !q->tierbroken ? osrmake(q, t, blk) : 0;
		o->ent = xrealloc(o->ent, (o->nent + 1) * sizeof *o->ent);
		e = &o->ent[o->nent++];
		*e = (struct OsrEnt){entry, blk, code};
	}
	code = e->code;
	o->entered += code != 0;
	pthread_mutex_unlock(&qlock);
	return code;
}

/* ---- continuation directives: comment lines of a unit that make continuations and mid-function exits of its
   functions (qbecont.h), for tests of the transformation and as its interface in IL text ----
     # qbemir-cont $F @B $NAME          adds function $NAME, the continuation of $F at block @B (QBECONT_DENSE)
     # qbemir-exit $S @FROM @TO $NAME   in $S, the edge from @FROM to @TO becomes an exit to the continuation $NAME,
                                        made by an earlier line of the unit; a live temporary's value is that of the
                                        temporary of the same name in $S
   A refusal is an error of the unit. Returns how many lines were applied; such a unit's functions are not tiered
   (a tier-up parses the unit's text again, which does not have them). */
static Fn *
dirfn(const char *sym)
{
	for (size_t n = 0; n < nfn; n++) {
		char *s = symname(fns[n]->name);
		int eq = strcmp(s, sym + (*sym == '$')) == 0;
		free(s);
		if (eq)
			return fns[n];
	}
	fail("continuation directive: function %s is not defined in the unit", sym);
	return 0;
}

static size_t
contdirs(const char *text, size_t len)
{
	static const char kc[] = "# qbemir-cont ", kx[] = "# qbemir-exit ";
	const char *p = text, *e = text + len, *nl;
	struct { char *name; QbeCont c; } *made = 0;
	size_t nmade = 0, done = 0;
	const char *why = 0;

	for (; p < e && !why; p = nl + 1) {
		char line[600], a[160], b[160], c[160], d[160];
		size_t l;
		nl = memchr(p, '\n', e - p);
		if (!nl)
			nl = e;
		l = nl - p;
		if (l < sizeof kc - 1 || l >= sizeof line || p[0] != '#')
			continue;
		memcpy(line, p, l);
		line[l] = 0;
		if (memcmp(line, kc, sizeof kc - 1) == 0 && sscanf(line + sizeof kc - 1, "%159s %159s %159s", a, b, c) == 3) {
			Fn *g = qbecont_clone(dirfn(a));
			made = xrealloc(made, (nmade + 1) * sizeof *made);
			why = qbecont_make(g, qbecont_blknamed(g, b + (*b == '@')), QBECONT_DENSE, c + (*c == '$'), &made[nmade].c);
			if (why)
				break;
			made[nmade++].name = strdup(c + (*c == '$'));
			fns = xrealloc(fns, (nfn + 1) * sizeof fns[0]);
			fnfile = xrealloc(fnfile, (nfn + 1) * sizeof fnfile[0]);
			fnfile[nfn] = 0;
			fns[nfn++] = g;
			done++;
		} else if (memcmp(line, kx, sizeof kx - 1) == 0
		&& sscanf(line + sizeof kx - 1, "%159s %159s %159s %159s", a, b, c, d) == 4) {
			Fn *s = dirfn(a);
			size_t k = 0;
			while (k < nmade && strcmp(made[k].name, d + (*d == '$')) != 0)
				k++;
			if (k == nmade)
				why = "no continuation of that name made before";
			else
				why = qbecont_exit(s, qbecont_blknamed(s, b + (*b == '@')), qbecont_blknamed(s, c + (*c == '@')),
				                   made[k].name, &made[k].c, 0, 0);
			done++;
		}
	}
	for (size_t k = 0; k < nmade; k++) {
		free(made[k].name);
		qbecont_free(&made[k].c);
	}
	free(made);
	if (why)
		fail("continuation directive refused: %s", why);
	return done;
}
