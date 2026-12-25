/* qbemir's code cache: the file, and the image of a whole context (docs/notes/qbe-mir.md, "Code cache").
   #included at the end of qbemir.c (it uses the context's internals and the translator's helpers).

   A cache file (named by the key: the units' text in order, the optimization level, the tier settings and this build)
   holds sections, each with its own checksum, so that a damaged one is only left out:
   - FUNCS: MIR's code of each function, by its item's number (cachesave1), for the partial path: the units are
     parsed and translated, MIR_link numbers the items, and each saved function is put in place of MIR's code
     generation (cacheload).
   - IMAGE: everything a run needs, so that the units are not parsed or translated at all and MIR makes no module
     (imgload): every item's address by its number (a function's code, a place in the data, memory qbemir allocates,
     an sljit function, a name resolved at load), the data's first bytes and the addresses in it (MIR's ref data,
     narrow references, the over-aligned and low data, the thread-local template), the symbols (exports, every named
     definition, thread-local ones), the startup functions, the code of every MIR function (FUNCS' records) with its
     LSDA's parts, the code of every sljit function (qbesljit_get) with its references, the units that tiering may
     need again (their text is the IL the caller adds anyway, the symbols by item), and the inline asm's text. It is
     written only when every function has code: qbemir_cache_save first has MIR compile the functions a lazy run did
     not call.
   - TIER: the code MIR made for hot sljit functions (tiersave1), by unit and function number. A run from the image
     takes it as the function's code (no sljit code, no count); a partial run as the code tiering switches to when
     the count runs out (nothing is compiled then). A run that tiers more functions writes the file again.
   With a cache, qbemir_add_il and qbemir_add_c only keep the unit and hash it: qbemir_link loads the image when the
   file has one that loads (every name resolves, ...), and otherwise parses the units (replay) and takes the partial
   path. */

enum { SEC_FUNCS = 1, SEC_IMAGE, SEC_TIER, NSEC };
typedef struct { const unsigned char *p; size_t n; } Sec;

/* a target of an address in the cache's records: none, an item by its number, a name (resolved at load), or a
   constant's bytes (MIR's own, of a tiered function's module) */
enum { T_NONE, T_ITEM, T_NAME, T_BYTES };
/* an item's address in the image */
enum { K_NONE, K_CODE, K_DATA, K_MEM, K_SLJIT, K_NAME, K_ALIAS };

struct Img {
	unsigned char *file;          /* the file (its sections are written again with new tiered functions) */
	size_t size;
	Sec sec[NSEC];
	uint32_t nitem;
	uint64_t *addr;               /* each item's address */
	unsigned char *kind;
	unsigned char *data;          /* the data */
	void **blob;                  /* constants of tiered functions' code */
	size_t nblob;
	/* the symbols, hashed by name: the first exported definition's address, and the first's of any */
	struct ISym { const char *name; void *a0, *a1; } *sym;
	size_t symcap;
	const char **slname;          /* sljit functions' names and entries (qbemir_sym finds them last) */
	void **slentry;
	size_t nsl;
};

/* an item's address, for addrid */
struct AMap { uintptr_t a; uint32_t id; };

static int
amapcmp(const void *a, const void *b)
{
	const struct AMap *x = a, *y = b;
	return x->a < y->a ? -1 : x->a > y->a;
}

static int cachedebug = -1;

static int
cdebug(void)
{
	if (cachedebug < 0)
		cachedebug = getenv("QBEMIR_CACHEDEBUG") != 0;
	return cachedebug;
}

static void
bstrz(Bytes *x, const char *s)
{
	size_t n = strlen(s);
	bu32(x, (uint32_t)n);
	bput(x, s, n + 1);
}

/* a NUL-terminated string of the record (in place), or 0 */
static const char *
rdstrz(Rd *r)
{
	uint32_t n = rd32(r);
	const char *s = (const char *)r->p;
	if (r->bad || (size_t)(r->e - r->p) < (size_t)n + 1 || r->p[n] != 0) {
		r->bad = 1;
		return 0;
	}
	r->p += n + 1;
	return s;
}

/* ---- the file ---- */

/* the file of q's key, read: its sections (one whose checksum fails is left out); 0 when there is none */
static unsigned char *
cfread(QbeMir *q, size_t *size, struct stat *st, Sec *sec)
{
	char path[4096];
	FILE *f;
	long sz;
	unsigned char *file;

	memset(sec, 0, NSEC * sizeof *sec);
	cachepath(q, path, sizeof path);
	if (!(f = fopen(path, "rb")))
		return 0;
	if (fstat(fileno(f), st) != 0 || fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) != 0) {
		fclose(f);
		return 0;
	}
	file = xrealloc(0, (size_t)sz);
	if (fread(file, 1, (size_t)sz, f) != (size_t)sz) {
		fclose(f);
		free(file);
		return 0;
	}
	fclose(f);
	Rd r = {file, file + sz, 0};
	char magic[sizeof CACHE_MAGIC - 1];
	uint64_t key[2];
	rd(&r, magic, sizeof magic);
	rd(&r, key, sizeof key);
	uint32_t ns = rd32(&r);
	if (r.bad || memcmp(magic, CACHE_MAGIC, sizeof magic) != 0 || memcmp(key, q->key, sizeof key) != 0) {
		free(file);
		return 0;
	}
	for (uint32_t i = 0; i < ns && !r.bad; i++) {
		uint32_t ty = rd32(&r);
		uint64_t len = rd64(&r), sum = rd64(&r);
		if (r.bad || len > (uint64_t)(r.e - r.p))
			break;
		if (ty > 0 && ty < NSEC && fnv(0xcbf29ce484222325ull, r.p, (size_t)len) == sum)
			sec[ty] = (Sec){r.p, (size_t)len};
		else if (cdebug())
			fprintf(stderr, "qbemir cache: section %u of %s is damaged: not used\n", ty, path);
		r.p += len;
	}
	*size = (size_t)sz;
	return file;
}

/* a hit: the file is recently used, for the directory's bound (cachetrim); refreshed at most hourly */
static void
cftouch(QbeMir *q, const struct stat *st)
{
	char path[4096];
	if (time(0) - st->st_mtime > CACHE_TOUCH_AGE) {
		cachepath(q, path, sizeof path);
		utimensat(AT_FDCWD, path, 0, 0);
	}
}

/* write the file of q's key with these sections, then keep the directory within its bound */
static int
cfwrite(QbeMir *q, const Sec *sec)
{
	char path[4096], tmp[4200];
	FILE *f;
	uint32_t ns = 0;

	cachepath(q, path, sizeof path);
	snprintf(tmp, sizeof tmp, "%s.%ld.tmp", path, (long)getpid());
	if (!(f = fopen(tmp, "wb")))
		return -1;
	for (int t = 1; t < NSEC; t++)
		ns += sec[t].p != 0;
	fwrite(CACHE_MAGIC, 1, sizeof CACHE_MAGIC - 1, f);
	fwrite(q->key, sizeof q->key, 1, f);
	fwrite(&ns, sizeof ns, 1, f);
	for (uint32_t t = 1; t < NSEC; t++) {
		if (!sec[t].p)
			continue;
		uint64_t len = sec[t].n, sum = fnv(0xcbf29ce484222325ull, sec[t].p, sec[t].n);
		fwrite(&t, sizeof t, 1, f);
		fwrite(&len, sizeof len, 1, f);
		fwrite(&sum, sizeof sum, 1, f);
		fwrite(sec[t].p, 1, sec[t].n, f);
	}
	if (fclose(f) != 0 || rename(tmp, path) != 0) {
		remove(tmp);
		return -1;
	}
	cachetrim(q->cachedir, cachemax(), strrchr(path, '/') + 1);   /* the directory has grown: keep it bounded */
	return 0;
}

/* ---- targets ---- */

/* the number of the item at address a (a symbol of a unit a tiered function's module imports by address) */
static int
addrid(QbeMir *q, uintptr_t a, uint32_t *id)
{
	struct AMap *m;
	size_t lo = 0, hi;

	if (!q->amap) {   /* every item with an address: MIR's, or the image's */
		size_t n = q->img ? q->img->nitem : q->nids, k = 0;
		m = xrealloc(0, (n + 1) * sizeof *m);
		for (uint32_t i = 0; i < n; i++) {
			uintptr_t x = q->img ? (uintptr_t)q->img->addr[i] : (uintptr_t)q->ids[i]->addr;
			if (x)
				m[k++] = (struct AMap){x, i};
		}
		qsort(m, k, sizeof *m, amapcmp);
		q->amap = m;
		q->namap = k;
	}
	m = q->amap;
	hi = q->namap;
	/* a tiered function's MIR code (a tier-up calls another tiered function's code directly): the function's own
	   item, its stub, unless the code is that item's address (from the image) */
	for (size_t n = 0; n < q->ntier; n++)
		if (q->tier[n].code && (uintptr_t)q->tier[n].code == a && q->tier[n].entry && q->tier[n].entry != q->tier[n].code) {
			uint32_t at;
			if (addrid(q, (uintptr_t)q->tier[n].entry, &at)) {
				*id = at;
				return 1;
			}
			break;
		}
	while (lo < hi) {
		size_t mid = (lo + hi) / 2;
		if (m[mid].a < a)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo < q->namap && m[lo].a == a) {
		*id = m[lo].id;
		return 1;
	}
	return 0;
}

/* the target of an item a record refers to; 0 when it is not one another process can know */
static int
tgtput(QbeMir *q, Bytes *x, MIR_item_t it)
{
	uint32_t id;

	if (!it) {
		bbyte(x, T_NONE);
		return 1;
	}
	if ((id = idof(q, it)) != UINT32_MAX) {
		bbyte(x, T_ITEM);
		bu32(x, id);
		return 1;
	}
	if (it->item_type == MIR_import_item) {
		const char *nm = MIR_item_name(q->ctx, it);
		if (strncmp(nm, MEM_PREFIX, strlen(MEM_PREFIX)) == 0) {
			if (!addrid(q, (uintptr_t)strtoull(nm + strlen(MEM_PREFIX), 0, 16), &id))
				return 0;
			bbyte(x, T_ITEM);
			bu32(x, id);
			return 1;
		}
		bbyte(x, T_NAME);
		bstr(x, nm);
		return 1;
	}
	if (it->item_type == MIR_data_item && it->u.data->name && _MIR_reserved_ref_name_p(q->ctx, it->u.data->name)) {
		size_t n = it->u.data->nel * _MIR_type_size(q->ctx, it->u.data->el_type);
		bbyte(x, T_BYTES);
		bu64(x, n);
		bput(x, it->u.data->u.els, n);
		return 1;
	}
	return 0;
}

