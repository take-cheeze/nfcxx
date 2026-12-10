/* qbemir-elf.c's AArch64 (LP64, AAPCS64) part (included by qbemir-elf.c; the interface is described there) */

#define QE_EM EM_AARCH64
#define QE_NAME "AArch64"

/* CFA = sp, the return address in x30 (where the call left it) */
static const unsigned char qe_leafcie[] = {
	1, 'z', 'R', 0, 1, 0x78 /* -8 */, 30, 1, 0x00 /* absolute FDE addresses */,
	0x0c, 31, 0,   /* CFA = sp + 0 */
	0x08, 30,      /* x30: the same value */
	0
};

/* MIR's prologue: [mov x9, sp;] sub sp, sp, #N (or movz/movk x10 then sub sp, sp, x10); [str x9, [sp, 16];]
   [str x30, [sp, 8];] str x29, [sp]; mov x29, sp: up to and with the mov. (sljit's prologue saves x29 with stp: its
   FDE, qbesljit.c's, has rows through its prologue already.) */
static size_t
qe_prologue(const uint8_t *code)
{
	uint32_t w;
	int sub = 0, fp = 0;
	for (size_t n = 0; n < 10; n++) {
		memcpy(&w, code + 4 * n, 4);
		if (w == 0x910003fd)   /* mov x29, sp */
			return sub && fp ? 4 * (n + 1) : 0;
		if ((w & 0xff8003ff) == 0xd10003ff || w == 0xcb2a63ff)   /* sub sp, sp, #imm; sub sp, sp, x10 */
			sub = 1;
		if (w == 0xf90003fd || w == 0xf83f6bfd || w == 0xf80003fd)   /* str x29, [sp] (imm, [sp, xzr] or stur) */
			fp = 1;
	}
	return 0;
}

static size_t
qe_relsize(unsigned t)
{
	switch (t) {
	case R_AARCH64_NONE: return 4;
	case R_AARCH64_ABS64: case R_AARCH64_PREL64: return 8;
	case R_AARCH64_ABS32: case R_AARCH64_PREL32:
	case R_AARCH64_CALL26: case R_AARCH64_JUMP26: case R_AARCH64_CONDBR19: case R_AARCH64_TSTBR14:
	case R_AARCH64_LD_PREL_LO19: case R_AARCH64_ADR_PREL_LO21:
	case R_AARCH64_ADR_PREL_PG_HI21: case R_AARCH64_ADR_PREL_PG_HI21_NC: case R_AARCH64_ADD_ABS_LO12_NC:
	case R_AARCH64_LDST8_ABS_LO12_NC: case R_AARCH64_LDST16_ABS_LO12_NC: case R_AARCH64_LDST32_ABS_LO12_NC:
	case R_AARCH64_LDST64_ABS_LO12_NC: case R_AARCH64_LDST128_ABS_LO12_NC:
	case R_AARCH64_MOVW_UABS_G0: case R_AARCH64_MOVW_UABS_G0_NC: case R_AARCH64_MOVW_UABS_G1:
	case R_AARCH64_MOVW_UABS_G1_NC: case R_AARCH64_MOVW_UABS_G2: case R_AARCH64_MOVW_UABS_G2_NC:
	case R_AARCH64_MOVW_UABS_G3:
	case R_AARCH64_ADR_GOT_PAGE: case R_AARCH64_LD64_GOT_LO12_NC:
		return 4;
	}
	return 0;
}

static void
qe_relcount(unsigned t, size_t *nstub, size_t *ngot)
{
	switch (t) {
	case R_AARCH64_CALL26: case R_AARCH64_JUMP26: ++*nstub; break;
	case R_AARCH64_ADR_GOT_PAGE: case R_AARCH64_LD64_GOT_LO12_NC: ++*ngot; break;
	}
}

/* adrp (and adr, ldr literal) reach their target from the mapping: within 4 GB (adrp's 21 bits of pages) */
static int
qe_neardata(unsigned t, int func)
{
	(void)func;
	return t == R_AARCH64_ADR_PREL_PG_HI21 || t == R_AARCH64_ADR_PREL_PG_HI21_NC || t == R_AARCH64_PREL32;
}

static int qe_nearok(int64_t d) { return d > -((int64_t)1 << 31) && d < ((int64_t)1 << 31); }

static void
qe_put(unsigned char *p, uint32_t clear, uint32_t set)
{
	uint32_t w;
	memcpy(&w, p, 4);
	w = (w & ~clear) | set;
	memcpy(p, &w, 4);
}

static int64_t qe_page(int64_t a) { return a & ~(int64_t)0xfff; }

/* a GOT slot holding S: the one an earlier relocation of S took (adrp and ldr of one load name one slot), or a new one */
static unsigned char *
qe_gotslot(QeArea *ar, int64_t S)
{
	for (unsigned char *g = ar->got0; g < ar->got; g += 8) {
		int64_t v;
		memcpy(&v, g, 8);
		if (v == S)
			return g;
	}
	unsigned char *g = ar->got;
	ar->got += 8;
	memcpy(g, &S, 8);
	return g;
}

