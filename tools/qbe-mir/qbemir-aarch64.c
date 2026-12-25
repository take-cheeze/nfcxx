/* qbemir on AArch64, LP64: Linux (AAPCS64) and macOS (Apple's variant of it, whose stack arguments MIR places) (qbemir-arch.h; docs/notes/qbe-mir.md, "Targets", "AArch64"): the
   aggregate classes of QBE's arm64/abi.c, unwind rules for MIR's aarch64 frame, the cache's movz/movk relocations,
   Path B's class-result markers, and qbemir-elf.c's pieces (GDB's view of MIR's prologue, the inline asm object's
   R_AARCH64_* relocations). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mir.h"
#include "mir-gen.h"
#include "il.h"
#include "qbemir-arch.h"
#include "qbemir-elf.h"
#include "qbemir-os.h"

uint64_t
qarch_rdtsc(void)
{
	uint64_t v;
	__asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
	return v;
}

/* ---- AAPCS64's classes of an aggregate (QBE's arm64/abi.c) ----
   A homogeneous floating-point aggregate (all its fields s, or all d, 1 to 4 of them) goes in as many consecutive v
   registers, as an argument (MIR_T_BLK + 1 or + 2: MIR's HFA block types) and as a result; another of at most 16
   bytes in one or two x registers (MIR_T_BLK); a larger one (or a dark or empty one) is passed by reference to a copy
   (MIR_T_BLK: MIR makes the copy) and returned in memory through x8 (MIR_T_RBLK). */
static int
isfloatv(Typ *typs, Typ *t, int *cls)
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
				if (isfloatv(typs, &typs[f->len], cls))
					break;
				/* fall through */
			default:
				return 0;
			}
	return 1;
}