typedef struct { int kind; uint32_t id; const unsigned char *s; size_t n; } Tgt;

static void
rdtgt(Rd *r, Tgt *t)
{
	memset(t, 0, sizeof *t);
	t->kind = rd8(r);
	switch (t->kind) {
	case T_NONE:
		break;
	case T_ITEM:
		t->id = rd32(r);
		break;
	case T_NAME:
	case T_BYTES:
		t->n = t->kind == T_NAME ? rd32(r) : (size_t)rd64(r);
		if (r->bad || (size_t)(r->e - r->p) < t->n || t->n > (1u << 30)) {
			r->bad = 1;
			break;
		}
		t->s = r->p;
		r->p += t->n;
		break;
	default:
		r->bad = 1;
	}
}

/* ---- the exception tables' parts of a function (an LSDA is made of them at load) ---- */
typedef struct { MIR_item_t proto; uint64_t start, end; } ECall;

static int
ehput(QbeMir *q, Bytes *x, EhInfo *e, const ECall *call, size_t ncall)
{
	size_t nv = 0;
	Bytes v = {0};

	if (!e) {
		bbyte(x, 0);
		return 1;
	}
	bbyte(x, (unsigned)e->kind);
	qsort(e->site, e->nsite, sizeof *e->site, escmp);
	for (size_t n = 0; n < ncall; n++) {   /* as mklsda */
		struct ESite key = {call[n].proto, 0}, *st = bsearch(&key, e->site, e->nsite, sizeof *e->site, escmp);
		if (!st)
			continue;
		bu64(&v, call[n].start);
		bu64(&v, call[n].end - call[n].start);
		bu64(&v, st->pad >= 0 ? call[n].end : 0);
		bu64(&v, st->pad >= 0 ? (uint64_t)e->padact[st->pad] : 0);
		nv++;
	}
	bu64(x, nv);
	if (nv)
		bput(x, v.b, v.n);
	free(v.b);
	bu64(x, e->nact);
	bput(x, e->act ? e->act : (unsigned char *)"", e->nact);
	bu64(x, e->nspec);
	bput(x, e->spec ? e->spec : (unsigned char *)"", e->nspec);
	bbyte(x, (unsigned)e->types);
	bu32(x, (uint32_t)(e->nty > 0 ? e->nty : 0));
	for (int t = 1; t < e->nty; t++) {
		MIR_item_t ty = e->ty ? e->ty[t] : 0;
		if (!tgtput(q, x, ty ? ty->u.ref_data->ref_item : 0))
			return 0;
		bu64(x, ty ? (uint64_t)ty->u.ref_data->disp : 0);
	}
	return 1;
}

/* the parts read: kind 0 for none */
typedef struct {
	int kind, types, nty;
	QmslSite *site;
	size_t nsite, nact, nspec;
	const unsigned char *act, *spec;
	Tgt *ty;
	int64_t *tyadd;
} EhRd;

static void
ehrd(Rd *r, EhRd *e)
{
	memset(e, 0, sizeof *e);
	e->kind = rd8(r);
	if (!e->kind)
		return;
	if (e->kind > 2) {
		r->bad = 1;
		e->kind = 0;
		return;
	}
	e->nsite = rd64(r);
	if (r->bad || e->nsite > (size_t)(r->e - r->p) / 32) {
		r->bad = 1;
		e->nsite = 0;
		return;
	}
	e->site = xrealloc(0, (e->nsite + 1) * sizeof *e->site);
	for (size_t n = 0; n < e->nsite; n++) {
		e->site[n].start = rd64(r);
		e->site[n].len = rd64(r);
		e->site[n].lp = rd64(r);
		e->site[n].act = rd64(r);
	}
	e->nact = rd64(r);
	if (r->bad || e->nact > (size_t)(r->e - r->p))
		return (void)(r->bad = 1);
	e->act = r->p;
	r->p += e->nact;
	e->nspec = rd64(r);
	if (r->bad || e->nspec > (size_t)(r->e - r->p))
		return (void)(r->bad = 1);
	e->spec = r->p;
	r->p += e->nspec;
	e->types = rd8(r);
	e->nty = (int)rd32(r);
	if (r->bad || e->nty < 0 || e->nty > 1 << 20)
		return (void)(r->bad = 1);
	e->ty = xrealloc(0, ((size_t)e->nty + 1) * sizeof *e->ty);
	e->tyadd = xrealloc(0, ((size_t)e->nty + 1) * sizeof *e->tyadd);
	for (int t = 1; t < e->nty; t++) {
		rdtgt(r, &e->ty[t]);
		e->tyadd[t] = (int64_t)rd64(r);
	}
}

static void
ehrdfree(EhRd *e)
{
	free(e->site);
	free(e->ty);
	free(e->tyadd);
}

/* ---- a function's code, read (FUNCS' records, and the tiered functions'): its relocations' targets ---- */
typedef struct {
	const unsigned char *code;
	size_t len;
	MIR_gen_frame_t fr;
	struct CRel { int kind; size_t off, slot; int64_t add; Tgt t; } *rel;
	size_t nrel;
} Code;

static int
rdcode(Rd *r, Code *c)
{
	memset(c, 0, sizeof *c);
	rd32(r);   /* (the item's number: FUNCS' own) */
	c->len = rd64(r);
	if (r->bad || (size_t)(r->e - r->p) < c->len)
		return r->bad = 1, 0;
	c->code = r->p;
	r->p += c->len;
	c->fr.fp_p = rd8(r);
	c->fr.cfa_off = (long long)rd64(r);   /* (riscv64's CFA = fp + cfa_off) */
	c->fr.nsaved = rd8(r);
	if (c->fr.nsaved > 32)   /* (MIR_gen_frame_t's saved_reg) */
		return r->bad = 1, 0;
	for (int i = 0; i < c->fr.nsaved; i++) {
		c->fr.saved_reg[i] = rd8(r);
		c->fr.saved_off[i] = (long long)rd64(r);
	}
	uint64_t nc = rd64(r);
	if (r->bad || nc > c->len)
		return r->bad = 1, 0;
	for (uint64_t i = 0; i < nc; i++) {   /* (the calls: an LSDA's parts are saved made) */
		rd32(r);
		rd64(r);
		rd64(r);
	}
	c->nrel = rd64(r);
	if (r->bad || c->nrel > c->len)
		return r->bad = 1, 0;
	c->rel = xrealloc(0, (c->nrel + 1) * sizeof *c->rel);
	for (size_t i = 0; i < c->nrel; i++) {
		struct CRel *x = &c->rel[i];
		x->kind = rd8(r);
		x->off = rd64(r);
		x->slot = rd64(r);
		x->add = (int64_t)rd64(r);
		rdtgt(r, &x->t);
		size_t need = x->kind <= MIR_GEN_RELOC_MOVW64 ? qarch_relsize(x->kind) : 0;   /* (0: not this target's) */
		int call = x->kind == MIR_GEN_RELOC_CALL || x->kind == MIR_GEN_RELOC_JMP;
		if (r->bad || !need || x->off + need > c->len || (call && x->slot + 8 > c->len))
			return r->bad = 1, 0;
	}
	return !r->bad;
}

/* ---- tiered functions' code (TIER) ---- */

/* MIR has made a hot sljit function's code (tiercur, under qlock): kept for the cache by its unit and number */
static void
tiersave1(QbeMir *q, MIR_item_t f, uint8_t *code, size_t len, const MIR_gen_frame_t *fr)
{
	struct Tier *t = tiercur;
	struct TUnit *u = &q->tunit[t->unit];
	Bytes x = {0};
	ECall *call = xrealloc(0, (fr->ncalls + 1) * sizeof *call);
	int ok = fr->reloc_ok_p;

	bu32(&x, (uint32_t)u->unitno);
	bu32(&x, (uint32_t)t->n);
	bu32(&x, UINT32_MAX);
	bu64(&x, len);
	bput(&x, code, len);
	bbyte(&x, (unsigned)fr->fp_p);
	bu64(&x, (uint64_t)fr->cfa_off);
	bbyte(&x, (unsigned)fr->nsaved);
	for (int r = 0; r < fr->nsaved; r++) {
		bbyte(&x, (unsigned)fr->saved_reg[r]);
		bu64(&x, (uint64_t)fr->saved_off[r]);
	}
	bu64(&x, 0);   /* (no calls: the LSDA's parts follow) */
	bu64(&x, fr->nrels);
	for (size_t n = 0; n < fr->nrels && ok; n++) {
		const MIR_gen_reloc_t *r = &fr->rels[n];
		bbyte(&x, r->kind);
		bu64(&x, r->offset);
		bu64(&x, r->slot);
		bu64(&x, (uint64_t)r->addend);
		ok = tgtput(q, &x, r->item);
	}
	for (size_t n = 0; n < fr->ncalls; n++)
		call[n] = (ECall){fr->calls[n].proto, fr->calls[n].start, fr->calls[n].end};
	ok = ok && ehput(q, &x, *ehslot(q, f), call, fr->ncalls);
	free(call);
	if (!ok) {
		free(x.b);
		if (cdebug())
			fprintf(stderr, "qbemir cache: the tiered %s not saved\n", MIR_item_name(q->ctx, f));
		return;
	}
	for (size_t n = 0; n < q->ntsave; n++)
		if (q->tsave[n].unit == u->unitno && q->tsave[n].n == t->n) {
			free(q->tsave[n].b);
			q->tsave[n].b = x.b;
			q->tsave[n].len = x.n;
			q->tdirty = 1;
			return;
		}
	q->tsave = xrealloc(q->tsave, (q->ntsave + 1) * sizeof *q->tsave);
	q->tsave[q->ntsave++] = (struct TSave){(uint32_t)u->unitno, (uint32_t)t->n, x.b, x.n};
	q->tdirty = 1;
}

