/* qbecont: continuation functions of QBE IL, made from the parsed function (qbecont.h says what they are for;
   docs/notes/qbe-mir.md, "On-stack replacement").

   The continuation of f at block b is f itself with another start: a new first block takes the one parameter (the
   buffer), loads each temporary that QBE's liveness (live.c's filllive, on f as parsed) finds live into b from its
   place in the buffer, and jumps to b. A temporary keeps its number and name; the IL the translators take need not be
   in SSA form (a temporary is a variable to them), so the load is one more definition of it. b's own phis get the
   new block as one more predecessor, with the loaded value. What b no longer reaches is cut out (f's old start
   with its parameters, among others), with the landing pads no remaining call can enter. */
#include "all.h"
#include "qbecont.h"

static int
hascall(Blk *b)
{
	for (Ins *i = b->ins; i < &b->ins[b->nins]; i++)
		if (i->op == Ocall)
			return 1;
	return 0;
}

/* why f as a whole has no continuation (nor exit), or 0 and its returns' jump type */
static const char *
fnrefuses(Fn *f, int *ret)
{
	static const char *const pb[] = {"__pathb_retaddr", "__pathb_frameaddr", "__pathb_sp"};

	*ret = -1;
	if (f->vararg)
		return "a variadic function";
	if (f->retty >= 0)
		return "an aggregate result";
	if (f->eh_lp)   /* (every call of such a function lands in its pad: the call of a continuation would too) */
		return "an eh.lp landing pad";
	for (int c = 0; c < f->ncon; c++)
		if (f->con[c].type == CAddr)
			for (size_t k = 0; k < sizeof pb / sizeof pb[0]; k++)
				if (strcmp(str(f->con[c].sym.id), pb[k]) == 0)
					return "it reads its own frame (__pathb_retaddr, __pathb_frameaddr, __pathb_sp)";
	for (Blk *b = f->start; b; b = b->link) {
		for (Ins *i = b->ins; i < &b->ins[b->nins]; i++) {
			if (i->op == Opare)
				return "an env parameter";
			if (i->op == Ovastart || i->op == Ovaarg)
				return "a variadic function";
		}
		if (b->jmp.type == Jretc)
			return "an aggregate result";
		if (isret(b->jmp.type)) {
			if (*ret >= 0 && *ret != b->jmp.type)
				return "returns of different types";
			*ret = b->jmp.type;
		}
	}
	if (*ret < 0)
		*ret = Jret0;
	return 0;
}

Blk *
qbecont_blkat(Fn *f, long n)
{
	Blk *b = f->start;
	for (; b && n > 0; n--)
		b = b->link;
	return n ? 0 : b;
}

Blk *
qbecont_blknamed(Fn *f, const char *name)
{
	for (Blk *b = f->start; b; b = b->link)
		if (strcmp(b->name, name) == 0)
			return b;
	return 0;
}

