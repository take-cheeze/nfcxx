/* beambc runtime glue: what the C that tools/beambc/lower_c.rb writes needs from erts (OTP-29, the interpreter build).
 * Included by every generated module and by beambc_rt.c; compiled into erts (docs/notes/beam-pathb.md, "Integration with
 * erts"). A lowered function is entered from the emulator through call_bif (a loaded function's first two words are
 * patched), and leaves it with a value (return to the caller), with THE_NON_VALUE and freason TRAP and c_p->i (a call or a
 * tail call, handled by the emulator), or with THE_NON_VALUE and another freason (an exception). */
#ifndef BEAMBC_RT_H
#define BEAMBC_RT_H

#ifdef HAVE_CONFIG_H
#  include "config.h"
#endif
#include "sys.h"
#include "erl_vm.h"
#include "global.h"
#include "bif.h"
#include "error.h"
#include "module.h"
#include "code_ix.h"
#include "export.h"
#include "beam_code.h"
#include "beam_common.h"
#include "erl_utils.h"
#include "erl_fun.h"
#include "erl_bits.h"
#include "big.h"

typedef Eterm (*BcFn)(Process *c_p, Eterm *reg, ErtsCodePtr I);

typedef struct { const char *module, *function; unsigned arity; } BcImport;
typedef struct { const char *function; unsigned arity; } BcLocal;
typedef struct { int old_uniq; int index; int arity; } BcFun;   /* a row of the FunT chunk: old uniq, index, arity less the free variables */
typedef struct { unsigned func; unsigned stub; } BcCatch;   /* a catch handler: the stub (of the function at that position) the emulator jumps to */
typedef struct { const unsigned char *data; unsigned size; } BcLit;   /* a literal of the module, in external term format */

typedef struct {
    const char *name;
    unsigned arity;
    BcFn entry;               /* the function entered from the emulator */
    unsigned nstubs;          /* resume points: one stub in the function's code each */
    const BcFn *stub_fns;     /* the function a stub calls, one per resume point */
    BeamInstr **stub_addrs;   /* filled in by bc_attach: the address of each stub's call_bif word */
    unsigned char *attached;  /* set by bc_attach: callers in the module may call the function directly */
    const ErtsCodeMFA **mfa;  /* set by bc_attach: the function's own MFA, for errors raised in a directly called callee */
    Eterm atom;               /* the name as an atom, interned on the first question of bc_min_words */
} BcFunc;

/* How deep direct C calls between lowered functions nest before a call goes through the emulator again (which returns to
 * its loop, and with it the C stack, and whose own stack is the process's). */
#define BC_MAX_DEPTH 64

typedef struct {
    const char *module;
    unsigned natoms;  const char *const *atom_names;  Eterm *atoms;   /* BEAM atom index i is atoms[i] (0 is unused: nil) */
    unsigned nimports; const BcImport *imports;       Export **imp;  ErtsBifFunc *bif;   /* bif[i]: the C function if import i is a BIF */
    unsigned nfuns;    const BcFun *funs;         const ErlFunEntry **fe;   /* fe[i]: the loader's fun entry for FunT row i */
    unsigned ncatches; const BcCatch *catches;    Eterm *catch_tags;   /* catch_tags[i]: the catch tag of handler i, made by bc_attach */
    unsigned nlits;    const BcLit *lits;         Eterm *lit;   /* the literals, decoded by bc_attach into a literal area of their own */
    unsigned nlocals;  const BcLocal *locals;         ErtsCodePtr *loc;
    unsigned nfuncs;   BcFunc *funcs;   Eterm atom;   /* the module's name, as for BcFunc */
} BcModule;

/* generated: the table of all lowered modules, ending in NULL */
extern BcModule *const bc_modules[];

/* A frame: ns y registers and the continuation-pointer word. Returns the new stack top. */
static ERTS_INLINE Eterm *bc_allocate(Process *c_p, Eterm *reg, Eterm *E, Uint ns, Uint nh, Uint live)
{
    Uint need = ns + 1 + nh;
    if (ERTS_UNLIKELY((E - c_p->htop) < (need + S_RESERVED))) {
        c_p->stop = E;
        c_p->fcalls -= erts_garbage_collect_nobump(c_p, need, reg, live, c_p->fcalls);
        E = c_p->stop;
    }
    E -= ns + 1;
    *E = NIL;
    return E;
}

