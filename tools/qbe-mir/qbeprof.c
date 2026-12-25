/* qbeprof: what the sljit tier's profile gives the optimizing tier at a tier-up (docs/notes/qbe-mir.md, "Tiering",
   "Profile-guided tier-up"). Part of qbemir.c, which includes it before its translator's call() (one translation
   unit: it uses the translator's state). Everything here runs under qlock, in tiermake or the adding of a unit.

   Inlining (QBEMIR_TIERINLINE, tierinl: the size of a small callee in IL instructions, 0 for none). tiermake parses
   the hot function alone. inlpick then finds the functions of its unit it calls by name that are worth a copy (small,
   or up to INLHOT times that when their own count says they are hot), and parses the hot function again with their
   text after it, INLDEPTH levels deep. inlcopies translates each callee into a function of the tier's module, under
   a name of its own (inlname); call() asks inlcallee at each direct call, and a call of a copy is a MIR_INLAY of it,
   which MIR's link always inlines. A copy has no code of its own: MIR_gen is only asked for the hot function, and
   nothing else refers to a copy. A call that cannot be inlined, and every reference that is not a call (the callee's
   address is its stub's, whoever asks), goes to the import as before.

   What keeps it sound:
   - a copy is only called by MIR_INLAY, and only a function MIR's inliner never refuses gets one (inlok: not variadic,
     no label references; the hot function itself may have a copy, whose own calls of it are calls of its stub);
   - a copy inlines only copies made before it (inlcopies goes from the deepest level up), so there is no cycle;
   - a callee with exception tables, or one that reads its caller's frame (pbframefn), has no copy, and a call the
     hot function's LSDA lists is not inlined (call() tests its entry), as in a unit MIR compiles alone;
   - the call's arguments must be the callee's parameters, one for one and of the same class (the IL lets them
     differ; MIR's inliner moves them by position);
   - the growth is bounded: INLGROW times tierinl IL instructions for the hot function, tierinl for a copy.

   Guarded devirtualization (QBEMIR_TIERDEVIRT, tierdev). The sljit code records at each indirect call a target it
   calls and the calls that went elsewhere (qbesljit_prof). devpick reads them at the tier-up: a site whose
   target is a function of the hot function's unit, with few misses, gets that function's name (devt, by the site's
   number: the hot function's calls of a temporary, in the IL's order, as qbesljit numbers them). call() asks devsplit
   first, which emits for such a site
       if callee == the function's address (its stub): the call, as a direct call of that function
       else: the call as it is
   by having call() translate the call twice. The direct side is inlined like any direct call (inlpick asks for a
   copy of the function); a site whose direct side would not be is left as it is. The guard tests the very value
   called, so the profile only has to be likely: a wrong or racy target, or sites numbered otherwise, costs a compare
   and nothing else, and nothing is deoptimized.

   Value versions (QBEMIR_TIERVALUES=1, tierval; off by default). The sljit code samples a function's first integer
   parameters at entries shortly before it is hot (qbesljit_vals). specpick takes the parameters that had one value in every sample
   and that MIR can fold something for: one compared with a constant, or branched on, in a block on a loop (specfolds).
   The hot function is then parsed once more, and that copy (NAME [version]) is translated with those parameters set
   to their values instead of read; the hot function's entry (specentry) tests its arguments against the values and,
   when all agree, is the copy inlined (MIR_INLAY, then a return), else goes on into its own body. The copy's own
   calls of the function go through the stub, so through the test. Only a function that can have a copy (inlok) of at
   most SPECMAX IL instructions has a version. */

typedef struct TFnInfo { char *name; uint32_t size; } TFnInfo;

enum { INLDEPTH = 2, INLMAX = 24, INLHOT = 4, INLGROW = 16, TIERINLINE = 24, DEVMISS = 16, SPECMAX = 400 };