/* TIER's records, kept (to be written again) */
static void
tierkeep(QbeMir *q, const Sec *s)
{
	Rd r = {s->p, s->p + s->n, 0};
	uint64_t n;

	if (!s->p)
		return;
	n = rd64(&r);
	for (uint64_t i = 0; i < n && !r.bad; i++) {
		uint64_t l = rd64(&r);
		if (r.bad || l < 8 || l > (uint64_t)(r.e - r.p))
			break;
		struct TSave t;
		memcpy(&t.unit, r.p, 4);
		memcpy(&t.n, r.p + 4, 4);
		t.b = xrealloc(0, l);
		memcpy(t.b, r.p, l);
		t.len = l;
		r.p += l;
		q->tsave = xrealloc(q->tsave, (q->ntsave + 1) * sizeof *q->tsave);
		q->tsave[q->ntsave++] = t;
	}
}

static void
tierbytes(QbeMir *q, Bytes *x)
{
	bu64(x, q->ntsave);
	for (size_t n = 0; n < q->ntsave; n++) {
		bu64(x, q->tsave[n].len);
		bput(x, q->tsave[n].b, q->tsave[n].len);
	}
}

/* ---- loading code: the image's (and, on the partial path, tiered functions') ---- */

/* a target's value: tv(arg, item) for an item; a name resolved (MIR's helpers, then as an import); a constant copied
   (kept in *blob). 0 on failure (*ok = 0) */
static uint64_t
tgtval(QbeMir *q, const Tgt *t, uint64_t (*tv)(QbeMir *, uint32_t, int *), void ***blob, size_t *nblob, int *ok)
{
	char nm[512];
	void *a = 0;

	switch (t->kind) {
	case T_NONE:
		return 0;
	case T_ITEM:
		return tv(q, t->id, ok);
	case T_NAME:
		if (t->n >= sizeof nm)
			break;
		memcpy(nm, t->s, t->n);
		nm[t->n] = 0;
		if (strncmp(nm, "mir.", 4) == 0)
			a = MIR_gen_builtin_addr(q->ctx, nm);
		if (!a) {
			jmp_buf jb, *old = failjb;   /* resolve fails (longjmp) on an undefined symbol */
			QbeMir *ol = linking;
			failjb = &jb;
			linking = q;
			if (!setjmp(jb))
				a = resolve(nm);
			linking = ol;
			failjb = old;
		}
		if (a)
			return (uint64_t)(uintptr_t)a;
		if (cdebug())
			fprintf(stderr, "qbemir cache: %s does not resolve\n", nm);
		break;
	case T_BYTES:
		a = aligned_alloc(16, (t->n + 15) / 16 * 16 + 16);
		if (!a)
			break;
		memcpy(a, t->s, t->n);
		*blob = xrealloc(*blob, (*nblob + 1) * sizeof **blob);
		(*blob)[(*nblob)++] = a;
		return (uint64_t)(uintptr_t)a;
	}
	*ok = 0;
	return 0;
}

/* an LSDA from its parts read, its typeinfos' addresses resolved; 0 on failure */
static unsigned char *
ehmake(QbeMir *q, EhRd *e, uint64_t (*tv)(QbeMir *, uint32_t, int *), void ***blob, size_t *nblob, int *ok)
{
	uint64_t *ty = xrealloc(0, ((size_t)e->nty + 1) * sizeof *ty);
	QmslSite *v = xrealloc(0, (e->nsite + 1) * sizeof *v);
	unsigned char *l;

	for (int t = 1; t < e->nty; t++)
		ty[t] = e->ty[t].kind == T_NONE ? 0 : tgtval(q, &e->ty[t], tv, blob, nblob, ok) + (uint64_t)e->tyadd[t];
	memcpy(v, e->site, e->nsite * sizeof *v);
	l = *ok ? qmsl_lsda(v, e->nsite, e->act, e->nact, e->types, ty, e->nty, e->spec, e->nspec) : 0;
	free(v);
	free(ty);
	return l;
}

/* a function's code in buf (at its place base), its relocations applied with their targets' values */
static int
codeput(QbeMir *q, const Code *c, uint8_t *buf, uint8_t *base, uint64_t (*tv)(QbeMir *, uint32_t, int *), void ***blob,
        size_t *nblob)
{
	Loaded ld;
	int ok = 1;

	memset(&ld, 0, sizeof ld);
	ld.code = c->code;
	ld.len = c->len;
	ld.nrel = c->nrel;
	ld.rel = xrealloc(0, (c->nrel + 1) * sizeof *ld.rel);
	for (size_t i = 0; i < c->nrel && ok; i++) {
		ld.rel[i] = (struct LRel){c->rel[i].kind, c->rel[i].off, c->rel[i].slot, c->rel[i].add, 0};
		ld.rel[i].s = tgtval(q, &c->rel[i].t, tv, blob, nblob, &ok);
	}
	memcpy(buf, c->code, c->len);
	if (ok)
		patch(buf, base, &ld);
	free(ld.rel);
	return ok;
}

/* the partial path's item values: MIR's (as readent) */
static uint64_t
mirval(QbeMir *q, uint32_t id, int *ok)
{
	MIR_item_t it = id < q->nids ? q->ids[id] : 0;
	if (!it) {
		*ok = 0;
		return 0;
	}
	if (it->item_type == MIR_data_item && it->u.data->name && _MIR_reserved_ref_name_p(q->ctx, it->u.data->name))
		return (uint64_t)(uintptr_t)it->u.data->u.els;
	return (uint64_t)(uintptr_t)it->addr;
}

/* the partial path: each tiered function's code saved (TIER) becomes the code tiering switches to when the
   function's count runs out, so that nothing is compiled then */
static void
tierload(QbeMir *q)
{
	for (size_t i = 0; i < q->ntsave; i++) {
		struct TSave *s = &q->tsave[i];
		struct Tier *t = 0;
		Rd r = {s->b, s->b + s->len, 0};
		Code c;
		EhRd e;
		void **blob = 0;
		size_t nblob = 0;
		int ok = 1;
		uint8_t *base, *buf;
		unsigned char *lsda = 0;

		for (size_t n = 0; n < q->ntier && !t; n++)
			if (q->tunit[q->tier[n].unit].unitno == s->unit && q->tier[n].n == s->n && !q->tier[n].tried)
				t = &q->tier[n];
		if (!t)
			continue;
		rd32(&r);
		rd32(&r);
		if (!rdcode(&r, &c)) {
			free(c.rel);
			continue;
		}
		ehrd(&r, &e);
		if (!r.bad && (!e.kind || qmsl_personality(e.kind)) && (base = _MIR_get_new_code_addr(q->ctx, c.len))) {
			buf = xrealloc(0, c.len);
			ok = codeput(q, &c, buf, base, mirval, &blob, &nblob);
			if (ok && e.kind)
				lsda = ehmake(q, &e, mirval, &blob, &nblob, &ok);
			if (ok && _MIR_publish_code_by_addr(q->ctx, base, buf, c.len) == base) {
				unwind2(q, base, c.len, &c.fr, lsda, e.kind);   /* (which keeps the LSDA in q->lsdas) */
				t->code = base;
				t->tried = 1;
				q->ctiered++;
				if (cdebug())
					fprintf(stderr, "qbemir cache: tiered code of unit %u function %u loaded\n", s->unit, s->n);
			} else
				free(lsda);
			free(buf);
		}
		for (size_t n = 0; n < nblob; n++)   /* (MIR's constants of the code: freed with the context) */
			q->mem = xrealloc(q->mem, (q->nmem + 1) * sizeof *q->mem), q->mem[q->nmem++] = blob[n];
		free(blob);
		free(c.rel);
		ehrdfree(&e);
	}
}

/* ---- the partial path (FUNCS) ---- */

/* after MIR_link (lazily): the saved code of every function the file has, in place of MIR's; and the tiered
   functions' code (tierload) */
static void
cacheload(QbeMir *q)
{
	Sec sec[NSEC];
	size_t sz;
	struct stat st;
	unsigned char *file = cfread(q, &sz, &st, sec);
	Loaded *ld = 0;
	size_t nld = 0, total = 0;

	if (!file)
		return;
	tierkeep(q, &sec[SEC_TIER]);
	if (q->ntier)
		tierload(q);
	Rd r = {sec[SEC_FUNCS].p, sec[SEC_FUNCS].p + sec[SEC_FUNCS].n, 0};
	uint32_t nids = rd32(&r);
	uint64_t n = rd64(&r);
	if (!sec[SEC_FUNCS].p || r.bad || nids != q->nids || n > (uint64_t)sz) {
		free(file);
		return;
	}
	ld = xrealloc(0, (n + 1) * sizeof *ld);
	for (uint64_t i = 0; i < n && !r.bad; i++) {
		uint64_t l = rd64(&r);
		if (r.bad || l > (uint64_t)(r.e - r.p))
			break;
		Rd e = {r.p, r.p + l, 0};
		const unsigned char *start = r.p;
		r.p += l;
		if (!readent(q, &e, &ld[nld])) {
			free(ld[nld].fr.calls);
			free(ld[nld].rel);
			continue;
		}
		/* kept as it is, to be written again with what this process compiles */
		unsigned char *b = xrealloc(0, l);
		memcpy(b, start, l);
		q->cent = xrealloc(q->cent, (q->ncent + 1) * sizeof *q->cent);
		q->cent[q->ncent++] = (struct CEnt){idof(q, ld[nld].f), b, l};
		total = (total + 15) / 16 * 16;
		ld[nld].at = total;
		total += ld[nld].len;
		nld++;
	}
	if (nld) {
		/* all the functions in one piece of code memory: one change of its protection */
		uint8_t *base = _MIR_get_new_code_addr(q->ctx, total), *buf = calloc(1, total);
		for (size_t i = 0; i < nld; i++) {
			memcpy(buf + ld[i].at, ld[i].code, ld[i].len);
			patch(buf + ld[i].at, base + ld[i].at, &ld[i]);
		}
		if (base && _MIR_publish_code_by_addr(q->ctx, base, buf, total) == base) {
			size_t f0 = q->nframes;
			for (size_t i = 0; i < nld; i++) {
				MIR_item_t fi = ld[i].f;
				uint8_t *code = base + ld[i].at;
				fi->u.func->machine_code = fi->u.func->call_addr = code;
				_MIR_redirect_thunk(q->ctx, fi->addr, code);
				unwind(q, fi, code, ld[i].len, &ld[i].fr);
			}
			if (q->gdb)
				gdbloaded(q, base, ld, nld, f0);
			q->cloaded = nld;
			cftouch(q, &st);
		} else {   /* not in place: forget the file; MIR compiles every function */
			for (size_t i = 0; i < q->ncent; i++)
				free(q->cent[i].b);
			q->ncent = 0;
		}
		free(buf);
	}
	for (size_t i = 0; i < nld; i++) {
		free(ld[i].fr.calls);
		free(ld[i].rel);
	}
	free(ld);
	free(file);
}

