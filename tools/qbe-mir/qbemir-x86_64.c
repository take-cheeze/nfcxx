/* qbemir on x86-64 System V (qbemir-arch.h; docs/notes/qbe-mir.md, "Targets"): the aggregate classes of QBE's
   amd64/sysv.c, unwind rules for MIR's frame, the cache's call relocations, and qbemir-elf.c's pieces (GDB's view of
   MIR's prologue, the inline asm object's relocations). */

#include <elf.h>
#include <stdio.h>

#include "mir.h"
#include "mir-gen.h"
#include "all.h"
#include "qbemir-arch.h"
#include "qbemir-elf.h"

/* ---- what QBE's main.c provides to parse.c, util.c and cfg.c ---- */
Target T = {.name = "amd64_sysv", .gpr0 = 1, .ngpr = 16, .fpr0 = 17, .nfpr = 16};

uint64_t
qarch_rdtsc(void)
{
	uint32_t lo, hi;
	__asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
	return (uint64_t)hi << 32 | lo;
}

/* ---- the System V classification of an aggregate (QBE's amd64/sysv.c) ---- */
static void
classify(AClass *a, Typ *typs, Typ *t, uint64_t s)
{
	Field *f;
	int *cls;
	uint64_t s1;
	uint n;

	for (n = 0, s1 = s; n < t->nunion; n++, s = s1)
		for (f = t->fields[n]; f->type != FEnd; f++) {
			if (s > 16)
				die("aggregate classification past 16 bytes");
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
				classify(a, typs, &typs[f->len], s);
				s += typs[f->len].size;
				break;
			default: break;
			}
		}
}

void
qarch_typclass(AClass *a, Typ *typs, Typ *t)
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
	classify(a, typs, t, 0);
	for (int n = 0; n < 2; n++)
		if (a->cls[n] == Kx)
			a->cls[n] = Kl;
}