static uint32_t
ilsize(Fn *f)
{
	uint32_t n = 0;
	for (Blk *b = f->start; b; b = b->link)
		n += b->nins + 1;
	return n;
}

static struct TUnit *pfsortu;

static int
pfcmp(const void *a, const void *b)
{
	return strcmp(pfsortu->pf[*(const uint32_t *)a].name, pfsortu->pf[*(const uint32_t *)b].name);
}

/* the unit's functions (fns: it is parsed) by name, with their sizes */
static void
profunit(struct TUnit *u)
{
	u->pf = xrealloc(0, (nfn + 1) * sizeof *u->pf);
	u->pfidx = xrealloc(0, (nfn + 1) * sizeof *u->pfidx);
	for (size_t n = 0; n < nfn; n++) {
		u->pf[n] = (TFnInfo){symname(fns[n]->name), ilsize(fns[n])};
		u->pfidx[n] = (uint32_t)n;
	}
	pfsortu = u;
	qsort(u->pfidx, nfn, sizeof *u->pfidx, pfcmp);
}

static void
proffree(struct TUnit *u)
{
	for (size_t n = 0; u->pf && n < u->nfn; n++)
		free(u->pf[n].name);
	free(u->pf);
	free(u->pfidx);
	u->pf = 0;
	u->pfidx = 0;
}

/* the unit's function of that name, or -1 */
static long
proffind(struct TUnit *u, const char *name)
{
	size_t a = 0, b = u->nfn;
	while (a < b) {
		size_t m = (a + b) / 2;
		int c = strcmp(name, u->pf[u->pfidx[m]].name);
		if (c == 0)
			return (long)u->pfidx[m];
		if (c < 0)
			b = m;
		else
			a = m + 1;
	}
	return -1;
}

/* ---- inlining ---- */

static MIR_item_t function(Fn *);
static void unitclear(void);

typedef struct { char *name; Fn *fn; MIR_item_t item; uint32_t size; } InlCopy;
static InlCopy *inlc;      /* the copies made so far in the tier's module */
static size_t ninlc;
static uint32_t *inlk;     /* the functions parsed after the hot one: their numbers in the unit */
static size_t ninlk;
static int inlmaking;      /* function() is translating a copy */
static uint32_t inlsize, inlcap;   /* the function being translated: its size with what it inlined, and its limit */
static size_t inlsites;    /* the calls inlined in this tier-up */
static FILE *inlf;

/* guarded devirtualization: the hot function's indirect call sites (by number: their instruction once the function
   is parsed for good, the name of the unit's function to test for, or 0) and how many call() split */
static Ins *devins[QSL_NSITE];
static const char *devt[QSL_NSITE];
static long devk[QSL_NSITE];       /* that function's number in the unit */
static int ndev;
static const char *devname;        /* call() is translating the direct side of a split call: its callee */
static int devslow;                /* ... or its indirect side */
static size_t devsites;

/* value versions: the hot function's parameters with a value to test for (bit k: parameter k) and the values; the
   function is parsed once more, last (specon), and that copy is the version: specmaking while function() translates
   it, specitem once it is made; devins2: its indirect call sites, as devins */
static int specmask, specon, specmaking;
static int64_t specval[QSL_NARG];
static MIR_item_t specitem;
static Ins *devins2[QSL_NSITE];

/* a copy's name: no symbol's (lookup finds functions by name), and not the hot function's own in the same module */
static char *
inlname(char *name)
{
	name = xrealloc(name, strlen(name) + 16);
	return strcat(name, specmaking ? " [version]" : " [inlined]");
}

static void
inlreset(void)
{
	for (size_t n = 0; n < ninlc; n++)
		free(inlc[n].name);
	free(inlc);
	inlc = 0;
	ninlc = 0;
	free(inlk);
	inlk = 0;
	ninlk = 0;
	inlmaking = 0;
	inlsites = 0;
	ndev = 0;
	devname = 0;
	devslow = 0;
	devsites = 0;
	specmask = specon = specmaking = 0;
	specitem = 0;
	if (inlf)
		fclose(inlf);
	inlf = 0;
}