/* test_heap: nh words of heap */
static ERTS_INLINE Eterm *bc_test_heap(Process *c_p, Eterm *reg, Eterm *E, Uint nh, Uint live)
{
    if (ERTS_UNLIKELY((E - c_p->htop) < (nh + S_RESERVED))) {
        c_p->stop = E;
        c_p->fcalls -= erts_garbage_collect_nobump(c_p, nh, reg, live, c_p->fcalls);
        E = c_p->stop;
    }
    return E;
}

static ERTS_INLINE Eterm *bc_hp(Process *c_p, Uint n)
{
    Eterm *hp = c_p->htop;
    c_p->htop += n;
    return hp;
}

/* An exception leaves with a code pointer in E[0], as a function called from the emulator does: erts walks the stack from
 * there. In a frame E[0] is NIL (the slot is the callee's continuation pointer); the function's reserved stub stands in. */
#define BC_MARK(E, STUB) do { if ((E)[0] == NIL) (E)[0] = (STUB); } while (0)
#define BC_RAISE(R, STUB) do { c_p->freason = (R); c_p->current = NULL; BC_MARK(E, STUB); c_p->stop = E; return THE_NON_VALUE; } while (0)
static const ErtsCodeMFA bc_apply3_mfa = {am_erlang, am_apply, 3};
/* a failed apply/3: the error is erlang:apply/3's, with reg[0..2] = module, function, arguments (as fixed_apply left them) */
#define BC_APPLY_ERROR(STUB) do { c_p->current = &bc_apply3_mfa; BC_MARK(E, STUB); c_p->stop = E; return THE_NON_VALUE; } while (0)
#define BC_FAIL(STUB) do { c_p->current = NULL; BC_MARK(E, STUB); c_p->stop = E; return THE_NON_VALUE; } while (0)
/* a failed arithmetic or comparison BIF in a body: the error is the BIF's, with its arguments (as handle_error wants them) */
#define BC_BIF_ERROR(EP, A, B, STUB) do { reg[0] = (A); reg[1] = (B); BC_MARK(E, STUB); c_p->stop = E; c_p->current = &(EP)->info.mfa; return THE_NON_VALUE; } while (0)

#define BC_BIF_ERROR_ARGS(EP, STUB, N, ARGS) do { int i_; for (i_ = 0; i_ < (N); i_++) reg[i_] = (ARGS)[i_]; BC_MARK(E, STUB); c_p->stop = E; c_p->current = &(EP)->info.mfa; return THE_NON_VALUE; } while (0)

/* catch_end: x0 is the value, or THE_NON_VALUE with x1 the reason or the thrown value, x2 the stack trace, x3 the class. */
static ERTS_INLINE Eterm *bc_catch_end(Process *c_p, Eterm *reg, Eterm *E)
{
    if (is_non_value(reg[0])) {
        if (reg[3] == am_throw) {
            reg[0] = reg[1];
        } else {
            if (reg[3] == am_error) {
                c_p->stop = E;
                reg[1] = add_stacktrace(c_p, reg[1], reg[2]);
            }
            if ((E - c_p->htop) < (3 + S_RESERVED)) {
                c_p->stop = E;
                c_p->fcalls -= erts_garbage_collect_nobump(c_p, 3, reg + 1, 1, c_p->fcalls);
                E = c_p->stop;
            }
            reg[0] = TUPLE2(c_p->htop, am_EXIT, reg[1]);
            c_p->htop += 3;
        }
    }
    return E;
}

/* The pairs of a map instruction in key order, as the loader sorts those whose keys are all constants (a pair with a register key
 * comes alone). ops: n pairs of key, value, each a loader-tagged register or a term. */
static ERTS_INLINE Eterm bc_term(const Eterm *reg, const Eterm *E, Eterm t)
{
    switch (loader_tag(t)) {
    case LOADER_X_REG: return reg[loader_x_reg_index(t)];
    case LOADER_Y_REG: return E[loader_y_reg_index(t)];
    default: return t;
    }
}
static ERTS_INLINE void bc_sort_pairs(const Eterm *reg, const Eterm *E, Eterm *ops, int n)
{
    int i, j;
    for (i = 1; i < n; i++) {
        Eterm k = ops[2 * i], v = ops[2 * i + 1];
        Eterm kt = bc_term(reg, E, k);
        for (j = i - 1; j >= 0 && erts_cmp_flatmap_keys(bc_term(reg, E, ops[2 * j]), kt) > 0; j--) {
            ops[2 * j + 2] = ops[2 * j];
            ops[2 * j + 3] = ops[2 * j + 1];
        }
        ops[2 * j + 2] = k;
        ops[2 * j + 3] = v;
    }
}

