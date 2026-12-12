/* qbemir's per-target pieces (docs/notes/qbe-mir.md, "Targets"): what qbemir.c and qbemir-elf.c ask of the target they
   are built for. Each target has its own file, qbemir-<arch>.c (the arch as `cc -dumpmachine` and MIR name it:
   x86_64, riscv64, ...), which scripts/setup-qbe-mir.sh builds with the rest. Internal to qbemir.

   The interface (a new target defines all of it; each item is described below):
     qbemir.c      T (QBE's Target), AClass, qarch_typclass, qarch_blktype (aggregates in calls); qarch_cie,
                   qarch_cie_rules, qarch_fde_rules (unwind tables of MIR's code); qarch_relsize, qarch_patchcall (the
                   code cache); qarch_rdtsc; qarch_pbframe (Path B's frame helpers);
                   qarch_markerasm (Path B's AArch64 class-result markers)
     qbemir-elf.c  declared in qbemir-elf.h: qarch_elf_machine, qarch_elf_name; qarch_prologue, qarch_leafcie,
                   qarch_leafcielen (GDB's view of MIR's frame); qarch_asm_* (the inline asm object: the assembler's
                   flags, its relocations and their stubs)
   Bytes and its b* writers below are shared helpers, not part of what a target defines. */
#ifndef QBEMIR_ARCH_H
#define QBEMIR_ARCH_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ---- growing byte buffers (unwind tables, LSDAs, cache entries) ---- */
typedef struct { unsigned char *b; size_t n, cap; } Bytes;

static inline void
bput(Bytes *x, const void *p, size_t n)
{
	if (x->n + n > x->cap) {
		x->cap = (x->n + n) * 2 + 64;
		x->b = realloc(x->b, x->cap);
		if (!x->b)
			abort();
	}
	memcpy(x->b + x->n, p, n);
	x->n += n;
}

static inline void bbyte(Bytes *x, unsigned v) { unsigned char c = (unsigned char)v; bput(x, &c, 1); }
static inline void bu32(Bytes *x, uint32_t v) { bput(x, &v, 4); }
static inline void bu64(Bytes *x, uint64_t v) { bput(x, &v, 8); }

static inline void
buleb(Bytes *x, uint64_t v)
{
	do {
		unsigned c = v & 0x7f;
		v >>= 7;
		bbyte(x, c | (v ? 0x80 : 0));
	} while (v);
}

static inline void
bsleb(Bytes *x, int64_t v)
{
	for (;;) {
		unsigned c = v & 0x7f;
		v >>= 7;   /* arithmetic */
		if ((v == 0 && !(c & 0x40)) || (v == -1 && (c & 0x40))) {
			bbyte(x, c);
			return;
		}
		bbyte(x, c | 0x80);
	}
}

/* ---- for qbemir.c (MIR's and QBE's types: included after mir.h, mir-gen.h and QBE's all.h) ---- */
#ifdef MIR_H

/* QBE's target, for its parser */
extern Target T;

/* An aggregate type's C ABI class: in memory (by a hidden pointer or a copy's address), or ncls parts in registers,
   each of QBE class cls[n] at offset off[n] of the aggregate (at most QARCH_MAXCLS: AArch64's HFAs have 4). A
   function returns its parts as MIR's results; an argument is a MIR block of the case qarch_blktype gives, or its
   parts as scalar arguments. */
#define QARCH_MAXCLS 4
typedef struct {
	int inmem;
	int ncls;
	int cls[QARCH_MAXCLS];    /* Kw, Kl, Ks or Kd */
	int off[QARCH_MAXCLS];
	uint64_t size;
	uint64_t align;
} AClass;

/* the class of type t (typs: the unit's types, which t's fields name) */
void qarch_typclass(AClass *a, Typ *typs, Typ *t);
/* how an aggregate argument (or parameter) of class a is passed, given gp and fp, the integer and floating point
   argument registers used so far (updated; va: a variadic argument): a MIR block type (MIR_T_BLK, MIR_T_BLK + 1..4),
   or MIR_T_UNDEF for its parts as scalar arguments of their classes */
MIR_type_t qarch_blktype(AClass *a, int *gp, int *fp, int va);

/* Unwind tables for MIR's code (a CIE and an FDE per function; qbemir.c writes the headers and the personality):
   the CIE's code and data alignment factors and return address column, then its initial instructions (the rule at
   the function's entry), and the FDE's instructions from the function's first byte, which hold at all its calls
   (fr: the code hook's frame, fp_p) */
void qarch_cie(Bytes *x);
void qarch_cie_rules(Bytes *x);
void qarch_fde_rules(Bytes *x, const MIR_gen_frame_t *fr);

/* the code cache: the bytes a relocation of this kind covers (0: a kind this target does not make), and a target
   relocation applied (buf: the function's code, at its final address base; s: S, and S + addend for AArch64's
   MOVW64): x86-64's CALL and JMP, AArch64's MOVW64 */
size_t qarch_relsize(int kind);
void qarch_patchcall(uint8_t *buf, uint64_t base, int kind, size_t off, size_t slot, uint64_t s);

/* __pathb_rdtsc: the target's cycle or time counter */
uint64_t qarch_rdtsc(void);

/* Path B's __pathb_retaddr, __pathb_frameaddr and __pathb_sp (__builtin_return_address(0), __builtin_frame_address(0),
   the stack pointer), as the caller's MIR frame has them: helpers that read the frame pointer and the frame record of
   the function that calls them (qbemir.c, pbframenames). Null where the target has none: a unit that calls one then fails
   to link. */
extern void *const qarch_pbframe[3];
/* a line of the IL that stands for assembly text (Path B's AArch64 class-result markers, `# pathb-hidden-...`): the
   text (malloc'd, *len bytes), or 0 */
char *qarch_markerasm(const char *line, size_t n, size_t *len);

#endif /* MIR_H */
#endif