static void
inlparsetext(char *text, size_t len)
{
	inlf = fmemopen(text, len, "r");
	if (!inlf)
		fail("fmemopen failed");
	qbemir_parse_errf = open_memstream(&parsemsg, &parsemsglen);
	parse(inlf, "tier", ondbgfile, ondata, onfunc);
	fclose(inlf);
	inlf = 0;
	fclose(qbemir_parse_errf);
	qbemir_parse_errf = 0;
	free(parsemsg);
	parsemsg = 0;
}

/* the hot function parsed again, with the ninlk callees after it (*bufp: the text, tiermake's to free) */
static void
inlparse(struct TUnit *u, struct Tier *t, char *volatile *bufp)
{
	size_t len = u->ntypes + 2 * (u->fn[t->n][1] - u->fn[t->n][0] + 1), at = 0;
	char *b;

	for (size_t n = 0; n < ninlk; n++)
		len += u->fn[inlk[n]][1] - u->fn[inlk[n]][0] + 1;
	unitclear();
	free(*bufp);
	*bufp = b = xrealloc(0, len + 1);
	if (u->ntypes)
		memcpy(b, u->types, u->ntypes);
	at = u->ntypes;
	for (size_t n = 0; n <= ninlk + (size_t)specon; n++) {   /* (the hot function again, last, for its version) */
		size_t k = n && n <= ninlk ? inlk[n - 1] : t->n;
		memcpy(b + at, u->text + u->fn[k][0], u->fn[k][1] - u->fn[k][0]);
		at += u->fn[k][1] - u->fn[k][0];
		b[at++] = '\n';
	}
	inlparsetext(b, at);
	if (nfn != 1 + ninlk + (size_t)specon || ndat)
		fail("%zu functions and %zu data in the text of %zu functions", nfn, ndat, 1 + ninlk + (size_t)specon);
}

/* is function k of the unit worth a copy: small, or hot by its own count and not large */
static int
inlwant(QbeMir *q, struct TUnit *u, size_t k)
{
	uint32_t sz = u->pf[k].size;

	if (sz <= (uint32_t)q->tierinl)
		return 1;
	if (sz > (uint32_t)(INLHOT * q->tierinl))
		return 0;
	for (size_t n = 0; n < q->ntier; n++)
		if (q->tier[n].unit == (size_t)(u - q->tunit) && q->tier[n].n == k)
			return q->tier[n].code || qbesljit_used(q->sl, q->tier[n].entry) >= 500;
	return 0;
}

/* the hot function's indirect call sites with a target worth testing for: a function of its unit, which the site
   called first and nearly always (its misses against the count the function used up) */
static void
devpick(QbeMir *q, struct TUnit *u, struct Tier *t)
{
	void *target[QSL_NSITE];
	uint32_t miss[QSL_NSITE];
	int n = qbesljit_sites(q->sl, t->entry, target, miss), sites = 0;

	for (Blk *b = fns[0]->start; b; b = b->link)
		for (Ins *i = b->ins; i < &b->ins[b->nins]; i++)
			sites += i->op == Ocall && rtype(i->arg[0]) == RTmp;
	if (n > sites)   /* (code loaded from the cache has all the slots, and uses its sites') */
		n = sites;
	if (n < sites && n < QSL_NSITE)   /* (not this function's sites) */
		return;
	for (int k = 0; k < n; k++) {
		devt[k] = 0;
		if (!target[k] || (uint64_t)miss[k] * DEVMISS > (uint64_t)q->tierup)
			continue;
		for (size_t m = 0; m < q->ntier; m++)
			if (q->tier[m].entry == target[k] && q->tier[m].unit == t->unit) {
				devt[k] = u->pf[q->tier[m].n].name;
				devk[k] = (long)q->tier[m].n;
			}
	}
	ndev = n;
}

