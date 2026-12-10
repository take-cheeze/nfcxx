/* qbemir.c's AArch64 (Linux, LP64, AAPCS64) part (included by qbemir.c; the interface is listed there, "the target's
   part") */

Target T = {.name = "arm64", .gpr0 = 1, .ngpr = 32, .fpr0 = 33, .nfpr = 32};

static uint64_t qa_cycles(void) { uint64_t v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }

/* ---- AAPCS64's classes of an aggregate, as QBE's arm64/abi.c makes them ----
   A homogeneous floating-point aggregate (all its fields s, or all d, 1 to 4 of them, no padding) goes in as many
   consecutive v registers, as an argument (MIR_T_BLK + 1 or + 2: MIR's HFA block types) and as a result; another of
   at most 16 bytes in one or two x registers (MIR_T_BLK); a larger one (or an opaque one) is passed by reference to a
   copy (MIR_T_BLK: MIR makes the copy) and returned in memory through x8 (MIR_T_RBLK). */
static int
isfloatv(Typ *t, int *cls)
{
	for (uint n = 0; n < t->nunion; n++)
		for (Field *f = t->fields[n]; f->type != FEnd; f++)
			switch (f->type) {
			case Fs:
				if (*cls == Kd)
					return 0;
				*cls = Ks;
				break;
			case Fd:
				if (*cls == Ks)
					return 0;
				*cls = Kd;
				break;
			case FTyp:
				if (isfloatv(&typs[f->len], cls))
					break;
				/* fall through */
			default:
				return 0;
			}
	return 1;
}

static void
qa_typclass(AClass *a, Typ *t)
{
	uint64_t sz = (t->size + 7) & -8;
	int base = Kx;
	int hfa = isfloatv(t, &base) && base != Kx;
	uint64_t el = base == Kd ? 8 : 4, nel = t->size / el;

	a->size = t->size;
	a->align = (uint64_t)1 << (t->align < 0 ? 0 : t->align);
	a->inmem = 0;
	a->ncls = 0;
	if (hfa && !t->isdark && nel >= 1 && nel <= 4 && t->size % el == 0) {
		for (uint64_t n = 0; n < nel; n++) {
			a->cls[n] = base;
			a->off[n] = n * el;
		}
		a->ncls = (int)nel;
		return;
	}
	if (t->isdark || sz > 16 || sz == 0) {
		a->inmem = 1;
		return;
	}
	for (uint64_t n = 0; n < sz / 8; n++) {
		a->cls[n] = Kl;
		a->off[n] = 8 * n;
	}
	a->ncls = (int)(sz / 8);
}

static MIR_type_t
qa_argtype(AClass *a, int *gp, int *fp)
{
	(void)gp;
	(void)fp;
	if (!a->inmem && a->ncls && a->cls[0] == Ks)
		return MIR_T_BLK + 1;
	if (!a->inmem && a->ncls && a->cls[0] == Kd)
		return MIR_T_BLK + 2;
	return MIR_T_BLK;
}

/* ---- unwind tables: CFA = sp at entry, the return address in x30; with a frame (MIR's prologue: sub sp, sp, N;
   str x30, [sp, 8]; str x29, [sp]; mov x29, sp; then the callee-saved registers above), CFA = x29 + N and each saved
   register at its offset from x29, as MIR's code hook reports them (x29 and x30 included). DWARF numbers: x0-x30 are
   0-30, sp 31, v0-v31 64-95 (MIR's hard registers: x0-x30 0-30, sp 31, v0-v31 32-63; a saved v register's offset is
   its lower 8 bytes', d8-d15 being what AAPCS64 preserves). ---- */
static unsigned qa_dwra(void) { return 30; }

static void
qa_cieinit(Bytes *x)
{
	bbyte(x, 0x0c); bbyte(x, 31); buleb(x, 0);   /* CFA = sp + 0 */
}

