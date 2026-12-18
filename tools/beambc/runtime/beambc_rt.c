/* beambc runtime glue: attaching lowered functions to loaded modules (erts_debug:beambc_attach/1). Scratch-free: this is
 * the runtime of docs/notes/beam-pathb.md; it is compiled into erts with the patch next to it (otp-29.2.patch). */
#include "beambc_rt.h"
#include "external.h"
#include "beam_catches.h"
#include "erl_message.h"

#define BC_STUB_WORDS 5   /* [mfa x3] [call_bif] [function pointer] */

/* for gdb: the top of the process's stack, word by word */
void bc_dump(void)
{
    Process *p = erts_get_scheduler_data()->current_process;
    Eterm *e;
    int n = 0;
    for (e = p->stop; e < STACK_START(p) && n < 60; e++, n++) {
        const char *k = is_catch(*e) ? "catch" : is_CP(*e) ? "CP" : is_nil(*e) ? "nil" : "term";
        erts_fprintf(stderr, "%3d %p %016lx %s\n", n, (void *) e, (unsigned long) *e, k);
    }
}

BeamInstr bc_op_call_bif;
__thread int bc_tls_depth;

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

/* The module's literals again, from the external term format kept in the generated code, into a literal area of our own (the
 * loader's is not indexed by literal number once the code is loaded). The terms are literal-tagged as the loader's are, so the
 * garbage collector leaves them where they are. The area is not released: a module with lowered code is not purged. */
static void bc_literals(BcModule *m)
{
    unsigned i;
    Uint total = 0;
    ErlHeapFragment **frags;
    ErtsLiteralArea *area;
    Eterm *ptr;
    ErlOffHeap oh;

    if (m->nlits == 0)
        return;
    frags = erts_alloc(ERTS_ALC_T_TMP, m->nlits * sizeof(*frags));
    for (i = 0; i < m->nlits; i++) {
        const byte *p = m->lits[i].data;
        Sint sz = erts_decode_ext_size(p, m->lits[i].size);
        ErtsHeapFactory factory;

        frags[i] = NULL;
        if (sz > 0) {
            ErlHeapFragment *bp = (ErlHeapFragment *) ERTS_HEAP_ALLOC(ERTS_ALC_T_PREPARED_CODE, ERTS_HEAP_FRAG_SIZE(sz));
            ERTS_INIT_HEAP_FRAG(bp, sz, sz);
            erts_factory_heap_frag_init(&factory, bp);
            factory.alloc_type = ERTS_ALC_T_PREPARED_CODE;
            m->lit[i] = erts_decode_ext(&factory, &p, 0);
            erts_factory_close(&factory);
            total += erts_used_frag_sz(factory.heap_frags);
            frags[i] = factory.heap_frags;
        } else {
            erts_factory_dummy_init(&factory);
            m->lit[i] = erts_decode_ext(&factory, &p, 0);
        }
    }
    area = erts_alloc(ERTS_ALC_T_LITERAL, ERTS_LITERAL_AREA_ALLOC_SIZE(total));
    ptr = &area->start[0];
    area->end = ptr + total;
    ERTS_INIT_OFF_HEAP(&oh);
    for (i = 0; i < m->nlits; i++) {
        ErlHeapFragment *bp = frags[i];
        if (!bp)
            continue;
        erts_move_multi_frags(&ptr, &oh, bp, &m->lit[i], 1, 1);
        while (bp != NULL) {
            ErlHeapFragment *next = bp->next;
            erts_cleanup_offheap(&bp->off_heap);
            ERTS_HEAP_FREE(ERTS_ALC_T_PREPARED_CODE, (void *) bp, ERTS_HEAP_FRAG_SIZE(bp->size));
            bp = next;
        }
    }
    area->off_heap = oh.first;
    erts_free(ERTS_ALC_T_TMP, frags);
}

/* The words a function needs in the loaded code for its lowered form: the entry (two words) and 5 for each stub; 0 when the
 * function has no lowered code. Asked by the loader (emu_load.c, predicates.tab) before the module's atoms exist. */