/* (the hot function is parsed for good) its indirect call sites, by number; those of its version too */
static void
devbind(Fn *f, Ins **v)
{
	int k = 0;
	for (Blk *b = f->start; b; b = b->link)
		for (Ins *i = b->ins; i < &b->ins[b->nins]; i++)
			if (i->op == Ocall && rtype(i->arg[0]) == RTmp && k < ndev)
				v[k++] = i;
	if (k != ndev)
		ndev = 0;
}

static void call(Ins *, Ins *, Ins *);
static int callsite(Ins *, int *);
static InlCopy *inlcallee(Ins *, Ins *, Ins *);

/* an indirect call with a target to test for: translated twice, as a direct call of it under the test and as it is
   otherwise; 0 when i is not such a call */
static int
devsplit(Ins *i, Ins *a0, Ins *a1)
{
	MIR_insn_t slow, done;
	MIR_reg_t r;
	int k, entry;

	if (!ndev || devname || devslow || (inlmaking && !specmaking) || rtype(i->arg[0]) != RTmp)
		return 0;
	for (k = 0; k < ndev && (specmaking ? devins2 : devins)[k] != i; k++)
		;
	if (k == ndev || !devt[k])
		return 0;
	/* only where the direct side is inlined: a test and a direct call cost more than the indirect call */
	devname = devt[k];
	k = inlcallee(i, a0, a1) != 0 && (callsite(i, &entry), !entry);
	if (!k) {
		devname = 0;
		return 0;
	}
	slow = MIR_new_label(ctx);
	done = MIR_new_label(ctx);
	r = newreg(MIR_T_I64);
	EMIT(MIR_MOV, RG(r), MIR_new_ref_op(ctx, itemof(devname)));
	EMIT(MIR_BNE, MIR_new_label_op(ctx, slow), opnd(i->arg[0], Kl), RG(r));
	call(i, a0, a1);
	devname = 0;
	EMIT(MIR_JMP, MIR_new_label_op(ctx, done));
	MIR_append_insn(ctx, fitem, slow);
	devslow = 1;
	call(i, a0, a1);
	devslow = 0;
	MIR_append_insn(ctx, fitem, done);
	devsites += !inlmaking;
	return 1;
}

static int inlok(Fn *);

/* does MIR fold something when temporary t of f is a constant: t is compared with a constant, or branched on, in a
   block on a loop (between a jump back, in the IL's order of blocks, and its target). Elsewhere a folded branch saves
   about what the entry's test costs. */
static int
specfolds(Fn *f, Ref t)
{
	int *pos = xrealloc(0, (f->nblk + 1) * sizeof *pos), n = 0, found = 0, k, c;
	char *loop;

	for (Blk *b = f->start; b; b = b->link)
		pos[b->id] = n++;
	loop = xrealloc(0, (size_t)n + 1);
	memset(loop, 0, (size_t)n + 1);
	for (Blk *b = f->start; b; b = b->link) {
		Blk *s[2] = {b->s1, b->s2};
		for (int e = 0; e < 2; e++)
			if (s[e] && pos[s[e]->id] <= pos[b->id])
				memset(loop + pos[s[e]->id], 1, (size_t)(pos[b->id] - pos[s[e]->id] + 1));
		for (uint e = 0; e < b->ntab; e++)
			if (pos[b->tab[e]->id] <= pos[b->id])
				memset(loop + pos[b->tab[e]->id], 1, (size_t)(pos[b->id] - pos[b->tab[e]->id] + 1));
	}
	for (Blk *b = f->start; b && !found; b = b->link) {
		if (!loop[pos[b->id]])
			continue;
		if ((b->jmp.type == Jjnz || b->ntab) && req(b->jmp.arg, t))
			found = 1;
		for (Ins *i = b->ins; i < &b->ins[b->nins] && !found; i++)
			if (iscmp(i->op, &k, &c) && k != Ks && k != Kd)
				found = (req(i->arg[0], t) && rtype(i->arg[1]) == RCon && f->con[i->arg[1].val].type == CBits)
				     || (req(i->arg[1], t) && rtype(i->arg[0]) == RCon && f->con[i->arg[0].val].type == CBits);
	}
	free(pos);
	free(loop);
	return found;
}