/* ---- the image: made (imgbuild) ---- */

/* the region of memory qbemir allocated that holds a, or -1 */
static long
memrof(QbeMir *q, uintptr_t a)
{
	for (size_t r = 0; r < q->nmemr; r++)
		if (a >= (uintptr_t)q->memr[r].p && a < (uintptr_t)q->memr[r].p + q->memr[r].n)
			return (long)r;
	return -1;
}

/* the final definition an export, forward or import item stands for, if it is an item of the context */
static MIR_item_t
defof(MIR_item_t it)
{
	for (int n = 0; it && it->ref_def && n < 16; n++)
		it = it->ref_def;
	return it;
}

/* a record's calls, read from FUNCS' record b (for its LSDA's parts) */
static ECall *
centcalls(QbeMir *q, const unsigned char *b, size_t n, size_t *ncall)
{
	Rd r = {b, b + n, 0};
	ECall *v;
	rd32(&r);
	uint64_t len = rd64(&r);
	if (r.bad || len > n)
		return 0;
	r.p += len;
	rd8(&r);
	rd64(&r);   /* cfa_off */
	unsigned ns = rd8(&r);
	for (unsigned i = 0; i < ns; i++) {
		rd8(&r);
		rd64(&r);
	}
	uint64_t nc = rd64(&r);
	if (r.bad || nc > n)
		return 0;
	v = xrealloc(0, (nc + 1) * sizeof *v);
	for (uint64_t i = 0; i < nc; i++) {
		uint32_t pid = rd32(&r);
		v[i].proto = pid < q->nids ? q->ids[pid] : 0;
		v[i].start = rd64(&r);
		v[i].end = rd64(&r);
	}
	if (r.bad) {
		free(v);
		return 0;
	}
	*ncall = (size_t)nc;
	return v;
}

#define IMGFAIL(...) do { if (cdebug()) fprintf(stderr, "qbemir cache: no image: " __VA_ARGS__); goto out; } while (0)

/* the image of the context (linked by the full path, every function with its code saved), into x; 0 if it cannot
   be made */
static int
imgbuild(QbeMir *q, Bytes *x)
{
	MIR_context_t c = q->ctx;
	uint32_t n = q->nids, *ci = xrealloc(0, (n + 1) * sizeof *ci);
	uint64_t *doff = xrealloc(0, (n + 1) * sizeof *doff);
	Bytes data = {0}, rel = {0};
	uint64_t nrel = 0, prevoff = 0;
	uintptr_t prevaddr = 0;
	int ok = 0, prev = 0;
	size_t nsl = q->sl ? qbesljit_count(q->sl) : 0;

	memset(ci, 0, (n + 1) * sizeof *ci);
	for (size_t i = 0; i < q->ncent; i++)
		if (q->cent[i].fid < n)
			ci[q->cent[i].fid] = (uint32_t)i + 1;
	/* the data: each section of MIR's (a named datum and the anonymous ones after it) at the same place modulo 16 as
	   MIR's, its items at their offsets in it; MIR's constants alone. The first bytes: the items' own (the program
	   may have changed the memory since) */
	for (uint32_t id = 0; id < n; id++) {
		MIR_item_t m = q->ids[id];
		const void *init = 0;
		size_t sz;
		int resv = 0;
		uintptr_t a;
		uint64_t off;

		doff[id] = UINT64_MAX;
		switch (m->item_type) {
		case MIR_data_item:
			sz = m->u.data->nel * _MIR_type_size(c, m->u.data->el_type);
			init = m->u.data->u.els;
			resv = m->u.data->name && _MIR_reserved_ref_name_p(c, m->u.data->name);
			break;
		case MIR_ref_data_item:
			sz = 8;
			break;
		case MIR_bss_item:
			sz = m->u.bss->len;
			break;
		case MIR_lref_data_item:
		case MIR_expr_data_item:
			IMGFAIL("%s is label or expression data\n", MIR_item_name(c, m) ? MIR_item_name(c, m) : "an item");
		default:
			continue;
		}
		a = resv ? (uintptr_t)m->u.data->u.els : (uintptr_t)m->addr;
		if (!resv && prev && !m->section_head_p && a >= prevaddr && a - prevaddr < (1u << 30))
			off = prevoff + (a - prevaddr);
		else
			for (off = data.n; off % 16 != a % 16; off++)
				;
		if (off + sz > data.n) {
			size_t grow = off + sz - data.n;
			unsigned char *z = calloc(1, grow + 1);
			bput(&data, z, grow);
			free(z);
		}
		if (init && sz)
			memcpy(data.b + off, init, sz);
		doff[id] = off;
		if (!resv) {
			prevaddr = a;
			prevoff = off;
			prev = 1;
		}
		if (m->item_type == MIR_ref_data_item) {   /* the address it holds */
			bbyte(&rel, 0);
			bu32(&rel, 0);
			bu64(&rel, off);
			bbyte(&rel, 8);
			if (!tgtput(q, &rel, m->u.ref_data->ref_item))
				IMGFAIL("a ref data item refers to %s\n", MIR_item_name(c, m->u.ref_data->ref_item));
			bu64(&rel, (uint64_t)m->u.ref_data->disp);
			bstrz(&rel, "");
			nrel++;
		}
	}
	/* the patches: narrow references, the over-aligned and low data's references, the thread-local template's */
	for (int tls = 0; tls < 2; tls++)
		for (size_t i = 0; i < (tls ? q->ntpat : q->npat); i++) {
			struct Patch *p = tls ? &q->tpat[i] : &q->pat[i];
			long r = -1;
			if (tls) {
				bbyte(&rel, 2);
				bu32(&rel, 0);
				bu64(&rel, (uint64_t)(uintptr_t)p->at);
			} else if (p->at) {
				if ((r = memrof(q, (uintptr_t)p->at)) < 0)
					IMGFAIL("a patch outside qbemir's data\n");
				bbyte(&rel, 1);
				bu32(&rel, (uint32_t)r);
				bu64(&rel, (uint64_t)(p->at - q->memr[r].p));
			} else {
				uint32_t id = idof(q, p->in);
				if (id == UINT32_MAX || doff[id] == UINT64_MAX)
					IMGFAIL("a patch of an unknown datum\n");
				bbyte(&rel, 0);
				bu32(&rel, 0);
				bu64(&rel, doff[id]);
			}
			bbyte(&rel, (unsigned)p->w);
			if (!tgtput(q, &rel, p->ref->u.ref_data->ref_item))
				IMGFAIL("a patch refers to an unknown item\n");
			bu64(&rel, (uint64_t)p->ref->u.ref_data->disp);
			bstrz(&rel, p->what ? p->what : "");
			nrel++;
		}
	/* the items */
	bu32(x, (uint32_t)q->nunit);
	bu32(x, n);
	for (uint32_t id = 0; id < n; id++) {
		MIR_item_t m = q->ids[id], d;
		const char *nm;
		switch (m->item_type) {
		case MIR_func_item:
			if (!ci[id])
				IMGFAIL("%s has no code saved\n", MIR_item_name(c, m));
			bbyte(x, K_CODE);
			bu32(x, ci[id] - 1);
			break;
		case MIR_data_item:
		case MIR_ref_data_item:
		case MIR_bss_item:
			bbyte(x, K_DATA);
			bu64(x, doff[id]);
			break;
		case MIR_import_item:
			if ((d = defof(m)) != m && idof(q, d) != UINT32_MAX) {
				bbyte(x, K_ALIAS);
				bu32(x, idof(q, d));
				break;
			}
			nm = MIR_item_name(c, m);
			if (strncmp(nm, MEM_PREFIX, strlen(MEM_PREFIX)) == 0) {
				uintptr_t a = (uintptr_t)strtoull(nm + strlen(MEM_PREFIX), 0, 16);
				long r = memrof(q, a);
				size_t k;
				if (r >= 0) {
					bbyte(x, K_MEM);
					bu32(x, (uint32_t)r);
					bu64(x, (uint64_t)(a - (uintptr_t)q->memr[r].p));
					break;
				}
				for (k = 0; k < nsl && (uintptr_t)qbesljit_entry(q->sl, k) != a; k++)
					;
				if (k == nsl)
					IMGFAIL("%s is no memory the image knows\n", nm);
				bbyte(x, K_SLJIT);
				bu32(x, (uint32_t)k);
				break;
			}
			bbyte(x, K_NAME);
			bstrz(x, nm);
			break;
		case MIR_forward_item:
		case MIR_export_item:
			if ((d = defof(m)) != m && idof(q, d) != UINT32_MAX) {
				bbyte(x, K_ALIAS);
				bu32(x, idof(q, d));
			} else
				bbyte(x, K_NONE);
			break;
		default:
			bbyte(x, K_NONE);
		}
	}
	/* the data and its addresses */
	bu64(x, data.n);
	bput(x, data.b ? data.b : (unsigned char *)"", data.n);
	bu32(x, (uint32_t)q->nmemr);
	for (size_t r = 0; r < q->nmemr; r++) {
		bu64(x, q->memr[r].n);
		bu64(x, q->memr[r].al);
		bbyte(x, (unsigned)q->memr[r].low);
		bput(x, q->memr[r].init, q->memr[r].n);
	}
	bu64(x, q->tls.size);
	bu64(x, q->tls.align);
	bput(x, q->tls.tmpl, q->tls.size);
	bu32(x, (uint32_t)q->ntsym);
	for (size_t i = 0; i < q->ntsym; i++) {
		bstrz(x, q->tsym[i].name);
		bu64(x, q->tsym[i].off);
		bbyte(x, (unsigned)q->tsym[i].export);
	}
	bu64(x, nrel);
	bput(x, rel.b ? rel.b : (unsigned char *)"", rel.n);
	/* the exports, every named definition, the startup functions */
	bu32(x, (uint32_t)q->nexp);
	for (size_t e = 0; e < q->nexp; e++) {
		struct Export *p = &q->exp[e];
		bstrz(x, p->name);
		if (p->item) {
			if (idof(q, p->item) == UINT32_MAX)
				IMGFAIL("the export %s is no item of the context\n", p->name);
			bbyte(x, 0);
			bu32(x, idof(q, p->item));
		} else {
			long r = memrof(q, (uintptr_t)p->addr);
			size_t k;
			for (k = 0; r < 0 && k < nsl && qbesljit_entry(q->sl, k) != p->addr; k++)
				;
			if (r < 0 && k == nsl)
				IMGFAIL("the export %s is unknown\n", p->name);
			bbyte(x, r >= 0 ? 1 : 2);
			bu32(x, r >= 0 ? (uint32_t)r : (uint32_t)k);
		}
	}
	{
		Bytes sy = {0};
		uint32_t ns = 0;
		for (uint32_t id = 0; id < n; id++) {
			MIR_item_t m = q->ids[id];
			const char *nm;
			switch (m->item_type) {
			case MIR_func_item: case MIR_data_item: case MIR_ref_data_item: case MIR_bss_item:
				break;
			default:
				continue;
			}
			if (!(nm = MIR_item_name(c, m)) || (m->item_type == MIR_data_item && _MIR_reserved_ref_name_p(c, nm)))
				continue;
			bstrz(&sy, nm);
			bu32(&sy, id);
			bbyte(&sy, (unsigned)m->export_p);
			ns++;
		}
		bu32(x, ns);
		bput(x, sy.b ? sy.b : (unsigned char *)"", sy.n);
		free(sy.b);
	}
	bu32(x, (uint32_t)q->nst);
	for (size_t i = 0; i < q->nst; i++) {
		if (idof(q, q->st[i].item) == UINT32_MAX)
			IMGFAIL("a startup function is no item\n");
		bbyte(x, (unsigned)q->st[i].fini);
		bu32(x, (uint32_t)q->st[i].prio);
		bu64(x, q->st[i].seq);
		bu32(x, idof(q, q->st[i].item));
	}
	/* MIR's code: FUNCS' records, each with its name and its LSDA's parts */
	bu32(x, (uint32_t)q->ncent);
	for (size_t i = 0; i < q->ncent; i++) {
		struct CEnt *ce = &q->cent[i];
		MIR_item_t f = q->ids[ce->fid];
		EhInfo *e = *ehslot(q, f);
		size_t ncall = 0;
		ECall *call = e ? centcalls(q, ce->b, ce->n, &ncall) : 0;
		bstrz(x, MIR_item_name(c, f));
		bu64(x, ce->n);
		bput(x, ce->b, ce->n);
		if ((e && !call) || !ehput(q, x, e, call, ncall)) {
			free(call);
			IMGFAIL("the exception tables of %s\n", MIR_item_name(c, f));
		}
		free(call);
	}
	/* sljit's code */
	bu32(x, (uint32_t)nsl);
	for (size_t k = 0; k < nsl; k++) {
		QslFn f;
		uint32_t tu = UINT32_MAX, tn = 0;
		void *entry = qbesljit_entry(q->sl, k);
		if (!qbesljit_get(q->sl, k, &f))
			IMGFAIL("sljit function %zu is not linked\n", k);
		bstrz(x, f.name);
		bbyte(x, (unsigned)f.hot);
		bbyte(x, (unsigned)f.dyn);
		bu64(x, (uint64_t)f.dynoff);
		bu64(x, f.len);
		bput(x, f.code, f.len);
		bu64(x, f.nref);
		for (size_t r = 0; r < f.nref; r++) {
			bu64(x, f.ref[r].at);
			bbyte(x, (unsigned)f.ref[r].kind);
			bu32(x, (uint32_t)f.ref[r].tyid);
			bu64(x, (uint64_t)f.ref[r].off);
			if (!tgtput(q, x, f.ref[r].kind >= QSL_HOTCOUNT ? 0 : (MIR_item_t)f.ref[r].item)) {
				free(f.ref);
				IMGFAIL("sljit's %s refers to an unknown item\n", f.name);
			}
		}
		free(f.ref);
		bbyte(x, (unsigned)f.ehkind);
		if (f.ehkind) {
			bu64(x, f.nsite);
			for (size_t s = 0; s < f.nsite; s++) {
				bu64(x, f.site[s].start);
				bu64(x, f.site[s].len);
				bu64(x, f.site[s].lp);
				bu64(x, f.site[s].act);
			}
			bu64(x, f.nact);
			bput(x, f.act ? f.act : (unsigned char *)"", f.nact);
			bu64(x, f.nspec);
			bput(x, f.spec ? f.spec : (unsigned char *)"", f.nspec);
			bbyte(x, (unsigned)f.types);
			bu32(x, (uint32_t)f.nty);
		}
		for (size_t t = 0; t < q->ntier; t++)
			if (q->tier[t].entry == entry) {
				tu = (uint32_t)q->tier[t].unit;
				tn = (uint32_t)q->tier[t].n;
			}
		bu32(x, tu);
		bu32(x, tn);
	}
	/* the units tiering may need again: their numbers, their functions' count and their symbols */
	bu32(x, (uint32_t)q->ntunit);
	for (size_t u = 0; u < q->ntunit; u++) {
		struct TUnit *t = &q->tunit[u];
		bu32(x, (uint32_t)t->unitno);
		bu32(x, (uint32_t)t->nfn);
		bu32(x, (uint32_t)t->nsym);
		for (size_t s = 0; s < t->nsym; s++) {
			bstrz(x, t->sym[s].name);
			bu64(x, (uint64_t)t->sym[s].tls);
			if (t->sym[s].tls < 0 && !tgtput(q, x, t->sym[s].item))
				IMGFAIL("a tier unit's %s\n", t->sym[s].name);
		}
	}
	bu64(x, q->nasmtext);
	bput(x, q->asmtext ? (unsigned char *)q->asmtext : (unsigned char *)"", q->nasmtext);
	ok = 1;
out:
	free(ci);
	free(doff);
	free(data.b);
	free(rel.b);
	return ok;
}

