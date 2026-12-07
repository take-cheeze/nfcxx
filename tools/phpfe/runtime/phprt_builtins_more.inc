/* The builtins added with closures and classes (tools/phpfe/php_builtins.inc, from USORT on): callbacks, class
 * introspection, constants and the common array and string functions. Included by phprt.c; more_builtin returns 0 for
 * an id it does not handle. */

/* Calls the callable CB (resolved once) with N arguments. */
static void cb_call(PCall *c, PV *ret, PV *args, int n) { phprt_call(c, ret, args, n); }

typedef struct SortCtx {
  PCall *cb;      /* a user comparison, or NULL */
  int by_key;     /* compare the keys */
  int reverse;
} SortCtx;

static int entry_cmp(const SortCtx *s, const PV *ka, const PV *va, const PV *kb, const PV *vb) {
  const PV *a = s->by_key ? ka : va, *b = s->by_key ? kb : vb;
  int c;
  if (s->cb) {
    PV args[2], r;
    args[0] = pv_copy(a);
    args[1] = pv_copy(b);
    cb_call(s->cb, &r, args, 2);
    const PV *x = deref(&r);
    if (x->tag == PHP_TRUE || x->tag == PHP_FALSE) {
      static int warned;
      if (!warned++)
        deprecatedf("%s(): Returning bool from comparison function is deprecated, return an integer less than, equal "
                    "to, or greater than zero", "usort");
    }
    int64_t l = x->tag == PHP_DOUBLE ? (dbl(x) < 0 ? -1 : dbl(x) > 0) : get_long(x);
    c = l < 0 ? -1 : l > 0 ? 1 : 0;
  } else {
    c = compare(a, b);
  }
  return s->reverse ? -c : c;
}

/* A stable merge sort of the entries of A (zend_sort is stable since PHP 8.0). RENUMBER: the keys become 0.. */
static void sort_entries(PArr *a, const SortCtx *s, int renumber) {
  int64_t n = a->n;
  if (n > 1) {
    int64_t *idx = xalloc(sizeof(int64_t) * (size_t)n), *tmp = xalloc(sizeof(int64_t) * (size_t)n);
    for (int64_t i = 0; i < n; i++) idx[i] = i;
    for (int64_t w = 1; w < n; w *= 2) {
      for (int64_t lo = 0; lo < n; lo += 2 * w) {
        int64_t mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
        int64_t i = lo, j = mid, k = lo;
        while (i < mid && j < hi) {
          int c = entry_cmp(s, &a->keys[idx[i]], &a->vals[idx[i]], &a->keys[idx[j]], &a->vals[idx[j]]);
          tmp[k++] = c <= 0 ? idx[i++] : idx[j++];
        }
        while (i < mid) tmp[k++] = idx[i++];
        while (j < hi) tmp[k++] = idx[j++];
      }
      memcpy(idx, tmp, sizeof(int64_t) * (size_t)n);
    }
    PV *keys = xalloc(sizeof(PV) * (size_t)n), *vals = xalloc(sizeof(PV) * (size_t)n);
    for (int64_t i = 0; i < n; i++) {
      keys[i] = a->keys[idx[i]];
      vals[i] = a->vals[idx[i]];
    }
    memcpy(a->keys, keys, sizeof(PV) * (size_t)n);
    memcpy(a->vals, vals, sizeof(PV) * (size_t)n);
    free(keys);
    free(vals);
    free(idx);
    free(tmp);
  }
  if (renumber) {
    for (int64_t e = 0; e < n; e++) set_long(&a->keys[e], e);
    a->next = n ? n : INT64_MIN;
  }
  rehash(a);
}

static void charmask(const PStr *chars, unsigned char mask[256]) {
  memset(mask, 0, 256);
  for (int64_t i = 0; i < chars->len; i++) {
    unsigned char c = (unsigned char)chars->s[i];
    if (i + 3 < chars->len + 0 && chars->s[i + 1] == '.' && chars->s[i + 2] == '.' && (unsigned char)chars->s[i + 3] >= c) {
      for (unsigned x = c; x <= (unsigned char)chars->s[i + 3]; x++) mask[x] = 1;
      i += 3;
    } else {
      mask[c] = 1;
    }
  }
}

PStr *trim_str(const PStr *s, const PV *chars, int left, int right) {
  unsigned char mask[256];
  if (chars) {
    charmask(to_str(chars), mask);
  } else {
    memset(mask, 0, 256);
    mask[' '] = mask['\t'] = mask['\n'] = mask['\r'] = mask['\v'] = mask[0] = 1;
  }
  int64_t a = 0, b = s->len;
  if (left)
    while (a < b && mask[(unsigned char)s->s[a]]) a++;
  if (right)
    while (b > a && mask[(unsigned char)s->s[b - 1]]) b--;
  return new_str(s->s + a, b - a);
}