/* the hot function's parameters worth a version: an integer that had one value in all the samples of its entries, and
   that MIR can fold something for */
static void
specpick(QbeMir *q, struct TUnit *u, struct Tier *t)
{
	Fn *f = fns[0];
	int wide = 0, m;

	if (!inlok(f) || u->pf[t->n].size > SPECMAX)
		return;
	m = qbesljit_argvals(q->sl, t->entry, specval, &wide);
	for (int k = 0; k < QSL_NARG; k++) {
		Ins *i = &f->start->ins[k];
		if (!(m >> k & 1))
			continue;
		if (i >= &f->start->ins[f->start->nins] || i->op != Opar || i->cls != (wide >> k & 1 ? Kl : Kw) || !specfolds(f, i->to))
			continue;
		if (i->cls == Kw)
			specval[k] = (int32_t)specval[k];
		specmask |= 1 << k;
	}
	specon = specmask != 0;
}

/* (function(), the parameters) parameter np's value: its argument a, or in the version the value tested for */
static MIR_op_t
specarg(int np, MIR_op_t a)
{
	return specmaking && np < QSL_NARG && (specmask >> np & 1) ? MIR_new_int_op(ctx, specval[np]) : a;
}

static MIR_type_t argty(int, int);
static MIR_item_t proto(int, size_t, MIR_type_t *, size_t, MIR_var_t *);

/* (function(), after the hot function's parameters) the test of the arguments and the version inlined: when each
   tested parameter has its value, the function is its version, called with the arguments it got */
static void
specentry(Fn *f, int nres, MIR_type_t *rt)
{
	MIR_insn_t generic;
	MIR_var_t *vars;
	MIR_op_t *ops;
	MIR_op_t res = IM(0);
	char (*nm)[16];
	int npar = 0, nop = 2;

	if (!specitem || inlmaking || f != fns[0])
		return;
	for (Ins *i = f->start->ins; i < &f->start->ins[f->start->nins] && ispar(i->op); i++)
		npar++;
	generic = MIR_new_label(ctx);
	vars = xrealloc(0, (npar + 1) * sizeof *vars);
	ops = xrealloc(0, (npar + 4) * sizeof *ops);
	nm = xrealloc(0, (npar + 1) * sizeof *nm);
	for (int k = 0; k < npar; k++)
		snprintf(nm[k], sizeof nm[k], "a%d", k);
	for (int k = 0; k < QSL_NARG && k < npar; k++)
		if (specmask >> k & 1)
			EMIT(f->start->ins[k].cls == Kl ? MIR_BNE : MIR_BNES, MIR_new_label_op(ctx, generic),
			     MIR_new_reg_op(ctx, MIR_reg(ctx, nm[k], fitem->u.func)), MIR_new_int_op(ctx, specval[k]));
	if (nres) {
		res = MIR_new_reg_op(ctx, newreg(rt[0] == MIR_T_F || rt[0] == MIR_T_D ? rt[0] : MIR_T_I64));
		ops[nop++] = res;
	}
	for (int k = 0; k < npar; k++) {
		Ins *i = &f->start->ins[k];
		vars[k] = (MIR_var_t){argty(i->op, i->cls), "a", 0};
		ops[nop++] = MIR_new_reg_op(ctx, MIR_reg(ctx, nm[k], fitem->u.func));
	}
	ops[0] = MIR_new_ref_op(ctx, proto(0, (size_t)nres, rt, (size_t)npar, vars));
	ops[1] = MIR_new_ref_op(ctx, specitem);
	emit_(MIR_INLAY, (size_t)nop, ops);
	emit_(MIR_RET, (size_t)nres, &res);
	MIR_append_insn(ctx, fitem, generic);
	free(vars);
	free(ops);
	free(nm);
}