/* ---- the image: loaded (imgload) ---- */


static struct ISym *
isymslot(struct Img *g, const char *name)
{
	size_t h = 0;
	for (const char *p = name; *p; p++)
		h = (h ^ (unsigned char)*p) * 0x100000001b3ull;
	for (h &= g->symcap - 1; g->sym[h].name && strcmp(g->sym[h].name, name) != 0; h = (h + 1) & (g->symcap - 1))
		;
	return &g->sym[h];
}

/* lookup's passes in the image: an exported definition (pass 0), then any (pass 1) */
static void *
imglookup(QbeMir *q, const char *name, int passes)
{
	struct Img *g = q->img;
	struct ISym *s;
	if (!g->symcap)
		return 0;
	s = isymslot(g, name);
	if (!s->name)
		return 0;
	return s->a0 ? s->a0 : passes > 1 ? s->a1 : 0;
}

static void
imgfree(QbeMir *q)
{
	struct Img *g = q->img;
	if (!g)
		return;
	free(g->file);
	free(g->addr);
	free(g->kind);
	free(g->data);
	for (size_t n = 0; n < g->nblob; n++)
		free(g->blob[n]);
	free(g->blob);
	free(g->sym);
	free(g->slname);
	free(g->slentry);
	free(g);
	q->img = 0;
	free(q->amap);
	q->amap = 0;
	q->namap = 0;
}

static struct Img *imgcur;   /* the image being loaded (its items' values for tgtval) */

static uint64_t
imgval(QbeMir *q, uint32_t id, int *ok)
{
	(void)q;
	if (id >= imgcur->nitem || !imgcur->addr[id]) {
		*ok = 0;
		return 0;
	}
	return imgcur->addr[id];
}

/* a code record of the image or of TIER, read */
typedef struct { const char *name; Code c; EhRd e; size_t at; unsigned char *lsda; } ICode;

/* An sljit function read (its references' targets apart) */
typedef struct {
	QslFn f;
	Tgt *tgt;
	uint32_t tu, tn;
	long put;        /* its index in the sljit tier, or -1 when its tiered code is loaded instead */
	ICode *tier;     /* that code */
} ISl;

/* Load the image of the context from the cache file, if it has one that loads in this process: 1, the context is
   then linked; 0, nothing of it is left (the units are parsed instead). Under qlock. */
