/* M0 spike for docs/notes/beam-pathb.md: native functions entered from the
 * non-JIT emulator through the call_bif protocol, patched over loaded Erlang
 * functions.  Scratch code, not for the repository. */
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
#include "beam_code.h"
#include "beam_common.h"
#include "beam_load.h"
#include "erl_bif_unique.h"

static ErtsCodePtr code_other, code_churn, code_crash;
static BeamInstr *stub_spin, *stub_call, *stub_callgc, *stub_callerr;

typedef Eterm (*NativeFn)(Process*, Eterm*, ErtsCodePtr);

/* fib in plain C, with reductions charged as the emulator would (one per call). */
static Sint fib_c(Sint n, Sint *calls) {
    (*calls)++;
    return n < 2 ? n : fib_c(n-1, calls) + fib_c(n-2, calls);
}
static Eterm n_fib(Process *c_p, Eterm *reg, ErtsCodePtr I) {
    Sint calls = 0, n;
    if (!is_small(reg[0])) { c_p->freason = BADARG; return THE_NON_VALUE; }
    n = signed_val(reg[0]);
    Sint r = fib_c(n, &calls);
    c_p->fcalls -= calls;           /* charge reductions; no yield here (spike) */
    return make_small(r);
}

/* raise from native code */
static Eterm n_boom(Process *c_p, Eterm *reg, ErtsCodePtr I) {
    c_p->freason = BADARG;
    return THE_NON_VALUE;
}

/* tail call into an emulated function */
static Eterm n_tail(Process *c_p, Eterm *reg, ErtsCodePtr I) {
    c_p->i = code_other;
    c_p->arity = 1;
    c_p->freason = TRAP;
    return THE_NON_VALUE;
}

/* frame of 2 words: [CP/NIL][y0]; call target with return into a stub inside this function */
static Eterm call_with_frame(Process *c_p, Eterm *reg, ErtsCodePtr target,
                             BeamInstr *stub) {
    Eterm *E;
    if (c_p->stop - c_p->htop < 2 + 1) {
        erts_garbage_collect(c_p, 3, reg, 1);
    }
    E = c_p->stop - 2;
    E[1] = reg[0];
    E[0] = (BeamInstr) stub;         /* return address: the stub's call_bif word */
    c_p->stop = E;
    c_p->i = target;
    c_p->arity = 1;
    c_p->freason = TRAP;
    return THE_NON_VALUE;
}
static Eterm n_call(Process *c_p, Eterm *reg, ErtsCodePtr I)    { return call_with_frame(c_p, reg, code_other, stub_call); }
static Eterm n_callgc(Process *c_p, Eterm *reg, ErtsCodePtr I)  { return call_with_frame(c_p, reg, code_churn, stub_callgc); }
static Eterm n_callerr(Process *c_p, Eterm *reg, ErtsCodePtr I) { return call_with_frame(c_p, reg, code_crash, stub_callerr); }

/* a native loop that charges one reduction per iteration and yields through a resume stub */
static Eterm spin_run(Process *c_p, Eterm *reg, Sint n) {
    while (n > 0) {
        if (c_p->fcalls <= 0) {
            reg[0] = make_small(n);
            c_p->i = (ErtsCodePtr) stub_spin;
            c_p->arity = 1;
            c_p->freason = TRAP;
            return THE_NON_VALUE;
        }
        c_p->fcalls--; n--;
    }
    return am_ok;
}
static Eterm n_spin(Process *c_p, Eterm *reg, ErtsCodePtr I) { return spin_run(c_p, reg, signed_val(reg[0])); }
static Eterm r_spin(Process *c_p, Eterm *reg, ErtsCodePtr I) { return spin_run(c_p, reg, signed_val(reg[0])); }

/* resumes: x0 = result of the callee; y0 = the saved argument */
static Eterm pop_frame(Process *c_p, Eterm *y0) {
    Eterm *E = c_p->stop;
    *y0 = E[1];
    c_p->stop = E + 2;               /* deallocate: *E is now the caller's CP */
    return NIL;
}
static Eterm r_call(Process *c_p, Eterm *reg, ErtsCodePtr I) {
    Eterm y0; pop_frame(c_p, &y0);
    return make_small(signed_val(reg[0]) + signed_val(y0));   /* other(X) + X */
}
static Eterm r_callgc(Process *c_p, Eterm *reg, ErtsCodePtr I) {
    Eterm y0; Sint n = 0; pop_frame(c_p, &y0);
    while (is_list(y0)) { n++; y0 = CDR(list_val(y0)); }       /* walks the saved list after GCs */
    return make_small(n);
}
static Eterm r_callerr(Process *c_p, Eterm *reg, ErtsCodePtr I) {
    return reg[0];
}

static const struct { const char *name; NativeFn fn; } natives[] = {
    {"fib", n_fib}, {"boom", n_boom}, {"tail", n_tail},
    {"call", n_call}, {"spin", n_spin}, {"callgc", n_callgc}, {"callerr", n_callerr},
};

