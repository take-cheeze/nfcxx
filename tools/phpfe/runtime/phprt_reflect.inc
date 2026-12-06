/* What runtime/reflection.php (the Reflection classes, written in PHP) reads of the runtime: the builtins
 * __phprt_class_info, __phprt_fn_info and __phprt_new_without_ctor. Included at the end of phprt_obj.c. */

int phprt_unserialize(const char *s, int64_t len, PV *out);

enum { /* the builtin ids, as phprt.c numbers them */
#define BUILTIN(id, name, min, max, byref) RB_##id,
#include "../php_builtins.inc"
#undef BUILTIN
};

static void refl_array(PV *dst, const char *refl) {
  if (!refl || !phprt_unserialize(refl, (int64_t)strlen(refl), dst)) set_null(dst);
}

static void put_str(PArr *a, const char *k, const char *v) {
  if (v) set_pstr(arr_set_cstr(a, k), cstr(v));
  else set_null(arr_set_cstr(a, k));
}

static void add_iface_names(PArr *out, const PClass *c) {
  for (; c; c = c->parent)
    for (int i = 0; i < c->nifaces; i++) {
      PClass *f = c->ifaces[i];
      if (arr_find_cstr(out, f->lname->s) < 0) set_pstr(arr_set_cstr(out, f->lname->s), f->name);
      add_iface_names(out, f);
    }
}

static PArr *method_info(const PMethod *m) {
  PArr *a = new_arr(6);
  set_pstr(arr_set_cstr(a, "name"), m->name);
  set_long(arr_set_cstr(a, "flags"), m->flags);
  set_pstr(arr_set_cstr(a, "class"), m->decl->name);
  set_long(arr_set_cstr(a, "byref"), m->byref);
  refl_array(arr_set_cstr(a, "refl"), m->refl);
  put_str(a, "params", m->fn ? fn_info(m->fn) : NULL);
  return a;
}

static PArr *prop_info(const PProp *p, int is_static, const PV *value) {
  PArr *a = new_arr(8);
  set_pstr(arr_set_cstr(a, "name"), p->name);
  set_long(arr_set_cstr(a, "flags"), p->flags | (is_static ? PHPM_STATIC : 0));
  put_str(a, "type", p->type);
  set_pstr(arr_set_cstr(a, "class"), p->decl->name);
  set_bool(arr_set_cstr(a, "static"), is_static);
  set_bool(arr_set_cstr(a, "has_default"), is_static ? 1 : (p->has_default || !p->type));
  PV *d = arr_set_cstr(a, "default");
  if (value) *d = pv_copy(deref(value));
  else if (p->has_default) *d = pv_copy(&p->dflt);
  else set_null(d);
  return a;
}

static void class_info(PV *r, PClass *c) {
  phprt_class_ensure(c);
  PArr *a = new_arr(16);
  set_pstr(arr_set_cstr(a, "name"), c->name);
  if (c->parent) set_pstr(arr_set_cstr(a, "parent"), c->parent->name);
  else set_null(arr_set_cstr(a, "parent"));
  set_long(arr_set_cstr(a, "flags"), c->flags);
  set_bool(arr_set_cstr(a, "internal"), c->refl == NULL);
  refl_array(arr_set_cstr(a, "refl"), c->refl);
  PArr *ifs = new_arr(4);
  add_iface_names(ifs, c);
  if (c->flags & PHPCLASS_INTERFACE) {
    /* an interface's own parents are in ifaces; it is not its own */
    int64_t e = arr_find_cstr(ifs, c->lname->s);
    if (e >= 0) arr_remove(ifs, e);
  }
  set_parr(arr_set_cstr(a, "ifaces"), ifs);
  /* methods: the class's own first, then the inherited ones, as php lists them */
  PArr *ms = new_arr(c->methods->n + 1);
  for (int pass = 0; pass < 2; pass++)
    for (int64_t e = 0; e < c->methods->n; e++) {
      if (c->methods->vals[e].tag != PHP_PTR) continue;
      PMethod *m = ptr_of(&c->methods->vals[e]);
      if ((m->decl == c) != (pass == 0)) continue;
      set_parr(arr_set_cstr(ms, to_str(&c->methods->keys[e])->s), method_info(m));
    }
  set_parr(arr_set_cstr(a, "methods"), ms);
  PArr *ps = new_arr(c->nprops + 4);
  PProp **pl = (PProp **)c->props;
  for (int i = 0; i < c->nprops; i++) set_parr(arr_set_cstr(ps, pl[i]->name->s), prop_info(pl[i], 0, NULL));
  if (c->sprop_flags)
    for (int64_t e = 0; e < c->sprop_flags->n; e++) {
      if (c->sprop_flags->vals[e].tag != PHP_PTR) continue;
      PProp *p = ptr_of(&c->sprop_flags->vals[e]);
      int64_t v = arr_find_cstr(c->sprops, p->name->s);
      set_parr(arr_set_cstr(ps, p->name->s), prop_info(p, 1, v >= 0 ? &c->sprops->vals[v] : NULL));
    }
  set_parr(arr_set_cstr(a, "props"), ps);
  PArr *cs = new_arr(c->consts->n + 1);
  for (int64_t e = 0; e < c->consts->n; e++) {
    if (c->consts->vals[e].tag == PHP_UNDEF) continue;
    PStr *k = to_str(&c->consts->keys[e]);
    PArr *ci = new_arr(2);
    const PV *v = deref(&c->consts->vals[e]);
    if (v->tag == PHP_UNDEF) set_null(arr_set_cstr(ci, "value"));
    else *arr_set_cstr(ci, "value") = pv_copy(v);
    int64_t f = arr_find_cstr(c->const_flags, k->s);
    set_long(arr_set_cstr(ci, "flags"), f >= 0 ? c->const_flags->vals[f].v : 0);
    set_parr(arr_set_cstr(cs, k->s), ci);
  }
  set_parr(arr_set_cstr(a, "consts"), cs);
  PArr *cases = new_arr(4);
  if (c->cases)
    for (int64_t e = 0; e < c->cases->n; e++) {
      if (c->cases->vals[e].tag == PHP_UNDEF) continue;
      *arr_set_cstr(cases, to_str(&c->cases->keys[e])->s) = pv_copy(deref(&c->cases->vals[e]));
    }
  set_parr(arr_set_cstr(a, "cases"), cases);
  set_parr(r, a);
}