/* (the hot function is parsed, alone) its callees worth a copy, parsed with it: fns[0] is still the hot function,
   fns[1 + n] function inlk[n] of the unit */
static void
inlpick(QbeMir *q, struct TUnit *u, struct Tier *t, char *volatile *bufp)
{
	size_t from = 0;

	inlreset();
	if (!u->pf) {   /* a unit loaded from the cache's image was not parsed: once, now */
		unitclear();
		inlparsetext(u->text, u->len);
		if (nfn == u->nfn)
			profunit(u);
		inlparse(u, t, bufp);
		if (!u->pf)
			return;
	}
	if (q->tierdev)
		devpick(q, u, t);
	if (q->tierval)
		specpick(q, u, t);
	inlk = xrealloc(0, INLMAX * sizeof *inlk);
	for (int k = 0; k < ndev && q->tierinl; k++)   /* a tested target is called from here: a copy when it is not large */
		if (devt[k] && ninlk < INLMAX && u->pf[devk[k]].size <= (uint32_t)(INLHOT * q->tierinl)) {
			size_t n;
			for (n = 0; n < ninlk && inlk[n] != (uint32_t)devk[k]; n++)
				;
			if (n == ninlk)
				inlk[ninlk++] = (uint32_t)devk[k];
		}
	if (ninlk || specon)
		inlparse(u, t, bufp);
	for (int depth = 0; depth < INLDEPTH && q->tierinl; depth++) {
		size_t n0 = ninlk, nfn0 = nfn - (size_t)specon;
		for (size_t j = from; j < nfn0; j++)
			for (Blk *b = fns[j]->start; b; b = b->link)
				for (Ins *i = b->ins; i < &b->ins[b->nins]; i++) {
					Con *c;
					char *nm;
					long k;
					size_t n;
					if (i->op != Ocall || rtype(i->arg[0]) != RCon)
						continue;
					c = &fns[j]->con[i->arg[0].val];
					if (c->type != CAddr || c->bits.i || (c->sym.type & SThr))
						continue;
					nm = symname(str(c->sym.id));
					k = proffind(u, nm);
					free(nm);
					if (k < 0 || ninlk == INLMAX)
						continue;
					for (n = 0; n < ninlk && inlk[n] != (uint32_t)k; n++)
						;
					if (n == ninlk && inlwant(q, u, (size_t)k))
						inlk[ninlk++] = (uint32_t)k;
				}
		if (ninlk == n0)
			break;
		inlparse(u, t, bufp);
		from = nfn0;
	}
}

/* can f have a copy: what MIR's inliner takes whatever the call, and what call() can match a call's arguments to */
static int
inlok(Fn *f)
{
	if (f->vararg || f->retty >= 0 || fnhaseh(f) || pbframefn(f))
		return 0;
	for (Ins *i = f->start->ins; i < &f->start->ins[f->start->nins] && ispar(i->op); i++)
		if (i->op != Opar)
			return 0;
	return 1;
}