/* Calls through the export table. A function whose first code word is call_bif (a BIF, or a function with lowered code attached) takes
 * its arguments in the x registers and returns its value, so it can be called from C as the emulator's call_bif does, without the
 * round trip through the emulator that a trap is. The C depth of such calls is kept in bc_tls_depth (the entry of a lowered function
 * reads it), so mutual recursion across modules is bounded too; when it is used up, or the reductions are, the call is a trap. */
extern BeamInstr bc_op_call_bif;
extern __thread int bc_tls_depth;
#define bc_native(A) (*(const BeamInstr *) (A) == bc_op_call_bif)

static ERTS_INLINE Eterm bc_native_call(Process *c_p, Eterm *reg, ErtsCodePtr a, int depth)
{
    ErlHeapFragment *live_hf_end = c_p->mbuf;
    const ErtsCodeMFA *mfa = erts_code_to_codemfa(a);
    int saved = bc_tls_depth;
    Eterm r;

    c_p->current = mfa;
    c_p->arity = 0;   /* as call_bif: a BIF that collects the calling process has no x registers to keep */
    bc_tls_depth = depth;
    r = ((ErtsBifFunc) ((const BeamInstr *) a)[1])(c_p, reg, a);
    bc_tls_depth = saved;
    if (ERTS_LIKELY(is_value(r)) && ERTS_UNLIKELY(ERTS_IS_GC_AFTER_BIF_DESIRED(c_p)))
        r = erts_gc_after_bif_call_lhf(c_p, live_hf_end, r, reg, mfa->arity);
    return r;
}

/* ---- binary matching (the instructions of the emulator's bs_instrs.tab, on the match context, an ErlSubBits) ---- */
#define BC_SB(CTX) ((ErlSubBits *) bitstring_val(CTX))

/* GC_TEST_PRESERVE: room for need words of heap, a term kept alive across a collection. Returns the stack top (the stack moves). */
static ERTS_INLINE Eterm *bc_gc_preserve(Process *c_p, Eterm *reg, Eterm *E, Uint need, Uint live, Eterm *term)
{
    if (ERTS_UNLIKELY((E - c_p->htop) < (need + S_RESERVED))) {
        c_p->stop = E;
        reg[live] = *term;
        c_p->fcalls -= erts_garbage_collect_nobump(c_p, need, reg, live + 1, c_p->fcalls);
        *term = reg[live];
        E = c_p->stop;
    }
    return E;
}

/* the flags of a matched field, from the literal list of the loader's translation (little, native, signed) */
static ERTS_INLINE Uint bc_match_flags(Eterm list)
{
    Uint flags = 0;
    while (is_list(list)) {
        Eterm *cons = list_val(list);
        if (CAR(cons) == am_little) flags |= BSF_LITTLE;
        else if (CAR(cons) == am_native) flags |= BSF_NATIVE;
        else if (CAR(cons) == am_signed) flags |= BSF_SIGNED;
        list = CDR(cons);
    }
#ifndef WORDS_BIGENDIAN
    if (flags & BSF_NATIVE) flags |= BSF_LITTLE;
#endif
    return flags;
}

/* BS_GET_FIELD_SIZE: Size (a term) times Unit, in bits; 0 when it is not a non-negative small or overflows */
static ERTS_INLINE int bc_field_bits(Eterm size, Uint unit, Uint *bits)
{
    Sint s;
    if (!is_small(size))
        return 0;
    s = signed_val(size);
    if (s < 0)
        return 0;
    return !__builtin_mul_overflow((Uint) s, unit, bits);
}