static PStr *replace_str(const PStr *subject, const PStr *search, const PStr *rep, int64_t *count) {
  if (search->len == 0) return (PStr *)subject;
  Buf b = {0};
  buf_put(&b, "", 0);
  int64_t i = 0;
  while (i < subject->len) {
    if (i + search->len <= subject->len && memcmp(subject->s + i, search->s, (size_t)search->len) == 0) {
      buf_put(&b, rep->s, rep->len);
      i += search->len;
      (*count)++;
    } else {
      buf_put(&b, subject->s + i, 1);
      i++;
    }
  }
  return buf_str(&b);
}

static PStr *str_replace_one(PStr *s, const PV *search, const PV *replace, int64_t *count) {
  if (search->tag != PHP_ARRAY) return replace_str(s, to_str(search), to_str(replace), count);
  PArr *sa = arr(search);
  const PArr *ra = replace->tag == PHP_ARRAY ? arr(replace) : NULL;
  for (int64_t e = 0; e < sa->n; e++) {
    PStr *rep = ra ? (e < ra->n ? to_str(&ra->vals[e]) : new_str("", 0)) : to_str(replace);
    s = replace_str(s, to_str(&sa->vals[e]), rep, count);
  }
  return s;
}

/* The class named by V (an object's class, or a class name string; NULL when none). */
static PClass *class_arg(const PV *v0, int allow_string) {
  const PV *v = deref(v0);
  if (v->tag == PHP_OBJECT) return obj(v)->cls;
  if (v->tag == PHP_STRING && allow_string) {
    /* a class name: autoloaded (method_exists, property_exists, is_a, get_parent_class, class_implements...) */
    const char *n = str(v)->s;
    int64_t len = str(v)->len;
    if (len && n[0] == '\\') { n++; len--; }
    return len ? load_class(n, len) : NULL;
  }
  return NULL;
}

static PArr *iter_entries(const PV *v, const char *fn, int keys);
/* an array, or a Traversable's entries (KEYS: by their keys, else appended) */
static PArr *iter_entries(const PV *v, const char *fn, int keys) {
  const PV *x = deref(v);
  if (x->tag == PHP_ARRAY) return arr(x);
  if (x->tag == PHP_OBJECT) {
    PV iter = {0}, pos = {0}, key = {0}, val = {0};
    PArr *a = new_arr(4);
    phprt_fe_reset(&iter, &pos, x);
    memset(&key, 0, sizeof key);
    memset(&val, 0, sizeof val);
    while (phprt_fe_fetch(&iter, &pos, &key, &val)) {
      if (!keys) {
        *arr_append(a) = pv_copy(&val);
        continue;
      }
      PV k = norm_key(&key);
      *arr_lookup_w(a, &k) = pv_copy(&val);
    }
    return a;
  }
  fatalf("TypeError", "%s(): Argument #1 ($iterator) must be of type Traversable|array, %s given", fn, type_name(x));
}

/* array_walk_recursive: the callback on each value that is not an array, the arrays (separated) walked in turn. */
static void walk_recursive(PCall *c, PArr *a, PV *extra) {
  for (int64_t e = 0; e < a->n; e++) {
    if (a->vals[e].tag == PHP_UNDEF) continue;
    PV *v = &a->vals[e];
    PV *t = v->tag == PHP_REFERENCE ? (PV *)deref(v) : v;
    if (t->tag == PHP_ARRAY) {
      walk_recursive(c, separate(t), extra);
      continue;
    }
    PV cargs[3], res;
    if (phprt_call_byref(c, 0)) phprt_make_ref(&cargs[0], v);
    else cargs[0] = pv_copy(v);
    cargs[1] = a->keys[e];
    if (extra) cargs[2] = pv_copy(extra);
    cb_call(c, &res, cargs, extra ? 3 : 2);
    phprt_release(&cargs[0]);
  }
}