static void
qa_fderules(Bytes *x, const MIR_gen_frame_t *fr)
{
	bbyte(x, 0x0c); bbyte(x, 29); buleb(x, (uint64_t)fr->cfa_off);   /* CFA = x29 + the frame's size */
	for (int r = 0; r < fr->nsaved; r++) {
		int hr = fr->saved_reg[r], dw = hr < 32 ? hr : 64 + (hr - 32);
		uint64_t at = (uint64_t)(fr->cfa_off - fr->saved_off[r]) / 8;
		if (dw < 64) {
			bbyte(x, 0x80 | dw);
		} else {   /* DW_CFA_offset_extended */
			bbyte(x, 0x05);
			buleb(x, (uint64_t)dw);
		}
		buleb(x, at);
	}
}

/* ---- the code cache's relocations: an address in movz, movk, movk, movk (16 bits each, at bits 5-20) ---- */
static size_t
qa_relsize(int kind)
{
	switch (kind) {
	case MIR_GEN_RELOC_ABS64: case MIR_GEN_RELOC_SELF64: return 8;
	case MIR_GEN_RELOC_MOVW64: return 16;
	}
	return 0;
}

static void
qa_patch(uint8_t *buf, uint64_t base, const struct LRel *x)
{
	uint64_t v = x->s + (uint64_t)x->add;
	(void)base;
	for (int n = 0; n < 4; n++) {
		uint32_t w;
		memcpy(&w, buf + x->off + 4 * n, 4);
		w = (w & ~((uint32_t)0xffff << 5)) | (uint32_t)((v >> (16 * n)) & 0xffff) << 5;
		memcpy(buf + x->off + 4 * n, &w, 4);
	}
}

/* ---- Path B's class results (docs/notes/pathb-default.md, "Class results on AArch64"): the IL's body of such a
   function is NAME.nfcxxhid, which takes the result object after its N integer arguments, in xN; its AAPCS64 entry
   NAME (the result object in x8) and the thunks its callers use (NAME.nfcxxx8: x N to x8, then NAME; nfcxxx8.indN, for
   a call through the pointer in x N+1) are assembly, which scripts/pathb-ssa-build writes from these markers:
     # pathb-hidden-entry NAME N local|global|weak
     # pathb-hidden-thunk NAME N
     # pathb-hidden-ind N
   Here the same text goes to the inline asm loader. ---- */
static char *
qa_markerasm(const char *line, size_t n, size_t *len)
{
	static const char key[] = "# pathb-hidden-";
	char nm[512], kind[16], buf[2048], *t;
	int r, k, g;

	if (n < sizeof key - 1 || line[0] != '#' || memcmp(line, key, sizeof key - 1) != 0 || n >= sizeof buf)
		return 0;
	memcpy(buf, line, n);
	buf[n] = 0;
	if (sscanf(buf, "# pathb-hidden-entry %511s %d %15s", nm, &r, kind) == 3) {
		g = strcmp(kind, "global") == 0;
		k = snprintf(buf, sizeof buf, "\t.text\n%s%s%s\t.type %s, %%function\n%s:\n\tmov x%d, x8\n\tb %s.nfcxxhid\n"
		             "\t.size %s, .-%s\n",
		             g ? "\t.globl " : "", g ? nm : "", g ? "\n" : "", nm, nm, r, nm, nm, nm);
	} else if (sscanf(buf, "# pathb-hidden-thunk %511s %d", nm, &r) == 2)
		k = snprintf(buf, sizeof buf, "\t.text\n%s.nfcxxx8:\n\tmov x8, x%d\n\tb %s\n", nm, r, nm);
	else if (sscanf(buf, "# pathb-hidden-ind %d", &r) == 1)
		k = snprintf(buf, sizeof buf, "\t.text\nnfcxxx8.ind%d:\n\tmov x8, x%d\n\tmov x16, x%d\n\tbr x16\n", r, r, r + 1);
	else
		return 0;
	if (k <= 0 || (size_t)k >= sizeof buf || !(t = malloc((size_t)k + 1)))
		return 0;
	memcpy(t, buf, (size_t)k + 1);
	*len = (size_t)k;
	return t;
}
