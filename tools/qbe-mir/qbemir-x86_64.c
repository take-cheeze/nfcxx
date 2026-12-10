/* qbemir.c's x86-64 SysV part (included by qbemir.c; the interface is listed there, "the target's part") */

Target T = {.name = "amd64_sysv", .gpr0 = 1, .ngpr = 16, .fpr0 = 17, .nfpr = 16};

static uint64_t qa_cycles(void) { uint32_t lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi)); return (uint64_t)hi << 32 | lo; }

/* ---- the System V classification of an aggregate (QBE's amd64/sysv.c) ---- */
static void
classify(AClass *a, Typ *t, uint64_t s)
{
	Field *f;
	int *cls;
	uint64_t s1;
	uint n;

	for (n = 0, s1 = s; n < t->nunion; n++, s = s1)
		for (f = t->fields[n]; f->type != FEnd; f++) {
			if (s > 16)
				fail("aggregate classification past 16 bytes");
			cls = &a->cls[s/8];
			switch (f->type) {
			case FPad: s += f->len; break;
			case Fs: case Fd:
				if (*cls == Kx)
					*cls = Kd;
				s += f->len;
				break;
			case Fb: case Fh: case Fw: case Fl:
				*cls = Kl;
				s += f->len;
				break;
			case FTyp:
				classify(a, &typs[f->len], s);
				s += typs[f->len].size;
				break;
			default: break;
			}
		}
}

static void
qa_typclass(AClass *a, Typ *t)
{
	uint64_t sz, al;

	sz = t->size;
	al = (uint64_t)1 << (t->align < 0 ? 0 : t->align);
	if (al < 8)
		al = 8;
	sz = (sz + al-1) & -al;
	a->size = t->size;
	a->align = (uint64_t)1 << (t->align < 0 ? 0 : t->align);
	a->inmem = t->isdark || sz > 16 || sz == 0;
	a->ncls = sz > 8 ? 2 : 1;
	a->cls[0] = a->cls[1] = Kx;
	a->off[0] = 0;
	a->off[1] = 8;
	if (a->inmem)
		return;
	classify(a, t, 0);
	for (int n = 0; n < 2; n++)
		if (a->cls[n] == Kx)
			a->cls[n] = Kl;
}

/* MIR's block case: MIR_T_BLK + 1 (two integer registers or one), + 2 (SSE), + 3 (integer then SSE), + 4 (SSE then
   integer), or MIR_T_BLK in memory once the 6 integer or 8 SSE registers are used up */
static MIR_type_t
qa_argtype(AClass *a, int *gp, int *fp)
{
	int ng = 0, nf = 0;

	if (a->inmem)
		return MIR_T_BLK;
	for (int n = 0; n < a->ncls; n++)
		a->cls[n] == Kd ? nf++ : ng++;
	if (*gp + ng > 6 || *fp + nf > 8)
		return MIR_T_BLK;
	*gp += ng;
	*fp += nf;
	if (nf == 0)
		return MIR_T_BLK + 1;
	if (ng == 0)
		return MIR_T_BLK + 2;
	return a->cls[0] == Kl ? MIR_T_BLK + 3 : MIR_T_BLK + 4;
}

/* ---- unwind tables: CFA = rsp + 8 at entry; with a frame, CFA = rbp + 16 and rbp at CFA - 16 ---- */
static unsigned qa_dwra(void) { return 16; }

/* DWARF register numbers of MIR's x86-64 hard registers (rax rcx rdx rbx rsp rbp rsi rdi r8..r15) */
static const unsigned char dwreg[16] = {0, 2, 1, 3, 7, 6, 4, 5, 8, 9, 10, 11, 12, 13, 14, 15};

static void
qa_cieinit(Bytes *x)
{
	bbyte(x, 0x0c); bbyte(x, 7); buleb(x, 8);   /* CFA = rsp + 8 */
	bbyte(x, 0x80 | 16); buleb(x, 1);           /* the return address at CFA - 8 */
}

static void
qa_fderules(Bytes *x, const MIR_gen_frame_t *fr)
{
	bbyte(x, 0x0c); bbyte(x, 6); buleb(x, 16);
	bbyte(x, 0x80 | 6); buleb(x, 2);
	for (int r = 0; r < fr->nsaved; r++) {
		size_t at = (size_t)((16 - fr->saved_off[r]) / 8);
		bbyte(x, 0x80 | dwreg[fr->saved_reg[r] & 15]);
		buleb(x, at);
	}
}

/* ---- the code cache's relocations: a call or jmp through its slot (ff 15/25 disp32) or direct (40 e8/e9 rel32) ---- */
static size_t
qa_relsize(int kind)
{
	switch (kind) {
	case MIR_GEN_RELOC_ABS64: case MIR_GEN_RELOC_SELF64: return 8;
	case MIR_GEN_RELOC_CALL: case MIR_GEN_RELOC_JMP: return 6;
	}
	return 0;
}

static void
qa_patch(uint8_t *buf, uint64_t base, const struct LRel *x)
{
	int jmp = x->kind == MIR_GEN_RELOC_JMP;
	int64_t rel = (int64_t)(x->s - (base + x->off + 6));
	int32_t d;
	memcpy(buf + x->slot, &x->s, 8);
	if (rel == (int32_t)rel) {
		buf[x->off] = 0x40;
		buf[x->off + 1] = jmp ? 0xe9 : 0xe8;
		d = (int32_t)rel;
	} else {
		buf[x->off] = 0xff;
		buf[x->off + 1] = jmp ? 0x25 : 0x15;
		d = (int32_t)((int64_t)x->slot - (int64_t)(x->off + 6));
	}
	memcpy(buf + x->off + 2, &d, 4);
}

/* ---- no markers of its own ---- */
static char *
qa_markerasm(const char *line, size_t n, size_t *len)
{
	(void)line;
	(void)n;
	(void)len;
	return 0;
}
