/* qbemir-elf.c's x86-64 SysV part (included by qbemir-elf.c; the interface is described there) */

#define QE_EM EM_X86_64
#define QE_NAME "x86-64"

/* CFA = rsp + 8, the return address at CFA - 8 */
static const unsigned char qe_leafcie[] = {
	1, 'z', 'R', 0, 1, 0x78 /* -8 */, 16, 1, 0x00 /* absolute FDE addresses */,
	0x0c, 7, 8,    /* CFA = rsp + 8 */
	0x80 | 16, 1,  /* the return address at CFA - 8 */
	0, 0
};

static size_t
qe_prologue(const uint8_t *code)
{
	static const unsigned char pro[] = {
		0x48, 0x89, 0x6c, 0x24, 0xf8,   /* mov %rbp,-8(%rsp) */
		0x48, 0x8d, 0x6c, 0x24, 0xf8    /* lea -8(%rsp),%rbp */
	};
	return memcmp(code, pro, sizeof pro) == 0 ? sizeof pro : 0;
}

static size_t
qe_relsize(unsigned t)
{
	switch (t) {
	case R_X86_64_NONE: return 4;
	case R_X86_64_64: case R_X86_64_PC64: return 8;
	case R_X86_64_PC32: case R_X86_64_PLT32: case R_X86_64_GOTPCREL: case R_X86_64_GOTPCRELX:
	case R_X86_64_REX_GOTPCRELX: case R_X86_64_32: case R_X86_64_32S:
		return 4;
	}
	return 0;
}

static void
qe_relcount(unsigned t, size_t *nstub, size_t *ngot)
{
	switch (t) {
	case R_X86_64_PC32: case R_X86_64_PLT32: ++*nstub; break;
	case R_X86_64_GOTPCREL: case R_X86_64_GOTPCRELX: case R_X86_64_REX_GOTPCRELX: ++*ngot; break;
	}
}

static int qe_neardata(unsigned t, int func) { return t == R_X86_64_PC32 && !func; }
static int qe_nearok(int64_t d) { return fits32(d); }

static const char *
qe_reloc(unsigned t, unsigned char *p, int64_t S, int64_t A, int func, QeArea *ar)
{
	int64_t P = (int64_t)(uintptr_t)p, v;
	int32_t v32;

	switch (t) {
	case R_X86_64_NONE:
		break;
	case R_X86_64_64:
		v = S + A;
		memcpy(p, &v, 8);
		break;
	case R_X86_64_PC64:
		v = S + A - P;
		memcpy(p, &v, 8);
		break;
	case R_X86_64_PC32:
	case R_X86_64_PLT32:
		v = S + A - P;
		if (!fits32(v) && (t == R_X86_64_PLT32 || func)) {
			/* a far call or jump: through a stub, jmp *0(%rip) then the address */
			unsigned char *st = ar->stub;
			ar->stub += 16;
			memcpy(st, "\xff\x25\0\0\0\0", 6);
			memcpy(st + 6, &S, 8);
			v = (int64_t)(uintptr_t)st + A - P;
		}
		if (!fits32(v))
			return "inline asm: %s is beyond a 32-bit displacement (not supported)";
		v32 = (int32_t)v;
		memcpy(p, &v32, 4);
		break;
	case R_X86_64_GOTPCREL:
	case R_X86_64_GOTPCRELX:
	case R_X86_64_REX_GOTPCRELX: {
		unsigned char *g = ar->got;
		ar->got += 8;
		memcpy(g, &S, 8);
		v32 = (int32_t)((int64_t)(uintptr_t)g + A - P);
		memcpy(p, &v32, 4);
		break;
	}
	case R_X86_64_32:
	case R_X86_64_32S:
		v = S + A;
		if (t == R_X86_64_32 ? (uint64_t)v > UINT32_MAX : !fits32(v))
			/* `$sym` as an immediate: a native non-PIE link puts sym in the low 2 GB, MIR does not */
			return "inline asm: the address of %s in a 32-bit immediate is not supported";
		v32 = (int32_t)v;
		memcpy(p, &v32, 4);
		break;
	default:
		return "inline asm: a relocation (of %s) is not supported";
	}
	return 0;
}
