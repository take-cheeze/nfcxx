/* qbemir on RISC-V 64 Linux, LP64D (qbemir-arch.h; docs/notes/qbe-mir.md, "Targets", "RISC-V"): the aggregate classes
   of the psABI (QBE's rv64/abi.c), unwind rules for MIR's riscv64 frame, and qbemir-elf.c's pieces (GDB's view of
   MIR's prologue, the inline asm object's R_RISCV_* relocations). */

#include <elf.h>
#include <stdio.h>

#include "mir.h"
#include "mir-gen.h"
#include "all.h"
#include "qbemir-arch.h"
#include "qbemir-elf.h"

/* ---- what QBE's main.c provides to parse.c, util.c and cfg.c ---- */
Target T = {.name = "rv64", .gpr0 = 1, .ngpr = 32, .fpr0 = 33, .nfpr = 32};

uint64_t
qarch_rdtsc(void)
{
	uint64_t v;
	__asm__ volatile("rdtime %0" : "=r"(v));
	return v;
}

/* ---- the LP64D classification of an aggregate (QBE's rv64/abi.c) ----
   Larger than 16 bytes (or dark, or empty): in memory, by reference. A struct of one or two scalars at least one of
   which is a float (fpstruct; nested structs and arrays flattened, unions excluded) is passed as those scalars, the
   floats in floating point registers, when both kinds of registers are left for it, and returned so (fa0, fa1, a0).
   Anything else is one or two integer registers (eightbytes), as MIR passes a block of 16 bytes or less. */
static int
fpstruct(AClass *a, Typ *typs, Typ *t, int off, int *n)
{
	Field *f;

	if (t->isunion)
		return 0;
	for (f = *t->fields; f->type != FEnd; f++) {
		switch (f->type) {
		case FPad:
			off += f->len;
			continue;
		case FTyp:
			if (!fpstruct(a, typs, &typs[f->len], off, n))
				return 0;
			off += typs[f->len].size;
			continue;
		default:
			break;
		}
		if (*n == 2)
			return 0;
		switch (f->type) {
		case Fb: a->cls[*n] = Kw; off += 1; break;
		case Fh: a->cls[*n] = Kw; off += 2; break;
		case Fw: a->cls[*n] = Kw; off += 4; break;
		case Fl: a->cls[*n] = Kl; off += 8; break;
		case Fs: a->cls[*n] = Ks; off += 4; break;
		case Fd: a->cls[*n] = Kd; off += 8; break;
		default: return 0;
		}
		a->off[*n] = off - (f->type == Fb ? 1 : f->type == Fh ? 2 : f->type == Fw || f->type == Fs ? 4 : 8);
		++*n;
	}
	return 1;
}

static int
fpclass(const AClass *a)
{
	for (int n = 0; n < a->ncls; n++)
		if (a->cls[n] == Ks || a->cls[n] == Kd)
			return 1;
	return 0;
}

void
qarch_typclass(AClass *a, Typ *typs, Typ *t)
{
	int n = 0;

	a->size = t->size;
	a->align = (uint64_t)1 << (t->align < 0 ? 0 : t->align);
	a->inmem = t->isdark || t->size > 16 || t->size == 0;
	a->ncls = 0;
	if (a->inmem)
		return;
	if (fpstruct(a, typs, t, 0, &n) && n > 0) {
		a->ncls = n;
		if (fpclass(a))
			return;
	}
	a->ncls = t->size > 8 ? 2 : 1;
	a->cls[0] = a->cls[1] = Kl;
	a->off[0] = 0;
	a->off[1] = 8;
}

MIR_type_t
qarch_blktype(AClass *a, int *gp, int *fp, int va)
{
	int ng = 0, nf = 0;

	if (a->inmem) {
		++*gp;
		return MIR_T_BLK;   /* MIR copies it and passes the copy's address */
	}
	if (!va && fpclass(a)) {
		for (int n = 0; n < a->ncls; n++)
			a->cls[n] == Ks || a->cls[n] == Kd ? nf++ : ng++;
		if (*gp + ng <= 8 && *fp + nf <= 8) {
			*gp += ng;
			*fp += nf;
			return MIR_T_UNDEF;
		}
	}
	/* the integer convention: its eightbytes in a<n> (MIR_T_BLK: the stack past a7) */
	*gp += a->size > 8 ? 2 : 1;
	return MIR_T_BLK;
}