Fn *
qbecont_clone(Fn *f)
{
	Fn *g = alloc(sizeof *g);
	Blk **map, *b, *nb, **link;
	uint max = 0;

	*g = *f;
	g->tmp = vnew(f->ntmp, sizeof f->tmp[0], PFn);
	memcpy(g->tmp, f->tmp, f->ntmp * sizeof f->tmp[0]);
	g->con = vnew(f->ncon, sizeof f->con[0], PFn);
	memcpy(g->con, f->con, f->ncon * sizeof f->con[0]);
	g->mem = vnew(f->nmem, sizeof f->mem[0], PFn);
	if (f->nmem)
		memcpy(g->mem, f->mem, f->nmem * sizeof f->mem[0]);
	for (b = f->start; b; b = b->link)
		if (b->id > max)
			max = b->id;
	g->rpo = vnew(max + 1, sizeof g->rpo[0], PFn);
	map = emalloc((max + 2) * sizeof *map);
	memset(map, 0, (max + 2) * sizeof *map);
	link = &g->start;
	for (b = f->start; b; b = b->link) {
		Phi **pl;
		nb = alloc(sizeof *nb);
		*nb = *b;
		nb->ins = vnew(b->nins, sizeof b->ins[0], PFn);
		if (b->nins)
			memcpy(nb->ins, b->ins, b->nins * sizeof b->ins[0]);
		nb->pred = vnew(0, sizeof nb->pred[0], PFn);
		nb->npred = 0;
		nb->tab = vnew(b->ntab, sizeof nb->tab[0], PFn);
		if (b->ntab)
			memcpy(nb->tab, b->tab, b->ntab * sizeof b->tab[0]);
		memset(nb->in, 0, sizeof nb->in);
		memset(nb->out, 0, sizeof nb->out);
		memset(nb->gen, 0, sizeof nb->gen);
		nb->idom = nb->dom = nb->dlink = 0;
		nb->fron = 0;
		nb->nfron = 0;
		pl = &nb->phi;
		for (Phi *p = b->phi; p; p = p->link) {
			Phi *np = alloc(sizeof *np);
			*np = *p;
			np->arg = vnew(p->narg, sizeof p->arg[0], PFn);
			np->blk = vnew(p->narg, sizeof p->blk[0], PFn);
			memcpy(np->arg, p->arg, p->narg * sizeof p->arg[0]);
			memcpy(np->blk, p->blk, p->narg * sizeof p->blk[0]);
			*pl = np;
			pl = &np->link;
		}
		*pl = 0;
		map[b->id] = nb;
		*link = nb;
		link = &nb->link;
	}
	*link = 0;
#define MAP(x) ((x) ? map[(x)->id] : 0)
	for (nb = g->start; nb; nb = nb->link) {
		nb->s1 = MAP(nb->s1);
		nb->s2 = MAP(nb->s2);
		nb->ehlp = MAP(nb->ehlp);
		for (uint n = 0; n < nb->ntab; n++)
			nb->tab[n] = MAP(nb->tab[n]);
		for (Phi *p = nb->phi; p; p = p->link)
			for (uint n = 0; n < p->narg; n++)
				p->blk[n] = MAP(p->blk[n]);
	}
	g->eh_lp = MAP(f->eh_lp);
	g->ehpads = vnew(f->nehpad, sizeof g->ehpads[0], PFn);
	for (uint n = 0; n < f->nehpad; n++)
		g->ehpads[n] = MAP(f->ehpads[n]);
#undef MAP
	free(map);
	return g;
}

void
qbecont_free(QbeCont *c)
{
	free(c->live);
	memset(c, 0, sizeof *c);
}

/* the blocks a frame standing at the start of from can still run, marked by id (nb ids): by jumps, and by unwinding
   from a call into the block's landing pad or the function's */
static char *
reach(Fn *f, Blk *from, uint nb)
{
	char *r = emalloc(nb + 1);
	Blk **st = emalloc((nb + 1) * sizeof *st), *b;
	uint n = 0;

	memset(r, 0, nb + 1);
#define PUSH(x) do { Blk *x_ = (x); if (x_ && !r[x_->id]) { r[x_->id] = 1; st[n++] = x_; } } while (0)
	PUSH(from);
	while (n) {
		b = st[--n];
		PUSH(b->s1);
		PUSH(b->s2);
		for (uint t = 0; t < b->ntab; t++)
			PUSH(b->tab[t]);
		if (hascall(b)) {
			if (b->ehmode == EhPad)
				PUSH(b->ehlp);
			if (b != f->eh_lp)
				PUSH(f->eh_lp);
		}
	}
#undef PUSH
	free(st);
	return r;
}

/* A block of its own just before loop header h, which every entry of the loop from outside goes through: it takes
   over h's one jump from outside the loop, if it has just one, with the phi arguments of that edge (each phi of h
   has one in the new block, in the same order, and reads it). New entries are then jumps to this block. (*nb: the
   next block id; dom is filldom's, on f as it was.) */