static int
imgload(QbeMir *q)
{
	Sec sec[NSEC];
	size_t sz;
	struct stat st;
	unsigned char *file = cfread(q, &sz, &st, sec);
	struct Img *g;
	ICode *mc = 0, *tc = 0;
	ISl *sl = 0;
	size_t nmc = 0, ntc = 0, nsl = 0, nmem0 = q->nmem, nlow0 = q->nlow;
	size_t total = 0, nexp = 0, ntsym0 = q->ntsym;
	uint8_t *base = 0, *buf = 0;
	int ok = 0, okv = 1, put = 0;
	struct Startup *stv = 0;
	size_t nst = 0;
	struct Export *exv = 0;
	struct TUnit *tuv = 0;
	size_t ntu = 0;
	QTls tls0 = q->tls;
	unsigned char *tmpl = 0;
	const unsigned char *rel0 = 0;
	uint64_t nrel = 0;
	unsigned char **region = 0;
	uint32_t nregion = 0;
	const unsigned char *asmt = 0;
	uint64_t nasm = 0;
	double t0 = msnow();
	uint64_t *arg = 0, *rsize = 0, **slval = 0;
	uint32_t *arg2 = 0, *exarg = 0, *starg = 0;
	const char **inm = 0;
	unsigned char *exhow = 0;
	const unsigned char *sym0 = 0;
	uint32_t nsym = 0;
	uint64_t dn = 0;

	if (!file)
		return 0;
	if (!sec[SEC_IMAGE].p) {
		if (cdebug())
			fprintf(stderr, "qbemir cache: the file has no image\n");
		free(file);
		return 0;
	}
	g = calloc(1, sizeof *g);
	if (!g)
		abort();
	g->file = file;
	g->size = sz;
	memcpy(g->sec, sec, sizeof sec);
	imgcur = g;
	Rd r = {sec[SEC_IMAGE].p, sec[SEC_IMAGE].p + sec[SEC_IMAGE].n, 0};
	if (rd32(&r) != (uint32_t)q->nunit)
		IMGFAIL("another number of units\n");
	/* the items */
	g->nitem = rd32(&r);
	if (r.bad || g->nitem > sec[SEC_IMAGE].n)
		IMGFAIL("a damaged image\n");
	g->addr = calloc((size_t)g->nitem + 1, sizeof *g->addr);
	g->kind = calloc((size_t)g->nitem + 1, 1);
	arg = calloc((size_t)g->nitem + 1, sizeof *arg);   /* its index, offset or alias; its name */
	arg2 = calloc((size_t)g->nitem + 1, sizeof *arg2);
	inm = calloc((size_t)g->nitem + 1, sizeof *inm);
	if (!g->addr || !g->kind || !arg || !arg2 || !inm)
		abort();
	for (uint32_t i = 0; i < g->nitem && !r.bad; i++) {
		g->kind[i] = rd8(&r);
		switch (g->kind[i]) {
		case K_NONE: break;
		case K_CODE: case K_SLJIT: case K_ALIAS: arg[i] = rd32(&r); break;
		case K_DATA: arg[i] = rd64(&r); break;
		case K_MEM: arg2[i] = rd32(&r); arg[i] = rd64(&r); break;
		case K_NAME: inm[i] = rdstrz(&r); break;
		default: r.bad = 1;
		}
	}
	/* the data */
	dn = rd64(&r);
	if (r.bad || dn > (uint64_t)(r.e - r.p))
		IMGFAIL("a damaged image\n");
	g->data = aligned_alloc(16, (dn + 15) / 16 * 16 + 16);
	if (!g->data)
		abort();
	memcpy(g->data, r.p, dn);
	r.p += dn;
	nregion = rd32(&r);
	if (r.bad || nregion > sec[SEC_IMAGE].n)
		IMGFAIL("a damaged image\n");
	region = calloc((size_t)nregion + 1, sizeof *region);
	rsize = calloc((size_t)nregion + 1, sizeof *rsize);
	for (uint32_t i = 0; i < nregion && !r.bad; i++) {
		uint64_t n = rd64(&r), al = rd64(&r);
		int low = rd8(&r);
		if (r.bad || n > (uint64_t)(r.e - r.p) || !al || (al & (al - 1)) || al > 1 << 20) {
			r.bad = 1;
			break;
		}
		if (low) {
			DatRec d = {0};
			d.name = (char *)"(the cache's image)";
			jmp_buf jb, *old = failjb;
			failjb = &jb;
			if (!setjmp(jb))
				region[i] = lowalloc(q, &d, al, n);
			failjb = old;
		} else if ((region[i] = aligned_alloc(al, (n + al - 1) / al * al))) {
			q->mem = xrealloc(q->mem, (q->nmem + 1) * sizeof *q->mem);
			q->mem[q->nmem++] = region[i];
		}
		if (!region[i]) {
			r.bad = 1;
			break;
		}
		memcpy(region[i], r.p, n);
		rsize[i] = n;
		r.p += n;
	}
	if (r.bad)
		IMGFAIL("a damaged image, or no memory for its data\n");
	/* the thread-local template and symbols */
	{
		uint64_t n = rd64(&r), al = rd64(&r);
		if (r.bad || n > (uint64_t)(r.e - r.p) || n < TLS_HEADER || !al || (al & (al - 1)))
			IMGFAIL("a damaged image\n");
		tmpl = xrealloc(0, n);
		memcpy(tmpl, r.p, n);
		r.p += n;
		q->tls.tmpl = tmpl;
		q->tls.size = n;
		q->tls.align = al;
		uint32_t nt = rd32(&r);
		for (uint32_t i = 0; i < nt && !r.bad; i++) {
			const char *nm = rdstrz(&r);
			uint64_t off = rd64(&r);
			int ex = rd8(&r);
			if (r.bad)
				break;
			q->tsym = xrealloc(q->tsym, (q->ntsym + 1) * sizeof *q->tsym);
			q->tsym[q->ntsym++] = (struct TlsSym){strdup(nm), off, ex};
		}
	}
	nrel = rd64(&r);
	rel0 = r.p;
	for (uint64_t i = 0; i < nrel && !r.bad; i++) {   /* (applied once every item has its address) */
		Tgt t;
		rd8(&r);
		rd32(&r);
		rd64(&r);
		rd8(&r);
		rdtgt(&r, &t);
		rd64(&r);
		rdstrz(&r);
	}
	/* the exports, the symbols, the startups */
	nexp = rd32(&r);
	if (r.bad || nexp > sec[SEC_IMAGE].n)
		IMGFAIL("a damaged image\n");
	exv = calloc(nexp + 1, sizeof *exv);
	exarg = calloc(nexp + 1, sizeof *exarg);
	exhow = calloc(nexp + 1, 1);
	for (size_t i = 0; i < nexp && !r.bad; i++) {
		exv[i].name = (char *)rdstrz(&r);
		exhow[i] = rd8(&r);
		exarg[i] = rd32(&r);
	}
	nsym = rd32(&r);
	if (r.bad || nsym > sec[SEC_IMAGE].n)
		IMGFAIL("a damaged image\n");
	sym0 = r.p;
	for (uint32_t i = 0; i < nsym && !r.bad; i++) {
		rdstrz(&r);
		rd32(&r);
		rd8(&r);
	}
	nst = rd32(&r);
	if (r.bad || nst > sec[SEC_IMAGE].n)
		IMGFAIL("a damaged image\n");
	stv = calloc(nst + 1, sizeof *stv);
	starg = calloc(nst + 1, sizeof *starg);
	for (size_t i = 0; i < nst && !r.bad; i++) {
		stv[i].fini = rd8(&r);
		stv[i].prio = (int)rd32(&r);
		stv[i].seq = rd64(&r);
		starg[i] = rd32(&r);
	}
	/* MIR's code */
	nmc = rd32(&r);
	if (r.bad || nmc > sec[SEC_IMAGE].n)
		IMGFAIL("a damaged image\n");
	mc = calloc(nmc + 1, sizeof *mc);
	for (size_t i = 0; i < nmc && !r.bad; i++) {
		mc[i].name = rdstrz(&r);
		uint64_t l = rd64(&r);
		if (r.bad || l > (uint64_t)(r.e - r.p)) {
			r.bad = 1;
			break;
		}
		Rd e = {r.p, r.p + l, 0};
		r.p += l;
		if (!rdcode(&e, &mc[i].c))
			r.bad = 1;
		ehrd(&r, &mc[i].e);
		if (mc[i].e.kind && !qmsl_personality(mc[i].e.kind))   /* (the wrapper's: libstdc++'s, libgcc's) */
			IMGFAIL("no personality for %s's exception tables in this process\n", mc[i].name);
	}
	/* tiered code (TIER): by unit and function number */
	{
		Rd t = {sec[SEC_TIER].p, sec[SEC_TIER].p + sec[SEC_TIER].n, 0};
		uint64_t n = sec[SEC_TIER].p ? rd64(&t) : 0;
		if (n > sec[SEC_TIER].n)
			n = 0;
		tc = calloc(n + 1, sizeof *tc);
		uint32_t *tcu = calloc(n + 1, 2 * sizeof *tcu);
		for (uint64_t i = 0; i < n && !t.bad; i++) {
			uint64_t l = rd64(&t);
			if (t.bad || l > (uint64_t)(t.e - t.p))
				break;
			Rd e = {t.p, t.p + l, 0};
			t.p += l;
			tcu[2 * ntc] = rd32(&e);
			tcu[2 * ntc + 1] = rd32(&e);
			if (rdcode(&e, &tc[ntc].c)) {
				ehrd(&e, &tc[ntc].e);
				if (!e.bad && (!tc[ntc].e.kind || qmsl_personality(tc[ntc].e.kind))) {
					ntc++;
					continue;
				}
				ehrdfree(&tc[ntc].e);
			}
			free(tc[ntc].c.rel);
			memset(&tc[ntc], 0, sizeof tc[ntc]);
		}
		/* sljit's code: each function's own, or its tiered code */
		nsl = rd32(&r);
		if (r.bad || nsl > sec[SEC_IMAGE].n) {
			free(tcu);
			IMGFAIL("a damaged image\n");
		}
		sl = calloc(nsl + 1, sizeof *sl);
		for (size_t k = 0; k < nsl && !r.bad; k++) {
			QslFn *f = &sl[k].f;
			f->name = rdstrz(&r);
			f->hot = rd8(&r);
			f->dyn = rd8(&r);
			f->dynoff = (int64_t)rd64(&r);
			f->len = rd64(&r);
			if (r.bad || f->len > (uint64_t)(r.e - r.p)) {
				r.bad = 1;
				break;
			}
			f->code = r.p;
			r.p += f->len;
			f->nref = rd64(&r);
			if (r.bad || f->nref > f->len + 64) {
				r.bad = 1;
				break;
			}
			f->ref = calloc(f->nref + 1, sizeof *f->ref);
			sl[k].tgt = calloc(f->nref + 1, sizeof *sl[k].tgt);
			for (size_t i = 0; i < f->nref; i++) {
				f->ref[i].at = rd64(&r);
				f->ref[i].kind = rd8(&r);
				if (f->ref[i].kind > QSL_EHTLS)
					r.bad = 1;
				f->ref[i].tyid = (int)rd32(&r);
				f->ref[i].off = (int64_t)rd64(&r);
				rdtgt(&r, &sl[k].tgt[i]);
			}
			f->ehkind = rd8(&r);
			if (f->ehkind) {
				f->nsite = rd64(&r);
				if (r.bad || f->nsite > (size_t)(r.e - r.p) / 32) {
					r.bad = 1;
					break;
				}
				f->site = calloc(f->nsite + 1, sizeof *f->site);
				for (size_t s = 0; s < f->nsite; s++) {
					f->site[s].start = rd64(&r);
					f->site[s].len = rd64(&r);
					f->site[s].lp = rd64(&r);
					f->site[s].act = rd64(&r);
				}
				f->nact = rd64(&r);
				if (r.bad || f->nact > (size_t)(r.e - r.p)) {
					r.bad = 1;
					break;
				}
				f->act = r.p;
				r.p += f->nact;
				f->nspec = rd64(&r);
				if (r.bad || f->nspec > (size_t)(r.e - r.p)) {
					r.bad = 1;
					break;
				}
				f->spec = r.p;
				r.p += f->nspec;
				f->types = rd8(&r);
				f->nty = (int)rd32(&r);
			}
			sl[k].tu = rd32(&r);
			sl[k].tn = rd32(&r);
			sl[k].put = -1;
		}
		/* the tier units */
		ntu = rd32(&r);
		if (r.bad || ntu > sec[SEC_IMAGE].n) {
			free(tcu);
			IMGFAIL("a damaged image\n");
		}
		tuv = calloc(ntu + 1, sizeof *tuv);
		for (size_t u = 0; u < ntu && !r.bad; u++) {
			struct TUnit *t = &tuv[u];
			t->unitno = rd32(&r);
			t->nfn = rd32(&r);
			t->nsym = rd32(&r);
			if (r.bad || t->unitno >= q->npend || q->pend[t->unitno].c || t->nsym > sec[SEC_IMAGE].n) {
				r.bad = 1;
				break;
			}
			t->sym = calloc(t->nsym + 1, sizeof *t->sym);
			for (size_t s = 0; s < t->nsym && !r.bad; s++) {
				Tgt tg;
				const char *nm = rdstrz(&r);
				t->sym[s].name = strdup(nm ? nm : "");
				t->sym[s].tls = (int64_t)rd64(&r);
				if (t->sym[s].tls < 0) {
					rdtgt(&r, &tg);
					if (tg.kind != T_ITEM || tg.id >= g->nitem)
						r.bad = 1;
					else
						t->sym[s].addr = (void *)(uintptr_t)tg.id;   /* (the item's number, until it has an address) */
				}
			}
		}
		/* each sljit function with tiered code takes it */
		for (size_t k = 0; k < nsl && !r.bad; k++)
			for (size_t i = 0; i < ntc; i++)
				if (sl[k].tu < ntu && tcu[2 * i] == tuv[sl[k].tu].unitno && tcu[2 * i + 1] == sl[k].tn && !tc[i].name) {
					sl[k].tier = &tc[i];
					tc[i].name = sl[k].f.name;
				}
		free(tcu);
	}
	nasm = rd64(&r);
	if (r.bad || nasm > (uint64_t)(r.e - r.p))
		IMGFAIL("a damaged image\n");
	asmt = r.p;
	r.p += nasm;
	if (r.bad || r.p != r.e)
		IMGFAIL("a damaged image\n");

	/* places: MIR's code and the tiered code in one piece of code memory; sljit's code in sljit's memory (a stub
	   and a count when it tiers) */
	for (size_t i = 0; i < nmc; i++) {
		total = (total + 15) / 16 * 16;
		mc[i].at = total;
		total += mc[i].c.len;
	}
	for (size_t i = 0; i < ntc; i++)
		if (tc[i].name) {
			total = (total + 15) / 16 * 16;
			tc[i].at = total;
			total += tc[i].c.len;
		}
	if (total && !(base = _MIR_get_new_code_addr(q->ctx, total)))
		IMGFAIL("no code memory\n");
	put = 1;
	if (q->sl && q->tierup)   /* (as qbemir_add_il would) */
		qbesljit_tier(q->sl, q->tierup, tierhot, q);
	for (size_t k = 0; k < nsl; k++)
		if (!sl[k].tier) {
			if (!q->sl || (sl[k].put = qbesljit_put(q->sl, &sl[k].f)) < 0)
				IMGFAIL("sljit's %s does not load\n", sl[k].f.name);
		}
	/* each item's address */
	for (uint32_t i = 0; i < g->nitem; i++)
		switch (g->kind[i]) {
		case K_CODE:
			if (arg[i] >= nmc)
				IMGFAIL("a damaged image\n");
			g->addr[i] = (uint64_t)(uintptr_t)(base + mc[arg[i]].at);
			break;
		case K_DATA:
			if (arg[i] >= dn)
				IMGFAIL("a damaged image\n");
			g->addr[i] = (uint64_t)(uintptr_t)(g->data + arg[i]);
			break;
		case K_MEM:
			if (arg2[i] >= nregion || arg[i] >= rsize[arg2[i]])
				IMGFAIL("a damaged image\n");
			g->addr[i] = (uint64_t)(uintptr_t)(region[arg2[i]] + arg[i]);
			break;
		case K_SLJIT:
			if (arg[i] >= nsl)
				IMGFAIL("a damaged image\n");
			g->addr[i] = sl[arg[i]].tier ? (uint64_t)(uintptr_t)(base + sl[arg[i]].tier->at)
			                              : (uint64_t)(uintptr_t)qbesljit_entry(q->sl, (size_t)sl[arg[i]].put);
			break;
		}
	for (int pass = 0; pass < 16; pass++)   /* aliases (a chain at most as long as MIR's) */
		for (uint32_t i = 0; i < g->nitem; i++)
			if (g->kind[i] == K_ALIAS && !g->addr[i] && arg[i] < g->nitem)
				g->addr[i] = g->addr[arg[i]];
	/* the symbols, the exports, the thread-local ones: what the names resolve to */
	for (g->symcap = 16; g->symcap < 2 * (size_t)nsym + 2 * nsl + 2; g->symcap *= 2)
		;
	g->sym = calloc(g->symcap, sizeof *g->sym);
	{
		Rd s = {sym0, r.e, 0};
		for (uint32_t i = 0; i < nsym; i++) {
			const char *nm = rdstrz(&s);
			uint32_t id = rd32(&s);
			int ex = rd8(&s);
			if (s.bad || id >= g->nitem)
				IMGFAIL("a damaged image\n");
			struct ISym *y = isymslot(g, nm);
			y->name = nm;
			if (ex && !y->a0)
				y->a0 = (void *)(uintptr_t)g->addr[id];
			if (!y->a1)
				y->a1 = (void *)(uintptr_t)g->addr[id];
		}
		g->slname = calloc(nsl + 1, sizeof *g->slname);
		g->slentry = calloc(nsl + 1, sizeof *g->slentry);
		for (size_t k = 0; k < nsl; k++) {
			g->slname[k] = sl[k].f.name;
			g->slentry[k] = sl[k].tier ? base + sl[k].tier->at : qbesljit_entry(q->sl, (size_t)sl[k].put);
			g->nsl++;
		}
	}
	for (size_t i = 0; i < nexp; i++) {
		if ((exhow[i] == 0 && exarg[i] >= g->nitem) || (exhow[i] == 1 && exarg[i] >= nregion)
		    || (exhow[i] == 2 && exarg[i] >= nsl) || exhow[i] > 2)
			IMGFAIL("a damaged image\n");
		exv[i].addr = exhow[i] == 0 ? (void *)(uintptr_t)g->addr[exarg[i]] : exhow[i] == 1 ? (void *)region[exarg[i]]
		                                                                    : g->slentry[exarg[i]];
		exv[i].name = strdup(exv[i].name);
	}
	q->exp = exv;
	q->nexp = nexp;
	exv = 0;
	q->img = g;   /* (lookup's image symbols, from here on) */
	/* the inline asm's object (its operands find the symbols), then the names */
	if (nasm) {
		char err[sizeof q->err];
		if (!(q->asmobj = asmobj_load((const char *)asmt, (size_t)nasm, q->cachedir, asmlook, q, q->gdb, err, sizeof err)))
			IMGFAIL("%s\n", err);
	}
	for (uint32_t i = 0; i < g->nitem; i++)
		if (g->kind[i] == K_NAME) {
			Tgt t = {T_NAME, 0, (const unsigned char *)inm[i], inm[i] ? strlen(inm[i]) : 0};
			if (!inm[i])
				IMGFAIL("a damaged image\n");
			g->addr[i] = tgtval(q, &t, imgval, &g->blob, &g->nblob, &okv);
			if (!okv)
				IMGFAIL("%s does not resolve\n", inm[i]);
		}
	for (int pass = 0; pass < 16; pass++)
		for (uint32_t i = 0; i < g->nitem; i++)
			if (g->kind[i] == K_ALIAS && !g->addr[i] && arg[i] < g->nitem)
				g->addr[i] = g->addr[arg[i]];
	for (size_t i = 0; i < nst; i++) {
		if (starg[i] >= g->nitem || !g->addr[starg[i]])
			IMGFAIL("a damaged image\n");
		stv[i].addr = (void *)(uintptr_t)g->addr[starg[i]];
	}
	/* the addresses in the data */
	{
		Rd e = {rel0, r.e, 0};
		for (uint64_t i = 0; i < nrel; i++) {
			int loc = rd8(&e);
			uint32_t ri = rd32(&e);
			uint64_t off = rd64(&e);
			int w = rd8(&e);
			Tgt t;
			rdtgt(&e, &t);
			int64_t add = (int64_t)rd64(&e);
			const char *what = rdstrz(&e);
			unsigned char *at;
			if (e.bad || (w != 1 && w != 2 && w != 4 && w != 8))
				IMGFAIL("a damaged image\n");
			if (loc == 0 && off + (uint64_t)w <= dn)
				at = g->data + off;
			else if (loc == 1 && ri < nregion && off + (uint64_t)w <= rsize[ri])
				at = region[ri] + off;
			else if (loc == 2 && off + (uint64_t)w <= q->tls.size)
				at = q->tls.tmpl + off;
			else
				IMGFAIL("a damaged image\n");
			uint64_t v = tgtval(q, &t, imgval, &g->blob, &g->nblob, &okv) + (uint64_t)add;
			int bits = 8 * w;
			if (!okv)
				IMGFAIL("a reference in the data does not resolve\n");
			if (w < 8 && (v >> bits) != 0 && (w == 4 || (int64_t)v >> (bits - 1) != -1))
				IMGFAIL("%s: a %d-byte reference to an address that does not fit\n", what, w);
			memcpy(at, &v, (size_t)w);
		}
	}
	/* the code, its references in place */
	buf = calloc(1, total + 1);
	for (size_t i = 0; i < nmc; i++) {
		if (!codeput(q, &mc[i].c, buf + mc[i].at, base + mc[i].at, imgval, &g->blob, &g->nblob))
			IMGFAIL("%s's code does not link\n", mc[i].name);
		if (mc[i].e.kind && !(mc[i].lsda = ehmake(q, &mc[i].e, imgval, &g->blob, &g->nblob, &okv)))
			IMGFAIL("%s's LSDA\n", mc[i].name);
	}
	for (size_t i = 0; i < ntc; i++)
		if (tc[i].name) {
			if (!codeput(q, &tc[i].c, buf + tc[i].at, base + tc[i].at, imgval, &g->blob, &g->nblob))
				IMGFAIL("the tiered %s's code does not link\n", tc[i].name);
			if (tc[i].e.kind && !(tc[i].lsda = ehmake(q, &tc[i].e, imgval, &g->blob, &g->nblob, &okv)))
				IMGFAIL("the tiered %s's LSDA\n", tc[i].name);
		}
	slval = calloc(nsl + 1, sizeof *slval);
	for (size_t k = 0; k < nsl; k++) {
		if (sl[k].tier)
			continue;
		slval[k] = calloc(sl[k].f.nref + 1, sizeof **slval);
		for (size_t i = 0; i < sl[k].f.nref; i++) {
			slval[k][i] = tgtval(q, &sl[k].tgt[i], imgval, &g->blob, &g->nblob, &okv) + (uint64_t)sl[k].f.ref[i].off;
			if (sl[k].f.ref[i].kind == QSL_TYPE && sl[k].tgt[i].kind == T_NONE)
				slval[k][i] = 0;
		}
		if (!okv)
			IMGFAIL("sljit's %s does not link\n", sl[k].f.name);
	}
	if (total && _MIR_publish_code_by_addr(q->ctx, base, buf, total) != base)
		IMGFAIL("the code is not in place\n");
	/* nothing fails from here on: the unwind tables, GDB's JIT interface, the context's tables */
	size_t f0 = q->nframes;
	for (size_t i = 0; i < nmc; i++) {
		unwind2(q, base + mc[i].at, mc[i].c.len, &mc[i].c.fr, mc[i].lsda, mc[i].e.kind);   /* (keeps the LSDA) */
		mc[i].lsda = 0;
	}
	for (size_t i = 0; i < ntc; i++)
		if (tc[i].name) {
			unwind2(q, base + tc[i].at, tc[i].c.len, &tc[i].c.fr, tc[i].lsda, tc[i].e.kind);
			tc[i].lsda = 0;
			q->ctiered++;
		}
	if (q->gdb && (nmc || ntc)) {   /* MIR's and the tiered code: one object */
		size_t k = 0;
		const char **nm = xrealloc(0, (nmc + ntc + 1) * sizeof *nm);
		uint8_t **code = xrealloc(0, (nmc + ntc + 1) * sizeof *code);
		size_t *len = xrealloc(0, (nmc + ntc + 1) * sizeof *len);
		const unsigned char **fr = xrealloc(0, (nmc + ntc + 1) * sizeof *fr);
		for (size_t i = 0; i < nmc + ntc; i++) {
			ICode *c = i < nmc ? &mc[i] : &tc[i - nmc];
			if (!c->name)
				continue;
			nm[k] = c->name;
			code[k] = base + c->at;
			len[k] = c->c.len;
			fr[k++] = f0 < q->nframes && framepc(q->frames[f0]) == base + c->at ? q->frames[f0++] : 0;
		}
		gdbkeep(q, qbemir_gdb_add(k, nm, code, len, fr));
		free(nm);
		free(code);
		free(len);
		free(fr);
	}
	for (size_t k = 0; k < nsl; k++)
		if (!sl[k].tier)
			qbesljit_putlink(q->sl, (size_t)sl[k].put, slval[k]);
	if (q->sl) {
		qbesljit_gdb(q->sl, q->gdb);
		qbesljit_putdone(q->sl);
	}
	q->st = stv;
	q->nst = nst;
	stv = 0;
	/* tiering: the units and the sljit functions that may tier up */
	for (size_t u = 0; u < ntu; u++) {
		struct TUnit *t = &tuv[u];
		struct Pend *p = &q->pend[t->unitno];
		t->text = p->text;   /* (taken from the units kept) */
		t->len = p->len;
		p->text = 0;
		for (size_t s = 0; s < t->nsym; s++)
			if (t->sym[s].tls < 0)
				t->sym[s].addr = (void *)(uintptr_t)g->addr[(uintptr_t)t->sym[s].addr];
		qsort(t->sym, t->nsym, sizeof *t->sym, tsymcmp);
	}
	q->tunit = tuv;
	q->ntunit = ntu;
	tuv = 0;
	for (size_t k = 0; k < nsl; k++)
		if (!sl[k].tier && sl[k].f.hot && sl[k].tu < ntu) {
			q->tier = xrealloc(q->tier, (q->ntier + 1) * sizeof *q->tier);
			q->tier[q->ntier++] = (struct Tier){qbesljit_entry(q->sl, (size_t)sl[k].put), sl[k].tu, sl[k].tn, 0, 0};
		}
	tierkeep(q, &sec[SEC_TIER]);
	q->cloaded = nmc + nsl;
	q->imghave = 1;
	cftouch(q, &st);
	free(tls0.tmpl);   /* (the context's empty template, replaced) */
	ok = 1;
	if (cdebug())
		fprintf(stderr, "qbemir cache: the image: %zu MIR functions, %zu sljit's (%zu tiered), %u items, in %.3f ms\n",
		        nmc, nsl, ntc, g->nitem, msnow() - t0);
out:
	if (!ok) {   /* nothing of it is left */
		if (put && q->sl)
			qbesljit_drop(q->sl);
		if (q->asmobj) {
			asmobj_free(q->asmobj);
			q->asmobj = 0;
		}
		for (size_t n = nmem0; n < q->nmem; n++)
			free(q->mem[n]);
		q->nmem = nmem0;
		for (size_t n = nlow0; n < q->nlow; n++)
			munmap(q->low[n].p, q->low[n].n);
		q->nlow = nlow0;
		for (size_t n = ntsym0; n < q->ntsym; n++)
			free(q->tsym[n].name);
		q->ntsym = ntsym0;
		for (size_t e = 0; e < q->nexp; e++)
			free(q->exp[e].name);
		free(q->exp);
		q->exp = 0;
		q->nexp = 0;
		q->tls = tls0;
		free(tmpl);
		if (q->img != g)
			q->img = g;
		imgfree(q);
		g = 0;
	}
	imgcur = 0;
	for (size_t k = 0; slval && k < nsl; k++)
		free(slval[k]);
	free(slval);
	free(arg);
	free(arg2);
	free(inm);
	free(region);
	free(rsize);
	free(exv);
	free(exarg);
	free(exhow);
	free(stv);
	free(starg);
	for (size_t i = 0; i < nmc; i++) {
		free(mc[i].c.rel);
		ehrdfree(&mc[i].e);
		free(mc[i].lsda);
	}
	free(mc);
	for (size_t i = 0; i < ntc; i++) {
		free(tc[i].c.rel);
		ehrdfree(&tc[i].e);
		free(tc[i].lsda);
	}
	free(tc);
	for (size_t k = 0; k < nsl; k++) {
		free(sl[k].f.ref);
		free(sl[k].f.site);
		free(sl[k].tgt);
	}
	free(sl);
	for (size_t u = 0; tuv && u < ntu; u++) {
		for (size_t s = 0; s < tuv[u].nsym; s++)
			free(tuv[u].sym[s].name);
		free(tuv[u].sym);
	}
	free(tuv);
	free(buf);
	if (ok) {   /* the units kept: their texts are no longer needed (tiering took its own) */
		for (size_t n = 0; n < q->npend; n++) {
			free(q->pend[n].name);
			free(q->pend[n].text);
		}
		free(q->pend);
		q->pend = 0;
		q->npend = 0;
	}
	return ok;
}