Uint bc_min_words(Eterm mod, Eterm fun, Uint arity)
{
    BcModule *const *mp;

    if (bc_modules[0] == NULL)
        return 0;
    for (mp = bc_modules; *mp; mp++) {
        BcModule *m = *mp;
        unsigned i, k;

        if (m->atom == 0)
            m->atom = bc_atom(m->module);
        if (m->atom != mod)
            continue;
        for (i = 0; i < m->nfuncs; i++) {
            BcFunc *f = &m->funcs[i];
            Uint n = 0;

            if (f->arity != arity)
                continue;
            if (f->atom == 0)
                f->atom = bc_atom(f->name);
            if (f->atom != fun)
                continue;
            for (k = 0; k < f->nstubs; k++)
                if (f->stub_fns[k])
                    n++;
            return 2 + BC_STUB_WORDS * n;
        }
    }
    return 0;
}

/* erts_debug:beambc_attach(Module) -> {Attached, Skipped} | undefined (no lowered code for it) */
BIF_RETTYPE erts_debug_beambc_attach_1(BIF_ALIST_1)
{
    BcModule *const *mp;
    BcModule *m = NULL;
    const BeamCodeHeader *h;
    Module *modp;
    unsigned i, k, attached = 0, skipped = 0;
    unsigned range_lo = 0, range_hi = (unsigned) -1;
    Eterm modatom;
    Eterm *hp;

    bc_op_call_bif = BeamOpCodeAddr(op_call_bif_W);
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
    /* catch tags are rows of the catch table, which only the loader's staging may write: take the permission first, before
     * anything is patched (the BIF starts over if it has to wait) */
    if (m->ncatches && !erts_try_seize_code_load_permission(BIF_P))
        ERTS_BIF_YIELD1(BIF_TRAP_EXPORT(BIF_erts_debug_beambc_attach_1), BIF_P, BIF_ARG_1);

    for (i = 1; i <= m->natoms; i++)
        m->atoms[i] = bc_atom(m->atom_names[i - 1]);
    bc_literals(m);
    for (i = 0; i < m->nfuns; i++)
        m->fe[i] = erts_fun_entry_put(BIF_ARG_1, m->funs[i].old_uniq, i, h->md5_ptr, m->funs[i].index, m->funs[i].arity);
    for (i = 0; i < m->nimports; i++) {
        m->imp[i] = erts_export_put(bc_atom(m->imports[i].module), bc_atom(m->imports[i].function), m->imports[i].arity);
        m->bif[i] = m->imp[i]->bif_number >= 0 ? bif_table[m->imp[i]->bif_number].impl : NULL;
    }
    for (i = 0; i < m->nlocals; i++) {
        int ix;
        const ErtsCodeInfo *ci = bc_find(h, bc_atom(m->locals[i].function), m->locals[i].arity, &ix);
        m->loc[i] = ci ? erts_codeinfo_to_code(ci) : NULL;
    }

    /* BEAMBC_RANGE=lo-hi: attach only the functions lo..hi-1 of each module (in the order of the generated table), to find the
     * one that misbehaves. */
    {
        const char *r = getenv("BEAMBC_RANGE");
        if (r) { range_lo = (unsigned) strtoul(r, (char **) &r, 10); if (*r == '-') range_hi = (unsigned) strtoul(r + 1, NULL, 10); }
    }
    for (i = 0; i < m->nfuncs; i++) {
        BcFunc *f = &m->funcs[i];
        int ix;

        if (i < range_lo || i >= range_hi) { skipped++; continue; }
        const ErtsCodeInfo *ci = bc_find(h, bc_atom(f->name), f->arity, &ix);
        BeamInstr *code, *end, *s;

        if (!ci) { skipped++; continue; }
        code = (BeamInstr *) erts_codeinfo_to_code(ci);
        end = (BeamInstr *) h->functions[ix + 1];
        /* A function the loader has made a BIF (lists:reverse/2, keyfind/3...: the Erlang body is a nif_error stub) or the
         * module has made a NIF, or one already attached, is not ours to take over. */
        if (code[0] == BeamOpCodeAddr(op_call_bif_W) || code[0] == BeamOpCodeAddr(op_call_nif_WWW)) { skipped++; continue; }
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
    if (m->ncatches) {
        erts_start_staging_code_ix(0);
        for (i = 0; i < m->ncatches; i++) {
            BcFunc *f = &m->funcs[m->catches[i].func];
            BeamInstr *stub = f->stub_addrs[m->catches[i].stub];
            m->catch_tags[i] = stub ? make_catch(beam_catches_cons((ErtsCodePtr) stub, BEAM_CATCHES_NIL, NULL)) : NIL;
        }
        erts_end_staging_code_ix();
        erts_commit_staging_code_ix();
        erts_release_code_load_permission();
    }
    hp = HAlloc(BIF_P, 3);
    return TUPLE2(hp, make_small(attached), make_small(skipped));
}