/* ---- unwind tables ----
   MIR's riscv64 prologue: addi sp,sp,-N; sd ra,8(sp); sd s0,0(sp); mv s0,sp; then the callee-saved registers. At
   every call CFA = s0 + N (the code hook's cfa_off), and its saved registers (s0 and ra among them) are at their
   offsets from s0. MIR's hard register numbers are DWARF's (x0..x31, f0..f31 as 32..63). */
void
qarch_cie(Bytes *x)
{
	buleb(x, 1);   /* code alignment */
	bsleb(x, -8);  /* data alignment */
	bbyte(x, 1);   /* the return address column: ra */
}

void
qarch_cie_rules(Bytes *x)
{
	bbyte(x, 0x0c); buleb(x, 2); buleb(x, 0);   /* CFA = sp + 0; the return address in ra */
}

void
qarch_fde_rules(Bytes *x, const MIR_gen_frame_t *fr)
{
	bbyte(x, 0x0c); buleb(x, 8); buleb(x, (uint64_t)fr->cfa_off);   /* CFA = s0 + N */
	for (int r = 0; r < fr->nsaved; r++) {
		int reg = fr->saved_reg[r];
		uint64_t at = (uint64_t)((fr->cfa_off - fr->saved_off[r]) / 8);
		if (reg < 64) {
			bbyte(x, 0x80 | reg);   /* DW_CFA_offset: reg at CFA - 8 * at */
			buleb(x, at);
		} else {
			bbyte(x, 0x05);   /* DW_CFA_offset_extended */
			buleb(x, (uint64_t)reg);
			buleb(x, at);
		}
	}
}

/* ---- the code cache: riscv64 code has addresses in its constant pool and switch tables only (8 bytes) ---- */
size_t
qarch_relsize(int kind)
{
	return kind == MIR_GEN_RELOC_ABS64 || kind == MIR_GEN_RELOC_SELF64 ? 8 : 0;
}

void
qarch_patchcall(uint8_t *buf, uint64_t base, int kind, size_t off, size_t slot, uint64_t s)
{
	(void)buf, (void)base, (void)kind, (void)off, (void)slot, (void)s;   /* not made (qarch_relsize) */
}

/* ---- qbemir-elf.c's pieces ---- */
const unsigned qarch_elf_machine = EM_RISCV;
const char qarch_elf_name[] = "RISC-V";

/* MIR's prologue: [mv t1,sp;] addi sp,sp,-N (or lui/addi and add for a large frame), the stores of t1, ra and s0, then
   mv s0,sp (addi s0,sp,0 or c.mv s0,sp); its length up to that, or 0 when the code does not start so. GDB takes the
   CIE's rule (CFA = sp, the return address in ra) before it and the FDE's (from s0) after it. */
size_t
qarch_prologue(const uint8_t *code)
{
	size_t at = 0;

	for (int k = 0; k < 10; k++) {
		uint32_t w;
		size_t len = (code[at] & 3) == 3 ? 4 : 2;
		w = code[at] | (uint32_t)code[at + 1] << 8;
		if (len == 4)
			w |= (uint32_t)code[at + 2] << 16 | (uint32_t)code[at + 3] << 24;
		at += len;
		if ((len == 4 && w == 0x00010413) || (len == 2 && w == 0x840a))   /* addi s0,sp,0; c.mv s0,sp */
			return at;
		/* only the prologue's own: addi/c.addi16sp/lui/add on sp, t1, t2; stores to sp */
		if (k == 0 && !((len == 2 && (w & 0xef83) == 0x6101) || (len == 4 && (w & 0xfffff) == 0x10113)
		                || (len == 4 && w == 0x00010313) || (len == 2 && w == 0x830a) || (len == 4 && (w & 0x7f) == 0x37)))
			return 0;
	}
	return 0;
}

/* a CIE for a leaf: CFA = sp all along, the return address in ra */
const unsigned char qarch_leafcie[] = {
	1, 'z', 'R', 0, 1, 0x78 /* -8 */, 1 /* ra */, 1, 0x00 /* absolute FDE addresses */,
	0x0c, 2, 0,   /* CFA = sp + 0 */
	0, 0, 0, 0
};
const size_t qarch_leafcielen = sizeof qarch_leafcie;

