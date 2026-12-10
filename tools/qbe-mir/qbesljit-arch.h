/* qbesljit's per-target pieces (docs/notes/qbe-mir.md, "Targets"): what qbesljit.c asks of the target it is built
   for, in qbesljit-<arch>.c (x86_64, riscv64, ...), which scripts/setup-qbe-mir.sh builds with it. Internal to
   qbemir. Included after sljitLir.h, mir.h, mir-gen.h and QBE's all.h.

   The interface (a new target defines all of it; each item is described below):
     calls and parameters   qsl_abi, qsl_nint, qsl_nfp, qsl_valist, qsl_vafn, Loc, qsl_aggclass (qbesljit.c's),
                            qsl_classify, qsl_argreg, qsl_retreg, qsl_vasave, qsl_callreg, qsl_callpre, qsl_call
     code size              qsl_codesize
     unwinding              QslPrologue, qsl_prologue
     exceptions             qsl_tpoff, qsl_tplen, qsl_tpload, qsl_tpjump, qsl_tpset (0 from qsl_tpoff: the flag
                            through its address instead)
     frame records          qsl_fprec (-1: none, a function that reads its frame pointer is MIR's)
     tiering                qsl_stubsize, qsl_stubto, qsl_stubinit, qsl_hotcall
   A target with qsl_abi 0 leaves to MIR what sljit's own calls cannot do; its qsl_classify ... qsl_call are then not
   called (they may abort). */
#ifndef QBESLJIT_ARCH_H
#define QBESLJIT_ARCH_H

#include "qbemir-arch.h"

/* ---- calls and parameters beyond sljit's own (more than 4 arguments, aggregates, env, variadic) ----
   qsl_abi: whether the target has them (otherwise such a function is MIR's). The argument registers are numbered
   0..qsl_nint-1 (integer), then qsl_nfp floating point ones. qsl_valist: va_list's layout, for vaarg (0: none, 1:
   x86-64 SysV's, 2: a pointer to the next argument slot); qsl_vafn: whether a variadic function can be sljit's. */
enum { QSL_MAXAREG = 16 };
extern const int qsl_abi, qsl_nint, qsl_nfp, qsl_valist, qsl_vafn;

/* Where an argument or a parameter goes. stk: 1 all of it on the stack at off, -1 no place (env, the variadic
   marker). agg: an aggregate, of ncls parts, part n of class cls[n] at offset poff[n] of it, in argument register
   reg[n], or on the stack at off when reg[n] < 0 (an aggregate split between a7 and the stack). byref: an aggregate
   passed by reference (the address of a copy, as a scalar of class Kl in reg[0] or on the stack at off). */
typedef struct {
	int stk, agg, byref, ncls, cls[2], reg[2];
	int64_t poff[2];
	sljit_sw off;
	uint64_t size, align;
} Loc;

/* the class of aggregate type ty (qbemir-arch.h's AClass, through qbemir.c): parts, size and alignment into l;
   whether it is in memory */
int qsl_aggclass(Loc *l, int ty);
/* the places of a call's arguments (a0..a1) or a function's parameters (Opar...), the hidden result pointer first
   when retmem: *stk the stack arguments' size (a multiple of 16), *nfp the floating point registers used, *va whether
   variadic, *gp the integer registers used, *stkused the stack arguments' size before its rounding */
void qsl_classify(Ins *a0, Ins *a1, int retmem, Loc *loc, sljit_sw *stk, int *nfp, int *va, int *gp,
                  sljit_sw *stkused);

/* raw instructions (sljit_emit_op_custom): argument register a from [sp + off] (load) or to it, as class k (the
   width and extension a load needs); result register idx (fp: the floating point ones) likewise; the variadic
   function's register save area at [sp + off] (x86-64 SysV's); the call: the target is in qsl_callreg first, then
   qsl_callpre (before the argument registers are loaded), then qsl_call (va: variadic, nfp its floating point
   registers) */
void qsl_argreg(struct sljit_compiler *c, int load, int a, int k, sljit_sw off);
void qsl_retreg(struct sljit_compiler *c, int load, int fp, int idx, int k, sljit_sw off);
void qsl_vasave(struct sljit_compiler *c, sljit_sw off);
extern const sljit_s32 qsl_callreg;
void qsl_callpre(struct sljit_compiler *c);
void qsl_call(struct sljit_compiler *c, int va, int nfp);

/* the size of a function's code, from what sljit_get_generated_code_size says */
size_t qsl_codesize(size_t n);

/* ---- unwinding ----
   An sljit prologue read back from the code: its length, after which CFA = sp + cfa and each saved register reg[n]
   (a DWARF number) is at CFA + off[n]; 0 when it is not one this reads */
typedef struct {
	size_t len;
	int64_t cfa;
	int n, reg[48];
	int64_t off[48];
} QslPrologue;
int qsl_prologue(const unsigned char *p, size_t len, QslPrologue *g);

/* ---- exceptions ----
   The test after a call with a landing pad, of this thread's flag of a landed exception (an initial-exec
   thread-local, qbemir.c's eh_has) at a fixed offset from the thread pointer: qsl_tpoff, whether addr (the flag as
   this thread sees it) is at one the test can reach, and that offset. The test: qsl_tpload, raw instructions of
   qsl_tplen bytes that read the word at the thread pointer + off (they may set SLJIT_R0 and the flags), then
   qsl_tpjump, a jump taken when it is not 0. qsl_tpset puts another offset into qsl_tpload's instructions at p (the
   code cache, loading code another process made; the instructions take any offset qsl_tpoff accepts). */
int qsl_tpoff(void *addr, int32_t *off);
extern const size_t qsl_tplen;
void qsl_tpload(struct sljit_compiler *c, int32_t off);
struct sljit_jump *qsl_tpjump(struct sljit_compiler *c);
void qsl_tpset(unsigned char *p, int32_t off);

/* ---- frame records ----
   A function that calls __pathb_retaddr or __pathb_frameaddr keeps a frame record (qbesljit.c, pbframe) in the
   register MIR's frames use as the frame pointer, which must be sljit's SLJIT_S(qsl_fprec): the register allocator
   then uses S0..S(qsl_fprec - 1) (below 4, the parameters are read from the argument registers, as for qsl_abi's
   calls), and the return address must be at CFA - 8 (sljit's prologue). -1: no such register, the function is
   MIR's. */
extern const int qsl_fprec;

/* ---- tiering ----
   a function's tier-up stub: qsl_stubsize bytes, the code qsl_stubinit writes, which jumps to the 8-byte target at
   offset qsl_stubto (aligned; a call through the stub's cell reads it there too, qbesljit places each stub at a
   16-byte boundary); qsl_hotcall: tierhot with the floating point scratch registers kept (it calls
   qbesljit_tierhot), or 0 */
extern const size_t qsl_stubsize, qsl_stubto;
void qsl_stubinit(unsigned char *p);
void *qsl_hotcall(void);

#endif