void
qarch_typclass(AClass *a, Typ *typs, Typ *t)
{
	uint64_t sz = (t->size + 7) & -8;
	int base = Kx;
	int hfa = isfloatv(typs, t, &base) && base != Kx;
	uint64_t el = base == Kd ? 8 : 4, nel = t->size / el;

	a->size = t->size;
	a->align = (uint64_t)1 << (t->align < 0 ? 0 : t->align);
	a->inmem = 0;
	a->ncls = 0;
	if (hfa && !t->isdark && nel >= 1 && nel <= 4 && t->size % el == 0) {
		for (uint64_t n = 0; n < nel; n++) {
			a->cls[n] = base;
			a->off[n] = (int)(n * el);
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
		a->off[n] = (int)(8 * n);
	}
	a->ncls = (int)(sz / 8);
}

MIR_type_t
qarch_blktype(AClass *a, int *gp, int *fp, int va)
{
	(void)gp, (void)fp, (void)va;   /* (MIR's aarch64 call places the blocks itself; variadic as named on Linux) */
	if (!a->inmem && a->ncls && a->cls[0] == Ks)
		return MIR_T_BLK + 1;
	if (!a->inmem && a->ncls && a->cls[0] == Kd)
		return MIR_T_BLK + 2;
	return MIR_T_BLK;
}

/* ---- unwind tables ----
   CFA = sp at entry, the return address in x30. MIR's aarch64 prologue: sub sp, sp, N; str x30, [sp, 8];
   str x29, [sp]; mov x29, sp; then the callee-saved registers above. At every call CFA = x29 + N (the code hook's
   cfa_off) and each saved register (x29 and x30 among them) is at its offset from x29. DWARF numbers: x0-x30 are 0-30,
   sp 31, v0-v31 64-95; MIR's hard registers: x0-x30 0-30, sp 31, v0-v31 32-63 (a saved v register's offset is its
   lower 8 bytes', d8-d15 being what AAPCS64 preserves). */
void
qarch_cie(Bytes *x)
{
	buleb(x, 1);   /* code alignment */
	bsleb(x, -8);  /* data alignment */
	bbyte(x, 30);  /* the return address column: x30 */
}

void
qarch_cie_rules(Bytes *x)
{
	bbyte(x, 0x0c); buleb(x, 31); buleb(x, 0);   /* CFA = sp + 0; the return address in x30 */
}

void
qarch_fde_rules(Bytes *x, const MIR_gen_frame_t *fr)
{
	bbyte(x, 0x0c); buleb(x, 29); buleb(x, (uint64_t)fr->cfa_off);   /* CFA = x29 + N */
	for (int r = 0; r < fr->nsaved; r++) {
		int hr = fr->saved_reg[r], dw = hr < 32 ? hr : 64 + (hr - 32);
		uint64_t at = (uint64_t)((fr->cfa_off - fr->saved_off[r]) / 8);
		if (dw < 64)
			bbyte(x, 0x80 | dw);   /* DW_CFA_offset */
		else {
			bbyte(x, 0x05);   /* DW_CFA_offset_extended */
			buleb(x, (uint64_t)dw);
		}
		buleb(x, at);
	}
}

/* ---- the code cache: an address in movz, movk, movk, movk (16 bits each, at bits 5-20), MIR_GEN_RELOC_MOVW64 ---- */
size_t
qarch_relsize(int kind)
{
	switch (kind) {
	case MIR_GEN_RELOC_ABS64: case MIR_GEN_RELOC_SELF64: return 8;
	case MIR_GEN_RELOC_MOVW64: return 16;
	}
	return 0;
}

void
qarch_patchcall(uint8_t *buf, uint64_t base, int kind, size_t off, size_t slot, uint64_t s)
{
	(void)base, (void)slot;
	if (kind != MIR_GEN_RELOC_MOVW64)
		return;
	for (int n = 0; n < 4; n++) {
		uint32_t w;
		memcpy(&w, buf + off + 4 * n, 4);
		w = (w & ~((uint32_t)0xffff << 5)) | (uint32_t)((s >> (16 * n)) & 0xffff) << 5;
		memcpy(buf + off + 4 * n, &w, 4);
	}
}

/* ---- Path B's class results (docs/notes/pathb-default.md, "Class results on AArch64"): the IL's body of such a
   function is NAME.nfcxxhid, which takes the result object after its N integer arguments, in xN; its AAPCS64 entry
   NAME (the result object in x8) and the thunks its callers use (NAME.nfcxxx8: x N to x8, then NAME; nfcxxx8.indN, for
   a call through the pointer in x N+1) are assembly, which scripts/pathb-ssa-build writes from these markers:
     # pathb-hidden-entry NAME N local|global|weak
     # pathb-hidden-thunk NAME N
     # pathb-hidden-ind N
   Here the same text goes to the inline asm loader. */
char *
qarch_markerasm(const char *line, size_t n, size_t *len)
{
	static const char key[] = "# pathb-hidden-";
	char nm[512], kind[16], buf[4096], *t;
	int r, k, g;

	if (n < sizeof key - 1 || memcmp(line, key, sizeof key - 1) != 0 || n >= sizeof buf)
		return 0;
	memcpy(buf, line, n);
	buf[n] = 0;
	if (sscanf(buf, "# pathb-hidden-entry %511s %d %15s", nm, &r, kind) == 3) {
		g = strcmp(kind, "global") == 0;
#ifdef __APPLE__
#define L "_"   /* (Mach-O: a leading underscore, no .type or .size) */
		k = snprintf(buf, sizeof buf, "\t.text\n%s%s%s" L "%s:\n\tmov x%d, x8\n\tb " L "%s.nfcxxhid\n",
		             g ? "\t.globl " L : "", g ? nm : "", g ? "\n" : "", nm, r, nm);
#else
#define L ""
		k = snprintf(buf, sizeof buf, "\t.text\n%s%s%s\t.type %s, %%function\n%s:\n\tmov x%d, x8\n\tb %s.nfcxxhid\n"
		             "\t.size %s, .-%s\n",
		             g ? "\t.globl " : "", g ? nm : "", g ? "\n" : "", nm, nm, r, nm, nm, nm);
#endif
	} else if (sscanf(buf, "# pathb-hidden-thunk %511s %d", nm, &r) == 2)
		k = snprintf(buf, sizeof buf, "\t.text\n" L "%s.nfcxxx8:\n\tmov x8, x%d\n\tb " L "%s\n", nm, r, nm);
	else if (sscanf(buf, "# pathb-hidden-ind %d", &r) == 1)
		k = snprintf(buf, sizeof buf, "\t.text\n" L "nfcxxx8.ind%d:\n\tmov x8, x%d\n\tmov x16, x%d\n\tbr x16\n", r, r, r + 1);
	else
		return 0;
	if (k <= 0 || (size_t)k >= sizeof buf || !(t = malloc((size_t)k + 1)))
		return 0;
	memcpy(t, buf, (size_t)k + 1);
	*len = (size_t)k;
	return t;
}

#ifdef __APPLE__   /* (macOS: qbemir-macho.c, whole) */
const char qarch_asm_cc[] = "-femit-dwarf-unwind=always";   /* (not only compact unwind tables) */
#else
/* ---- qbemir-elf.c's pieces ---- */
const unsigned qarch_elf_machine = EM_AARCH64;
const char qarch_elf_name[] = "AArch64";

/* MIR's prologue: [mov x9, sp;] sub sp, sp, #N (or movz/movk x10 then sub sp, sp, x10); [str x9, [sp, 16];]
   [str x30, [sp, 8];] str x29, [sp]; mov x29, sp: its length up to and with the mov, or 0. (sljit's prologue saves
   x29 with stp: its FDE, qbesljit.c's, has rows through its prologue already.) */
size_t
qarch_prologue(const uint8_t *code)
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

/* a CIE for a leaf: CFA = sp all along, the return address in x30 */
const unsigned char qarch_leafcie[] = {
	1, 'z', 'R', 0, 1, 0x78 /* -8 */, 30 /* x30 */, 1, 0x00 /* absolute FDE addresses */,
	0x0c, 31, 0,   /* CFA = sp + 0 */
	0, 0, 0, 0
};
const size_t qarch_leafcielen = sizeof qarch_leafcie;

/* ---- the inline asm object's relocations ----
   A call or jump (bl, b) beyond its 128 MiB goes through a stub (ldr x16, 8; br x16; the address: x16 is the
   intra-procedure-call scratch register a linker's veneer uses too); a GOT reference through a slot of the object's
   own (adrp and ldr of one load name the same slot); adrp's page-relative references need the data within 4 GiB,
   which the mapping is asked for. */
const size_t qarch_asm_stubsize = 16;
const char qarch_asm_cc[] = "";

void
qarch_asm_count(unsigned type, size_t *nstub, size_t *ngot)
{
	switch (type) {
	case R_AARCH64_CALL26: case R_AARCH64_JUMP26: ++*nstub; break;
	case R_AARCH64_ADR_GOT_PAGE: case R_AARCH64_LD64_GOT_LO12_NC: ++*ngot; break;
	}
}

int
qarch_asm_near(unsigned type)
{
	return type == R_AARCH64_ADR_PREL_PG_HI21 || type == R_AARCH64_ADR_PREL_PG_HI21_NC || type == R_AARCH64_PREL32;
}

size_t
qarch_asm_relsize(unsigned type)
{
	switch (type) {
	case R_AARCH64_NONE: return 0;
	case R_AARCH64_ABS64: case R_AARCH64_PREL64: return 8;
	}
	return 4;
}

static void
put(unsigned char *p, uint32_t clear, uint32_t set)
{
	uint32_t w;
	memcpy(&w, p, 4);
	w = (w & ~clear) | set;
	memcpy(p, &w, 4);
}

static int64_t page(int64_t a) { return a & ~(int64_t)0xfff; }

/* a GOT slot holding S: the one an earlier relocation of S took, or a new one */
static unsigned char *
gotslot(AsmRel *c, int64_t S)
{
	for (size_t k = 0; k < c->ngt; k++) {
		int64_t v;
		memcpy(&v, c->mem + c->got + 8 * k, 8);
		if (v == S)
			return c->mem + c->got + 8 * k;
	}
	unsigned char *g = c->mem + c->got + 8 * c->ngt++;
	memcpy(g, &S, 8);
	return g;
}

int
qarch_asm_reloc(AsmRel *c, size_t r, int64_t S, const char *nm, int func)
{
	Elf64_Rela *x = &c->rel[r];
	unsigned t = (unsigned)ELF64_R_TYPE(x->r_info);
	unsigned char *p = c->base + x->r_offset;
	int64_t P = (int64_t)(uintptr_t)p, v = S + x->r_addend, d;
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
			goto far;
		v32 = (int32_t)v;
		memcpy(p, &v32, 4);
		break;
	case R_AARCH64_PREL32:
		v -= P;
		if (v != (int32_t)v)
			goto far;
		v32 = (int32_t)v;
		memcpy(p, &v32, 4);
		break;
	case R_AARCH64_CALL26:
	case R_AARCH64_JUMP26:
		d = v - P;
		if (d < -((int64_t)1 << 27) || d >= ((int64_t)1 << 27)) {
			unsigned char *st = c->mem + c->stubs + qarch_asm_stubsize * c->nst++;
			memcpy(st, "\x50\x00\x00\x58\x00\x02\x1f\xd6", 8);   /* ldr x16, 8; br x16 */
			memcpy(st + 8, &v, 8);
			d = (int64_t)(uintptr_t)st - P;
			if (d < -((int64_t)1 << 27) || d >= ((int64_t)1 << 27))
				goto far;
		}
		put(p, 0x03ffffff, (uint32_t)(d >> 2) & 0x03ffffff);
		break;
	case R_AARCH64_CONDBR19:
	case R_AARCH64_LD_PREL_LO19:
		d = v - P;
		if (d < -((int64_t)1 << 20) || d >= ((int64_t)1 << 20))
			goto far;
		put(p, 0x7ffff << 5, ((uint32_t)(d >> 2) & 0x7ffff) << 5);
		break;
	case R_AARCH64_TSTBR14:
		d = v - P;
		if (d < -((int64_t)1 << 15) || d >= ((int64_t)1 << 15))
			goto far;
		put(p, 0x3fff << 5, ((uint32_t)(d >> 2) & 0x3fff) << 5);
		break;
	case R_AARCH64_ADR_PREL_LO21:
		d = v - P;
		if (d < -((int64_t)1 << 20) || d >= ((int64_t)1 << 20))
			goto far;
		put(p, (3u << 29) | (0x7ffff << 5), ((uint32_t)d & 3) << 29 | (((uint32_t)(d >> 2) & 0x7ffff) << 5));
		break;
	case R_AARCH64_ADR_GOT_PAGE:
		v = (int64_t)(uintptr_t)gotslot(c, v);
		/* fall through */
	case R_AARCH64_ADR_PREL_PG_HI21:
	case R_AARCH64_ADR_PREL_PG_HI21_NC:
		d = (page(v) - page(P)) >> 12;
		if (t != R_AARCH64_ADR_PREL_PG_HI21_NC && (d < -((int64_t)1 << 20) || d >= ((int64_t)1 << 20)))
			goto far;
		put(p, (3u << 29) | (0x7ffff << 5), ((uint32_t)d & 3) << 29 | (((uint32_t)(d >> 2) & 0x7ffff) << 5));
		break;
	case R_AARCH64_ADD_ABS_LO12_NC:
	case R_AARCH64_LDST8_ABS_LO12_NC:
		put(p, 0xfff << 10, ((uint32_t)v & 0xfff) << 10);
		break;
	case R_AARCH64_LDST16_ABS_LO12_NC:
		put(p, 0xfff << 10, (((uint32_t)v & 0xfff) >> 1) << 10);
		break;
	case R_AARCH64_LDST32_ABS_LO12_NC:
		put(p, 0xfff << 10, (((uint32_t)v & 0xfff) >> 2) << 10);
		break;
	case R_AARCH64_LD64_GOT_LO12_NC:
		v = (int64_t)(uintptr_t)gotslot(c, v);
		/* fall through */
	case R_AARCH64_LDST64_ABS_LO12_NC:
		put(p, 0xfff << 10, (((uint32_t)v & 0xfff) >> 3) << 10);
		break;
	case R_AARCH64_LDST128_ABS_LO12_NC:
		put(p, 0xfff << 10, (((uint32_t)v & 0xfff) >> 4) << 10);
		break;
	case R_AARCH64_MOVW_UABS_G0: case R_AARCH64_MOVW_UABS_G0_NC:
	case R_AARCH64_MOVW_UABS_G1: case R_AARCH64_MOVW_UABS_G1_NC:
	case R_AARCH64_MOVW_UABS_G2: case R_AARCH64_MOVW_UABS_G2_NC:
	case R_AARCH64_MOVW_UABS_G3: {
		int g = t == R_AARCH64_MOVW_UABS_G3 ? 3
		        : t >= R_AARCH64_MOVW_UABS_G2 ? 2 : t >= R_AARCH64_MOVW_UABS_G1 ? 1 : 0;
		put(p, 0xffff << 5, (uint32_t)(((uint64_t)v >> (16 * g)) & 0xffff) << 5);
		break;
	}
	default:
		snprintf(c->err, c->nerr, "inline asm: relocation type %u (of %s) is not supported", t, nm);
		return -1;
	}
	return 0;
far:
	snprintf(c->err, c->nerr, "inline asm: %s is out of reach of relocation type %u (not supported)", nm, t);
	return -1;
}

#endif

/* Path B's frame helpers (qbemir.c, pbframenames): MIR's frame keeps x29 at the frame's sp, the caller's x29 at [x29]
   and x30 at [x29, 8] (mir-gen-aarch64.c's prologue); a call moves no sp */
void qbemir_pb_retaddr(void), qbemir_pb_frameaddr(void), qbemir_pb_sp(void);
__asm__(".text\n"
        ".p2align 2\n" QOS_HIDDEN("qbemir_pb_retaddr") QOS_ASM("qbemir_pb_retaddr") ":\n\tldr x0, [x29, 8]\n\tret\n"
        ".p2align 2\n" QOS_HIDDEN("qbemir_pb_frameaddr") QOS_ASM("qbemir_pb_frameaddr") ":\n\tmov x0, x29\n\tret\n"
        ".p2align 2\n" QOS_HIDDEN("qbemir_pb_sp") QOS_ASM("qbemir_pb_sp") ":\n\tmov x0, sp\n\tret\n");
void *const qarch_pbframe[3] = {(void *)qbemir_pb_retaddr, (void *)qbemir_pb_frameaddr, (void *)qbemir_pb_sp};