static void fn_info_of(PV *r, const PV *f) {
  PArr *a = new_arr(12);
  const PV *v = deref(f);
  if (v->tag == PHP_OBJECT && obj(v)->cls == phprt_closure_class) {
    PClosure *k = obj(v)->native;
    put_str(a, "name", k->name);
    set_bool(arr_set_cstr(a, "closure"), 1);
    set_bool(arr_set_cstr(a, "builtin"), k->builtin >= 0);
    if (k->self) set_pobj(arr_set_cstr(a, "this"), k->self);
    else set_null(arr_set_cstr(a, "this"));
    if (k->scope) set_pstr(arr_set_cstr(a, "scope"), k->scope->name);
    else set_null(arr_set_cstr(a, "scope"));
    set_bool(arr_set_cstr(a, "static"), k->is_static);
    set_long(arr_set_cstr(a, "byref"), k->byref);
    refl_array(arr_set_cstr(a, "refl"), k->fn ? fn_refl(k->fn) : NULL);
    put_str(a, "params", k->builtin >= 0 ? builtin_params(k->builtin) : k->fn && fn_info(k->fn) ? fn_info(k->fn) : k->info);
    PArr *uses = new_arr(4);
    if (k->uses)
      for (int64_t e = 0; e < k->uses->n; e++) *arr_append(uses) = pv_copy(deref(&k->uses->vals[e]));
    set_parr(arr_set_cstr(a, "uses"), uses);
    put_str(a, "useinfo", k->info);
    set_parr(r, a);
    return;
  }
  PStr *name = to_str(v);
  const char *n = name->s[0] == '\\' ? name->s + 1 : name->s;
  PStr *ln = lower_str(n, (int64_t)strlen(n));
  int64_t e = functions ? arr_find_cstr(functions, ln->s) : -1;
  if (e >= 0) {
    PCall *c = ptr_of(&functions->vals[e]);
    put_str(a, "name", c->name);
    set_bool(arr_set_cstr(a, "builtin"), 0);
    set_long(arr_set_cstr(a, "byref"), c->byref);
    refl_array(arr_set_cstr(a, "refl"), fn_refl(c->fn));
    put_str(a, "params", fn_info(c->fn));
  } else {
    int id = builtin_lookup(ln->s);
    if (id < 0) {
      set_bool(r, 0);
      return;
    }
    put_str(a, "name", builtin_name(id));
    set_bool(arr_set_cstr(a, "builtin"), 1);
    set_long(arr_set_cstr(a, "byref"), 0);
    set_null(arr_set_cstr(a, "refl"));
    put_str(a, "params", builtin_params(id));
  }
  set_bool(arr_set_cstr(a, "closure"), 0);
  set_null(arr_set_cstr(a, "this"));
  set_null(arr_set_cstr(a, "scope"));
  set_bool(arr_set_cstr(a, "static"), 0);
  set_parr(r, a);
}

int phprt_reflect_builtin(int id, PV *r, PV *args, int nargs) {
  (void)nargs;
  switch (id) {
    case RB_PHPRT_CLASS_INFO: {
      PStr *n = to_str(deref(&args[0]));
      const char *s = n->s[0] == '\\' ? n->s + 1 : n->s;
      PClass *c = load_class(s, (int64_t)strlen(s));
      if (!c) set_bool(r, 0);
      else class_info(r, c);
      return 1;
    }
    case RB_PHPRT_FN_INFO: fn_info_of(r, &args[0]); return 1;
    case RB_PHPRT_NEW_WITHOUT_CTOR: {
      PStr *n = to_str(deref(&args[0]));
      PClass *c = load_class(n->s, n->len);
      if (!c) fatalf("ReflectionException", "Class \"%s\" does not exist", n->s);
      set_pobj(r, new_obj(c));
      return 1;
    }
    default: return 0;
  }
}