/* bs_start_match3/4: a binary or a match context to match on. 0 when it is neither; else the context in *dst. May collect. */
static ERTS_INLINE int bc_start_match(Process *c_p, Eterm *reg, Eterm **Ep, Uint live, Eterm src, Eterm *dst)
{
    Eterm header;
    ErlSubBits *sb;
    int reuse = 0;

    if (!is_boxed(src))
        return 0;
    header = *boxed_val(src);
    if (!is_bitstring_header(header))
        return 0;
    if (header == HEADER_SUB_BITS) {
        sb = (ErlSubBits *) bitstring_val(src);
        reuse = erl_sub_bits_is_match_context(sb);
    }
    if (!reuse) {
        *Ep = bc_gc_preserve(c_p, reg, *Ep, ERL_SUB_BITS_SIZE, live, &src);
        c_p->stop = *Ep;
        sb = erts_bs_start_match_3(c_p, src);
        src = make_bitstring(sb);
    }
    *dst = src;
    return 1;
}

/* a sub bitstring of the match context's binary, from bit start, size bits; heap space already reserved */
static ERTS_INLINE Eterm bc_sub_bits(Process *c_p, ErlSubBits *sb, Uint start, Uint size)
{
    Eterm *htop = c_p->htop;
    Eterm bin = erts_build_sub_bitstring(&htop, sb->orig & TAG_PTR_MASK__, (BinRef *) boxed_val(sb->orig),
                                         erl_sub_bits_get_base(sb), start, size);
    c_p->htop = htop;
    return bin;
}

/* the next size (at most 64) bits as a number, without moving the position */
static ERTS_INLINE Uint bc_peek_bits(const ErlSubBits *sb, Uint size)
{
    const byte *p = erl_sub_bits_get_base(sb);
    Uint v = 0, i;
    for (i = 0; i < size; i++) {
        Uint at = sb->start + i;
        v = (v << 1) | ((p[at >> 3] >> (7 - (at & 7))) & 1);
    }
    return v;
}

static ERTS_INLINE Eterm bc_get_utf8(ErlSubBits *sb)
{
    Eterm result;
    if (sb->end - sb->start < 8)
        return THE_NON_VALUE;
    if (BIT_OFFSET(sb->start) != 0) {
        result = erts_bs_get_utf8(sb);
    } else {
        byte b = *(erl_sub_bits_get_base(sb) + BYTE_OFFSET(sb->start));
        if (b < 128) {
            result = make_small(b);
            sb->start += 8;
        } else {
            result = erts_bs_get_utf8(sb);
        }
    }
    return result;
}

/* ---- select_val on many atoms: the atoms' terms sorted, each with the index of its pair ---- */
typedef struct { Eterm key; int tgt; } BcSel;
static ERTS_INLINE void bc_sel_build(BcSel *sel, const Eterm *keys, int n)
{
    int i, j;
    for (i = 0; i < n; i++) {
        BcSel x = {keys[i], i};
        for (j = i; j > 0 && sel[j - 1].key > x.key; j--) sel[j] = sel[j - 1];
        sel[j] = x;
    }
}
static ERTS_INLINE int bc_sel_find(const BcSel *sel, int n, Eterm v)
{
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if (sel[mid].key == v) return sel[mid].tgt;
        if (sel[mid].key < v) lo = mid + 1; else hi = mid - 1;
    }
    return -1;
}

/* ---- bs_create_bin: the segments are described once, statically; the operands are resolved here, after any garbage collection ---- */
enum { BC_O_X, BC_O_Y, BC_O_LIT, BC_O_IMM, BC_O_ATOM };
#define BC_OPND(KIND, N) ((((Uint) (Sint) (N)) << 3) | (KIND))
typedef struct {
    BeamInstr p[5];       /* what erts_prepare_bs_construct_fail_info reads: [0] the BSC_ type, [1] the unit, [2] segment << 3 */
    Uint src, size;       /* BC_OPND codes: the source and the size operand */
    Sint flags_lit;       /* the literal that holds the flags list, or -1 */
    Uint fixed;           /* the size in bits (bytes for a string) of a fixed-size segment */
    const byte *str;      /* the bytes of a string segment */
} BcSeg;
int bc_create_bin(Process *c_p, Eterm *reg, Eterm **Ep, Uint alloc, Uint live, int n, const BcSeg *seg, const Eterm *lit, const Eterm *atoms, Eterm *dst);

static ERTS_INLINE Eterm bc_dispatch_addr(Export *ep) { return (Eterm) ep->dispatch.addresses[erts_active_code_ix()]; }

#endif
