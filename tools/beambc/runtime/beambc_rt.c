/* beambc runtime glue: attaching lowered functions to loaded modules (erts_debug:beambc_attach/1). Scratch-free: this is
 * the runtime of docs/notes/beam-pathb.md; it is compiled into erts with the patch next to it (otp-29.2.patch). */
#include "beambc_rt.h"

#define BC_STUB_WORDS 5   /* [mfa x3] [call_bif] [function pointer] */

static const ErtsCodeInfo *bc_find(const BeamCodeHeader *h, Eterm f, unsigned arity, int *ix)
{
    int i;
    for (i = 0; i < (int) h->num_functions; i++)
        if (h->functions[i]->mfa.function == f && h->functions[i]->mfa.arity == arity) {
            *ix = i;
            return h->functions[i];
        }
    return NULL;
}

static Eterm bc_atom(const char *s)
{
    return erts_atom_put((const byte *) s, sys_strlen(s), ERTS_ATOM_ENC_UTF8, 1);
}

/* erts_debug:beambc_attach(Module) -> {Attached, Skipped} | undefined (no lowered code for it) */
BIF_RETTYPE erts_debug_beambc_attach_1(BIF_ALIST_1)
{
    BcModule *const *mp;
    BcModule *m = NULL;
    const BeamCodeHeader *h;
    Module *modp;
    unsigned i, k, attached = 0, skipped = 0;
    Eterm modatom;
    Eterm *hp;

    if (is_not_atom(BIF_ARG_1))
        BIF_ERROR(BIF_P, BADARG);
    for (mp = bc_modules; *mp; mp++)
        if (bc_atom((*mp)->module) == BIF_ARG_1) { m = *mp; break; }
    if (!m)
        return am_undefined;
    modp = erts_get_module(BIF_ARG_1, erts_active_code_ix());
    if (!modp || !(h = modp->curr.code_hdr))
        BIF_ERROR(BIF_P, BADARG);
    modatom = BIF_ARG_1;

    for (i = 1; i <= m->natoms; i++)
        m->atoms[i] = bc_atom(m->atom_names[i - 1]);
    for (i = 0; i < m->nimports; i++) {
        m->imp[i] = erts_export_put(bc_atom(m->imports[i].module), bc_atom(m->imports[i].function), m->imports[i].arity);
        m->bif[i] = m->imp[i]->bif_number >= 0 ? bif_table[m->imp[i]->bif_number].impl : NULL;
    }
    for (i = 0; i < m->nlocals; i++) {
        int ix;
        const ErtsCodeInfo *ci = bc_find(h, bc_atom(m->locals[i].function), m->locals[i].arity, &ix);
        m->loc[i] = ci ? erts_codeinfo_to_code(ci) : NULL;
    }

    for (i = 0; i < m->nfuncs; i++) {
        BcFunc *f = &m->funcs[i];
        int ix;
        const ErtsCodeInfo *ci = bc_find(h, bc_atom(f->name), f->arity, &ix);
        BeamInstr *code, *end, *s;

        if (!ci) { skipped++; continue; }
        code = (BeamInstr *) erts_codeinfo_to_code(ci);
        end = (BeamInstr *) h->functions[ix + 1];
        {
            Uint n = 0;
            for (k = 0; k < f->nstubs; k++)
                if (f->stub_fns[k]) n++;
            if ((Uint) (end - code) < 2 + BC_STUB_WORDS * n) { skipped++; continue; }
        }
        s = code + 2;
        for (k = 0; k < f->nstubs; k++) {
            if (!f->stub_fns[k]) { f->stub_addrs[k] = NULL; continue; }
            s[0] = (BeamInstr) ci->mfa.module;
            s[1] = (BeamInstr) ci->mfa.function;
            s[2] = ci->mfa.arity;
            s[3] = BeamOpCodeAddr(op_call_bif_W);
            s[4] = (BeamInstr) f->stub_fns[k];
            f->stub_addrs[k] = s + 3;
            s += BC_STUB_WORDS;
        }
        code[1] = (BeamInstr) f->entry;
        code[0] = BeamOpCodeAddr(op_call_bif_W);
        *f->mfa = &ci->mfa;
        *f->attached = 1;
        attached++;
    }
    (void) modatom;
    hp = HAlloc(BIF_P, 3);
    return TUPLE2(hp, make_small(attached), make_small(skipped));
}