static int more_builtin(int id, PV *r, PV *args, int nargs) {
  switch (id) {
    case B_USORT:
    case B_UASORT:
    case B_UKSORT: {
      const char *fn = id == B_USORT ? "usort" : id == B_UASORT ? "uasort" : "uksort";
      PCall c;
      phprt_resolve_callable(&c, &args[1]);
      PArr *a = ref_array(&args[0], fn);
      SortCtx s = {&c, id == B_UKSORT, 0};
      sort_entries(a, &s, id == B_USORT);
      set_bool(r, 1);
      return 1;
    }
    case B_KSORT:
    case B_KRSORT:
    case B_ASORT:
    case B_ARSORT: {
      static const char *names[] = {"ksort", "krsort", "asort", "arsort"};
      PArr *a = ref_array(&args[0], names[id - B_KSORT]);
      SortCtx s = {NULL, id == B_KSORT || id == B_KRSORT, id == B_KRSORT || id == B_ARSORT};
      sort_entries(a, &s, 0);
      set_bool(r, 1);
      return 1;
    }
    case B_ARRAY_MAP: {
      const PV *cbv = deref(&args[0]);
      PCall c;
      int has_cb = cbv->tag != PHP_NULL;
      if (has_cb) phprt_resolve_callable(&c, cbv);
      if (nargs == 2) {
        PArr *a = arg_array(&args[1], "array_map", 2, "array");
        if (!has_cb) {
          phprt_copy(r, &args[1]);
          return 1;
        }
        PArr *o = new_arr(a->n + 1);
        for (int64_t e = 0; e < a->n; e++) {
          PV arg = pv_copy(&a->vals[e]), res;
          cb_call(&c, &res, &arg, 1);
          *arr_lookup_w(o, &a->keys[e]) = res;
        }
        o->next = a->next;
        set_parr(r, o);
        return 1;
      }
      int64_t len = 0;
      PArr **as = xalloc(sizeof(PArr *) * (size_t)nargs);
      for (int i = 1; i < nargs; i++) {
        as[i] = arg_array(&args[i], "array_map", i + 1, "arrays");
        if (as[i]->n > len) len = as[i]->n;
      }
      PArr *o = new_arr(len + 1);
      PV *cargs = xalloc(sizeof(PV) * (size_t)nargs);
      for (int64_t e = 0; e < len; e++) {
        for (int i = 1; i < nargs; i++) {
          if (e < as[i]->n) cargs[i - 1] = pv_copy(&as[i]->vals[e]);
          else set_null(&cargs[i - 1]);
        }
        PV res = {0};
        if (has_cb) {
          cb_call(&c, &res, cargs, nargs - 1);
        } else {
          PArr *t = new_arr(nargs);
          for (int i = 0; i < nargs - 1; i++) *arr_append(t) = cargs[i];
          set_parr(&res, t);
        }
        *arr_append(o) = res;
      }
      set_parr(r, o);
      return 1;
    }
    case B_ARRAY_FILTER: {
      PArr *a = arg_array(&args[0], "array_filter", 1, "array");
      int has_cb = nargs > 1 && deref(&args[1])->tag != PHP_NULL;
      int64_t mode = nargs > 2 ? get_long(&args[2]) : 0;
      PCall c;
      if (has_cb) phprt_resolve_callable(&c, &args[1]);
      PArr *o = new_arr(a->n + 1);
      for (int64_t e = 0; e < a->n; e++) {
        int keep;
        if (!has_cb) {
          keep = phprt_truthy(&a->vals[e]);
        } else {
          PV cargs[2], res;
          int n = 1;
          if (mode == 2) cargs[0] = a->keys[e];
          else {
            cargs[0] = pv_copy(&a->vals[e]);
            if (mode == 1) {
              cargs[1] = a->keys[e];
              n = 2;
            }
          }
          cb_call(&c, &res, cargs, n);
          keep = phprt_truthy(&res);
        }
        if (keep) *arr_lookup_w(o, &a->keys[e]) = pv_copy(&a->vals[e]);
      }
      o->next = a->next;
      set_parr(r, o);
      return 1;
    }
    case B_ARRAY_REDUCE: {
      PArr *a = arg_array(&args[0], "array_reduce", 1, "array");
      PCall c;
      phprt_resolve_callable(&c, &args[1]);
      PV acc = {0};
      if (nargs > 2) acc = pv_copy(&args[2]);
      else set_null(&acc);
      for (int64_t e = 0; e < a->n; e++) {
        PV cargs[2];
        cargs[0] = acc;
        cargs[1] = pv_copy(&a->vals[e]);
        cb_call(&c, &acc, cargs, 2);
      }
      *r = acc;
      return 1;
    }
    case B_ARRAY_WALK: {
      PCall c;
      phprt_resolve_callable(&c, &args[1]);
      PArr *a = ref_array(&args[0], "array_walk");
      for (int64_t e = 0; e < a->n; e++) {
        PV cargs[3], res;
        if (phprt_call_byref(&c, 0)) phprt_make_ref(&cargs[0], &a->vals[e]);
        else cargs[0] = pv_copy(&a->vals[e]);
        cargs[1] = a->keys[e];
        if (nargs > 2) cargs[2] = pv_copy(&args[2]);
        cb_call(&c, &res, cargs, nargs > 2 ? 3 : 2);
        phprt_release(&cargs[0]);
      }
      set_bool(r, 1);
      return 1;
    }
    case B_ARRAY_WALK_RECURSIVE: {
      PCall c;
      phprt_resolve_callable(&c, &args[1]);
      walk_recursive(&c, ref_array(&args[0], "array_walk_recursive"), nargs > 2 ? &args[2] : NULL);
      set_bool(r, 1);
      return 1;
    }
    case B_CALL_USER_FUNC: {
      PCall c;
      phprt_resolve_callable(&c, &args[0]);
      PV *cargs = xalloc(sizeof(PV) * (size_t)(nargs > 1 ? nargs - 1 : 1));
      for (int i = 1; i < nargs; i++) cargs[i - 1] = pv_copy(&args[i]);
      cb_call(&c, r, cargs, nargs - 1);
      return 1;
    }
    case B_CALL_USER_FUNC_ARRAY: {
      PCall c;
      phprt_resolve_callable(&c, &args[0]);
      PArr *a = arg_array(&args[1], "call_user_func_array", 2, "args");
      for (int64_t e = 0; e < a->n; e++)
        if (a->keys[e].tag == PHP_STRING) {
          /* string keys are named arguments */
          phprt_call_spread(&c, r, &args[1]);
          return 1;
        }
      PV *cargs = xalloc(sizeof(PV) * (size_t)(a->n + 1));
      /* call_user_func_array('f', [&$x]): a reference in the array goes to a by-reference parameter as one */
      for (int64_t e = 0; e < a->n; e++)
        if (a->vals[e].tag == PHP_REFERENCE && phprt_call_byref(&c, (int)e)) phprt_copy_ref(&cargs[e], &a->vals[e]);
        else cargs[e] = pv_copy(&a->vals[e]);
      cb_call(&c, r, cargs, (int)a->n);
      return 1;
    }
    case B_IS_CALLABLE: {
      PCall c;
      extern int resolve_callable_quiet(PCall *c, const PV *callable, PClass *scope);
      const PV *v = deref(&args[0]);
      int syntax_only = nargs > 1 && phprt_truthy(&args[1]);
      int ok = syntax_only ? (v->tag == PHP_STRING || v->tag == PHP_OBJECT ||
                              (v->tag == PHP_ARRAY && arr(v)->n == 2))
                           : resolve_callable_quiet(&c, &args[0], phprt_scope);
      if (nargs > 2) {
        PStr *nm;
        if (v->tag == PHP_STRING) nm = str(v);
        else if (v->tag == PHP_OBJECT) {
          char b[512];
          snprintf(b, sizeof b, "%s::__invoke", obj(v)->cls->name->s);
          nm = cstr(b);
        } else if (v->tag == PHP_ARRAY && arr(v)->n == 2) {
          const PV *o = deref(&arr(v)->vals[0]);
          char b[512];
          snprintf(b, sizeof b, "%s::%s", o->tag == PHP_OBJECT ? obj(o)->cls->name->s : to_str(o)->s,
                   to_str(deref(&arr(v)->vals[1]))->s);
          nm = cstr(b);
        } else nm = cstr(v->tag == PHP_ARRAY ? "Array" : to_str(v)->s);
        set_pstr(W(&args[2]), nm);
      }
      set_bool(r, ok);
      return 1;
    }
    case B_FUNCTION_EXISTS: {
      PCall c;
      extern int resolve_callable_quiet(PCall *c, const PV *callable, PClass *scope);
      PV name = {0};
      set_pstr(&name, to_str(&args[0]));
      set_bool(r, !strstr(str(&name)->s, "::") && resolve_callable_quiet(&c, &name, NULL));
      return 1;
    }
    case B_GET_CLASS: {
      const PV *v = deref(&args[0]);
      if (v->tag != PHP_OBJECT)
        fatalf("TypeError", "get_class(): Argument #1 ($object) must be of type object, %s given", type_name(v));
      set_pstr(r, obj(v)->cls->name);
      return 1;
    }
    case B_GET_PARENT_CLASS: {
      PClass *c = class_arg(&args[0], 1);
      if (c && c->parent) set_pstr(r, c->parent->name);
      else set_bool(r, 0);
      return 1;
    }
    case B_GET_OBJECT_VARS: {
      const PV *v = deref(&args[0]);
      if (v->tag != PHP_OBJECT)
        fatalf("TypeError", "get_object_vars(): Argument #1 ($object) must be of type object, %s given", type_name(v));
      set_parr(r, obj_props_array(obj(v), phprt_scope, 0));
      return 1;
    }
    case B_METHOD_EXISTS: {
      PClass *c = class_arg(&args[0], 1);
      PStr *n = to_str(&args[1]);
      PStr *ln = lower_str(n->s, n->len);
      set_bool(r, c && arr_find_cstr(c->methods, ln->s) >= 0);
      return 1;
    }
    case B_PROPERTY_EXISTS: {
      const PV *v = deref(&args[0]);
      PClass *c = class_arg(v, 1);
      PStr *n = to_str(&args[1]);
      int found = 0;
      if (c) {
        PProp **pl = (PProp **)c->props;
        for (int i = 0; i < c->nprops; i++)
          if (strcmp(pl[i]->name->s, n->s) == 0) found = 1;
        if (arr_find_cstr(c->sprops, n->s) >= 0) found = 1;
        if (v->tag == PHP_OBJECT && arr_find_cstr(obj(v)->props, n->s) >= 0) found = 1;
      }
      set_bool(r, found);
      return 1;
    }
    case B_SPL_AUTOLOAD_REGISTER:
      if (nargs > 0 && deref(&args[0])->tag != PHP_NULL) phprt_autoload_register(deref(&args[0]), nargs > 2 && phprt_truthy(&args[2]));
      set_bool(r, 1);
      return 1;
    case B_SPL_AUTOLOAD_UNREGISTER:
      phprt_autoload_unregister(deref(&args[0]));
      set_bool(r, 1);
      return 1;
    case B_SPL_AUTOLOAD_FUNCTIONS: phprt_autoload_functions(r); return 1;
    case B_CLASS_EXISTS:
    case B_INTERFACE_EXISTS: {
      PStr *n = to_str(&args[0]);
      int autoload = nargs < 2 || phprt_truthy(&args[1]);
      const char *nm = n->s[0] == '\\' ? n->s + 1 : n->s;
      PClass *c = autoload ? load_class(nm, (int64_t)strlen(nm)) : find_class(nm, (int64_t)strlen(nm));
      int is_iface = c && (c->flags & PHPCLASS_INTERFACE);
      set_bool(r, c && (id == B_INTERFACE_EXISTS ? is_iface : !is_iface && !(c->flags & PHPCLASS_TRAIT)));
      return 1;
    }
    case B_IS_OBJECT: set_bool(r, deref(&args[0])->tag == PHP_OBJECT); return 1;
    case B_IS_A:
    case B_IS_SUBCLASS_OF: {
      int allow_string = nargs > 2 ? phprt_truthy(&args[2]) : id == B_IS_SUBCLASS_OF;
      PClass *c = class_arg(&args[0], allow_string);
      PStr *n = to_str(&args[1]);
      PClass *of = find_class(n->s, n->len);
      set_bool(r, c && of && instance_of_class(c, of) && (id == B_IS_A || c != of));
      return 1;
    }
    case B_SPL_OBJECT_ID:
    case B_SPL_OBJECT_HASH: {
      const PV *v = deref(&args[0]);
      if (v->tag != PHP_OBJECT)
        fatalf("TypeError", "%s(): Argument #1 ($object) must be of type object, %s given",
               id == B_SPL_OBJECT_ID ? "spl_object_id" : "spl_object_hash", type_name(v));
      if (id == B_SPL_OBJECT_ID) {
        set_long(r, obj(v)->id);
      } else {
        char buf[40];
        snprintf(buf, sizeof buf, "%016llx%016llx", (unsigned long long)obj(v)->id, 0ull);
        set_pstr(r, cstr(buf));
      }
      return 1;
    }
    case B_ITERATOR_TO_ARRAY: {
      int keys = nargs > 1 ? phprt_truthy(&args[1]) : 1;
      PArr *a = iter_entries(&args[0], "iterator_to_array", keys);
      if (keys) {
        set_parr(r, arr_copy(a));
      } else {
        PArr *o = new_arr(a->n + 1);
        for (int64_t e = 0; e < a->n; e++) *arr_append(o) = pv_copy(&a->vals[e]);
        set_parr(r, o);
      }
      return 1;
    }
    case B_DEFINE: {
      PStr *n = to_str(&args[0]);
      phprt_define(n->s, &args[1]);
      set_bool(r, 1);
      return 1;
    }
    case B_DEFINED:
    case B_CONSTANT: {
      PStr *n = to_str(&args[0]);
      const char *dc = strstr(n->s, "::");
      if (dc && id == B_DEFINED) {
        /* a class constant or an enum case (the class is autoloaded) */
        const char *cn = n->s[0] == '\\' ? n->s + 1 : n->s;
        PClass *c = load_class(cn, dc - cn);
        set_bool(r, c && (arr_find_cstr(c->consts, dc + 2) >= 0 || arr_find_cstr(c->cases, dc + 2) >= 0));
        return 1;
      }
      if (dc && id == B_CONSTANT) {
        const char *cn = n->s[0] == '\\' ? n->s + 1 : n->s;
        PClass *c = load_class(cn, dc - cn);
        if (!c) fatalf("Error", "Class \"%.*s\" not found", (int)(dc - cn), cn);
        phprt_cconst(r, c, dc + 2, phprt_scope);
        return 1;
      }
      extern int constant_lookup(const char *name, PV *out);
      PV v = {0};
      int found = constant_lookup(n->s, &v);
      if (id == B_DEFINED) set_bool(r, found);
      else if (found) *r = v;
      else fatalf("Error", "Undefined constant \"%s\"", n->s);
      return 1;
    }
    case B_ARRAY_KEY_FIRST:
    case B_ARRAY_KEY_LAST: {
      PArr *a = arg_array(&args[0], id == B_ARRAY_KEY_FIRST ? "array_key_first" : "array_key_last", 1, "array");
      if (a->n) *r = a->keys[id == B_ARRAY_KEY_FIRST ? 0 : a->n - 1];
      return 1;
    }
    case B_ARRAY_SEARCH: {
      PArr *a = arg_array(&args[1], "array_search", 2, "haystack");
      int strict = nargs > 2 && phprt_truthy(&args[2]);
      set_bool(r, 0);
      for (int64_t e = 0; e < a->n; e++)
        if (strict ? identical(&args[0], &a->vals[e]) : compare(&args[0], &a->vals[e]) == 0) {
          *r = a->keys[e];
          break;
        }
      return 1;
    }
    case B_ARRAY_UNIQUE: {
      PArr *a = arg_array(&args[0], "array_unique", 1, "array");
      PArr *o = new_arr(a->n + 1);
      PArr *seen = new_arr(a->n + 1);
      for (int64_t e = 0; e < a->n; e++) {
        PV k = {0};
        set_pstr(&k, to_str(&a->vals[e]));
        if (arr_find(seen, &k) >= 0) continue;
        set_null(arr_lookup_w(seen, &k));
        *arr_lookup_w(o, &a->keys[e]) = pv_copy(&a->vals[e]);
      }
      set_parr(r, o);
      return 1;
    }
    case B_ARRAY_FLIP: {
      PArr *a = arg_array(&args[0], "array_flip", 1, "array");
      PArr *o = new_arr(a->n + 1);
      for (int64_t e = 0; e < a->n; e++) {
        const PV *v = deref(&a->vals[e]);
        if (v->tag != PHP_LONG && v->tag != PHP_STRING) {
          warnf("array_flip(): Can only flip string and integer values, entry skipped");
          continue;
        }
        PV k = norm_key(v);
        *arr_lookup_w(o, &k) = a->keys[e];
      }
      set_parr(r, o);
      return 1;
    }
    case B_ARRAY_FILL: {
      int64_t start = get_long(&args[0]), n = get_long(&args[1]);
      if (n < 0) phprt_fatal("ValueError", "array_fill(): Argument #2 ($count) must be greater than or equal to 0");
      PArr *o = new_arr(n + 1);
      for (int64_t i = 0; i < n; i++) {
        PV k = {0};
        set_long(&k, start + i);
        *arr_lookup_w(o, &k) = pv_copy(&args[2]);
      }
      set_parr(r, o);
      return 1;
    }
    case B_ARRAY_FILL_KEYS: {
      PArr *a = arg_array(&args[0], "array_fill_keys", 1, "keys");
      PArr *o = new_arr(a->n + 1);
      for (int64_t e = 0; e < a->n; e++) {
        PV k = *deref(&a->vals[e]);
        if (k.tag != PHP_LONG) {
          set_pstr(&k, to_str(&a->vals[e]));
          k = norm_key(&k);
        }
        *arr_lookup_w(o, &k) = pv_copy(&args[1]);
      }
      set_parr(r, o);
      return 1;
    }
    case B_ARRAY_COMBINE: {
      PArr *k = arg_array(&args[0], "array_combine", 1, "keys"), *v = arg_array(&args[1], "array_combine", 2, "values");
      if (k->n != v->n)
        phprt_fatal("ValueError", "array_combine(): Argument #1 ($keys) and argument #2 ($values) must have the same number of elements");
      PArr *o = new_arr(k->n + 1);
      for (int64_t e = 0; e < k->n; e++) {
        PV key = {0};
        const PV *kv = deref(&k->vals[e]);
        if (kv->tag == PHP_LONG) key = *kv;
        else {
          set_pstr(&key, to_str(kv));
          key = norm_key(&key);
        }
        *arr_lookup_w(o, &key) = pv_copy(&v->vals[e]);
      }
      set_parr(r, o);
      return 1;
    }
    case B_ARRAY_COLUMN: {
      PArr *a = arg_array(&args[0], "array_column", 1, "array");
      const PV *col = deref(&args[1]);
      const PV *idx = nargs > 2 ? deref(&args[2]) : &phprt_null_value;
      PArr *o = new_arr(a->n + 1);
      for (int64_t e = 0; e < a->n; e++) {
        const PV *row = deref(&a->vals[e]);
        PV val = {0}, key = {0};
        int has_val = 0, has_key = 0;
        if (row->tag == PHP_ARRAY) {
          if (col->tag == PHP_NULL) {
            val = pv_copy(row);
            has_val = 1;
          } else {
            PV k = norm_key(col);
            int64_t f = arr_find(arr(row), &k);
            if (f >= 0) {
              val = pv_copy(&arr(row)->vals[f]);
              has_val = 1;
            }
          }
          if (idx->tag != PHP_NULL) {
            PV k = norm_key(idx);
            int64_t f = arr_find(arr(row), &k);
            if (f >= 0) {
              key = norm_key(&arr(row)->vals[f]);
              has_key = 1;
            }
          }
        } else if (row->tag == PHP_OBJECT) {
          if (col->tag == PHP_NULL) {
            val = *row;
            has_val = 1;
          } else {
            int64_t f = arr_find_cstr(obj(row)->props, to_str(col)->s);
            if (f >= 0 && obj(row)->props->vals[f].tag != PHP_UNDEF) {
              val = pv_copy(&obj(row)->props->vals[f]);
              has_val = 1;
            }
          }
          if (idx->tag != PHP_NULL) {
            int64_t f = arr_find_cstr(obj(row)->props, to_str(idx)->s);
            if (f >= 0) {
              key = norm_key(&obj(row)->props->vals[f]);
              has_key = 1;
            }
          }
        }
        if (!has_val) continue;
        if (has_key) *arr_lookup_w(o, &key) = val;
        else *arr_append(o) = val;
      }
      set_parr(r, o);
      return 1;
    }
    case B_ARRAY_CHUNK: {
      PArr *a = arg_array(&args[0], "array_chunk", 1, "array");
      int64_t size = get_long(&args[1]);
      int keep = nargs > 2 && phprt_truthy(&args[2]);
      if (size < 1) phprt_fatal("ValueError", "array_chunk(): Argument #2 ($length) must be greater than 0");
      PArr *o = new_arr(4), *cur = NULL;
      for (int64_t e = 0; e < a->n; e++) {
        if (!cur || cur->n == size) {
          cur = new_arr(size);
          set_parr(arr_append(o), cur);
        }
        PV *slot = keep ? arr_lookup_w(cur, &a->keys[e]) : arr_append(cur);
        *slot = pv_copy(&a->vals[e]);
      }
      set_parr(r, o);
      return 1;
    }
    case B_ARRAY_PRODUCT: {
      PArr *a = arg_array(&args[0], "array_product", 1, "array");
      set_long(r, 1);
      for (int64_t e = 0; e < a->n; e++) {
        PV n = *deref(&a->vals[e]);
        if (n.tag != PHP_LONG && n.tag != PHP_DOUBLE) {
          int64_t l;
          double d;
          int k = n.tag == PHP_STRING ? numeric_str(str(&n)->s, str(&n)->len, &l, &d, NULL) : 0;
          if (k == 2) set_long(&n, l);
          else if (k == 1) set_double(&n, d);
          else set_long(&n, get_long(&n));
        }
        phprt_binop(PHPOP_MUL, r, r, &n);
      }
      return 1;
    }
    case B_ARRAY_IS_LIST: {
      PArr *a = arg_array(&args[0], "array_is_list", 1, "array");
      int ok = 1;
      for (int64_t e = 0; e < a->n && ok; e++) ok = a->keys[e].tag == PHP_LONG && a->keys[e].v == e;
      set_bool(r, ok);
      return 1;
    }
    case B_ARRAY_UNSHIFT: {
      PArr *a = ref_array(&args[0], "array_unshift");
      PArr *o = new_arr(a->n + nargs);
      for (int i = 1; i < nargs; i++) *arr_append(o) = pv_copy(&args[i]);
      for (int64_t e = 0; e < a->n; e++) {
        PV *slot = a->keys[e].tag == PHP_LONG ? arr_append(o) : arr_lookup_w(o, &a->keys[e]);
        *slot = a->vals[e];
      }
      PV *t = &ref_of(&args[0])->val;
      set_parr(t, o);
      set_long(r, o->n);
      return 1;
    }
    case B_STR_REPLACE: {
      const PV *search = deref(&args[0]), *replace = deref(&args[1]), *subject = deref(&args[2]);
      int64_t count = 0;
      if (subject->tag == PHP_ARRAY) {
        PArr *a = arr(subject), *o = new_arr(a->n + 1);
        for (int64_t e = 0; e < a->n; e++)
          set_pstr(arr_lookup_w(o, &a->keys[e]), str_replace_one(to_str(&a->vals[e]), search, replace, &count));
        set_parr(r, o);
      } else {
        set_pstr(r, str_replace_one(to_str(subject), search, replace, &count));
      }
      if (nargs > 3) set_long(W(&args[3]), count);
      return 1;
    }
    case B_UCWORDS: {
      PStr *s = to_str(&args[0]);
      unsigned char mask[256];
      if (nargs > 1) charmask(to_str(&args[1]), mask);
      else {
        memset(mask, 0, 256);
        mask[' '] = mask['\t'] = mask['\r'] = mask['\n'] = mask['\f'] = mask['\v'] = 1;
      }
      PStr *o = new_str(s->s, s->len);
      for (int64_t i = 0; i < o->len; i++)
        if ((i == 0 || mask[(unsigned char)o->s[i - 1]]) && o->s[i] >= 'a' && o->s[i] <= 'z') o->s[i] = (char)(o->s[i] - 32);
      set_pstr(r, o);
      return 1;
    }
    case B_LCFIRST: {
      PStr *s = to_str(&args[0]);
      PStr *o = new_str(s->s, s->len);
      if (o->len && o->s[0] >= 'A' && o->s[0] <= 'Z') o->s[0] = (char)(o->s[0] + 32);
      set_pstr(r, o);
      return 1;
    }
    case B_STR_STARTS_WITH:
    case B_STR_ENDS_WITH: {
      PStr *h = to_str(&args[0]), *n = to_str(&args[1]);
      int ok = n->len <= h->len &&
               memcmp(id == B_STR_STARTS_WITH ? h->s : h->s + h->len - n->len, n->s, (size_t)n->len) == 0;
      set_bool(r, ok);
      return 1;
    }
    case B_SUBSTR_COUNT: {
      PStr *h = to_str(&args[0]), *n = to_str(&args[1]);
      if (n->len == 0) phprt_fatal("ValueError", "substr_count(): Argument #2 ($needle) cannot be empty");
      int64_t c = 0, off = nargs > 2 ? get_long(deref(&args[2])) : 0;
      if (off < 0) off += h->len;
      if (off < 0 || off > h->len) phprt_fatal("ValueError", "substr_count(): Argument #3 ($offset) must be contained in argument #1 ($haystack)");
      int64_t end = h->len;
      if (nargs > 3 && deref(&args[3])->tag != PHP_NULL) {
        int64_t l = get_long(deref(&args[3]));
        end = l < 0 ? h->len + l : off + l;
        if (end < off || end > h->len) phprt_fatal("ValueError", "substr_count(): Argument #4 ($length) must be contained in argument #1 ($haystack)");
      }
      for (int64_t i = off; i + n->len <= end;) {
        if (memcmp(h->s + i, n->s, (size_t)n->len) == 0) {
          c++;
          i += n->len;
        } else {
          i++;
        }
      }
      set_long(r, c);
      return 1;
    }
    case B_STRRPOS: {
      PStr *h = to_str(&args[0]), *n = to_str(&args[1]);
      int64_t off = nargs > 2 ? get_long(deref(&args[2])) : 0, lo = 0, hi = h->len - n->len;
      if (off > h->len || -off > h->len) phprt_fatal("ValueError", "strrpos(): Argument #3 ($offset) must be contained in argument #1 ($haystack)");
      if (off >= 0) lo = off;
      else if (h->len + off < hi + 0) hi = h->len + off < h->len - n->len ? h->len + off : h->len - n->len;
      set_bool(r, 0);
      for (int64_t i = hi; i >= lo; i--)
        if (memcmp(h->s + i, n->s, (size_t)n->len) == 0) {
          set_long(r, i);
          break;
        }
      return 1;
    }
    case B_LTRIM:
    case B_RTRIM:
      set_pstr(r, trim_str(to_str(&args[0]), nargs > 1 ? &args[1] : NULL, id == B_LTRIM, id == B_RTRIM));
      return 1;
    case B_STRCMP: {
      PStr *a = to_str(&args[0]), *b = to_str(&args[1]);
      int64_t n = a->len < b->len ? a->len : b->len;
      int c = memcmp(a->s, b->s, (size_t)n);
      if (!c) c = a->len < b->len ? -1 : a->len > b->len;
      set_long(r, c < 0 ? -1 : c > 0);
      return 1;
    }
    case B_IS_SCALAR: {
      unsigned t = deref(&args[0])->tag;
      set_bool(r, t >= PHP_FALSE && t <= PHP_STRING);
      return 1;
    }
    case B_IS_ITERABLE: {
      const PV *v = deref(&args[0]);
      set_bool(r, v->tag == PHP_ARRAY || (v->tag == PHP_OBJECT && instance_of_class(obj(v)->cls, find_class("Traversable", 11))));
      return 1;
    }
    case B_ARRAY_DIFF:
    case B_ARRAY_INTERSECT: {
      const char *fn = id == B_ARRAY_DIFF ? "array_diff" : "array_intersect";
      PArr *a = arg_array(&args[0], fn, 1, "array");
      PArr *o = new_arr(a->n + 1);
      for (int64_t e = 0; e < a->n; e++) {
        PStr *s = to_str(&a->vals[e]);
        int in_all = 1, in_any = 0;
        for (int i = 1; i < nargs; i++) {
          PArr *b = arg_array(&args[i], fn, i + 1, "arrays");
          int found = 0;
          for (int64_t f = 0; f < b->n && !found; f++) {
            PStr *t = to_str(&b->vals[f]);
            found = t->len == s->len && memcmp(t->s, s->s, (size_t)s->len) == 0;
          }
          in_any |= found;
          in_all &= found;
        }
        if (id == B_ARRAY_DIFF ? !in_any : in_all) *arr_lookup_w(o, &a->keys[e]) = pv_copy(&a->vals[e]);
      }
      set_parr(r, o);
      return 1;
    }
    case B_ARRAY_COUNT_VALUES: {
      PArr *a = arg_array(&args[0], "array_count_values", 1, "array");
      PArr *o = new_arr(a->n + 1);
      for (int64_t e = 0; e < a->n; e++) {
        const PV *v = deref(&a->vals[e]);
        if (v->tag != PHP_LONG && v->tag != PHP_STRING) {
          warnf("array_count_values(): Can only count string and integer values, entry skipped");
          continue;
        }
        PV k = norm_key(v);
        PV *slot = arr_lookup_w(o, &k);
        set_long(slot, slot->tag == PHP_LONG ? slot->v + 1 : 1);
      }
      set_parr(r, o);
      return 1;
    }
    case B_FMOD: set_double(r, fmod(get_double(&args[0]), get_double(&args[1]))); return 1;
    default: return 0;  /* the next dispatcher of builtin_chain (phprt.c) */
  }
}