/* MIR's block case for an aggregate argument; gp and fp count the argument registers used so far */
MIR_type_t
qarch_blktype(AClass *a, int *gp, int *fp, int va)
{
	int ng = 0, nf = 0;

	(void)va;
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

/* ---- unwind tables ----
   The code hook makes every function with a frame keep the frame pointer, so one rule holds at all its calls: CFA =
   rbp + 16, rbp at CFA - 16, and each callee-saved register where the prologue put it. */

/* DWARF register numbers of MIR's x86-64 hard registers (rax rcx rdx rbx rsp rbp rsi rdi r8..r15) */
static const unsigned char dwreg[16] = {0, 2, 1, 3, 7, 6, 4, 5, 8, 9, 10, 11, 12, 13, 14, 15};

void
qarch_cie(Bytes *x)
{
	buleb(x, 1);   /* code alignment */
	bsleb(x, -8);  /* data alignment */
	bbyte(x, 16);  /* the return address column */
}

void
qarch_cie_rules(Bytes *x)
{
	bbyte(x, 0x0c); bbyte(x, 7); buleb(x, 8);   /* CFA = rsp + 8 */
	bbyte(x, 0x80 | 16); buleb(x, 1);           /* the return address at CFA - 8 */
}

void
qarch_fde_rules(Bytes *x, const MIR_gen_frame_t *fr)
{
	/* after the prologue (no call comes before it): CFA = rbp + 16, rbp at CFA - 16, the saves */
	bbyte(x, 0x0c); bbyte(x, 6); buleb(x, 16);
	bbyte(x, 0x80 | 6); buleb(x, 2);
	for (int r = 0; r < fr->nsaved; r++) {
		size_t at = (size_t)((16 - fr->saved_off[r]) / 8);
		bbyte(x, 0x80 | dwreg[fr->saved_reg[r] & 15]);
		buleb(x, at);
	}
}

/* ---- the code cache's relocations: a call or jmp through its slot, or direct when in range ---- */
size_t
qarch_relsize(int kind)
{
	return kind == MIR_GEN_RELOC_CALL || kind == MIR_GEN_RELOC_JMP ? 6 : 8;
}

void
qarch_patchcall(uint8_t *buf, uint64_t base, int kind, size_t off, size_t slot, uint64_t s)
{
	int jmp = kind == MIR_GEN_RELOC_JMP;
	int64_t rel = (int64_t)(s - (base + off + 6));
	int32_t d;
	memcpy(buf + slot, &s, 8);
	if (rel == (int32_t)rel) {
		buf[off] = 0x40;
		buf[off + 1] = jmp ? 0xe9 : 0xe8;
		d = (int32_t)rel;
	} else {
		buf[off] = 0xff;
		buf[off + 1] = jmp ? 0x25 : 0x15;
		d = (int32_t)((int64_t)slot - (int64_t)(off + 6));
	}
	memcpy(buf + off + 2, &d, 4);
}

/* ---- qbemir-elf.c's pieces ---- */
const unsigned qarch_elf_machine = EM_X86_64;
const char qarch_elf_name[] = "x86-64";

/* MIR's prologue (mov %rbp,-8(%rsp); lea -8(%rsp),%rbp): its length, or 0 when the code does not start with it */
size_t
qarch_prologue(const uint8_t *code)
{
	static const unsigned char pro[] = {
		0x48, 0x89, 0x6c, 0x24, 0xf8,   /* mov %rbp,-8(%rsp) */
		0x48, 0x8d, 0x6c, 0x24, 0xf8    /* lea -8(%rsp),%rbp */
	};
	return memcmp(code, pro, sizeof pro) == 0 ? sizeof pro : 0;
}

/* a CIE for a leaf: CFA = rsp + 8 all along, the return address at CFA - 8 */
const unsigned char qarch_leafcie[] = {
	1, 'z', 'R', 0, 1, 0x78 /* -8 */, 16, 1, 0x00 /* absolute FDE addresses */,
	0x0c, 7, 8,    /* CFA = rsp + 8 */
	0x80 | 16, 1,  /* the return address at CFA - 8 */
	0, 0
};
const size_t qarch_leafcielen = sizeof qarch_leafcie;

/* The inline asm object's relocations. A call or jump out of reach of a 32-bit displacement goes through a stub
   (jmp *0(%rip) and the address), a GOT reference through a slot of the object's own. */
const size_t qarch_asm_stubsize = 16;
const char qarch_asm_cc[] = "";

void
qarch_asm_count(unsigned type, size_t *nstub, size_t *ngot)
{
	switch (type) {
	case R_X86_64_PC32: case R_X86_64_PLT32: ++*nstub; break;
	case R_X86_64_GOTPCREL: case R_X86_64_GOTPCRELX: case R_X86_64_REX_GOTPCRELX: ++*ngot; break;
	}
}

int
qarch_asm_near(unsigned type)
{
	return type == R_X86_64_PC32;
}

size_t
qarch_asm_relsize(unsigned type)
{
	return type == R_X86_64_64 || type == R_X86_64_PC64 ? 8 : 4;
}

static int fits32(int64_t v) { return v == (int32_t)v; }

int
qarch_asm_reloc(AsmRel *c, size_t r, int64_t S, const char *nm, int func)
{
	Elf64_Rela *x = &c->rel[r];
	unsigned t = (unsigned)ELF64_R_TYPE(x->r_info);
	unsigned char *p = c->base + x->r_offset;
	int64_t A = x->r_addend, P = (int64_t)(uintptr_t)p, v;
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
			unsigned char *st = c->mem + c->stubs + qarch_asm_stubsize * c->nst++;
			memcpy(st, "\xff\x25\0\0\0\0", 6);
			memcpy(st + 6, &S, 8);
			v = (int64_t)(uintptr_t)st + A - P;
		}
		if (!fits32(v)) {
			snprintf(c->err, c->nerr, "inline asm: %s is beyond a 32-bit displacement (not supported)", nm);
			return -1;
		}
		v32 = (int32_t)v;
		memcpy(p, &v32, 4);
		break;
	case R_X86_64_GOTPCREL:
	case R_X86_64_GOTPCRELX:
	case R_X86_64_REX_GOTPCRELX: {
		unsigned char *g = c->mem + c->got + 8 * c->ngt++;
		memcpy(g, &S, 8);
		v32 = (int32_t)((int64_t)(uintptr_t)g + A - P);
		memcpy(p, &v32, 4);
		break;
	}
	case R_X86_64_32:
	case R_X86_64_32S:
		v = S + A;
		if (t == R_X86_64_32 ? (uint64_t)v > UINT32_MAX : !fits32(v)) {
			/* `$sym` as an immediate: a native non-PIE link puts sym in the low 2 GB, MIR does not */
			snprintf(c->err, c->nerr, "inline asm: the address of %s in a 32-bit immediate is not supported", nm);
			return -1;
		}
		v32 = (int32_t)v;
		memcpy(p, &v32, 4);
		break;
	default:
		snprintf(c->err, c->nerr, "inline asm: relocation type %u (of %s) is not supported", t, nm);
		return -1;
	}
	return 0;
}

/* Path B's frame helpers (qbemir.c, pbframenames): MIR's frame record at rbp, as push %rbp; mov %rsp,%rbp makes it */
void qbemir_pb_retaddr(void), qbemir_pb_frameaddr(void), qbemir_pb_sp(void);
__asm__(".text\n"
        ".p2align 4\n.hidden qbemir_pb_retaddr\nqbemir_pb_retaddr:\n\tmovq 8(%rbp), %rax\n\tret\n"
        ".p2align 4\n.hidden qbemir_pb_frameaddr\nqbemir_pb_frameaddr:\n\tmovq %rbp, %rax\n\tret\n"
        ".p2align 4\n.hidden qbemir_pb_sp\nqbemir_pb_sp:\n\tleaq 8(%rsp), %rax\n\tret\n");
void *const qarch_pbframe[3] = {(void *)qbemir_pb_retaddr, (void *)qbemir_pb_frameaddr, (void *)qbemir_pb_sp};

/* ---- Path B's AArch64 class-result markers: none here ---- */
char *
qarch_markerasm(const char *line, size_t n, size_t *len)
{
	(void)line, (void)n, (void)len;
	return 0;
}