static Blk *
prehdr(Fn *f, Blk *h, uint *nb)
{
	Blk *j = newblk(), *out = 0, **link;
	Phi **pl = &j->phi;
	uint nout = 0;

	for (uint q = 0; q < h->npred; q++)
		if (!dom(h, h->pred[q])) {
			out = h->pred[q];
			nout++;
		}
	if (nout != 1)
		out = 0;
	j->name = strf(PFn, "%s.pre", h->name);
	j->id = (*nb)++;
	j->jmp.type = Jjmp;
	j->s1 = h;
	for (link = &f->start; *link != h; link = &(*link)->link)
		;
	*link = j;
	j->link = h;
	if (out)
		for (uint k = 0; k < nsuccslot(out); k++)
			if (*succslot(out, k) == h)
				*succslot(out, k) = j;
	for (Phi *p = h->phi; p; p = p->link) {
		Phi *pj = alloc(sizeof *pj);
		pj->to = newtmp("cont", p->cls, f);
		pj->cls = p->cls;
		pj->arg = vnew(1, sizeof pj->arg[0], PFn);
		pj->blk = vnew(1, sizeof pj->blk[0], PFn);
		for (uint n = 0; n < p->narg; n++)
			if (p->blk[n] == out) {
				pj->arg[0] = p->arg[n];
				pj->blk[0] = out;
				pj->narg = 1;
				p->narg--;
				p->arg[n] = p->arg[p->narg];
				p->blk[n] = p->blk[p->narg];
				break;
			}
		vgrow(&p->arg, p->narg + 1);
		vgrow(&p->blk, p->narg + 1);
		p->arg[p->narg] = pj->to;
		p->blk[p->narg++] = j;
		*pl = pj;
		pl = &pj->link;
	}
	return j;
}

