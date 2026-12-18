/* beambc runtime glue: attaching lowered functions to loaded modules (erts_debug:beambc_attach/1). Scratch-free: this is
 * the runtime of docs/notes/beam-pathb.md; it is compiled into erts with the patch next to it (otp-29.2.patch). */
#include "beambc_rt.h"
#include "external.h"
#include "big.h"
#include "erl_binary.h"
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


/* ---- bs_create_bin, after the emulator's i_bs_create_bin (bs_instrs.tab) ---- */
static Eterm bc_opnd(Uint o, const Eterm *reg, const Eterm *E, const Eterm *lit, const Eterm *atoms)
{
    Uint n = o >> 3;
    switch (o & 7) {
    case BC_O_X: return reg[n];
    case BC_O_Y: return E[n];
    case BC_O_LIT: return lit[n];
    case BC_O_IMM: return make_small((Sint) o >> 3);
    default: return n == 0 ? NIL : atoms[n];
    }
}

static Uint bc_seg_flags(Eterm list)
{
    Uint flags = 0;
    while (is_list(list)) {
        Eterm *cons = list_val(list);
        if (CAR(cons) == am_little) flags |= BSF_LITTLE;
        else if (CAR(cons) == am_native) flags |= BSF_NATIVE;
        list = CDR(cons);
    }
#ifndef WORDS_BIGENDIAN
    if (flags & BSF_NATIVE) flags |= BSF_LITTLE;
#endif
    return flags & (BSF_LITTLE | BSF_NATIVE);
}

#define BC_FAIL_INFO(P, REASON, TYPE, VALUE) do { erts_prepare_bs_construct_fail_info(c_p, (P), (REASON), (TYPE), (VALUE)); goto fail; } while (0)