/* ---- the inline asm object's relocations ----
   The text is assembled with -mno-relax: no linker relaxation, so the code is as the assembler laid it out and no
   R_RISCV_RELAX or R_RISCV_ALIGN needs acting on. A call (auipc and jalr, R_RISCV_CALL[_PLT]) or a jal beyond reach
   goes through a stub (auipc t1; ld t1; jr t1; the address); a GOT reference through a slot of the object's own; a
   pc-relative reference to data (auipc and addi/ld/sd) needs the data within +-2 GiB, which the mapping is asked for. */
const size_t qarch_asm_stubsize = 24;
const char qarch_asm_cc[] = "-mno-relax";

void
qarch_asm_count(unsigned type, size_t *nstub, size_t *ngot)
{
	switch (type) {
	case R_RISCV_CALL: case R_RISCV_CALL_PLT: case R_RISCV_JAL: ++*nstub; break;
	case R_RISCV_GOT_HI20: ++*ngot; break;
	}
}

int
qarch_asm_near(unsigned type)
{
	return type == R_RISCV_PCREL_HI20;
}

size_t
qarch_asm_relsize(unsigned type)
{
	switch (type) {
	case R_RISCV_NONE: case R_RISCV_RELAX: case R_RISCV_ALIGN: return 0;
	case R_RISCV_64: case R_RISCV_ADD64: case R_RISCV_SUB64: case R_RISCV_CALL: case R_RISCV_CALL_PLT: return 8;
	case R_RISCV_ADD8: case R_RISCV_SUB8: case R_RISCV_SET8: case R_RISCV_SET6: case R_RISCV_SUB6: return 1;
	case R_RISCV_ADD16: case R_RISCV_SUB16: case R_RISCV_SET16: case R_RISCV_RVC_BRANCH: case R_RISCV_RVC_JUMP: return 2;
	default: return 4;
	}
}