const char *
qbecont_make(Fn *f, Blk *b, int layout, const char *name, QbeCont *c)
{
	const char *why;
	char *mark, *wide;
	int ret, t, *ndef, nlive = 0, ntmp0, multi = 0;
	uint nb, n;
	Blk *s, *x, **link, *hm = 0;
	int bcopy;
	Ref buf;
	Ins *ins;
	uint nins = 0;

	memset(c, 0, sizeof *c);
	if ((why = fnrefuses(f, &ret)))
		return why;
	if (!b || b == f->start)
		return "the start block";
	if (b->ehpad || b == f->eh_lp)
		return "a landing pad";
	for (x = f->start; x; x = x->link)   /* (cfg.c's fixphis takes a phi's blocks for predecessors by jumps) */
		if (x->ehpad && x->phi)
			return "a landing pad with phis";
	fillcfg(f);   /* (the blocks' order for filllive; what the start does not reach is gone) */
	if (b->id == -1u)
		return "an unreachable block";
	nb = f->nblk;
	/* the landed exception (ehptr, ehsel) is the frame's own state, which the buffer does not carry: no read of it
	   may be reached from b by jumps alone (a pad entered from a call of the continuation sets it again) */
	{
		Blk **st = emalloc((nb + 1) * sizeof *st);
		uint ns = 0;
		mark = emalloc(nb + 1);
		memset(mark, 0, nb + 1);
		why = 0;
		st[ns++] = b;
		mark[b->id] = 1;
		while (ns) {
			x = st[--ns];
			for (Ins *i = x->ins; i < &x->ins[x->nins]; i++)
				if (i->op == Oehptr || i->op == Oehsel)
					why = "it reads the landed exception (ehptr, ehsel) with no landing after the block";
			for (uint k = 0; k < nsuccslot(x); k++) {
				Blk *y = *succslot(x, k);
				if (y && !mark[y->id]) {
					mark[y->id] = 1;
					st[ns++] = y;
				}
			}
		}
		free(st);
		free(mark);
		if (why)
			return why;
	}
	/* each temporary's definitions: how many, and whether one is of class l (a temporary of class w may have one) */
	ntmp0 = f->ntmp;
	ndef = emalloc((ntmp0 + 1) * sizeof *ndef);
	wide = emalloc(ntmp0 + 1);
	memset(ndef, 0, (ntmp0 + 1) * sizeof *ndef);
	memset(wide, 0, ntmp0 + 1);
	for (x = f->start; x; x = x->link) {
		for (Phi *p = x->phi; p; p = p->link)
			if (rtype(p->to) == RTmp) {
				multi |= ++ndef[p->to.val] > 1;
				wide[p->to.val] |= p->cls == Kl;
			}
		for (Ins *i = x->ins; i < &x->ins[x->nins]; i++)
			if (rtype(i->to) == RTmp) {
				multi |= ++ndef[i->to.val] > 1;
				wide[i->to.val] |= i->cls == Kl;
			}
	}
	free(ndef);
	if (multi && (f->eh_lp || f->nehpad)) {
		free(wide);
		return "landing pads in IL that is not in SSA form";
	}
	filllive(f);
	for (t = Tmp0; bsiter(b->in, &t); t++)
		nlive++;
	c->live = malloc((nlive + 1) * sizeof *c->live);
	if (!c->live)
		abort();
	for (t = Tmp0; bsiter(b->in, &t); t++) {
		int k = f->tmp[t].cls;
		if (k == Kw && wide[t])
			k = Kl;
		c->live[c->nlive] = (QbeContLive){f->tmp[t].name, t, k, layout == QBECONT_BYTMP ? 8L * t : 8L * (long)c->nlive};
		c->nlive++;
	}
	free(wide);
	c->size = layout == QBECONT_BYTMP ? 8L * ntmp0 : 8L * (nlive ? nlive : 1);
	c->ret = ret;

	/* The way in. The frame stands at b's start, inside the loops around b; what matters to the code MIR makes is
	   the innermost of them, whose invariants it moves out only when the loop's header has one entry from outside,
	   from the block laid out just before it (mir-gen.c's find_loop_entry_edge). An edge from the new start
	   straight to the header would be a second entry (11% on a matrix product's inner loop). So the entry keeps
	   that shape (prehdr): the header gets a block of its own before it, which takes over its entry from outside
	   and is where the new start jumps. When b is not the header (it ends an iteration: b is where the count
	   is), entering b would make it a second way into the loop besides the header, once a loop around it comes
	   back there; instead a copy of b runs the rest of this iteration and enters the loop as b's jump says, through
	   that block. The loops further out get a second entry and are not loops to MIR (measured: no loss).
	   A loop is a jump back to a block that dominates its source; hm, the header of the innermost one with b. */
	filldom(f);
	mark = emalloc(nb + 1);
	{
		Blk **st = emalloc((nb + 1) * sizeof *st);
		for (x = f->start; x; x = x->link)
			for (uint k = 0; k < nsuccslot(x); k++) {
				Blk *h = *succslot(x, k);
				uint ns = 0;
				if (!h || !dom(h, x) || (hm && dom(h, hm)))   /* (not a loop, or not further in than hm) */
					continue;
				memset(mark, 0, nb + 1);   /* the loop's blocks: those that reach x without passing h */
				mark[h->id] = 1;
				if (!mark[x->id]) {
					mark[x->id] = 1;
					st[ns++] = x;
				}
				while (ns) {
					Blk *y = st[--ns];
					for (uint q = 0; q < y->npred; q++)
						if (!mark[y->pred[q]->id]) {
							mark[y->pred[q]->id] = 1;
							st[ns++] = y->pred[q];
						}
				}
				if (mark[b->id])
					hm = h;
			}
		free(st);
	}
	free(mark);

	/* the new start: the buffer, each live temporary loaded (one of b's phis, when b is entered: into a temporary
	   of its own, the phi's argument on that edge) */
	s = newblk();
	s->name = strf(PFn, "cont.start");
	s->id = nb++;
	buf = newtmp("cont", Kl, f);
	ins = vnew(1 + 2 * (ulong)nlive, sizeof ins[0], PFn);
	ins[nins++] = (Ins){.op = Opar, .cls = Kl, .to = buf};
	bcopy = hm && hm != b;
	for (Phi *p = b->phi; p; p = p->link)
		p->visit = -1;
	for (n = 0; n < c->nlive; n++) {
		QbeContLive *l = &c->live[n];
		Ref addr = buf, to = TMP(l->tmp);
		if (l->off) {
			addr = newtmp("cont", Kl, f);
			ins[nins++] = (Ins){.op = Oadd, .cls = Kl, .to = addr, .arg = {buf, getcon(l->off, f)}};
		}
		for (Phi *p = bcopy ? 0 : b->phi; p; p = p->link)
			if (req(p->to, TMP(l->tmp))) {
				to = newtmp("cont", l->cls, f);
				p->visit = (int)to.val;
			}
		ins[nins++] = (Ins){.op = l->cls == Kw ? Oloadsw : Oload, .cls = l->cls, .to = to, .arg = {addr, R}};
	}
	s->ins = ins;
	s->nins = nins;
	s->jmp.type = Jjmp;
	if (bcopy) {   /* b again, without its phis (their values are loaded): what b jumps to has one more predecessor */
		Blk *bc = newblk();
		bc->name = strf(PFn, "%s.cont", b->name);
		bc->id = nb++;
		vfree(bc->ins);
		bc->ins = vnew(b->nins, sizeof b->ins[0], PFn);
		if (b->nins)
			memcpy(bc->ins, b->ins, b->nins * sizeof b->ins[0]);
		bc->nins = b->nins;
		bc->jmp = b->jmp;
		bc->s1 = b->s1;
		bc->s2 = b->s2;
		vfree(bc->tab);
		bc->tab = vnew(b->ntab, sizeof b->tab[0], PFn);
		if (b->ntab)
			memcpy(bc->tab, b->tab, b->ntab * sizeof b->tab[0]);
		bc->ntab = b->ntab;
		bc->ehmode = b->ehmode;
		bc->ehlp = b->ehlp;
		for (x = f->start; x; x = x->link)
			for (Phi *p = x->phi; p; p = p->link)
				for (n = 0; n < p->narg; n++)
					if (p->blk[n] == b) {
						vgrow(&p->arg, p->narg + 1);
						vgrow(&p->blk, p->narg + 1);
						p->arg[p->narg] = p->arg[n];
						p->blk[p->narg++] = bc;
						break;
					}
		if (hassucc(bc, hm)) {   /* its entry into the loop: through the header's block before it */
			x = prehdr(f, hm, &nb);
			for (uint k = 0; k < nsuccslot(bc); k++)
				if (*succslot(bc, k) == hm)
					*succslot(bc, k) = x;
			for (Phi *p = hm->phi, *pj = x->phi; p; p = p->link, pj = pj->link)
				for (n = 0; n < p->narg; n++)
					if (p->blk[n] == bc) {
						vgrow(&pj->arg, pj->narg + 1);
						vgrow(&pj->blk, pj->narg + 1);
						pj->arg[pj->narg] = p->arg[n];
						pj->blk[pj->narg++] = bc;
						p->narg--;
						p->arg[n] = p->arg[p->narg];
						p->blk[n] = p->blk[p->narg];
						break;
					}
		}
		s->s1 = bc;
		bc->link = f->start;
		f->start = bc;
	} else {
		Phi *to = b->phi;
		s->s1 = b;
		if (hm) {
			s->s1 = prehdr(f, b, &nb);
			to = s->s1->phi;
		}
		for (Phi *p = b->phi; p; p = p->link, to = to->link) {
			vgrow(&to->arg, to->narg + 1);
			vgrow(&to->blk, to->narg + 1);
			to->arg[to->narg] = p->visit >= 0 ? TMP(p->visit) : CON_Z;   /* (a phi nothing reads: any value) */
			to->blk[to->narg++] = s;
			p->visit = 0;
		}
	}
	s->link = f->start;
	f->start = s;

	/* what is left of f: the blocks, the pads, the phis' arguments */
	mark = reach(f, s, nb);
	for (x = f->start; x; x = x->link)
		if (mark[x->id])
			for (Phi *p = x->phi; p; p = p->link) {
				uint k = 0;
				for (n = 0; n < p->narg; n++)
					if (mark[p->blk[n]->id]) {
						p->arg[k] = p->arg[n];
						p->blk[k++] = p->blk[n];
					}
				p->narg = k;
			}
	if (f->eh_lp && !mark[f->eh_lp->id])
		f->eh_lp = 0;
	n = 0;
	for (uint k = 0; k < f->nehpad; k++)
		if (mark[f->ehpads[k]->id])
			f->ehpads[n++] = f->ehpads[k];
	f->nehpad = n;
	for (x = f->start; x; x = x->link)
		if (x->ehmode == EhPad && !mark[x->ehlp->id]) {   /* (a block without a call) */
			x->ehmode = EhDefault;
			x->ehlp = 0;
		}
	link = &f->start;
	while ((x = *link))
		if (mark[x->id])
			link = &x->link;
		else
			*link = x->link;
	free(mark);
	n = 0;
	for (x = f->start; x; x = x->link)
		x->id = n++;
	f->nblk = n;
	vgrow(&f->rpo, n);
	n = 0;
	for (x = f->start; x; x = x->link)
		f->rpo[n++] = x;
	f->name = strf(PFn, "%s", name);
	f->lnk.export = 0;
	return 0;
}