/* (in the tier's module, before the hot function) the copies, the deepest callees first */
static void
inlcopies(QbeMir *q)
{
	if (nfn > 1)
		inlc = xrealloc(0, nfn * sizeof *inlc);
	for (size_t j = nfn - (size_t)specon; j-- > 1;) {
		Fn *f = fns[j];
		MIR_item_t it;
		if (!inlok(f))
			continue;
		inlmaking = 1;
		inlsize = ilsize(f);
		inlcap = inlsize + (uint32_t)q->tierinl;
		it = function(f);
		inlmaking = 0;
		if (it->u.func->first_lref || it->u.func->jret_p || it->u.func->vararg_p)
			continue;
		inlc[ninlc++] = (InlCopy){symname(f->name), f, it, inlsize};
	}
	devbind(fns[0], devins);
	if (specon) {   /* the version: the hot function's text with the tested parameters set, and all it would inline */
		MIR_item_t it;
		devbind(fns[nfn - 1], devins2);
		inlmaking = specmaking = 1;
		inlsize = ilsize(fns[nfn - 1]);
		inlcap = inlsize + INLGROW * (uint32_t)q->tierinl;
		it = function(fns[nfn - 1]);
		inlmaking = specmaking = 0;
		if (!it->u.func->first_lref && !it->u.func->jret_p && !it->u.func->vararg_p)
			specitem = it;
	}
	inlsize = ilsize(fns[0]);
	inlcap = inlsize + INLGROW * (uint32_t)q->tierinl;
	inlsites = 0;
}

/* the copy a direct call i of the function being translated can inline (its arguments: a0 to a1), or 0 */
static InlCopy *
inlcallee(Ins *i, Ins *a0, Ins *a1)
{
	InlCopy *c = 0;
	Con *k;
	char *nm;
	Ins *p, *pe;

	if (!ninlc || devslow || rtype(i->arg[1]) == RType)
		return 0;
	if (devname)   /* the direct side of a split indirect call (devsplit) */
		nm = strdup(devname);
	else {
		if (rtype(i->arg[0]) != RCon)
			return 0;
		k = &fn->con[i->arg[0].val];
		if (k->type != CAddr || k->bits.i || (k->sym.type & SThr))
			return 0;
		nm = symname(str(k->sym.id));
	}
	for (size_t n = 0; n < ninlc && !c; n++)
		if (strcmp(inlc[n].name, nm) == 0)
			c = &inlc[n];
	free(nm);
	if (!c || inlsize + c->size > inlcap)
		return 0;
	p = c->fn->start->ins;
	pe = p + c->fn->start->nins;
	for (Ins *a = a0; a < a1; a++, p++)
		if (a->op != Oarg || p >= pe || p->op != Opar || a->cls != p->cls)
			return 0;
	if (p < pe && ispar(p->op))
		return 0;
	return c;
}

/* the call of c is inlined (a MIR_INLAY) */
static MIR_op_t
inluse(InlCopy *c)
{
	inlsize += c->size;
	if (!inlmaking)
		inlsites++;
	return MIR_new_ref_op(ctx, c->item);
}

/* the tier-up is over (made: MIR has the hot function's code) */
static void
inlend(QbeMir *q, int made)
{
	if (made && inlsites) {
		q->ninlined += inlsites;
		q->ninlfn++;
		if (getenv("QBEMIR_TIERDEBUG"))
			fprintf(stderr, "qbemir tier: $%s: %zu calls inlined (%zu callees copied)\n", fns ? fns[0]->name : "?", inlsites,
			        ninlc);
	}
	if (made && specitem) {
		q->nvalver++;
		if (getenv("QBEMIR_TIERDEBUG"))
			fprintf(stderr, "qbemir tier: $%s: a version for its arguments' values (parameters %#x)\n",
			        fns ? fns[0]->name : "?", specmask);
	}
	if (made && devsites) {
		q->ndevirt += devsites;
		if (getenv("QBEMIR_TIERDEBUG"))
			fprintf(stderr, "qbemir tier: $%s: %zu indirect calls test for their target\n", fns ? fns[0]->name : "?", devsites);
	}
	inlreset();
}

void
qbemir_prof_stats(QbeMir *q, size_t *inlined, size_t *inlfns, size_t *devirt, size_t *versions)
{
	pthread_mutex_lock(&qlock);
	*inlined = q->ninlined;
	*inlfns = q->ninlfn;
	*devirt = q->ndevirt;
	*versions = q->nvalver;
	pthread_mutex_unlock(&qlock);
}