static uint32_t rd32(const unsigned char *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr32(unsigned char *p, uint32_t v) { memcpy(p, &v, 4); }
static uint16_t rd16(const unsigned char *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static void wr16(unsigned char *p, uint16_t v) { memcpy(p, &v, 2); }

/* whether v is reached by auipc's 20 bits and a 12-bit signed low part */
static int fitshi20(int64_t v) { return v >= -(INT64_C(1) << 31) - 0x800 && v < (INT64_C(1) << 31) - 0x800; }

static void
sethi20(unsigned char *p, int64_t v)   /* a U-type insn's immediate: the high part of v, rounded for its low part */
{
	uint32_t hi = (uint32_t)((v + 0x800) >> 12) & 0xfffff;
	wr32(p, (rd32(p) & 0xfff) | hi << 12);
}

static void
setlo12i(unsigned char *p, int64_t v)   /* an I-type insn's immediate */
{
	uint32_t lo = (uint32_t)v & 0xfff;
	wr32(p, (rd32(p) & 0xfffff) | lo << 20);
}

static void
setlo12s(unsigned char *p, int64_t v)   /* an S-type insn's immediate */
{
	uint32_t lo = (uint32_t)v & 0xfff;
	wr32(p, (rd32(p) & 0x1fff07f) | (lo >> 5) << 25 | (lo & 0x1f) << 7);
}

/* a stub that jumps to S: auipc t1,0; ld t1,16(t1); jr t1; nop; .quad S */
static unsigned char *
stub(AsmRel *c, int64_t S)
{
	unsigned char *st = c->mem + c->stubs + qarch_asm_stubsize * c->nst++;
	wr32(st, 0x00000317);
	wr32(st + 4, 0x01033303);
	wr32(st + 8, 0x00030067);
	wr32(st + 12, 0x00000013);
	memcpy(st + 16, &S, 8);
	return st;
}

/* the pc-relative value of the HI20 relocation r (a GOT reference gets its slot now) */
static int
hival(AsmRel *c, size_t r, int64_t *v)
{
	Elf64_Rela *x = &c->rel[r];
	unsigned t = (unsigned)ELF64_R_TYPE(x->r_info);
	size_t s = ELF64_R_SYM(x->r_info);
	int64_t S = s < c->nsym ? (int64_t)c->addr[s] : 0, P = (int64_t)(uintptr_t)(c->base + x->r_offset);

	if (c->has[r]) {
		*v = c->val[r];
		return 0;
	}
	if (t == R_RISCV_GOT_HI20) {
		unsigned char *g = c->mem + c->got + 8 * c->ngt++;
		int64_t a = S + x->r_addend;
		memcpy(g, &a, 8);
		*v = (int64_t)(uintptr_t)g - P;
	} else if (t == R_RISCV_PCREL_HI20)
		*v = S + x->r_addend - P;
	else
		return -1;
	c->val[r] = *v;
	c->has[r] = 1;
	return 0;
}

int
qarch_asm_reloc(AsmRel *c, size_t r, int64_t S, const char *nm, int func)
{
	Elf64_Rela *x = &c->rel[r];
	unsigned t = (unsigned)ELF64_R_TYPE(x->r_info);
	unsigned char *p = c->base + x->r_offset;
	int64_t A = x->r_addend, P = (int64_t)(uintptr_t)p, v;
	uint64_t u;

	switch (t) {
	case R_RISCV_NONE: case R_RISCV_RELAX: case R_RISCV_ALIGN:
		break;
	case R_RISCV_64:
		v = S + A;
		memcpy(p, &v, 8);
		break;
	case R_RISCV_32:
		v = S + A;
		if (v != (int32_t)v && (uint64_t)v > UINT32_MAX)
			goto far;
		wr32(p, (uint32_t)v);
		break;
	case R_RISCV_32_PCREL:
		v = S + A - P;
		if (v != (int32_t)v)
			goto far;
		wr32(p, (uint32_t)v);
		break;
	case R_RISCV_ADD8: *p += (uint8_t)(S + A); break;
	case R_RISCV_SUB8: *p -= (uint8_t)(S + A); break;
	case R_RISCV_SET8: *p = (uint8_t)(S + A); break;
	case R_RISCV_SET6: *p = (uint8_t)((*p & 0xc0) | ((S + A) & 0x3f)); break;
	case R_RISCV_SUB6: *p = (uint8_t)((*p & 0xc0) | ((*p - (S + A)) & 0x3f)); break;
	case R_RISCV_ADD16: wr16(p, (uint16_t)(rd16(p) + (S + A))); break;
	case R_RISCV_SUB16: wr16(p, (uint16_t)(rd16(p) - (S + A))); break;
	case R_RISCV_SET16: wr16(p, (uint16_t)(S + A)); break;
	case R_RISCV_ADD32: wr32(p, (uint32_t)(rd32(p) + (S + A))); break;
	case R_RISCV_SUB32: wr32(p, (uint32_t)(rd32(p) - (S + A))); break;
	case R_RISCV_SET32: wr32(p, (uint32_t)(S + A)); break;
	case R_RISCV_ADD64: memcpy(&u, p, 8); u += (uint64_t)(S + A); memcpy(p, &u, 8); break;
	case R_RISCV_SUB64: memcpy(&u, p, 8); u -= (uint64_t)(S + A); memcpy(p, &u, 8); break;
	case R_RISCV_CALL:
	case R_RISCV_CALL_PLT:   /* auipc ra,hi; jalr ra,lo(ra) */
		v = S + A - P;
		if (!fitshi20(v))
			v = (int64_t)(uintptr_t)stub(c, S + A) - P;
		sethi20(p, v);
		setlo12i(p + 4, v);
		break;
	case R_RISCV_JAL:   /* J-type: +-1 MiB */
		v = S + A - P;
		if (v < -(1 << 20) || v >= (1 << 20))
			v = (int64_t)(uintptr_t)stub(c, S + A) - P;
		if (v < -(1 << 20) || v >= (1 << 20))
			goto far;
		u = (uint64_t)v;
		wr32(p, (rd32(p) & 0xfff) | (uint32_t)(((u >> 20) & 1) << 31 | ((u >> 1) & 0x3ff) << 21
		                                       | ((u >> 11) & 1) << 20 | ((u >> 12) & 0xff) << 12));
		break;
	case R_RISCV_BRANCH:   /* B-type: +-4 KiB */
		v = S + A - P;
		if (v < -(1 << 12) || v >= (1 << 12))
			goto far;
		u = (uint64_t)v;
		wr32(p, (rd32(p) & 0x1fff07f) | (uint32_t)(((u >> 12) & 1) << 31 | ((u >> 5) & 0x3f) << 25
		                                            | ((u >> 1) & 0xf) << 8 | ((u >> 11) & 1) << 7));
		break;
	case R_RISCV_RVC_JUMP:   /* c.j: +-2 KiB */
		v = S + A - P;
		if (v < -(1 << 11) || v >= (1 << 11))
			goto far;
		u = (uint64_t)v;
		wr16(p, (uint16_t)((rd16(p) & 0xe003) | ((u >> 11) & 1) << 12 | ((u >> 4) & 1) << 11 | ((u >> 8) & 3) << 9
		                   | ((u >> 10) & 1) << 8 | ((u >> 6) & 1) << 7 | ((u >> 7) & 1) << 6
		                   | ((u >> 1) & 7) << 3 | ((u >> 5) & 1) << 2));
		break;
	case R_RISCV_RVC_BRANCH:   /* c.beqz/c.bnez: +-256 */
		v = S + A - P;
		if (v < -(1 << 8) || v >= (1 << 8))
			goto far;
		u = (uint64_t)v;
		wr16(p, (uint16_t)((rd16(p) & 0xe383) | ((u >> 8) & 1) << 12 | ((u >> 3) & 3) << 10 | ((u >> 6) & 3) << 5
		                   | ((u >> 1) & 3) << 3 | ((u >> 5) & 1) << 2));
		break;
	case R_RISCV_PCREL_HI20:
	case R_RISCV_GOT_HI20:
		if (hival(c, r, &v) != 0)
			goto bad;
		if (!fitshi20(v)) {
			if (t == R_RISCV_PCREL_HI20 && func) {   /* `la` of a far function: its stub's address */
				v = (int64_t)(uintptr_t)stub(c, S + A) - P;
				c->val[r] = v;
			}
			if (!fitshi20(v))
				goto far;
		}
		sethi20(p, v);
		break;
	case R_RISCV_PCREL_LO12_I:
	case R_RISCV_PCREL_LO12_S: {   /* S is the label of the auipc whose HI20 this completes */
		size_t k;
		for (k = 0; k < c->nrel; k++)
			if (c->base + c->rel[k].r_offset == (unsigned char *)(uintptr_t)S
			    && (ELF64_R_TYPE(c->rel[k].r_info) == R_RISCV_PCREL_HI20 || ELF64_R_TYPE(c->rel[k].r_info) == R_RISCV_GOT_HI20))
				break;
		if (k == c->nrel || hival(c, k, &v) != 0)
			goto bad;
		if (t == R_RISCV_PCREL_LO12_I)
			setlo12i(p, v);
		else
			setlo12s(p, v);
		break;
	}
	case R_RISCV_HI20:
	case R_RISCV_LO12_I:
	case R_RISCV_LO12_S:
		v = S + A;
		if (!fitshi20(v)) {   /* an absolute address in lui's 32 bits: a native link of non-PIC code at low addresses */
			snprintf(c->err, c->nerr, "inline asm: the absolute address of %s in lui/addi is not supported", nm);
			return -1;
		}
		if (t == R_RISCV_HI20)
			sethi20(p, v);
		else if (t == R_RISCV_LO12_I)
			setlo12i(p, v);
		else
			setlo12s(p, v);
		break;
	default:
		snprintf(c->err, c->nerr, "inline asm: relocation type %u (of %s) is not supported", t, nm);
		return -1;
	}
	return 0;
far:
	snprintf(c->err, c->nerr, "inline asm: %s is out of reach of relocation type %u (not supported)", nm, t);
	return -1;
bad:
	snprintf(c->err, c->nerr, "inline asm: a bad relocation (type %u, of %s)", t, nm);
	return -1;
}

/* Path B's frame helpers (qbemir.c, pbframenames): MIR's frame keeps s0 at the frame's sp, the caller's s0 at 0(s0)
   and ra at 8(s0) (mir-gen-riscv64.c's prologue); a call moves no sp */
void qbemir_pb_retaddr(void), qbemir_pb_frameaddr(void), qbemir_pb_sp(void);
__asm__(".text\n"
        ".p2align 2\n.hidden qbemir_pb_retaddr\nqbemir_pb_retaddr:\n\tld a0, 8(s0)\n\tret\n"
        ".p2align 2\n.hidden qbemir_pb_frameaddr\nqbemir_pb_frameaddr:\n\tmv a0, s0\n\tret\n"
        ".p2align 2\n.hidden qbemir_pb_sp\nqbemir_pb_sp:\n\tmv a0, sp\n\tret\n");
void *const qarch_pbframe[3] = {(void *)qbemir_pb_retaddr, (void *)qbemir_pb_frameaddr, (void *)qbemir_pb_sp};

/* ---- Path B's AArch64 class-result markers: none here ---- */
char *
qarch_markerasm(const char *line, size_t n, size_t *len)
{
	(void)line, (void)n, (void)len;
	return 0;
}