static const ErtsCodeInfo *find(const BeamCodeHeader *h, Eterm f, int arity, int *ix) {
    int i;
    for (i = 0; i < (int) h->num_functions; i++)
        if (h->functions[i]->mfa.function == f && (int) h->functions[i]->mfa.arity == arity) {
            *ix = i; return h->functions[i];
        }
    return NULL;
}

static BeamInstr *make_stub(const BeamCodeHeader *h, int ix, NativeFn fn) {
    /* put [mfa x3][call_bif][fnptr] in the dead body of function ix; return stub base (mfa) */
    const ErtsCodeInfo *ci = h->functions[ix];
    BeamInstr *code = (BeamInstr *) erts_codeinfo_to_code(ci);
    BeamInstr *end = (BeamInstr *) h->functions[ix+1];
    if (end - code < 9) return NULL;
    BeamInstr *s = code + 4;
    s[0] = (BeamInstr) ci->mfa.module; s[1] = (BeamInstr) ci->mfa.function; s[2] = ci->mfa.arity;
    s[3] = BeamOpCodeAddr(op_call_bif_W);
    s[4] = (BeamInstr) fn;
    return s + 3;                      /* the return address: the call_bif word, mfa at I[-3..-1] */
}

/* erts_debug:beambc_patch(Mod, Fun, Arity) -> ok | {error, Why} */
BIF_RETTYPE erts_debug_beambc_patch_3(BIF_ALIST_3)
{
    Module *modp = erts_get_module(BIF_ARG_1, erts_active_code_ix());
    const BeamCodeHeader *h;
    const ErtsCodeInfo *ci; int ix, k; NativeFn fn = NULL;
    if (!modp || !(h = modp->curr.code_hdr) || is_not_atom(BIF_ARG_2) || is_not_small(BIF_ARG_3))
        BIF_ERROR(BIF_P, BADARG);
    ci = find(h, BIF_ARG_2, (int) signed_val(BIF_ARG_3), &ix);
    if (!ci) return am_undefined;
    for (k = 0; k < (int)(sizeof natives/sizeof natives[0]); k++)
        if (erts_atom_put((byte*) natives[k].name, sys_strlen(natives[k].name),
                          ERTS_ATOM_ENC_LATIN1, 1) == BIF_ARG_2) fn = natives[k].fn;
    if (!fn) return am_badarg;

    /* locate helper targets once */
    {
        int j; const ErtsCodeInfo *c;
        if ((c = find(h, erts_atom_put((byte*)"other", 5, ERTS_ATOM_ENC_LATIN1, 1), 1, &j))) code_other = erts_codeinfo_to_code(c);
        if ((c = find(h, erts_atom_put((byte*)"churn", 5, ERTS_ATOM_ENC_LATIN1, 1), 1, &j))) code_churn = erts_codeinfo_to_code(c);
        if ((c = find(h, erts_atom_put((byte*)"crash", 5, ERTS_ATOM_ENC_LATIN1, 1), 1, &j))) code_crash = erts_codeinfo_to_code(c);
    }
    if (fn == n_spin) {
        stub_spin = make_stub(h, ix, r_spin);
        if (!stub_spin) return am_error;
    }
    if (fn == n_call || fn == n_callgc || fn == n_callerr) {
        NativeFn rfn = fn == n_call ? r_call : fn == n_callgc ? r_callgc : r_callerr;
        BeamInstr *s = make_stub(h, ix, rfn);
        if (!s) return am_error;       /* body too small for a resume stub */
        if (fn == n_call) stub_call = s; else if (fn == n_callgc) stub_callgc = s; else stub_callerr = s;
    }
    {
        BeamInstr *code = (BeamInstr *) erts_codeinfo_to_code(ci);
        code[1] = (BeamInstr) fn;           /* function pointer first, then the opcode */
        code[0] = BeamOpCodeAddr(op_call_bif_W);
    }
    return am_ok;
}

/* erts_debug:beambc_sizes(Mod) -> [{F, A, WordsOfCode}] */
BIF_RETTYPE erts_debug_beambc_sizes_1(BIF_ALIST_1)
{
    Module *modp = erts_get_module(BIF_ARG_1, erts_active_code_ix());
    const BeamCodeHeader *h; Uint n; Eterm *hp, res = NIL; int i;
    if (!modp || !(h = modp->curr.code_hdr)) BIF_ERROR(BIF_P, BADARG);
    n = h->num_functions;
    hp = HAlloc(BIF_P, n * 6);
    for (i = (int) n - 1; i >= 0; i--) {
        Uint w = (BeamInstr *) h->functions[i+1] - (BeamInstr *) erts_codeinfo_to_code(h->functions[i]);
        Eterm t = TUPLE3(hp, h->functions[i]->mfa.function, make_small(h->functions[i]->mfa.arity), make_small(w));
        hp += 4;
        res = CONS(hp, t, res); hp += 2;
    }
    return res;
}