/* ---- saving ---- */

/* (under qlock) MIR makes the code of every function a lazy run did not call, so that the image is complete; 0 when
   one cannot be made */
static int
genall(QbeMir *q)
{
	jmp_buf jb, *old = failjb;
	failjb = &jb;
	if (setjmp(jb)) {
		failjb = old;
		if (cdebug())
			fprintf(stderr, "qbemir cache: no image: %s\n", failmsg);
		return 0;
	}
	for (uint32_t id = 0; id < q->nids; id++) {
		MIR_item_t it = q->ids[id];
		if (it->item_type == MIR_func_item && !it->u.func->machine_code)
			MIR_gen(q->ctx, it);
	}
	failjb = old;
	return 1;
}

/* (under qlock) */
static int
cachesave(QbeMir *q)
{
	Sec sec[NSEC];
	Bytes fx = {0}, ix = {0}, tx = {0};
	int r;

	if (!q->cachedir || !q->linked || q->broken)
		return 0;
	memset(sec, 0, sizeof sec);
	if (q->img) {   /* from the image: written again only for new tiered code */
		if (!q->tdirty)
			return 0;
		sec[SEC_FUNCS] = q->img->sec[SEC_FUNCS];
		sec[SEC_IMAGE] = q->img->sec[SEC_IMAGE];
	} else {
		if (!q->cdirty && !q->tdirty && (q->imghave || q->noimg))
			return 0;
		if (!q->imghave && !q->noimg) {
			size_t made = q->cmade;
			if (!q->ids || !genall(q))
				q->noimg = 1;
			if (q->cmade != made && cdebug())
				fprintf(stderr, "qbemir cache: %zu functions compiled for the image\n", q->cmade - made);
		}
		bu32(&fx, q->nids);
		bu64(&fx, q->ncent);
		for (size_t i = 0; i < q->ncent; i++) {
			bu64(&fx, q->cent[i].n);
			bput(&fx, q->cent[i].b, q->cent[i].n);
		}
		sec[SEC_FUNCS] = (Sec){fx.b ? fx.b : (unsigned char *)"", fx.n};
		if (!q->noimg) {
			if (imgbuild(q, &ix))
				sec[SEC_IMAGE] = (Sec){ix.b, ix.n};
			else
				q->noimg = 1;
		}
	}
	if (q->ntsave) {
		tierbytes(q, &tx);
		sec[SEC_TIER] = (Sec){tx.b, tx.n};
	}
	r = cfwrite(q, sec);
	if (r == 0) {
		q->cdirty = 0;
		q->tdirty = 0;
		if (sec[SEC_IMAGE].p)
			q->imghave = 1;
	}
	free(fx.b);
	free(ix.b);
	free(tx.b);
	return r;
}

int
qbemir_cache_save(QbeMir *q)
{
	pthread_mutex_lock(&qlock);
	int r = cachesave(q);
	pthread_mutex_unlock(&qlock);
	return r;
}

int
qbemir_cache_whole(QbeMir *q, size_t *parsed, size_t *tiered)
{
	if (parsed)
		*parsed = q->nparsed;
	if (tiered)
		*tiered = q->ctiered;
	return q->img != 0;
}