int bc_create_bin(Process *c_p, Eterm *reg, Eterm **Ep, Uint alloc, Uint live, int n, const BcSeg *seg, const Eterm *lit, const Eterm *atoms, Eterm *dst)
{
    ErlBitsState *EBS = ERL_BITS_EBS_FROM_REG(reg);
    Eterm *E = *Ep;
    Uint num_bits = 0;
    Eterm new_binary;
    int first = 0, k;

#define SRC(S) bc_opnd((S)->src, reg, E, lit, atoms)
#define SIZE(S) bc_opnd((S)->size, reg, E, lit, atoms)
    for (k = 0; k < n; k++) {
        const BcSeg *s = &seg[k];
        Eterm Src, Size;
        switch (s->p[0]) {
        case BSC_APPEND:
        case BSC_PRIVATE_APPEND:
            break;
        case BSC_BINARY_ALL:
            Src = SRC(s);
            if (is_not_bitstring(Src)) BC_FAIL_INFO(s->p, BADARG, am_type, Src);
            num_bits += bitstring_size(Src);
            break;
        case BSC_BINARY_FIXED_SIZE:
        case BSC_FLOAT_FIXED_SIZE:
        case BSC_INTEGER_FIXED_SIZE:
            num_bits += s->fixed;
            break;
        case BSC_STRING:
            num_bits += s->fixed * 8;
            break;
        case BSC_BINARY:
        case BSC_FLOAT:
        case BSC_INTEGER:
            Size = SIZE(s);
            if (is_small(Size)) {
                Sint signed_size = signed_val(Size);
                Uint size;
                if (signed_size < 0) BC_FAIL_INFO(s->p, BADARG, am_size, Size);
                if (__builtin_mul_overflow((Uint) signed_size, s->p[1], &size))
                    BC_FAIL_INFO(s->p, SYSTEM_LIMIT, am_size, Size);
                if (size >> (sizeof(Uint) * 8 - 1) != 0) BC_FAIL_INFO(s->p, SYSTEM_LIMIT, am_size, Size);
                num_bits += size;
            } else if (is_big(Size) && !big_sign(Size)) {
                BC_FAIL_INFO(s->p, SYSTEM_LIMIT, am_size, Size);
            } else {
                BC_FAIL_INFO(s->p, BADARG, am_size, Size);
            }
            break;
        case BSC_UTF8:
            Src = SRC(s);
            num_bits += (Src < make_small(0x80UL) ? 1 : Src < make_small(0x800UL) ? 2 : Src < make_small(0x10000UL) ? 3 : 4) * 8;
            break;
        case BSC_UTF16:
            Src = SRC(s);
            num_bits += (Src >= make_small(0x10000UL) ? 4 : 2) * 8;
            break;
        case BSC_UTF32:
            Src = SRC(s);
            if (is_not_small(Src) || Src > make_small(0x10FFFFUL) ||
                (make_small(0xD800UL) <= Src && Src <= make_small(0xDFFFUL)))
                BC_FAIL_INFO(s->p, BADARG, am_type, Src);
            num_bits += 32;
            break;
        default:
            goto fail;
        }
    }

    if (seg[0].p[0] == BSC_APPEND) {
        Eterm Src = SRC(&seg[0]);
        c_p->stop = E;
        reg[live] = Src;
        new_binary = erts_bs_append_checked(c_p, reg, live, num_bits, alloc, seg[0].p[1]);
        E = c_p->stop;
        if (is_non_value(new_binary))
            BC_FAIL_INFO(seg[0].p, c_p->freason, c_p->fvalue, reg[live]);
        first = 1;
    } else if (seg[0].p[0] == BSC_PRIVATE_APPEND) {
        Eterm Src;
        E = bc_test_heap(c_p, reg, E, alloc, live);
        Src = SRC(&seg[0]);
        new_binary = erts_bs_private_append_checked(EBS, c_p, Src, num_bits);
        if (is_non_value(new_binary))
            BC_FAIL_INFO(seg[0].p, c_p->freason, c_p->fvalue, Src);
        first = 1;
    } else {
        if (num_bits <= ERL_ONHEAP_BITS_LIMIT) alloc += heap_bits_size(num_bits);
        else alloc += ERL_REFC_BITS_SIZE;
        EBS->erts_bin_offset = 0;
        if (num_bits <= ERL_ONHEAP_BITS_LIMIT) {
            ErlHeapBits *hb;
            E = bc_test_heap(c_p, reg, E, alloc, live);
            hb = (ErlHeapBits *) c_p->htop;
            c_p->htop += heap_bits_size(num_bits);
            hb->thing_word = header_heap_bits(num_bits);
            hb->size = num_bits;
            EBS->erts_current_bin = (byte *) hb->data;
            new_binary = make_bitstring(hb);
        } else {
            Binary *bptr;
            Uint need = alloc + ERL_REFC_BITS_SIZE;
            if ((E - c_p->htop < (need + S_RESERVED)) ||
                (MSO(c_p).overhead + NBYTES(num_bits) / sizeof(Eterm) >= c_p->bin_vheap_sz)) {
                c_p->stop = E;
                c_p->fcalls -= erts_garbage_collect_nobump(c_p, need, reg, live, c_p->fcalls);
                E = c_p->stop;
            }
            bptr = erts_bin_nrml_alloc(NBYTES(num_bits));
            EBS->erts_current_bin = (byte *) bptr->orig_bytes;
            new_binary = erts_wrap_refc_bitstring(&MSO(c_p).first, &MSO(c_p).overhead, &c_p->htop,
                                                  bptr, EBS->erts_current_bin, 0, num_bits);
        }
    }

    for (k = first; k < n; k++) {
        const BcSeg *s = &seg[k];
        Eterm Src, Size;
        Uint flags = s->flags_lit >= 0 ? bc_seg_flags(lit[s->flags_lit]) : 0;
        Sint size;

        if (s->p[0] == BSC_STRING) {
            erts_bs_put_string(EBS, (byte *) s->str, s->fixed);
            continue;
        }
        Src = SRC(s);
        switch (s->p[0]) {
        case BSC_BINARY_ALL:
            if (!erts_bs_put_binary_all(EBS, c_p, Src, s->p[1])) BC_FAIL_INFO(s->p, BADARG, am_unit, Src);
            break;
        case BSC_BINARY:
            Size = SIZE(s);
            size = signed_val(Size) * s->p[1];
            if (!erts_bs_put_binary(EBS, c_p, Src, size)) {
                BC_FAIL_INFO(s->p, BADARG, is_bitstring(Src) ? am_short : am_type, Src);
            }
            break;
        case BSC_BINARY_FIXED_SIZE:
            if (!erts_bs_put_binary(EBS, c_p, Src, s->fixed)) {
                BC_FAIL_INFO(s->p, BADARG, is_bitstring(Src) ? am_short : am_type, Src);
            }
            break;
        case BSC_FLOAT:
            Size = SIZE(s);
            size = signed_val(Size) * s->p[1];
            Src = erts_bs_put_float(EBS, c_p, Src, size, flags);
            if (is_value(Src)) BC_FAIL_INFO(s->p, BADARG, c_p->fvalue, Src);
            break;
        case BSC_FLOAT_FIXED_SIZE:
            Src = erts_bs_put_float(EBS, c_p, Src, s->fixed, flags);
            if (is_value(Src)) BC_FAIL_INFO(s->p, BADARG, c_p->fvalue, Src);
            break;
        case BSC_INTEGER:
            Size = SIZE(s);
            size = signed_val(Size) * s->p[1];
            if (!((flags & BSF_LITTLE) ? erts_bs_put_integer_le(EBS, Src, size) : erts_bs_put_integer_be(EBS, Src, size)))
                BC_FAIL_INFO(s->p, BADARG, am_type, Src);
            break;
        case BSC_INTEGER_FIXED_SIZE:
        case BSC_UTF32:
            if (!((flags & BSF_LITTLE) ? erts_bs_put_integer_le(EBS, Src, s->fixed) : erts_bs_put_integer_be(EBS, Src, s->fixed)))
                BC_FAIL_INFO(s->p, BADARG, am_type, Src);
            break;
        case BSC_UTF8:
            if (!erts_bs_put_utf8(EBS, Src)) BC_FAIL_INFO(s->p, BADARG, am_type, Src);
            break;
        case BSC_UTF16:
            if (!erts_bs_put_utf16(EBS, Src, flags)) BC_FAIL_INFO(s->p, BADARG, am_type, Src);
            break;
        default:
            goto fail;
        }
    }
    *Ep = E;
    *dst = new_binary;
    return 1;
fail:
    *Ep = E;
    return 0;
#undef SRC
#undef SIZE
}