static const char *
qe_reloc(unsigned t, unsigned char *p, int64_t S, int64_t A, int func, QeArea *ar)
{
	int64_t P = (int64_t)(uintptr_t)p, v = S + A, d;
	int32_t v32;
	(void)func;

	switch (t) {
	case R_AARCH64_NONE:
		break;
	case R_AARCH64_ABS64:
		memcpy(p, &v, 8);
		break;
	case R_AARCH64_PREL64:
		v -= P;
		memcpy(p, &v, 8);
		break;
	case R_AARCH64_ABS32:
		if (v != (int32_t)v && (uint64_t)v > UINT32_MAX)
			return "inline asm: the address of %s in 32 bits is not supported";
		v32 = (int32_t)v;
		memcpy(p, &v32, 4);
		break;
	case R_AARCH64_PREL32:
		v -= P;
		if (!fits32(v))
			return "inline asm: %s is beyond a 32-bit displacement (not supported)";
		v32 = (int32_t)v;
		memcpy(p, &v32, 4);
		break;
	case R_AARCH64_CALL26:
	case R_AARCH64_JUMP26:
		d = v - P;
		if (d < -((int64_t)1 << 27) || d >= ((int64_t)1 << 27)) {
			/* a far call or jump: through a stub, ldr x16, 8; br x16; then the address (x16 is the intra-procedure
			   call scratch register a linker's veneer uses too) */
			unsigned char *st = ar->stub;
			ar->stub += 16;
			memcpy(st, "\x50\x00\x00\x58\x00\x02\x1f\xd6", 8);
			memcpy(st + 8, &v, 8);
			d = (int64_t)(uintptr_t)st - P;
			if (d < -((int64_t)1 << 27) || d >= ((int64_t)1 << 27))
				return "inline asm: %s is beyond a branch's reach (not supported)";
		}
		qe_put(p, 0x03ffffff, (uint32_t)(d >> 2) & 0x03ffffff);
		break;
	case R_AARCH64_CONDBR19:
	case R_AARCH64_LD_PREL_LO19:
		d = v - P;
		if (d < -((int64_t)1 << 20) || d >= ((int64_t)1 << 20))
			return "inline asm: %s is beyond a 19-bit displacement (not supported)";
		qe_put(p, 0x7ffff << 5, ((uint32_t)(d >> 2) & 0x7ffff) << 5);
		break;
	case R_AARCH64_TSTBR14:
		d = v - P;
		if (d < -((int64_t)1 << 15) || d >= ((int64_t)1 << 15))
			return "inline asm: %s is beyond a 14-bit displacement (not supported)";
		qe_put(p, 0x3fff << 5, ((uint32_t)(d >> 2) & 0x3fff) << 5);
		break;
	case R_AARCH64_ADR_PREL_LO21:
		d = v - P;
		if (d < -((int64_t)1 << 20) || d >= ((int64_t)1 << 20))
			return "inline asm: %s is beyond adr's reach (not supported)";
		qe_put(p, (3u << 29) | (0x7ffff << 5), ((uint32_t)d & 3) << 29 | (((uint32_t)(d >> 2) & 0x7ffff) << 5));
		break;
	case R_AARCH64_ADR_GOT_PAGE:
		v = (int64_t)(uintptr_t)qe_gotslot(ar, S);
		/* fall through */
	case R_AARCH64_ADR_PREL_PG_HI21:
	case R_AARCH64_ADR_PREL_PG_HI21_NC:
		d = (qe_page(v) - qe_page(P)) >> 12;
		if (t != R_AARCH64_ADR_PREL_PG_HI21_NC && (d < -((int64_t)1 << 20) || d >= ((int64_t)1 << 20)))
			return "inline asm: %s is beyond adrp's 4 GB (not supported)";
		qe_put(p, (3u << 29) | (0x7ffff << 5), ((uint32_t)d & 3) << 29 | (((uint32_t)(d >> 2) & 0x7ffff) << 5));
		break;
	case R_AARCH64_ADD_ABS_LO12_NC:
	case R_AARCH64_LDST8_ABS_LO12_NC:
		qe_put(p, 0xfff << 10, ((uint32_t)v & 0xfff) << 10);
		break;
	case R_AARCH64_LDST16_ABS_LO12_NC:
		qe_put(p, 0xfff << 10, (((uint32_t)v & 0xfff) >> 1) << 10);
		break;
	case R_AARCH64_LDST32_ABS_LO12_NC:
		qe_put(p, 0xfff << 10, (((uint32_t)v & 0xfff) >> 2) << 10);
		break;
	case R_AARCH64_LD64_GOT_LO12_NC:
		v = (int64_t)(uintptr_t)qe_gotslot(ar, S);
		/* fall through */
	case R_AARCH64_LDST64_ABS_LO12_NC:
		qe_put(p, 0xfff << 10, (((uint32_t)v & 0xfff) >> 3) << 10);
		break;
	case R_AARCH64_LDST128_ABS_LO12_NC:
		qe_put(p, 0xfff << 10, (((uint32_t)v & 0xfff) >> 4) << 10);
		break;
	case R_AARCH64_MOVW_UABS_G0: case R_AARCH64_MOVW_UABS_G0_NC:
	case R_AARCH64_MOVW_UABS_G1: case R_AARCH64_MOVW_UABS_G1_NC:
	case R_AARCH64_MOVW_UABS_G2: case R_AARCH64_MOVW_UABS_G2_NC:
	case R_AARCH64_MOVW_UABS_G3: {
		int g = t == R_AARCH64_MOVW_UABS_G3 ? 3
		        : t >= R_AARCH64_MOVW_UABS_G2 ? 2 : t >= R_AARCH64_MOVW_UABS_G1 ? 1 : 0;
		qe_put(p, 0xffff << 5, (uint32_t)(((uint64_t)v >> (16 * g)) & 0xffff) << 5);
		break;
	}
	default:
		return "inline asm: a relocation (of %s) is not supported";
	}
	return 0;
}