static Ref
byname(Fn *spec, const QbeContLive *l)
{
	for (int t = Tmp0; t < spec->ntmp; t++)
		if (spec->tmp[t].name && strcmp(spec->tmp[t].name, l->name) == 0)
			return TMP(t);
	return TYPE(0);
}

const char *
qbecont_exit(Fn *spec, Blk *from, Blk *to, const char *name, const QbeCont *c,
             Ref (*val)(void *, Fn *, const QbeContLive *), void *arg)
{
	static const int rk[] = {Kw, Kl, Ks, Kd, Kw, Kw, Kw, Kw};
	static const int st[] = {Ostorew, Ostorel, Ostores, Ostored};
	const char *why;
	int ret;
	Blk *x, *last, **edge;
	Ref *v, buf, r = R;
	Ins *ins;
	uint nins = 0;
	Con sym = {.type = CAddr};

	if (!from || !to)
		return "no such block";
	if ((why = fnrefuses(spec, &ret)))
		return why;
	if (from->jmp.type != Jjnz && from->jmp.type != Jjmp)
		return "the guard's block does not end in jmp or jnz";
	if ((from->s1 == to) == (from->s2 == to))
		return "the guard's block has not one edge to the failing block";
	edge = from->s1 == to ? &from->s1 : &from->s2;
	for (x = spec->start; x; x = x->link)
		if (isret(x->jmp.type) && x->jmp.type != c->ret)
			return "its result is not the continuation's";
	v = emalloc((c->nlive + 1) * sizeof *v);
	for (size_t n = 0; n < c->nlive; n++) {
		v[n] = val ? val(arg, spec, &c->live[n]) : byname(spec, &c->live[n]);
		if (rtype(v[n]) == RType) {
			free(v);
			return "no value for a temporary live in the continuation";
		}
	}
	x = newblk();
	x->name = strf(PFn, "cont.exit.%u", spec->nblk);
	x->id = spec->nblk++;
	vgrow(&spec->rpo, spec->nblk);
	for (last = spec->start; last->link; last = last->link)
		;
	last->link = x;
	buf = newtmp("cont", Kl, spec);
	ins = vnew(3 + 2 * (ulong)c->nlive, sizeof ins[0], PFn);
	ins[nins++] = (Ins){.op = Oalloc8, .cls = Kl, .to = buf, .arg = {getcon(c->size, spec), R}};
	for (size_t n = 0; n < c->nlive; n++) {
		const QbeContLive *l = &c->live[n];
		Ref addr = buf;
		if (l->off) {
			addr = newtmp("cont", Kl, spec);
			ins[nins++] = (Ins){.op = Oadd, .cls = Kl, .to = addr, .arg = {buf, getcon(l->off, spec)}};
		}
		ins[nins++] = (Ins){.op = st[l->cls], .cls = Kw, .to = R, .arg = {v[n], addr}};
	}
	free(v);
	ins[nins++] = (Ins){.op = Oarg, .cls = Kl, .to = R, .arg = {buf, R}};
	sym.sym.type = SGlo;
	sym.sym.id = intern((char *)name);
	if (c->ret != Jret0)
		r = newtmp("cont", rk[c->ret - Jretw], spec);
	ins[nins++] = (Ins){.op = Ocall, .cls = c->ret != Jret0 ? rk[c->ret - Jretw] : Kw, .to = r,
	                    .arg = {newcon(&sym, spec), R}};
	x->ins = ins;
	x->nins = nins;
	x->jmp.type = c->ret;
	x->jmp.arg = r;
	*edge = x;
	for (Phi *p = to->phi; p; p = p->link) {   /* to has lost from */
		uint k = 0;
		for (uint n = 0; n < p->narg; n++)
			if (p->blk[n] != from) {
				p->arg[k] = p->arg[n];
				p->blk[k++] = p->blk[n];
			}
		p->narg = k;
	}
	return 0;
}
