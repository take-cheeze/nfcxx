/* qbesljit's AArch64 parts (included by qbesljit.c; the interface is described there, "target"): the tiering stub
   and the reading of sljit's prologue for the FDE. tierhot goes through the generic path (fsave around the call). */

/* ldr x16, 8; br x16; then the target (at +8) */
static void
qs_stub(unsigned char *p, void *to)
{
	static const uint32_t ins[2] = {0x58000050, 0xd61f0200};
	memcpy(p, ins, 8);
	memcpy(p + 8, &to, 8);
	__builtin___clear_cache((char *)p, (char *)p + 16);
}

/* the CIE: CFA = sp + 0, the return address in x30 */
static const unsigned char qs_cie[] = {0x0c, 31, 0};
enum { QS_RA = 30, QS_SP = 31 };

/* a row: from offset at in the code, the CFA is sp + cfa */
static int
spat(Prologue *g, size_t at, int64_t cfa)
{
	if (g->nsp >= (int)(sizeof g->spat / sizeof *g->spat))
		return 0;
	g->spat[g->nsp] = at;
	g->spcfa[g->nsp++] = cfa;
	return 1;
}

/* sljit's prologue on AArch64 (sljitNativeARM_64.c, sljit_emit_enter): stp x29, x30, [sp, -N]! or sub sp, sp, N,
   stores of the saved registers (stp/str, of x and d registers) at sp + offsets, movs of the parameters to saved
   registers, perhaps more sub sp and stp x29, x30 (a large frame), and last mov x29, sp (add x29, sp, 0). sp then
   stays put until the epilogue (sljit's own calls take their arguments in registers). */
static int
qs_prologue(const unsigned char *p, size_t len, Prologue *g)
{
	int64_t sp = 0;   /* sp's distance below the CFA */

	g->nsaved = 0;
	g->nsp = 0;
	for (size_t i = 0; i + 4 <= len && i < 256; i += 4) {
		uint32_t w;
		int fp, rt, rt2, rn;
		int64_t imm;

		memcpy(&w, p + i, 4);
		rt = w & 31, rn = (w >> 5) & 31, rt2 = (w >> 10) & 31;
		if (w == 0x910003fd) {   /* mov x29, sp: the end */
			g->len = i + 4;
			g->cfa = sp;
			return sp > 0;
		}
		if ((w & 0xff8003ff) == 0xd10003ff) {   /* sub sp, sp, imm12 (lsl 12) */
			sp += (int64_t)((w >> 10) & 0xfff) << ((w >> 22) & 1 ? 12 : 0);
			if (!spat(g, i + 4, sp))
				return 0;
			continue;
		}
		if ((w & 0xffe0ffe0) == 0xaa0003e0)   /* mov xd, xm */
			continue;
		if (rn != 31)
			return 0;
		imm = (int64_t)(int32_t)(w << 10) >> 25;   /* imm7 (signed) */
		fp = 0;
		switch (w & 0xffc00000) {
		case 0xa9800000:   /* stp xt, xt2, [sp, imm]! */
			sp -= imm * 8;
			imm = 0;
			if (!spat(g, i + 4, sp))
				return 0;
			break;
		case 0x6d000000:   /* stp dt, dt2, [sp, imm] */
			fp = 1;
			/* fallthrough */
		case 0xa9000000:   /* stp xt, xt2, [sp, imm] */
			break;
		case 0xfd000000:   /* str dt, [sp, imm12] */
			fp = 1;
			/* fallthrough */
		case 0xf9000000:   /* str xt, [sp, imm12] */
			imm = (w >> 10) & 0xfff;
			rt2 = -1;
			break;
		default:
			return 0;
		}
		if (g->nsaved + 2 > (int)(sizeof g->dw / sizeof *g->dw))
			return 0;
		g->at[g->nsaved] = i + 4;
		g->dw[g->nsaved] = (fp ? 64 : 0) + rt;
		g->off[g->nsaved++] = sp - imm * 8;
		if (rt2 >= 0) {
			g->at[g->nsaved] = i + 4;
			g->dw[g->nsaved] = (fp ? 64 : 0) + rt2;
			g->off[g->nsaved++] = sp - imm * 8 - 8;
		}
	}
	return 0;
}
