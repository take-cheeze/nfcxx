/* nfcxx Path B: OpenMP (docs/notes/pathb-openmp.md). Included by nfcxx_ir.c. With NFCXX_IR_OPENMP=1 the front end keeps the
   text of each `#pragma omp` line, bound to the statement after it (be/nfcxx_omp_fe.h), and ir_stmt hands such a statement
   to ir_omp_stmt. The data environment and the work sharing are written here, as ordinary IR with calls of libgomp's
   GOMP_* entry points (the ones gcc's code calls, so units of both compilers share one team). What another thread
   runs is only marked: (omp-outline KIND (args ...) (body STMT...) (outer ...) (eh ...)), and scripts/pathb-omp.rb makes a
   function of it.

   Whatever is not lowered here is refused by name: (unsupported openmp "..."). A directive that is dropped in a program whose
   other directives work would give wrong results, not slower ones. */

#include "nfcxx_omp_fe.h"

static int ir_omp;                       /* NFCXX_IR_OPENMP=1 */
static a_statement_ptr ir_omp_raw;       /* the statement being lowered below its own pragmas */
static int ir_omp_level;                 /* the parallel constructs around the code, in this function */

/* ---- scopes and names ---- */

typedef struct ir_omp_scope {
  a_scope_ptr scope;
  int level;
  struct ir_omp_scope *prev;
} ir_omp_scope;
static ir_omp_scope *ir_omp_scopes;      /* the scopes open around the code, innermost first */

static ir_omp_scope *ir_omp_enter(a_scope_ptr scope)
{
  ir_omp_scope *mark = ir_omp_scopes, *r;
  if (!ir_omp || scope == NULL) return mark;
  r = (ir_omp_scope *)malloc(sizeof *r);
  if (r == NULL) abort();
  r->scope = scope;
  r->level = ir_omp_level;
  r->prev = mark;
  ir_omp_scopes = r;
  return mark;
}

static void ir_omp_leave(ir_omp_scope *mark)
{
  while (ir_omp_scopes != mark) {
    ir_omp_scope *r = ir_omp_scopes;
    ir_omp_scopes = r->prev;
    free(r);
  }
}

static a_variable_ptr ir_omp_in_list(a_variable_ptr v, const char *name)
{
  for (; v != NULL; v = v->next)
    if (v->source_corresp.name != NULL && strcmp(v->source_corresp.name, name) == 0 && !ignore_variable_in_back_end(v)) return v;
  return NULL;
}

/* The variable a clause names: of the function's open scopes, else of the file. */
static a_variable_ptr ir_omp_var(const char *name)
{
  ir_omp_scope *r;
  a_variable_ptr v;
  for (r = ir_omp_scopes; r != NULL; r = r->prev) {
    if ((v = ir_omp_in_list(r->scope->nonstatic_variables, name)) != NULL) return v;
    if ((v = ir_omp_in_list(r->scope->variables, name)) != NULL) return v;
    if (r->scope->kind == sck_function && (v = ir_omp_in_list(r->scope->variant.routine.parameters, name)) != NULL) return v;
  }
  return ir_omp_in_list(il_header.primary_scope->variables, name);
}

/* ---- the text of a directive ---- */

#define IR_OMP_CL 256
typedef struct ir_omp_clause {
  const char *name;
  int a, b;                        /* the tokens between its parentheses: [a, b); a == b when it has none */
} ir_omp_clause;
typedef struct ir_omp_dir {
  char **tok;
  int ntok;
  char *name;                      /* the directive's words: "parallel for" */
  ir_omp_clause cl[IR_OMP_CL];
  int ncl;
  int d;                           /* the depth its statements are written at */
  int bad;                         /* it has been refused */
  a_source_position at;            /* of its statement */
  struct ir_omp_dir *under;        /* it is in the `apply` of this one, whose loops it takes */
  int applied;                     /* that has been looked at */
  char *nowait;                    /* `nowait(E)`: an int with its value */
} ir_omp_dir;

static void ir_omp_refuse(ir_omp_dir *o, const char *why)
{
  if (!o->bad) ir_line(o->d, ir_fmt("(unsupported openmp \"`omp %s`: %s\")", o->name != NULL ? o->name : "?", why));
  o->bad = 1;
}

static int ir_omp_is_id(int c) { return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int ir_omp_is_digit(int c) { return c >= '0' && c <= '9'; }

static int ir_omp_word(const char *w)
{
  static const char *const words[] = { "parallel", "for", "simd", "sections", "section", "single", "master", "masked", "critical", "atomic",
    "barrier", "task", "taskwait", "taskyield", "taskgroup", "taskloop", "flush", "ordered", "threadprivate", "declare", "target",
    "teams", "distribute", "cancel", "cancellation", "loop", "scope", "scan", "tile", "unroll", "stripe", "reverse", "interchange", "fuse", "split", "taskgraph", "requires", "assume", "assumes", "begin",
    "end", "nothing", "error", "metadirective", "interop", "dispatch", "allocate", "depobj", "data", "enter", "exit", "point", NULL };
  int i;
  for (i = 0; words[i] != NULL; i++) if (strcmp(words[i], w) == 0) return 1;
  return 0;
}

static ir_omp_dir *ir_omp_parse(const char *p, int d)
{
  ir_omp_dir *o = (ir_omp_dir *)calloc(1, sizeof *o);
  int i;
  if (o == NULL) abort();
  o->d = d;
  o->name = ir_dup("");
  while (*p != '\0') {
    const char *q = p;
    char *t;
    if (*p == ' ' || *p == '\t' || *p == '\n') { p++; continue; }
    if (ir_omp_is_id((unsigned char)*p)) while (ir_omp_is_id((unsigned char)*q) || ir_omp_is_digit((unsigned char)*q)) q++;
    else if (ir_omp_is_digit((unsigned char)*p)) while (ir_omp_is_id((unsigned char)*q) || ir_omp_is_digit((unsigned char)*q) || *q == '.') q++;
    else if (*p != '\0' && p[1] != '\0' && strchr("&|=<>!:", *p) != NULL && (p[1] == *p || p[1] == '=')) q = p + 2;
    else q = p + 1;
    if (*p == '"') {      /* one token, without its spaces: the keys of the hidden statements have none */
      while (*q != '\0' && *q != '"') q += *q == '\\' && q[1] != '\0' ? 2 : 1;
      if (*q == '"') q++;
    }
    t = (char *)malloc((size_t)(q - p) + 1);
    if (t == NULL) abort();
    memcpy(t, p, (size_t)(q - p));
    t[q - p] = '\0';
    if (*p == '"') {
      char *a, *b;
      for (a = b = t; *a != '\0'; a++) if (strchr(" \t\n", *a) == NULL) *b++ = *a;
      *b = '\0';
    }
    if (o->ntok % 64 == 0) {
      o->tok = (char **)realloc((void *)o->tok, (size_t)(o->ntok + 64) * sizeof *o->tok);
      if (o->tok == NULL) abort();
    }
    o->tok[o->ntok++] = t;
    p = q;
  }
  i = o->ntok > 0 && strcmp(o->tok[0], "omp") == 0 ? 1 : 0;
  {      /* `cancel, parallel` */
    int k = i + 1 < o->ntok && strcmp(o->tok[i], "cancel") == 0 ? i + 1 : i + 2 < o->ntok && strcmp(o->tok[i], "cancellation") == 0 && strcmp(o->tok[i + 1], "point") == 0 ? i + 2 : 0;
    if (k > 0 && strcmp(o->tok[k], ",") == 0) { o->ntok--; for (; k < o->ntok; k++) o->tok[k] = o->tok[k + 1]; }
  }
  if (i + 1 < o->ntok && strcmp(o->tok[i], "declare") == 0 && strcmp(o->tok[i + 1], "target") == 0) { o->name = ir_dup("declare target"); i += 2; }      /* `enter` is a clause */
  else
  /* `ordered` is a directive, and a clause of a loop; `allocate` too; `update` a word of `target update`, and a clause of atomic */
  for (; i < o->ntok && (strcmp(o->tok[i], "ordered") == 0 ? o->name[0] == '\0' : strcmp(o->tok[i], "update") == 0 ? strcmp(o->name, "target") == 0
                                                           : strcmp(o->tok[i], "allocate") == 0 ? o->name[0] == '\0'
                                                           : ir_omp_word(o->tok[i])); i++) o->name = o->name[0] == '\0' ? ir_dup(o->tok[i]) : ir_fmt("%s %s", o->name, o->tok[i]);
  if (o->name[0] == '\0') { o->name = i < o->ntok ? o->tok[i] : o->name; ir_omp_refuse(o, "unknown directive"); return o; }
  while (i < o->ntok) {
    ir_omp_clause *c;
    if (strcmp(o->tok[i], ",") == 0) { i++; continue; }
    if (o->ncl == IR_OMP_CL) { ir_omp_refuse(o, "too many clauses"); return o; }
    c = &o->cl[o->ncl++];
    if (strcmp(o->tok[i], "(") == 0) c->name = "()";       /* critical (NAME), flush (LIST), threadprivate (LIST) */
    else c->name = o->tok[i++];
    c->a = c->b = i;
    if (i < o->ntok && strcmp(o->tok[i], "(") == 0) {
      int depth = 0;
      c->a = ++i;
      for (; i < o->ntok; i++) {
        if (strcmp(o->tok[i], "(") == 0) depth++;
        else if (strcmp(o->tok[i], ")") == 0 && depth-- == 0) break;
      }
      c->b = i;
      if (i == o->ntok) { ir_omp_refuse(o, "a missing `)`"); return o; }
      i++;
    }
  }
  return o;
}

static ir_omp_clause *ir_omp_find(ir_omp_dir *o, const char *name)
{
  int i;
  for (i = 0; i < o->ncl; i++) if (strcmp(o->cl[i].name, name) == 0) return &o->cl[i];
  return NULL;
}

/* The argument of a clause that says if the clause counts, when the front end could not tell (it takes the others out). */
static int ir_omp_asks(ir_omp_clause *c) { return c != NULL && c->a < c->b; }

/* What `default` says about variables of this type: "" when it is about another category of them. */
static int ir_omp_category(const char *c, a_type_ptr t)
{
  t = skip_typerefs(t);
  if (is_any_reference_type(t)) t = skip_typerefs(t->variant.pointer.type);
  return strcmp(c, "all") == 0 || strcmp(c, ir_is_pointer(t) ? "pointer" : is_array_type(t) || is_class_struct_union_type(t) ? "aggregate" : "scalar") == 0;
}
static const char *ir_omp_default(ir_omp_dir *o, a_variable_ptr v)
{
  ir_omp_clause *c = ir_omp_find(o, "default");
  if (c == NULL || c->a >= c->b || (c->a + 2 < c->b && !ir_omp_category(o->tok[c->a + 2], v->type))) return "";
  return o->tok[c->a];
}

/* The type of a pointer to a t. The value of an array or a class object is its address already. */
static char *ir_omp_ptr(a_type_ptr t)
{
  a_type_ptr u = skip_typerefs(t);
  return is_array_type(u) || is_class_struct_union_type(u) ? ir_valtext(t) : ir_fmt("(ptr %s)", ir_valtext(t));
}

/* All of the predefined allocators give the same memory here; omp_null_allocator is the program's default one (2). */
static int ir_omp_allocator(const char *w)
{
  if (strcmp(w, "omp_null_allocator") == 0) return 2;
  return strstr("|omp_null_allocator|omp_default_mem_alloc|omp_large_cap_mem_alloc|omp_const_mem_alloc|omp_high_bw_mem_alloc|omp_low_lat_mem_alloc|"
                "omp_cgroup_mem_alloc|omp_pteam_mem_alloc|omp_thread_mem_alloc|", ir_fmt("|%s|", w)) != NULL;
}

/* allocate([allocator(A), align(N):] LIST), or A: LIST. With a predefined allocator the copies are where they would be without it, with the
   alignment. Returns that of the item name (0: not in the list); name NULL: refuse what is not supported. ir_omp_alloc_a, _b: the tokens of
   an allocator of the program's for it (a: -1 without one, which means the default allocator: the program can set it; -2 for a predefined one).
   libgomp gives the memory of the copy (ir_omp_privatize) unless it is a predefined one. */
static int ir_omp_alloc_a, ir_omp_alloc_b;
static unsigned long long ir_omp_allocate(ir_omp_dir *o, ir_omp_clause *c, const char *name)
{
  int i, colon = -1, depth = 0, ua = -1, ub = -1;
  unsigned long long al = 1;
  for (i = c->a; i < c->b; i++) {
    depth += strcmp(o->tok[i], "(") == 0 ? 1 : strcmp(o->tok[i], ")") == 0 ? -1 : 0;
    if (depth == 0 && strcmp(o->tok[i], ":") == 0) { colon = i; break; }
  }
  for (i = c->a; i < colon; ) {
    if (strcmp(o->tok[i], ",") == 0) { i++; continue; }
    if (i + 3 < colon && strcmp(o->tok[i], "align") == 0 && strcmp(o->tok[i + 1], "(") == 0 && strcmp(o->tok[i + 3], ")") == 0 && ir_omp_is_digit((unsigned char)o->tok[i + 2][0])) {
      al = strtoull(o->tok[i + 2], NULL, 0);
      i += 4;
    } else if (i + 3 < colon && strcmp(o->tok[i], "allocator") == 0 && strcmp(o->tok[i + 1], "(") == 0 && strcmp(o->tok[i + 3], ")") == 0 && ir_omp_allocator(o->tok[i + 2])) {
      if (ir_omp_allocator(o->tok[i + 2]) == 1) ua = -2;
      i += 4;
    }
    else if (ir_omp_allocator(o->tok[i]) && (i + 1 == colon || strcmp(o->tok[i + 1], ",") == 0)) {
      if (ir_omp_allocator(o->tok[i]) == 1) ua = -2;
      i++;
    } else if (strcmp(o->tok[i], "align") == 0) { ir_omp_refuse(o, "`allocate` with an alignment that is not a number"); return 0; }
    else {         /* an allocator of the program's: allocator(EXPR), or EXPR alone */
      int e, dp = 0, in = strcmp(o->tok[i], "allocator") == 0 && i + 1 < colon && strcmp(o->tok[i + 1], "(") == 0;
      if (in) i += 2;
      for (e = i; e < colon; e++) {
        if (strcmp(o->tok[e], "(") == 0) dp++;
        else if (strcmp(o->tok[e], ")") == 0) { if (dp-- == 0) break; }
        else if (strcmp(o->tok[e], ",") == 0 && dp == 0) break;
      }
      if (ua != -1 || e == i || (in && (e == colon || strcmp(o->tok[e], ")") != 0))) { ir_omp_refuse(o, "the allocator of `allocate`"); return 0; }
      ua = i;
      ub = e;
      i = e + in;
    }
  }
  if (al == 0 || (al & (al - 1)) != 0) { ir_omp_refuse(o, "`allocate` with an alignment that is not a power of two"); return 0; }
  for (i = colon < 0 ? c->a : colon + 1; name != NULL && i < c->b; i++)
    if (strcmp(o->tok[i], name) == 0) {
      ir_omp_alloc_a = ua;
      ir_omp_alloc_b = ub;
      return al;
    }
  return 0;
}

/* Does an `allocate` clause ask for memory for the item name that the variable would not have anyway? */
static int ir_omp_allocated(ir_omp_dir *o, const char *name)
{
  int i;
  for (i = 0; i < o->ncl && name != NULL && !o->bad; i++) {
    if (strcmp(o->cl[i].name, "allocate") != 0) continue;
    {
      unsigned long long al = ir_omp_allocate(o, &o->cl[i], name);
      if (al > 1 || (al == 1 && ir_omp_alloc_a != -2)) return 1;
    }
  }
  return 0;
}

/* Refuse the clauses that are not in the list ok ("|a|b|"). */
static void ir_omp_only(ir_omp_dir *o, const char *ok)
{
  int i;
  for (i = 0; i < o->ncl && !o->bad; i++)
    if (strstr(o->name, "simd") != NULL && strstr("|nontemporal|simdlen|safelen|aligned|", ir_fmt("|%s|", o->cl[i].name)) != NULL) continue;      /* hints */
    else if (strcmp(o->cl[i].name, "allocate") == 0 && strstr(ok, "|private|") != NULL) (void)ir_omp_allocate(o, &o->cl[i], NULL);
    else
    if (strcmp(o->cl[i].name, "__nfcxx_omp_own") == 0) {
      if (strstr(o->name, "loop") != NULL) ir_omp_refuse(o, "`reduction(original(private), ...)`");
      else if (ir_omp_find(o, "nowait") != NULL) ir_omp_refuse(o, "`reduction(original(private), ...)` together with `nowait`");
    } else if (ir_omp_asks(&o->cl[i]) && strstr("|full|seq_cst|acq_rel|acquire|release|relaxed|read|write|capture|compare|weak|threads|simd|", ir_fmt("|%s|", o->cl[i].name)) != NULL)
      ir_omp_refuse(o, ir_fmt("the argument of `%s`, which is not constant", o->cl[i].name));
    else if (strstr(ok, ir_fmt("|%s|", o->cl[i].name)) == NULL) ir_omp_refuse(o, ir_fmt("clause `%s` is not supported", o->cl[i].name));
}

/* v holds the address of its object: a reference, or a parameter of a class that is passed by the address of a copy. */
static int ir_omp_isref(a_variable_ptr v)
{
  return ir_is_ref_type(v->type) ||
         (v->is_parameter && v->variant.assoc_param_type != NULL && v->variant.assoc_param_type->passed_via_copy_constructor && ir_is_pointer(v->type) &&
          ir_is_aggregate(skip_typerefs(v->type)->variant.pointer.type));
}

/* ---- what the front end scanned for the clauses (nfcxx_omp_hide) ---- */

typedef struct ir_omp_hid { const char *key; a_statement_ptr s; struct ir_omp_hid *next; } ir_omp_hid;
static ir_omp_hid *ir_omp_hids;    /* the ones met in the function, the last first */

static nfcxx_omp_hidden *ir_omp_hidden_of(a_statement_ptr s)
{
  nfcxx_omp_hidden *h;
  if (s->kind != stmk_expr) return NULL;
  for (h = *nfcxx_omp_hiddens(); h != NULL; h = h->next) if (h->stmt == (void *)s) return h;
  return NULL;
}

/* 1 when s is such a statement: it is kept for its clause. */
static int ir_omp_hidden(a_statement_ptr s)
{
  nfcxx_omp_hidden *h = ir_omp_hidden_of(s);
  ir_omp_hid *n;
  if (h == NULL) return 0;
  n = (ir_omp_hid *)malloc(sizeof *n);
  if (n == NULL) abort();
  n->key = h->key;
  n->s = s;
  n->next = ir_omp_hids;
  ir_omp_hids = n;
  return 1;
}

static an_expr_node_ptr ir_omp_hid_expr(const char *key)
{
  ir_omp_hid *h;
  for (h = ir_omp_hids; h != NULL; h = h->next) if (strcmp(h->key, key) == 0) return h->s->expr;
  return NULL;
}

/* The tokens [a, b) without spaces, after kind. */
static char *ir_omp_text(ir_omp_dir *o, const char *kind, int a, int b)
{
  char *r = ir_dup(kind);
  for (; a < b; a++) r = ir_fmt("%s%s", r, o->tok[a]);
  return r;
}

/* The value of a scanned expression. */
static ir_val ir_omp_hid_value(an_expr_node_ptr e)
{
  ir_tmp_scope tmps;
  ir_val v;
  while (e->kind == enk_operation && e->variant.operation.kind == (an_expr_operator_kind)eok_cast && ir_is_void(e->type)) e = ir_operand(e, 0);
  ir_tmp_begin(&tmps);
  v = ir_rval(e);
  ir_tmp_flush(&tmps, ir_depth);
  ir_tmp_end(&tmps, ir_depth);
  return v;
}

static char *ir_omp_sym(const char *name) { return name != NULL ? ir_fmt("&\"%s\"", name) : NULL; }

/* The function called in e, but for the front end's own elem(). */
static a_routine_ptr ir_omp_callee(an_expr_node_ptr e)
{
  a_routine_ptr r = NULL;
  an_expr_node_ptr p;
  if (e == NULL) return NULL;
  if (e->kind == enk_object_lifetime) return ir_omp_callee(e->variant.object_lifetime.expr);
  if (e->kind != enk_operation) return NULL;
  if (e->variant.operation.kind == (an_expr_operator_kind)eok_call) {
    for (p = ir_operand(e, 0); p != NULL && p->kind == enk_operation; p = ir_operand(p, 0)) ;
    if (p != NULL && p->kind == enk_routine && strstr(ir_rout_name(p->variant.routine.ptr), "__nfcxx_omp4elemI") == NULL) return p->variant.routine.ptr;
  }
  for (p = e->variant.operation.operands; p != NULL && r == NULL; p = p->next) r = ir_omp_callee(p);
  return r;
}

/* The function that the scanned call with this key calls (an operand), or NULL. */
static char *ir_omp_fn(const char *key)
{
  const char *why = NULL;
  a_routine_ptr r = ir_omp_callee(ir_omp_hid_expr(key));
  return r != NULL ? ir_omp_sym(ir_rout_addr(r, &why)) : NULL;
}

/* ---- expressions in clauses: computed as long ---- */

typedef struct ir_omp_ex { ir_omp_dir *o; int i, b; } ir_omp_ex;
static char *ir_omp_expr(ir_omp_ex *x, int prec);
static ir_val ir_conv_num(ir_val v, a_type_ptr to);

static const char *ir_omp_peek(ir_omp_ex *x) { return x->i < x->b ? x->o->tok[x->i] : ""; }
static a_type_ptr ir_omp_long(void) { return integer_type((an_integer_kind)ik_long); }

static char *ir_omp_as_long(ir_omp_dir *o, ir_val v)
{
  if (v.t == NULL) return ir_cv("long", v.s);
  if (ir_is_integer(v.t) && !ir_is_i128(v.t)) return ir_cv("long", v.s);
  if (ir_is_pointer(v.t)) return ir_let("long", ir_fmt("(p2i long %s)", v.s));
  ir_omp_refuse(o, "an expression in a clause that is not an integer");
  return ir_dup("(const long 0)");
}

static char *ir_omp_name(ir_omp_ex *x)
{
  const char *n = x->o->tok[x->i++];
  a_variable_ptr v;
  if (strcmp(n, "true") == 0) return ir_dup("(const long 1)");
  if (strcmp(n, "false") == 0) return ir_dup("(const long 0)");
  if (strncmp(n, "omp_get_", 8) == 0 && x->i + 1 < x->b && strcmp(x->o->tok[x->i], "(") == 0 && strcmp(x->o->tok[x->i + 1], ")") == 0) {
    x->i += 2;
    return ir_cv("long", ir_let("int", ir_fmt("(call int &\"%s\")", n)));
  }
  v = ir_omp_var(n);
  if (v == NULL) {
    ir_omp_refuse(x->o, ir_fmt("`%s` in a clause is not a variable of the function or the file", n));
    return ir_dup("(const long 0)");
  }
  {
    a_type_ptr t = v->type;
    ir_val a;
    /* a constant that is folded where the program reads it may have no storage: its value */
    if (var_has_static_or_thread_storage_duration(v) && v->init_kind == initk_static && v->initializer.constant != NULL &&
        v->initializer.constant->kind == ck_integer && is_const_qualified_type(t))
      return ir_omp_as_long(x->o, ir_const_value(v->initializer.constant, t));
    a = ir_var_addr(v, t, ir_is_volatile(t));
    if (ir_is_ref_type(t)) a = ir_mk_addr(ir_load(a).s, skip_typerefs(t)->variant.pointer.type, 0);
    if (ir_is_aggregate(a.t)) { ir_omp_refuse(x->o, ir_fmt("`%s` in a clause's expression", n)); return ir_dup("(const long 0)"); }
    return ir_omp_as_long(x->o, ir_load(a));
  }
}

static char *ir_omp_unary(ir_omp_ex *x)
{
  const char *t = ir_omp_peek(x);
  if (strcmp(t, "(") == 0) {
    char *r;
    x->i++;
    r = ir_omp_expr(x, 0);
    if (strcmp(ir_omp_peek(x), ")") != 0) ir_omp_refuse(x->o, "an expression in a clause is not understood");
    x->i++;
    return r;
  }
  if (strcmp(t, "-") == 0) { x->i++; return ir_let("long", ir_fmt("(wneg long %s)", ir_omp_unary(x))); }
  if (strcmp(t, "+") == 0) { x->i++; return ir_omp_unary(x); }
  if (strcmp(t, "!") == 0) { x->i++; return ir_cv("long", ir_let("bool", ir_fmt("(eq long %s (const long 0))", ir_omp_unary(x)))); }
  if (ir_omp_is_digit((unsigned char)t[0])) {
    char *end;
    unsigned long long v = strtoull(t, &end, 0);
    x->i++;
    if (strspn(end, "uUlL") != strlen(end)) ir_omp_refuse(x->o, ir_fmt("`%s` in a clause is not an integer", t));
    return ir_fmt("(const long %lld)", (long long)v);
  }
  if (ir_omp_is_id((unsigned char)t[0])) return ir_omp_name(x);
  ir_omp_refuse(x->o, "an expression in a clause is not understood");
  x->i = x->b;
  return ir_dup("(const long 0)");
}

/* Binary operators by precedence. Both operands of && and || are evaluated: nothing in these expressions has an effect. */
static char *ir_omp_expr(ir_omp_ex *x, int prec)
{
  static const struct { const char *t; int p; const char *op; int cmp; } ops[] = {
    { "||", 1, "or", 2 }, { "&&", 2, "and", 2 }, { "==", 3, "eq", 1 }, { "!=", 3, "ne", 1 }, { "<", 4, "lt.s", 1 }, { "<=", 4, "le.s", 1 },
    { ">", 4, "lt.s", 3 }, { ">=", 4, "le.s", 3 }, { "<<", 5, "cshl", 0 }, { ">>", 5, "cshr", 0 }, { "+", 6, "wadd", 0 }, { "-", 6, "wsub", 0 },
    { "*", 7, "wmul", 0 }, { "/", 7, "cdiv", 0 }, { "%", 7, "crem", 0 }, { NULL, 0, NULL, 0 } };
  char *a = ir_omp_unary(x);
  for (;;) {
    const char *t = ir_omp_peek(x);
    char *b;
    int k;
    if (x->o->bad) return a;
    if (strcmp(t, "?") == 0 && prec == 0) {
      char *y, *z, *r = NULL;
      ir_val s = ir_temp(ir_omp_long());
      x->i++;
      y = ir_omp_expr(x, 0);
      if (strcmp(ir_omp_peek(x), ":") != 0) { ir_omp_refuse(x->o, "an expression in a clause is not understood"); return a; }
      x->i++;
      z = ir_omp_expr(x, 0);
      ir_emit(ir_fmt("(store long %s %s)", s.s, z));
      ir_emit(ir_fmt("(if %s (then (store long %s %s)))", ir_let("bool", ir_fmt("(ne long %s (const long 0))", a)), s.s, y));
      r = ir_let("long", ir_fmt("(load long %s)", s.s));
      return r;
    }
    for (k = 0; ops[k].t != NULL && strcmp(ops[k].t, t) != 0; k++) ;
    if (ops[k].t == NULL || ops[k].p <= prec) return a;
    x->i++;
    b = ir_omp_expr(x, ops[k].p);
    if (ops[k].cmp == 2) {
      a = ir_cv("long", ir_let("bool", ir_fmt("(ne long %s (const long 0))", a)));
      b = ir_cv("long", ir_let("bool", ir_fmt("(ne long %s (const long 0))", b)));
    }
    if (ops[k].cmp == 1) a = ir_cv("long", ir_let("bool", ir_fmt("(%s long %s %s)", ops[k].op, a, b)));
    else if (ops[k].cmp == 3) a = ir_cv("long", ir_let("bool", ir_fmt("(%s long %s %s)", ops[k].op, b, a)));
    else a = ir_let("long", ir_fmt("(%s long %s %s)", ops[k].op, a, ops[k].p == 5 ? ir_cv("int", b) : b));
  }
}

/* The whole of tokens [a, b) as a long. */
static char *ir_omp_value(ir_omp_dir *o, int a, int b)
{
  ir_omp_ex x;
  char *r;
  x.o = o;
  x.i = a;
  x.b = b;
  if (a >= b) { ir_omp_refuse(o, "a clause has no expression"); return ir_dup("(const long 0)"); }
  {
    an_expr_node_ptr e = ir_omp_hid_expr(ir_omp_text(o, "I:", a, b));
    if (e == NULL) e = ir_omp_hid_expr(ir_omp_text(o, "E:", a, b));
    if (e != NULL) return ir_omp_as_long(o, ir_omp_hid_value(e));
  }
  r = ir_omp_expr(&x, 0);
  if (x.i != b) ir_omp_refuse(o, "an expression in a clause is not understood");
  return r;
}

/* `if` with an optional modifier: if(parallel: e). 1 (a bool operand in *c) when the directive has one that applies to it. */
static int ir_omp_if(ir_omp_dir *o, const char *which, char **c)
{
  int i;
  for (i = 0; i < o->ncl; i++) {
    int a = o->cl[i].a;
    if (strcmp(o->cl[i].name, "if") != 0) continue;
    if (a + 1 < o->cl[i].b && strcmp(o->tok[a + 1], ":") == 0) {
      if (strcmp(o->tok[a], which) != 0) continue;
      a += 2;
    }
    *c = ir_let("bool", ir_fmt("(ne long %s (const long 0))", ir_omp_value(o, a, o->cl[i].b)));
    return 1;
  }
  return 0;
}

/* ---- private copies ---- */

enum { IR_OMP_PRIVATE = 1, IR_OMP_FIRST = 2, IR_OMP_LAST = 4, IR_OMP_REDUCE = 8, IR_OMP_SECTION = 16, IR_OMP_EVEN_NONE = 32 };      /* EVEN_NONE: the value after the loop also when it has no iterations */
typedef struct ir_omp_copy {
  a_variable_ptr var;
  int slot;                        /* its entry in ir_slots */
  char *old;                       /* what the entry held */
  a_type_ptr t;                    /* the object's type (a reference's referent) */
  char *orig, *copy;               /* the addresses of the object and of the thread's copy */
  int what, level;
  const char *op;                  /* of a reduction */
  const char *item;                /* its name in the clause */
  int own;                         /* of a reduction: each thread has an original of its own (original(private)) */
  int cls;                         /* its class has operations of its own: the functions the front end instantiated do them */
  char *comb, *init;               /* the functions of a `declare reduction` */
  an_expr_node_ptr combx, initx;   /* C: the statement expressions of one declared in a block */
  struct ir_omp_reg *reg;          /* no variable: the end of a reduction(task, ...) (ir_omp_reg_end) */
  char *count;                     /* an array section: orig and copy are its first elements, t their type, count (a long) their number */
  char *last, *wrote;              /* lastprivate(conditional:): the number (from 1) of the last iteration that wrote the copy; an int: this one did */
  char *alloc;                     /* the allocator (an unsigned long) whose memory the copy is */
  struct ir_omp_copy *prev;
} ir_omp_copy;
static ir_omp_copy *ir_omp_copies;     /* the variables that have a copy here, the most recent first */

static int ir_omp_same(an_expr_node_ptr a, an_expr_node_ptr b);
struct ir_omp_object;
static void ir_omp_user_reduction(ir_omp_copy *c, a_type_ptr e);
static void ir_omp_section_end(ir_omp_copy *c);

static ir_omp_copy *ir_omp_copy_of(a_variable_ptr v)
{
  ir_omp_copy *c;
  for (c = ir_omp_copies; c != NULL; c = c->prev) if (c->var == v) return c;
  return NULL;
}

/* The entry of ir_slots for var; one is made for a static object, which has none. */
static int ir_omp_slot_index(a_variable_ptr v)
{
  int i;
  if (ir_tab_find(&ir_slots, v) == NULL) {
    if (var_has_static_or_thread_storage_duration(v)) ir_tab_put(&ir_slots, v, ir_global_op(v));
    else (void)ir_var_addr(v, v->type, 0);
  }
  for (i = 0; i < ir_slots.n; i++) if (ir_slots.e[i].key == (const void *)v) return i;
  abort();
}

static a_type_ptr ir_omp_elem(a_type_ptr t)
{
  t = skip_typerefs(t);
  while (t->kind == tk_array) t = skip_typerefs(t->variant.array.element_type);
  return t;
}

/* Is e a class of C++? Not the struct that the front end makes for a _Complex type. */
static int ir_omp_class(a_type_ptr e)
{
  return !C_mode() && (e->kind == tk_struct || e->kind == tk_union || e->kind == tk_class) &&
         (e->source_corresp.name == NULL || strncmp(e->source_corresp.name, "_Complex_", 9) != 0);
}

static int ir_omp_is_cls(a_type_ptr e)
{
  if (!ir_omp_class(e)) return 0;
  return nfcxx_omp_class_marked(e, -1) >= 0 ? nfcxx_omp_class_marked(e, -1) & 1 : !is_trivially_copyable_type(e) || type_has_nontrivial_default_constructor(e);
}

/* Is a copy of an object of type e more than its bytes? */
static int ir_omp_copied_by_code(a_type_ptr e)
{
  if (!ir_omp_class(e)) return 0;
  return nfcxx_omp_class_marked(e, -1) >= 0 ? (nfcxx_omp_class_marked(e, -1) >> 1) & 1 : !is_trivially_copyable_type(e);
}

/* Has an object of type t (the elements of an array) a destructor to run? */
static int ir_omp_destroyed(a_type_ptr t)
{
  a_type_ptr e = ir_omp_elem(t);
  if (!ir_omp_class(e) || e->source_corresp.assoc_info == NULL) return 0;      /* (none: the front end made it up, for EH tables) */
  return nfcxx_omp_class_marked(e, -1) >= 0 ? (nfcxx_omp_class_marked(e, -1) >> 2) & 1 : type_has_nontrivial_destructor(e);
}

/* Call the class's operation fn (dflt, copy, asgn, dtor) for item's object at dst, from the one at src. */
static void ir_omp_class_op(ir_omp_dir *o, const char *fn, const char *item, const char *dst, const char *src)
{
  char *f = ir_omp_fn(ir_fmt("%s:%s", fn, item));
  if (f == NULL) { ir_omp_refuse(o, ir_fmt("a copy of `%s`, whose class has a constructor, destructor or copy operation of its own", item)); return; }
  if (src != NULL) src = ir_let("(ptr void)", ir_fmt("(offset %s 0)", src));
  ir_emit(ir_fmt("(eval (call void %s %s%s%s))", f, dst, src != NULL ? " " : "", src != NULL ? src : ""));
}

/* An item that is no variable of the function (what a lambda captured, a member, a structured binding) is given a variable of
   its own here, at the object's address; while a copy of it is in use, the nodes of the program that mean the object
   mean the copy (ir_omp_sub_of). */
/* e: its node, or (ptr) the one of its address, as for what a lambda captured by reference */
/* bits: it is a bit-field, and the variable (as every copy of it) an object of its type whose low bits are the value */
/* held: a task group that is open reduces it */
typedef struct ir_omp_object { a_variable_ptr v; an_expr_node_ptr e; int ptr, on, bits, held; struct ir_omp_object *next; } ir_omp_object;
static ir_omp_object *ir_omp_objects;

static an_expr_node_ptr ir_omp_item_node(const char *key, int *ptr)
{
  an_expr_node_ptr e = ir_omp_hid_expr(key);
  *ptr = 1;
  if (e == NULL && key[0] == 'V' && key[1] == ':' && (e = ir_omp_hid_expr(ir_fmt("VB:%s", key + 2))) != NULL) {      /* a bit-field */
    while (e->kind == enk_operation && (ir_is_void(e->type) || e->variant.operation.kind == (an_expr_operator_kind)eok_cast)) e = ir_operand(e, 0);
    if (e->kind == enk_operation && e->variant.operation.kind == (an_expr_operator_kind)eok_assign) e = ir_operand(e, 1);
    while (e->kind == enk_operation && (e->variant.operation.kind == (an_expr_operator_kind)eok_cast || e->variant.operation.kind == (an_expr_operator_kind)eok_parens)) e = ir_operand(e, 0);
    *ptr = 0;
    return e;
  }
  for (; e != NULL && e->kind == enk_operation; e = ir_operand(e, 0)) {
    if (e->variant.operation.kind == (an_expr_operator_kind)eok_address_of) *ptr = 0;
    else if (e->variant.operation.kind != (an_expr_operator_kind)eok_cast && e->variant.operation.kind != (an_expr_operator_kind)eok_parens) break;
  }
  return e;
}

/* 1 when the program's node e stands for the object of x. */
static int ir_omp_means(ir_omp_object *x, an_expr_node_ptr e)
{
  if (!x->ptr) return ir_omp_same(x->e, e);
  return e->kind == enk_operation && e->variant.operation.kind == (an_expr_operator_kind)eok_indirect && ir_omp_same(x->e, ir_operand(e, 0));
}

static ir_omp_object *ir_omp_object_of(a_variable_ptr v)
{
  ir_omp_object *x;
  for (x = ir_omp_objects; x != NULL; x = x->next) if (x->v == v) return x;
  return NULL;
}

/* The static variable whose address the constant e is, or NULL. */
static a_variable_ptr ir_omp_address_of(an_expr_node_ptr e)
{
  a_constant_ptr c = e->kind == enk_constant ? e->variant.constant.ptr : NULL;
  if (c == NULL || c->kind != ck_address || c->variant.address.kind != abk_variable || c->variant.address.offset != 0) return NULL;
  return identical_types(skip_typerefs(skip_typerefs(e->type)->variant.pointer.type), skip_typerefs(c->variant.address.variant.variable->type)) ? c->variant.address.variant.variable : NULL;
}

static a_variable_ptr ir_omp_object_for(an_expr_node_ptr e, int ptr, char *name);
/* The field when the node is a bit-field, or NULL. */
static a_field_ptr ir_omp_bit_field(an_expr_node_ptr e)
{
  an_expr_node_ptr f;
  if (e == NULL || e->kind != enk_operation || (e->variant.operation.kind != (an_expr_operator_kind)eok_points_to_field && e->variant.operation.kind != (an_expr_operator_kind)eok_dot_field)) return NULL;
  f = ir_operand(e, 1);
  return f != NULL && f->kind == enk_field && f->variant.field.ptr->is_bit_field ? f->variant.field.ptr : NULL;
}
/* The value of the bit-field x in the variable, or a copy of it, at op. */
static ir_val ir_omp_bits_at(ir_omp_object *x, const char *op)
{
  a_field_ptr f = ir_omp_bit_field(x->e);
  ir_val a = ir_mk_addr((char *)op, x->v->type, 0);
  a.bf_unit = (unsigned)ir_size_of(x->v->type);
  a.bf_boff = 0;
  a.bf_width = (unsigned)f->bit_size;
  a.bf_sign = f->bit_field_is_signed != 0;
  a.bf_ty = ir_bf_type(x->v->type, a.bf_sign);
  return a;
}
/* Before the lowering reads such an object whole: the program wrote its low bits only. */
static void ir_omp_bits_tidy(ir_omp_copy *c, const char *op)
{
  ir_omp_object *x = ir_omp_object_of(c->var);
  if (x != NULL && x->bits) ir_store(x->v->type, op, ir_load(ir_omp_bits_at(x, op)).s, 0);
}
/* The bit-field itself, when c is a copy of it and not of another copy: to c->orig (out 0) or from it. */
static void ir_omp_bits_sync(ir_omp_copy *c, int out)
{
  ir_omp_object *x = ir_omp_object_of(c->var);
  ir_omp_copy *y;
  int on;
  ir_val a;
  if (x == NULL || !x->bits) return;
  for (y = c->prev; y != NULL && y->var != c->var; y = y->prev) ;
  if (y != NULL) { ir_omp_bits_tidy(c, c->orig); return; }
  on = x->on;
  x->on = 0;
  a = ir_lval(x->e);
  if (out) ir_store_lv(a, ir_load(ir_mk_addr(c->orig, x->v->type, 0)).s);
  else {
    c->orig = ir_temp(x->v->type).s;      /* not the one that the threads share */
    ir_store(x->v->type, c->orig, ir_load(a).s, 0);
  }
  x->on = on;
}
/* Can the clause that has token a in its list take a bit-field? The others write the object, or leave a copy of it, in ways of their own. */
static int ir_omp_bits_ok(ir_omp_dir *o, int a, const char **clause)
{
  int i;
  const char *c;
  for (i = 0; i < o->ncl && !(a >= o->cl[i].a && a < o->cl[i].b); i++) ;
  *clause = "";
  if (i == o->ncl) return 0;
  *clause = c = o->cl[i].name;
  return strcmp(c, "shared") == 0 || strcmp(c, "private") == 0 || strcmp(c, "firstprivate") == 0 || strcmp(c, "lastprivate") == 0 || strcmp(c, "linear") == 0 ||
         strcmp(c, "copyprivate") == 0 || strcmp(c, "task_reduction") == 0 || strcmp(c, "in_reduction") == 0 ||
         (strcmp(c, "reduction") == 0 && strcmp(o->tok[o->cl[i].a], "inscan") != 0);
}
static a_variable_ptr ir_omp_item(ir_omp_dir *o, int a, int b)
{
  char *name = ir_omp_text(o, "", a, b);
  int ptr;
  an_expr_node_ptr e = ir_omp_item_node(ir_fmt("V:%s", name), &ptr);
  if (e != NULL && ir_omp_bit_field(e) != NULL) {
    const char *clause;
    ir_omp_object *x;
    if (!ir_omp_bits_ok(o, a, &clause)) { ir_omp_refuse(o, ir_fmt("the bit-field `%s` in this clause", name)); return NULL; }
    if (strcmp(clause, "in_reduction") == 0)      /* libgomp knows it by the address that the group around the task has registered */
      for (x = ir_omp_objects; x != NULL; x = x->next) if ((x->on || x->held) && ir_omp_same(x->e, e)) return x->v;
  }
  if (e == NULL || (b == a + 1 && ir_omp_hid_expr(ir_fmt("VN:%s", name)) != NULL)) return b == a + 1 ? ir_omp_var(o->tok[a]) : NULL;
  if (ir_omp_address_of(e) != NULL) return ir_omp_address_of(e);
  if (e->kind == enk_variable && (!ptr || ir_omp_isref(e->variant.variable.ptr))) return e->variant.variable.ptr;
  if (!ptr && e->kind == enk_operation && e->variant.operation.kind == (an_expr_operator_kind)eok_indirect && ir_operand(e, 0)->kind == enk_variable &&
      ir_omp_isref(ir_operand(e, 0)->variant.variable.ptr)) return ir_operand(e, 0)->variant.variable.ptr;     /* a reference */
  return ir_omp_object_for(e, ptr, name);
}

/* The variable for the object that node e means (ptr: whose address it is), which is none of the function's. */
static a_variable_ptr ir_omp_object_for(an_expr_node_ptr e, int ptr, char *name)
{
  ir_omp_object *x;
  a_type_ptr t;
  for (x = ir_omp_objects; x != NULL; x = x->next) if (x->ptr == ptr && ir_omp_same(x->e, e) && x->on) return x->v;
  t = ptr ? skip_typerefs(e->type)->variant.pointer.type : e->type;
  x = (ir_omp_object *)calloc(1, sizeof *x);
  if (x == NULL || (x->v = (a_variable_ptr)calloc(1, sizeof *x->v)) == NULL) abort();
  x->v->source_corresp.name = name;
  x->v->type = t;
  x->e = e;
  x->ptr = ptr;
  if ((x->bits = !ptr && ir_omp_bit_field(e) != NULL)) {
    char *op = ir_temp(t).s;
    ir_store(t, op, ir_load(ir_lval(e)).s, 0);
    ir_tab_put(&ir_slots, x->v, op);
  } else
  ir_tab_put(&ir_slots, x->v, ptr ? ir_rval(e).s : ir_lval(e).s);
  x->next = ir_omp_objects;
  ir_omp_objects = x;
  return x->v;
}

/* An array of variable length named item: the number of its elements (a long), or NULL when it is none. */
static char *ir_omp_vla(const char *item)
{
  an_expr_node_ptr e = item != NULL ? ir_omp_hid_expr(ir_fmt("VN:%s", item)) : NULL;
  return e != NULL ? ir_cv("long", ir_omp_hid_value(e).s) : NULL;
}
static a_type_ptr ir_omp_vla_elem(a_variable_ptr v) { return ir_omp_elem(skip_typerefs(v->type)->variant.pointer.type); }
/* Where its elements are: the variable, whose slot is op, is a pointer to them, also when it is a reference. */
static char *ir_omp_vla_at(a_variable_ptr v, const char *op)
{
  char *pt = ir_omp_ptr(ir_omp_vla_elem(v));
  return ir_let(pt, ir_fmt("(bitcast %s %s)", pt, ir_let(ir_valtext(v->type), ir_fmt("(load %s %s)", ir_valtext(v->type), op))));
}
/* What a step of 1 adds to a pointer: GNU arithmetic on `void *` counts bytes. */
static unsigned long long ir_omp_pointee_size(a_type_ptr pt)
{
  a_type_ptr t = skip_typerefs(pt)->variant.pointer.type;
  return ir_is_void(t) ? 1 : ir_size_of(t);
}

static char *ir_omp_bytes(ir_omp_copy *c) { return ir_o2("wmul", "unsigned_long", ir_cv("unsigned_long", c->count), ir_fmt("(const unsigned_long %llu)", ir_size_of(c->t))); }
/* The allocator (an unsigned long) that an `allocate` clause means for the item name; NULL: ordinary memory. *al: the alignment, when larger. */
static char *ir_omp_alloc_of(ir_omp_dir *o, const char *name, unsigned long long *al)
{
  int i, u = -2, ub = -1;
  unsigned long long more;
  for (i = 0; i < o->ncl && name != NULL; i++)
    if (strcmp(o->cl[i].name, "allocate") == 0 && (more = ir_omp_allocate(o, &o->cl[i], name)) > 0) {
      if (more > *al) *al = more;
      u = ir_omp_alloc_a;
      ub = ir_omp_alloc_b;
    }
  return u == -2 ? NULL : u == -1 ? ir_dup("(const unsigned_long 0)") : ir_cv("unsigned_long", ir_omp_value(o, u, ub));
}
/* Memory for the elements of c, a copy of an array of variable length or of a section, for the variable name. */
static char *ir_omp_vla_new(ir_omp_dir *o, ir_omp_copy *c, const char *name)
{
  char *pt = ir_omp_ptr(c->t), *p;
  unsigned long long al = 16;
  c->alloc = ir_omp_alloc_of(o, name, &al);
  if (c->alloc == NULL && al > 16) c->alloc = ir_dup("(const unsigned_long 1)");      /* omp_default_mem_alloc */
  p = c->alloc != NULL ? ir_fmt("(call (ptr void) &\"GOMP_alloc\" (const unsigned_long %llu) %s %s)", al, ir_omp_bytes(c), c->alloc)
                       : ir_fmt("(call (ptr void) &\"malloc\" %s)", ir_omp_bytes(c));
  return ir_let(pt, ir_fmt("(bitcast %s %s)", pt, ir_let("(ptr void)", p)));
}
static void ir_omp_assign(a_type_ptr t, const char *dst, const char *src);
/* c's object from src to dst. */
static void ir_omp_move(ir_omp_copy *c, const char *dst, const char *src)
{
  if (c->count == NULL) { ir_omp_assign(c->t, dst, src); return; }
  ir_emit(ir_fmt("(eval (call (ptr void) &\"memmove\" %s %s %s))", ir_let("(ptr void)", ir_fmt("(bitcast (ptr void) %s)", dst)),
                 ir_let("(ptr void)", ir_fmt("(bitcast (ptr void) %s)", src)), ir_omp_bytes(c)));
}

/* From here to ir_omp_drop the function's code for v uses a fresh object. NULL when its type is not supported. */
static ir_omp_copy *ir_omp_privatize(ir_omp_dir *o, a_variable_ptr v, int what)
{
  ir_omp_copy *c;
  a_type_ptr e;
  char *count;
  const char *nm = v->source_corresp.name;
  a_type_ptr t = ir_omp_isref(v) ? skip_typerefs(v->type)->variant.pointer.type : v->type;
  e = ir_omp_elem(t);
  if (!(what & IR_OMP_SECTION) && (count = ir_omp_vla(nm)) != NULL) {      /* an array of variable length: its variable is a pointer */
    char *slot;
    e = ir_omp_vla_elem(v);
    if ((c = ir_omp_privatize(o, v, what | IR_OMP_SECTION)) == NULL) return NULL;
    c->what = what;
    c->t = e;
    c->cls = ir_omp_is_cls(e);
    c->count = count;
    c->orig = ir_omp_vla_at(v, c->old);
    c->copy = ir_omp_vla_new(o, c, nm);
    slot = (char *)ir_slot_op((char *)malloc(1), ir_name_or(nm, "tmp"), v->type, 0);
    ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(v->type), slot, ir_let(ir_valtext(v->type), ir_fmt("(bitcast %s %s)", ir_valtext(v->type), c->copy))));
    ir_slots.e[c->slot].op = slot;
    return c;
  }
  if (!(what & IR_OMP_SECTION) && (v->is_vla || ir_type_is_variable(t))) { ir_omp_refuse(o, ir_fmt("a copy of `%s`, an array of variable length", nm)); return NULL; }
  c = (ir_omp_copy *)calloc(1, sizeof *c);
  if (c == NULL) abort();
  c->var = v;
  c->t = t;
  c->what = what;
  c->item = nm;
  c->cls = ir_omp_is_cls(e);
  c->level = ir_omp_level;
  c->slot = ir_omp_slot_index(v);
  { ir_omp_object *x = ir_omp_object_of(v); if (x != NULL) { x->on++; ir_omp_nobj++; } }
  c->old = ir_slots.e[c->slot].op;
  c->prev = ir_omp_copies;
  ir_omp_copies = c;
  if (what & IR_OMP_SECTION) return c;
  c->orig = ir_omp_isref(v) ? ir_load(ir_mk_addr(c->old, v->type, 0)).s : c->old;
  {
    char *key = (char *)malloc(1);     /* a slot of its own, named after the variable */
    unsigned long long al = ir_omp_isref(v) ? 0 : (unsigned long long)alignment_of_variable(v), more = 1;
    c->alloc = ir_omp_alloc_of(o, nm, &more);
    if (more > ir_align_of(t) && more > al) al = more;
    if (c->alloc != NULL) {
      char *pt = ir_omp_ptr(t);
      c->copy = ir_let(pt, ir_fmt("(bitcast %s %s)", pt, ir_let("(ptr void)", ir_fmt("(call (ptr void) &\"GOMP_alloc\" (const unsigned_long %llu) (const unsigned_long %llu) %s)",
                       al > ir_align_of(t) ? al : (unsigned long long)ir_align_of(t), ir_size_of(t), c->alloc))));
    } else
    c->copy = (char *)ir_slot_op(key, ir_name_or(nm, "tmp"), t, al);
    if (ir_omp_isref(v)) {
      char *pkey = (char *)malloc(1);
      const char *ps = ir_slot_op(pkey, ir_name_or(nm, "tmp"), v->type, 0);
      ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(v->type), ps, c->copy));
      ir_slots.e[c->slot].op = (char *)ps;
    } else {
      ir_slots.e[c->slot].op = c->copy;
    }
  }
  return c;
}

/* An item that is a reference r to a static object: the clause's variable is the object (the front end replaces r by it in constants), but the
   program's code can also read r. While c, the copy of the object, is in use, r refers to it. */
static void ir_omp_alias(ir_omp_dir *o, const char *item, ir_omp_copy *c)
{
  a_variable_ptr r = item != NULL && item[strspn(item, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")] == '\0' ? ir_omp_var(item) : NULL;
  ir_omp_copy *n;
  char *ref;
  if (r == NULL || c == NULL || r == c->var || !ir_omp_isref(r) || c->var == NULL || !var_has_static_or_thread_storage_duration(c->var)) return;
  if ((n = ir_omp_privatize(o, r, IR_OMP_SECTION)) == NULL) return;
  n->what = 0;
  n->cls = 0;
  n->copy = c->copy;
  ref = (char *)ir_slot_op((char *)malloc(1), ir_name_or(r->source_corresp.name, "tmp"), r->type, 0);
  ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(r->type), ref, c->copy));
  ir_slots.e[n->slot].op = ref;
}

static void ir_omp_assign(a_type_ptr t, const char *dst, const char *src)
{
  if (ir_is_aggregate(t) || ir_is_memval(t)) ir_copy(t, dst, src);
  else ir_store(t, dst, ir_load(ir_mk_addr((char *)src, t, 0)).s, 0);
}

static ir_omp_dir ir_omp_none;     /* for a refusal without a directive */

/* Run one(c, i) with i, a long operand, from 0 to n - 1. */
static void ir_omp_each(const char *n, void (*one)(ir_omp_copy *c, const char *i), ir_omp_copy *c)
{
  int d = ir_depth;
  ir_val k = ir_temp(ir_omp_long());
  char *i;
  ir_emit(ir_fmt("(store long %s (const long 0))", k.s));
  ir_line(d, "(loop");
  ir_line(d + 1, "(body");
  ir_depth = d + 2;
  i = ir_let("long", ir_fmt("(load long %s)", k.s));
  ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.s long %s %s)", i, n))));
  one(c, i);
  ir_close(1);
  ir_line(d + 1, "(step");
  ir_emit(ir_fmt("(store long %s %s)", k.s, ir_let("long", ir_fmt("(wadd long %s (const long 1))", ir_let("long", ir_fmt("(load long %s)", k.s))))));
  ir_close(2);
  ir_depth = d;
}

/* The same for each element of c, when it is an array of variable length. */
static struct { ir_omp_dir *o; const char *fn, *dst, *src; } ir_omp_whole;
static void ir_omp_class_at(ir_omp_copy *c, const char *i)
{
  char *src = ir_omp_whole.src != NULL ? ir_elem_addr((char *)ir_omp_whole.src, (char *)i, c->t, 0).s : NULL;
  ir_omp_class_op(ir_omp_whole.o, ir_omp_whole.fn, c->item, ir_elem_addr((char *)ir_omp_whole.dst, (char *)i, c->t, 0).s, src);
}
static void ir_omp_class_all(ir_omp_dir *o, const char *fn, ir_omp_copy *c, const char *dst, const char *src)
{
  if (c->count == NULL) { ir_omp_class_op(o, fn, c->item, dst, src); return; }
  ir_omp_whole.o = o;
  ir_omp_whole.fn = fn;
  ir_omp_whole.dst = dst;
  ir_omp_whole.src = src;
  ir_omp_each(c->count, ir_omp_class_at, c);
}
static void ir_omp_section_dtor(ir_omp_copy *c, const char *i) { ir_omp_class_op(&ir_omp_none, "dtor", c->item, ir_elem_addr(c->copy, (char *)i, c->t, 0).s, NULL); }
static void ir_omp_alloc_end(ir_omp_copy *c)
{
  if (c->alloc != NULL) ir_emit(ir_fmt("(eval (call void &\"GOMP_free\" %s %s))", ir_let("(ptr void)", ir_fmt("(bitcast (ptr void) %s)", c->copy)), c->alloc));
}
static void ir_omp_section_end(ir_omp_copy *c)
{
  if (c->cls) ir_omp_each(c->count, ir_omp_section_dtor, c);
  if (c->alloc != NULL) ir_omp_alloc_end(c);
  else ir_emit(ir_fmt("(eval (call void &\"free\" %s))", ir_let("(ptr void)", ir_fmt("(offset %s 0)", c->copy))));
}

/* The end of the copies made since mark, in code that leaves their construct by a jump. */
static void ir_omp_leave_copies(ir_omp_dir *o, ir_omp_copy *mark)
{
  ir_omp_copy *c;
  for (c = ir_omp_copies; c != mark && c != NULL; c = c->prev)
    if (c->count != NULL) ir_omp_section_end(c);
    else {
      if (c->cls && c->item != NULL) ir_omp_class_op(o, "dtor", c->item, c->copy, NULL);
      ir_omp_alloc_end(c);
    }
}

static void ir_omp_drop(ir_omp_copy *mark)
{
  while (ir_omp_copies != mark) {
    ir_omp_copy *c = ir_omp_copies;
    ir_omp_object *x;
    if (c->reg != NULL) {
      ir_omp_copies = c->prev;
      free(c->reg);
      free(c);
      continue;
    }
    x = ir_omp_object_of(c->var);
    ir_omp_none.name = ir_dup("");
    ir_omp_none.d = ir_depth;
    ir_omp_none.bad = 0;
    if (c->count != NULL) ir_omp_section_end(c);
    else {
      if (c->cls && c->item != NULL) ir_omp_class_op(&ir_omp_none, "dtor", c->item, c->copy, NULL);
      ir_omp_alloc_end(c);
    }
    if (x != NULL) { x->on--; ir_omp_nobj--; }
    ir_slots.e[c->slot].op = c->old;
    ir_omp_copies = c->prev;
    free(c);
  }
}

static ir_val ir_omp_int(int v, a_type_ptr t)
{
  return ir_conv_num(ir_mk_value(ir_fmt("(const int %d)", v), integer_type((an_integer_kind)ik_int)), t);
}

/* The identity of reduction operator op for the arithmetic type t. */
static ir_val ir_omp_identity(const char *op, a_type_ptr t)
{
  if (strcmp(op, "*") == 0 || strcmp(op, "&&") == 0) return ir_omp_int(1, t);
  if (strcmp(op, "&") == 0) return ir_omp_int(-1, t);
  if (strcmp(op, "min") == 0 || strcmp(op, "max") == 0) {
    int mx = op[1] == 'i';        /* min starts at the largest value */
    if (ir_is_float(t) || ir_is_fobj(t)) {
      int ok = 1;
      return ir_arith((an_expr_operator_kind)eok_divide, t, ir_omp_int(mx ? 1 : -1, t), ir_omp_int(0, t), 0, &ok);
    } else {
      int bits = (int)ir_size_of(t) * 8;
      unsigned long long all = bits == 64 ? ~0ULL : (1ULL << bits) - 1;
      if (ir_is_bool(t)) return ir_mk_value(ir_fmt("(const bool %d)", mx), t);
      if (ir_is_signed(t))
        return ir_mk_value(ir_fmt("(const %s %lld)", ir_valtext(t), mx ? (long long)(all >> 1) : -(long long)(all >> 1) - 1), t);
      return ir_mk_value(ir_fmt("(const %s %llu)", ir_valtext(t), mx ? all : 0ULL), t);
    }
  }
  return ir_omp_int(0, t);
}

/* *dst = *dst op *src, for one element. */
static void ir_omp_combine(ir_omp_dir *o, const char *op, a_type_ptr t, char *dst, char *src)
{
  ir_val a = ir_load(ir_mk_addr(dst, t, 0)), b = ir_load(ir_mk_addr(src, t, 0)), r;
  int ok = 1;
  if (strcmp(op, "min") == 0 || strcmp(op, "max") == 0) {
    char *c = ir_to_bool(ir_compare((an_expr_operator_kind)(op[1] == 'i' ? eok_lt : eok_gt), b, a));
    int d = ir_depth;
    ir_line(d, ir_fmt("(if %s", c));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    ir_store(t, dst, b.s, 0);
    ir_close(2);
    ir_depth = d;
    return;
  }
  if (strcmp(op, "&&") == 0 || strcmp(op, "||") == 0) {
    char *x = ir_cv("int", ir_to_bool(a)), *y = ir_cv("int", ir_to_bool(b));
    char *z = ir_let("int", ir_fmt("(%s int %s %s)", op[0] == '&' ? "and" : "or", x, y));
    r = ir_is_bool(t) ? ir_mk_value(ir_let("bool", ir_fmt("(ne int %s (const int 0))", z)), t)
                      : ir_conv_num(ir_mk_value(z, integer_type((an_integer_kind)ik_int)), t);
  } else {
    an_expr_operator_kind k = (an_expr_operator_kind)(op[0] == '*' ? eok_multiply : op[0] == '&' ? eok_and : op[0] == '|' ? eok_or :
                                                      op[0] == '^' ? eok_xor : eok_add);
    r = ir_arith(k, t, a, b, 0, &ok);
  }
  if (!ok) ir_omp_refuse(o, ir_fmt("reduction operator `%s` for this type", op));
  else ir_store(t, dst, r.s, 0);
}

static int ir_omp_builtin_op(const char *op) { return nfcxx_omp_op_builtin(op); }

static an_expr_node_ptr ir_omp_block_expr(const char *key)
{
  an_expr_node_ptr e = ir_omp_hid_expr(key);
  while (e != NULL && e->kind == enk_operation) e = ir_operand(e, 0);
  return e != NULL && e->kind == enk_statement ? e : NULL;
}

/* Run e with its variables __nfcxx_omp_p and __nfcxx_omp_q at p and q. */
static void ir_omp_block_run(an_expr_node_ptr e, const char *p, const char *q)
{
  a_statement_ptr s = e->variant.statement;
  a_scope_ptr scope = s->variant.block.extra_info != NULL ? s->variant.block.extra_info->assoc_scope : NULL;
  a_variable_ptr v;
  for (v = scope != NULL ? scope->nonstatic_variables : NULL; v != NULL; v = v->next)
    if (v->source_corresp.name != NULL && strncmp(v->source_corresp.name, "__nfcxx_omp_", 12) == 0)
      ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(v->type), ir_var_addr(v, v->type, 0).s, v->source_corresp.name[12] == 'p' ? p : q));
  (void)ir_rval(e);
}

/* The functions of the program's own reduction c->op for type e, when it has one: in C++ the ones that overload resolution
   found, in C the ones for this type. */
static void ir_omp_user_reduction(ir_omp_copy *c, a_type_ptr e)
{
  a_routine_ptr r;
  const char *why = NULL;
  if (!C_mode()) {
    /* a built-in operator on a scalar: the front end asked for no function, and one found here would be another variable's */
    if (ir_omp_builtin_op(c->op) ? !ir_is_aggregate(e) : !nfcxx_omp_declared(c->op)) return;
    c->comb = ir_omp_fn(ir_fmt("comb:%s:%s", c->op, c->item));
    c->init = ir_omp_fn(ir_fmt("init:%s:%s", c->op, c->item));
    return;
  }
  if (!nfcxx_omp_declared(c->op) && !(ir_omp_builtin_op(c->op) && ir_is_aggregate(e))) return;      /* (a _Complex object is an aggregate here) */
  c->combx = ir_omp_block_expr(ir_fmt("bcomb:%s:%s", c->op, c->item));
  c->initx = ir_omp_block_expr(ir_fmt("binit:%s:%s", c->op, c->item));
  if (c->combx != NULL) return;
  for (r = il_header.primary_scope->routines; r != NULL; r = r->next) {
    const char *n = r->source_corresp.name, *op = nfcxx_omp_op_name(c->op);
    int comb;
    a_param_type_ptr p;
    if (n == NULL || strncmp(n, "__nfcxx_omp_", 12) != 0) continue;
    comb = strncmp(n + 12, "comb_", 5) == 0;
    if (strncmp(n + 17, op, strlen(op)) != 0 || strncmp(n + 17 + strlen(op), "__", 2) != 0) continue;
    p = skip_typerefs(r->type)->variant.routine.extra_info->param_type_list;
    if (!identical_types(skip_typerefs(skip_typerefs(p->type)->variant.pointer.type), skip_typerefs(e))) continue;
    if (comb) c->comb = ir_omp_sym(ir_rout_addr(r, &why));
    else c->init = ir_omp_sym(ir_rout_addr(r, &why));
  }
}

/* One element: the copy from its start, or into the original. */
static void ir_omp_reduce_one(ir_omp_dir *o, ir_omp_copy *c, a_type_ptr e, int combine, char *orig, char *copy)
{
  if (c->combx != NULL && c->initx != NULL) {
    if (combine) ir_omp_block_run(c->combx, orig, copy);
    else ir_omp_block_run(c->initx, copy, orig);
  } else if (c->comb != NULL && c->init == NULL && !combine) {      /* C, without an initializer */
    ir_emit(ir_fmt("(eval (call (ptr void) &\"memset\" %s (const int 0) (const unsigned_long %llu)))", ir_let("(ptr void)", ir_fmt("(offset %s 0)", copy)), ir_size_of(e)));
  } else if (c->comb != NULL) {
    if (combine) ir_emit(ir_fmt("(eval (call void %s %s %s))", c->comb, orig, copy));
    else ir_emit(ir_fmt("(eval (call void %s %s %s))", c->init, C_mode() ? copy : ir_let("(ptr void)", ir_fmt("(offset %s 0)", copy)), orig));
  } else if (combine) ir_omp_combine(o, c->op, e, orig, copy);
  else ir_store(e, copy, ir_omp_identity(c->op, e).s, 0);
}

/* Start the copy (combine 0) or add it to the original (combine 1), element by element for an array. */
static ir_omp_dir *ir_omp_reduce_o;
static int ir_omp_reduce_combine;
static void ir_omp_reduce_at(ir_omp_copy *c, const char *i)
{
  a_type_ptr e = ir_omp_elem(c->t);
  ir_omp_reduce_one(ir_omp_reduce_o, c, e, ir_omp_reduce_combine, ir_elem_addr(c->orig, (char *)i, e, 0).s, ir_elem_addr(c->copy, (char *)i, e, 0).s);
}
static void ir_omp_reduce(ir_omp_dir *o, ir_omp_copy *c, int combine)
{
  a_type_ptr e = ir_omp_elem(c->t);
  if (c->count == NULL && skip_typerefs(c->t)->kind != tk_array) {
    ir_omp_reduce_one(o, c, e, combine, c->orig, c->copy);
    return;
  }
  ir_omp_reduce_o = o;
  ir_omp_reduce_combine = combine;
  ir_omp_each(c->count != NULL ? c->count : ir_fmt("(const long %llu)", ir_size_of(c->t) / ir_size_of(e)), ir_omp_reduce_at, c);
}

/* Array sections: the address of the first element and the number of the elements. Found before the construct's code, when that is another
   function (ir_omp_find_sections), where the program's variables have their values of then. */
/* count NULL: no section, but the address that an in_reduction adds to. mine: the first element as the code around has it, or NULL (first). */
typedef struct ir_omp_sect { ir_omp_dir *o; char *item, *first, *count; a_type_ptr e; struct ir_omp_sect *next; } ir_omp_sect;
static ir_omp_sect *ir_omp_sects;

static ir_omp_sect *ir_omp_section(ir_omp_dir *o, char *item)
{
  ir_omp_sect *r;
  an_expr_node_ptr a, b;
  a_type_ptr t;
  char *last;
  for (r = ir_omp_sects; r != NULL; r = r->next) if (r->o == o && r->count != NULL && strcmp(r->item, item) == 0) return r;
  a = ir_omp_hid_expr(ir_fmt("S0:%s", item));
  b = ir_omp_hid_expr(ir_fmt("S1:%s", item));
  if (a == NULL || b == NULL) { ir_omp_refuse(o, ir_fmt("`%s` is not an array section that is understood", item)); return NULL; }
  while (a->kind == enk_operation && a->variant.operation.kind == (an_expr_operator_kind)eok_cast && ir_is_void(a->type)) a = ir_operand(a, 0);
  t = skip_typerefs(a->type)->variant.pointer.type;
  if ((r = (ir_omp_sect *)calloc(1, sizeof *r)) == NULL) abort();
  r->o = o;
  r->item = item;
  r->e = ir_omp_elem(t);
  if (ir_type_is_variable(t) || alignment_of_type(r->e) > 16) { ir_omp_refuse(o, ir_fmt("an array section `%s` of elements of this type", item)); return NULL; }
  r->first = ir_let(ir_omp_ptr(r->e), ir_fmt("(bitcast (ptr %s) %s)", ir_valtext(r->e), ir_omp_hid_value(a).s));
  last = ir_omp_hid_value(b).s;
  last = ir_o2("wsub", "long", ir_let("long", ir_fmt("(p2i long %s)", last)), ir_let("long", ir_fmt("(p2i long %s)", r->first)));
  r->count = ir_let("long", ir_fmt("(cdiv long %s (const long %llu))", ir_o2("wadd", "long", last, ir_fmt("(const long %llu)", ir_size_of(t))), ir_size_of(r->e)));
  r->next = ir_omp_sects;
  ir_omp_sects = r;
  return r;
}

/* The end of the item that starts at token a of a list that ends at b; *br: its first `[`, or -1. */
static int ir_omp_item_end(ir_omp_dir *o, int a, int b, int *br)
{
  int depth = 0;
  for (*br = -1; a < b && (depth > 0 || strcmp(o->tok[a], ",") != 0); a++) {
    if (depth == 0 && *br < 0 && strcmp(o->tok[a], "[") == 0) *br = a;
    depth += strchr("([", o->tok[a][0]) != NULL ? 1 : strchr(")]", o->tok[a][0]) != NULL ? -1 : 0;
  }
  return a;
}

static void ir_omp_find_sections(ir_omp_dir *o)
{
  int i, a, e, br;
  for (i = 0; i < o->ncl; i++) {
    if (strcmp(o->cl[i].name, "reduction") != 0 && strcmp(o->cl[i].name, "in_reduction") != 0 && strcmp(o->cl[i].name, "task_reduction") != 0) continue;
    for (a = o->cl[i].a; a < o->cl[i].b && strcmp(o->tok[a], ":") != 0; a++) ;
    for (a++; a < o->cl[i].b && !o->bad; a = e + 1) {
      e = ir_omp_item_end(o, a, o->cl[i].b, &br);
      if (br >= 0) (void)ir_omp_section(o, ir_omp_text(o, "", a, e));
    }
  }
}

/* c's variable, of type t (an array or a pointer), means the memory in which c->copy is what c->orig is in its own. */
static void ir_omp_section_at(ir_omp_copy *c, a_type_ptr t)
{
  a_variable_ptr v = c->var;
  int isref = ir_omp_isref(v);
  char *base, *pt, *slot, *at;
  at = isref ? ir_load(ir_mk_addr(c->old, v->type, 0)).s : c->old;
  base = ir_is_pointer(t) ? ir_load(ir_mk_addr(at, t, 0)).s : at;
  base = ir_o2("wsub", "long", ir_let("long", ir_fmt("(p2i long %s)", base)), ir_let("long", ir_fmt("(p2i long %s)", c->orig)));
  base = ir_o2("wadd", "long", base, ir_let("long", ir_fmt("(p2i long %s)", c->copy)));
  pt = ir_is_pointer(t) ? ir_valtext(t) : ir_omp_ptr(t);
  base = ir_let(pt, ir_fmt("(i2p %s %s)", pt, base));
  slot = base;
  if (ir_is_pointer(t)) {
    slot = (char *)ir_slot_op((char *)malloc(1), ir_name_or(v->source_corresp.name, "tmp"), t, 0);
    ir_emit(ir_fmt("(store %s %s %s)", pt, slot, base));
  }
  if (isref) {
    char *ref = (char *)ir_slot_op((char *)malloc(1), ir_name_or(v->source_corresp.name, "tmp"), v->type, 0);
    ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(v->type), ref, slot));
    slot = ref;
  }
  ir_slots.e[c->slot].op = slot;
}

/* The thread's copy of the array section [a, e): new memory, and v, the array or pointer before the `[` at br, moved so that v[i] is in it. */
static ir_omp_copy *ir_omp_privatize_section(ir_omp_dir *o, int a, int br, int e)
{
  ir_omp_sect *r = ir_omp_section(o, ir_omp_text(o, "", a, e)), **q;
  a_variable_ptr v;
  ir_omp_copy *c;
  a_type_ptr t;
  if (r == NULL) return NULL;
  for (q = &ir_omp_sects; *q != NULL && *q != r; q = &(*q)->next) ;      /* it is for this construct */
  if (*q != NULL) *q = r->next;
  if ((v = ir_omp_item(o, a, br)) == NULL) { ir_omp_refuse(o, ir_fmt("`%s` is not a variable of the function or the file", ir_omp_text(o, "", a, br))); return NULL; }
  if ((c = ir_omp_privatize(o, v, IR_OMP_REDUCE | IR_OMP_SECTION)) == NULL) return NULL;
  t = c->t;                                      /* of the array or pointer */
  c->t = r->e;
  c->cls = ir_omp_is_cls(r->e);
  c->item = r->item;
  c->orig = r->first;
  c->count = r->count;
  c->copy = ir_omp_vla_new(o, c, v->source_corresp.name);
  ir_omp_section_at(c, t);
  return c;
}

static void ir_omp_call(const char *name, const char *args)
{
  ir_emit(ir_fmt("(eval (call void &\"%s\"%s%s))", name, args[0] != '\0' ? " " : "", args));
}

static char *ir_omp_item_text;           /* of the variable that ir_omp_next_var found last: the front end's functions for it are named so */

/* The variables in the list of tokens [a, b), one by one: NULL at the end or when it is refused. */
static a_variable_ptr ir_omp_next_var(ir_omp_dir *o, int *a, int b)
{
  a_variable_ptr v;
  int e, depth = 0;
  if (o->bad || *a >= b) return NULL;
  for (e = *a; e < b && (depth > 0 || strcmp(o->tok[e], ",") != 0); e++) depth += strchr("([", o->tok[e][0]) != NULL ? 1 : strchr(")]", o->tok[e][0]) != NULL ? -1 : 0;
  if (e == *a + 1 && (strcmp(o->tok[*a], "__func__") == 0 || strcmp(o->tok[*a], "__FUNCTION__") == 0 || strcmp(o->tok[*a], "__PRETTY_FUNCTION__") == 0)) {
    *a = e + 1;      /* one constant object for all */
    return ir_omp_next_var(o, a, b);
  }
  v = ir_omp_item(o, *a, e);
  ir_omp_item_text = ir_omp_text(o, "", *a, e);
  if (v == NULL && o->bad) ;
  else if (v == NULL && e > *a + 1) ir_omp_refuse(o, "an item of a clause's list that is not the name of a variable");
  else if (v == NULL) ir_omp_refuse(o, ir_fmt("`%s` is not a variable of the function or the file", o->tok[*a]));
  *a = e + 1;
  return v;
}

static a_variable_ptr ir_omp_no_private; /* a combined construct's loop variable: the loop makes its copy, after its start is read */

/* The modifier of a reduction clause: default, task or inscan; *a: the token after it. */
static const char *ir_omp_modifier(ir_omp_dir *o, ir_omp_clause *c, int *a)
{
  *a = c->a;
  if (strcmp(c->name, "reduction") != 0 || c->a + 1 >= c->b || strcmp(o->tok[c->a + 1], ",") != 0 || strstr("|default|task|inscan|", ir_fmt("|%s|", o->tok[c->a])) == NULL) return "default";
  *a = c->a + 2;
  return o->tok[c->a];
}

static int ir_omp_inscan(ir_omp_dir *o)
{
  int i, a;
  for (i = 0; i < o->ncl; i++) if (strcmp(ir_omp_modifier(o, &o->cl[i], &a), "inscan") == 0) return 1;
  return 0;
}

/* n is the copy of a reduction with this operator: find its functions and start it. */
static int ir_omp_reduction_of(ir_omp_dir *o, ir_omp_copy *n, const char *op)
{
  a_type_ptr e = ir_omp_elem(n->t);
  n->op = op;
  ir_omp_user_reduction(n, e);
  if (n->comb == NULL && n->combx == NULL && !ir_omp_builtin_op(op)) { ir_omp_refuse(o, ir_fmt("no `declare reduction(%s ...)` for the type of `%s`", op, n->item)); return 0; }
  if (n->comb == NULL && n->combx == NULL && !ir_is_integer(e) && !ir_is_float(e) && !ir_is_fobj(e)) { ir_omp_refuse(o, ir_fmt("reduction of `%s`, which is not arithmetic", n->item)); return 0; }
  if (n->comb == NULL && n->combx == NULL) n->op = nfcxx_omp_op_plain(op);
  if (n->copy != NULL) ir_omp_reduce(o, n, 0);
  return 1;
}

/* The copies the clauses ask for: which is a list of the clause names that count. The construct has made the copies after mark. */
static char *ir_omp_longs(const char *name, int n);
static char *ir_omp_long_at(const char *a, int i);

/* ---- reductions that tasks take part in: libgomp keeps the copies, one set for each thread, until the construct ends ---- */

#define IR_OMP_REGS 32
typedef struct ir_omp_reg { int n; ir_omp_copy it[IR_OMP_REGS]; a_type_ptr vt[IR_OMP_REGS]; char *size[IR_OMP_REGS], *data, vla[IR_OMP_REGS]; unsigned long long al[IR_OMP_REGS]; } ir_omp_reg;

/* The items of the clauses with this name (tasks: the ones with the modifier `task`): where they are, and what reduces them. */
static void ir_omp_reg_items(ir_omp_dir *o, const char *clause, int tasks, ir_omp_reg *g)
{
  int i, a, e, br;
  for (i = 0; i < o->ncl && !o->bad; i++) {
    ir_omp_clause *cl = &o->cl[i];
    const char *mod;
    char *op;
    if (strcmp(cl->name, clause) != 0) continue;
    mod = ir_omp_modifier(o, cl, &a);
    if (tasks && strcmp(mod, "task") != 0) continue;
    for (e = a; e < cl->b && strcmp(o->tok[e], ":") != 0; e++) ;
    op = ir_omp_text(o, "", a, e);
    if (e >= cl->b) { ir_omp_refuse(o, ir_fmt("`%s(%s...)`", clause, op)); return; }
    for (a = e + 1; a < cl->b && !o->bad; a = e + 1) {
      ir_omp_copy *c;
      a_variable_ptr v;
      if (g->n == IR_OMP_REGS) { ir_omp_refuse(o, "too many items in reductions of tasks"); return; }
      e = ir_omp_item_end(o, a, cl->b, &br);
      c = &g->it[g->n];
      memset(c, 0, sizeof *c);
      if ((v = ir_omp_item(o, a, br >= 0 ? br : e)) == NULL) { ir_omp_refuse(o, ir_fmt("`%s` is not a variable of the function or the file", ir_omp_text(o, "", a, e))); return; }
      c->var = v;
      c->prev = ir_omp_copies;      /* ir_omp_bits_sync looks for a copy around the construct */
      c->slot = ir_omp_slot_index(v);
      g->vt[g->n] = ir_omp_isref(v) ? skip_typerefs(v->type)->variant.pointer.type : v->type;
      if (br >= 0) {
        ir_omp_sect *r = ir_omp_section(o, ir_omp_text(o, "", a, e));
        if (r == NULL) return;
        c->t = r->e;
        c->orig = r->first;
        c->count = r->count;
        c->item = r->item;
        r->o = NULL;                 /* it is for this construct */
        g->size[g->n] = ir_o2("wmul", "long", r->count, ir_fmt("(const long %llu)", ir_size_of(r->e)));
      } else {
        c->t = g->vt[g->n];
        c->item = ir_omp_text(o, "", a, e);
        if ((c->count = ir_omp_vla(c->item)) != NULL) {
          c->t = ir_omp_vla_elem(v);
          c->orig = ir_omp_vla_at(v, ir_slots.e[c->slot].op);
          g->vla[g->n] = 1;
          g->vt[g->n] = v->type;
          g->size[g->n] = ir_o2("wmul", "long", c->count, ir_fmt("(const long %llu)", ir_size_of(c->t)));
          c->cls = ir_omp_is_cls(c->t);
          if (!ir_omp_reduction_of(o, c, op)) return;
          g->n++;
          continue;
        }
        if (v->is_vla || ir_type_is_variable(c->t)) { ir_omp_refuse(o, ir_fmt("a reduction of `%s`, an array of variable length", v->source_corresp.name)); return; }
        c->orig = ir_omp_isref(v) ? ir_load(ir_mk_addr(ir_slots.e[c->slot].op, v->type, 0)).s : ir_slots.e[c->slot].op;
        c->item = ir_omp_text(o, "", a, e);
        g->size[g->n] = ir_fmt("(const long %llu)", ir_size_of(c->t));
      }
      c->cls = ir_omp_is_cls(ir_omp_elem(c->t));
      if (!ir_omp_reduction_of(o, c, op)) return;
      g->n++;
    }
  }
}

static char *ir_omp_typed(ir_omp_copy *c, const char *l) { return ir_let(ir_omp_ptr(c->t), ir_fmt("(i2p %s %s)", ir_omp_ptr(c->t), l)); }
static char *ir_omp_long_load(const char *a, int i) { return ir_let("long", ir_fmt("(load long %s)", ir_omp_long_at(a, i))); }

/* The array that tells libgomp about them: their number, the size and alignment of a thread's memory, -1, 0, two words of its own, and for
   each the address, the place in the thread's memory, and a word of its own. A byte after the object says that it was made. */
static void ir_omp_reg_data(ir_omp_reg *g)
{
  int i;
  char *off = ir_dup("(const long 0)");
  unsigned long long all = 64;
  g->data = ir_omp_longs("omp.red", 7 + 3 * g->n);
  for (i = 0; i < g->n; i++) {
    unsigned long long al = ir_align_of(ir_omp_elem(g->it[i].t));
    if (g->al[i] > al) al = g->al[i];
    if (al > all) all = al;
    if (al > 1) off = ir_o2("and", "long", ir_o2("wadd", "long", off, ir_fmt("(const long %llu)", al - 1)), ir_fmt("(const long -%llu)", al));
    ir_emit(ir_fmt("(store long %s %s)", ir_omp_long_at(g->data, 7 + 3 * i), ir_let("long", ir_fmt("(p2i long %s)", g->it[i].orig))));
    ir_emit(ir_fmt("(store long %s %s)", ir_omp_long_at(g->data, 8 + 3 * i), off));
    off = ir_o2("wadd", "long", ir_o2("wadd", "long", off, g->size[i]), "(const long 1)");
  }
  ir_emit(ir_fmt("(store long %s (const long %d))", g->data, g->n));
  ir_emit(ir_fmt("(store long %s %s)", ir_omp_long_at(g->data, 1), ir_o2("and", "long", ir_o2("wadd", "long", off, ir_fmt("(const long %llu)", all - 1)), ir_fmt("(const long -%llu)", all))));
  ir_emit(ir_fmt("(store long %s (const long %llu))", ir_omp_long_at(g->data, 2), all));
  ir_emit(ir_fmt("(store long %s (const long -1))", ir_omp_long_at(g->data, 3)));
  ir_emit(ir_fmt("(store long %s (const long 0))", ir_omp_long_at(g->data, 4)));
}

static char *ir_omp_reg_made(ir_omp_reg *g, int i, const char *at)
{
  return ir_let("(ptr char)", ir_fmt("(i2p (ptr char) %s)", ir_o2("wadd", "long", at, g->size[i])));
}

/* Item i's copy is at the address `at` (a long): its variable means that until ir_omp_drop. orig: the object (a long). */
static void ir_omp_reg_use(ir_omp_dir *o, ir_omp_reg *g, int i, const char *at, const char *orig)
{
  ir_omp_copy *c = &g->it[i], *n;
  char *made = ir_omp_reg_made(g, i, at), *first = c->orig;
  int d = ir_depth;
  c->copy = ir_omp_typed(c, at);
  c->orig = ir_omp_typed(c, orig);
  /* also at the start of a construct: a thread can have run tasks of it while it still was in the barrier before it */
  ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(eq char %s (const char 0))", ir_let("char", ir_fmt("(load char %s)", made))))));
  ir_line(d + 1, "(then");
  ir_depth = d + 2;
  ir_omp_reduce(o, c, 0);
  ir_emit(ir_fmt("(store char %s (const char 1))", made));
  ir_close(2);
  ir_depth = d;
  if ((n = ir_omp_privatize(o, c->var, IR_OMP_SECTION)) == NULL) return;
  n->what = 0;
  n->cls = 0;
  n->copy = c->copy;
  n->orig = first;
  if (g->vla[i]) {
    char *slot = (char *)ir_slot_op((char *)malloc(1), ir_name_or(c->var->source_corresp.name, "tmp"), c->var->type, 0), *vt = ir_valtext(c->var->type);
    ir_emit(ir_fmt("(store %s %s %s)", vt, slot, ir_let(vt, ir_fmt("(bitcast %s %s)", vt, c->copy))));
    ir_slots.e[n->slot].op = slot;
  } else if (c->count != NULL) ir_omp_section_at(n, g->vt[i]);
  else if (ir_omp_isref(c->var)) {
    char *ref = (char *)ir_slot_op((char *)malloc(1), ir_name_or(c->var->source_corresp.name, "tmp"), c->var->type, 0);
    ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(c->var->type), ref, c->copy));
    ir_slots.e[n->slot].op = ref;
  } else ir_slots.e[n->slot].op = c->copy;
  n->orig = c->orig;
  if (c->count == NULL) ir_omp_alias(o, c->item, n);
}

/* In the code of a task, or on the thread that meets a target construct: the items of g mean this thread's copies. */
static void ir_omp_reg_remap(ir_omp_dir *o, ir_omp_reg *g)
{
  char *p;
  int i, k, n = 0, own = 0, at[IR_OMP_REGS];
  if (g->n == 0 || o->bad) return;
  p = ir_omp_longs("omp.at", 2 * g->n);
  /* the ones that the program's own reductions make come first: only for them libgomp is asked for the object as well */
  for (k = 0; k < 2; k++)
    for (i = 0; i < g->n; i++)
      if (((g->it[i].init != NULL || g->it[i].initx != NULL) ? 0 : 1) == k) { at[i] = n++; if (k == 0) own = n; }
  for (i = 0; i < g->n; i++) ir_emit(ir_fmt("(store long %s %s)", ir_omp_long_at(p, at[i]), ir_let("long", ir_fmt("(p2i long %s)", g->it[i].orig))));
  ir_omp_call("GOMP_task_reduction_remap", ir_fmt("(const unsigned_long %d) (const unsigned_long %d) %s", g->n, own, p));
  for (i = 0; i < g->n && !o->bad; i++) {
    char *here = ir_omp_long_load(p, at[i]);
    ir_omp_reg_use(o, g, i, here, at[i] < own ? ir_omp_long_load(p, g->n + at[i]) : here);
  }
}

static void ir_omp_reg_dtor(ir_omp_copy *c, const char *i) { ir_omp_class_op(&ir_omp_none, "dtor", c->item, ir_elem_addr(c->copy, (char *)i, c->t, 0).s, NULL); }

/* Add the copies of all threads to the objects. */
static void ir_omp_reg_finish(ir_omp_dir *o, ir_omp_reg *g)
{
  int d = ir_depth, i, e;
  ir_val k = ir_temp(ir_omp_long());
  char *nth = ir_cv("long", ir_let("int", "(call int &\"omp_get_num_threads\")")), *t, *base;
  ir_emit(ir_fmt("(store long %s (const long 0))", k.s));
  ir_line(d, "(loop");
  ir_line(d + 1, "(body");
  ir_depth = e = d + 2;
  t = ir_let("long", ir_fmt("(load long %s)", k.s));
  ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.s long %s %s)", t, nth))));
  base = ir_o2("wadd", "long", ir_omp_long_load(g->data, 2), ir_o2("wmul", "long", t, ir_omp_long_load(g->data, 1)));
  for (i = 0; i < g->n; i++) {
    ir_omp_copy *c = &g->it[i];
    char *at = ir_o2("wadd", "long", base, ir_omp_long_load(g->data, 8 + 3 * i));
    ir_line(e, ir_fmt("(if %s", ir_let("bool", ir_fmt("(ne char %s (const char 0))", ir_let("char", ir_fmt("(load char %s)", ir_omp_reg_made(g, i, at)))))));
    ir_line(e + 1, "(then");
    ir_depth = e + 2;
    c->copy = ir_omp_typed(c, at);
    c->orig = ir_omp_typed(c, ir_omp_long_load(g->data, 7 + 3 * i));
    ir_omp_bits_sync(c, 0);
    ir_omp_bits_tidy(c, c->copy);
    ir_omp_reduce(o, c, 1);
    ir_omp_bits_sync(c, 1);
    if (c->cls && c->count != NULL) ir_omp_each(c->count, ir_omp_reg_dtor, c);
    else if (c->cls) ir_omp_class_op(o, "dtor", c->item, c->copy, NULL);
    ir_close(2);
    ir_depth = e;
  }
  ir_close(1);
  ir_line(d + 1, "(step");
  ir_depth = d + 2;
  ir_emit(ir_fmt("(store long %s %s)", k.s, ir_o2("wadd", "long", ir_let("long", ir_fmt("(load long %s)", k.s)), "(const long 1)")));
  ir_close(2);
  ir_depth = d;
}

/* taskgroup with task_reduction, or a taskloop with reduction: from here to the end the thread's task group has them. */
static void ir_omp_reg_hold(ir_omp_reg *g, int by)
{
  int i;
  for (i = 0; i < g->n; i++) { ir_omp_object *x = ir_omp_object_of(g->it[i].var); if (x != NULL && x->bits) x->held += by; }
}
static void ir_omp_reg_group(ir_omp_reg *g)
{
  ir_omp_reg_hold(g, 1);
  ir_omp_reg_data(g);
  ir_omp_call("GOMP_taskgroup_start", "");
  ir_omp_call("GOMP_taskgroup_reduction_register", g->data);
}
static void ir_omp_reg_group_end(ir_omp_dir *o, ir_omp_reg *g)
{
  ir_omp_reg_hold(g, -1);
  ir_omp_call("GOMP_taskgroup_end", "");
  ir_omp_reg_finish(o, g);
  ir_omp_call("GOMP_taskgroup_reduction_unregister", g->data);
}

/* reduction(task, ...) of a construct that the threads of a team run: each has its copies from the start. */
static void ir_omp_reg_begin(ir_omp_dir *o)
{
  ir_omp_reg *g = (ir_omp_reg *)calloc(1, sizeof *g);
  ir_omp_copy *c = (ir_omp_copy *)calloc(1, sizeof *c);
  char *base;
  int i;
  if (g == NULL || c == NULL) abort();
  ir_omp_reg_items(o, "reduction", 1, g);
  if (o->bad) return;
  ir_omp_reg_data(g);
  ir_omp_call("GOMP_scope_start", g->data);
  base = ir_o2("wadd", "long", ir_omp_long_load(g->data, 2),
               ir_o2("wmul", "long", ir_cv("long", ir_let("int", "(call int &\"omp_get_thread_num\")")), ir_omp_long_load(g->data, 1)));
  c->reg = g;
  c->slot = -1;
  c->level = ir_omp_level;
  c->prev = ir_omp_copies;
  ir_omp_copies = c;
  for (i = 0; i < g->n && !o->bad; i++) {
    char *orig = ir_omp_long_load(g->data, 7 + 3 * i);
    ir_omp_reg_use(o, g, i, ir_o2("wadd", "long", base, ir_omp_long_load(g->data, 8 + 3 * i)), orig);
  }
}
static void ir_omp_reg_end(ir_omp_dir *o, ir_omp_reg *g)
{
  int d = ir_depth;
  ir_omp_call("GOMP_barrier", "");       /* the tasks of all threads have ended */
  ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(eq int %s (const int 0))", ir_let("int", "(call int &\"omp_get_thread_num\")")))));
  ir_line(d + 1, "(then");
  ir_depth = d + 2;
  ir_omp_reg_finish(o, g);
  ir_close(2);
  ir_depth = d;
  ir_omp_call("GOMP_workshare_task_reduction_unregister", "(const bool 0)");
}

static int ir_omp_named(ir_omp_dir *o, const char *clause, a_variable_ptr v);
static int ir_omp_first_later;           /* the parallel part of `parallel for`: what is also lastprivate is copied by the loop */

/* ir_omp_named, also for an object that has a variable of its own (ir_omp_object). */
static int ir_omp_lists(ir_omp_dir *o, const char *clause, a_variable_ptr v)
{
  ir_omp_object *x = ir_omp_object_of(v);
  int i, a, e, br, ptr;
  if (x == NULL) return ir_omp_named(o, clause, v);
  for (i = 0; i < o->ncl; i++) {
    if (strcmp(o->cl[i].name, clause) != 0) continue;
    a = o->cl[i].a;
    if (strcmp(clause, "linear") != 0) {      /* after `+ :` or `conditional:` */
      int depth = 0;
      for (e = a; e < o->cl[i].b && (depth != 0 || strcmp(o->tok[e], ":") != 0); e++)
        if (strcmp(o->tok[e], "(") == 0 || strcmp(o->tok[e], "[") == 0) depth++;
        else if (strcmp(o->tok[e], ")") == 0 || strcmp(o->tok[e], "]") == 0) depth--;
      if (e < o->cl[i].b) a = e + 1;
    }
    for (; a < o->cl[i].b; a = e + 1) {
      an_expr_node_ptr n;
      int end;
      e = ir_omp_item_end(o, a, o->cl[i].b, &br);
      for (end = a; end < e && strcmp(o->tok[end], ":") != 0; end++) ;      /* linear(x : 2) */
      n = ir_omp_item_node(ir_fmt("V:%s", ir_omp_text(o, "", a, strcmp(clause, "linear") == 0 ? end : e)), &ptr);
      if (n != NULL && ptr == x->ptr && ir_omp_same(x->e, n)) return 1;
    }
  }
  return 0;
}

/* Is the item of a reduction one that the front end put in `__nfcxx_omp_own`? */
static int ir_omp_own(ir_omp_dir *o, const char *item)
{
  int i, a, e, br;
  for (i = 0; i < o->ncl; i++)
    if (strcmp(o->cl[i].name, "__nfcxx_omp_own") == 0)
      for (a = o->cl[i].a; a < o->cl[i].b; a = e + 1) {
        e = ir_omp_item_end(o, a, o->cl[i].b, &br);
        if (strcmp(ir_omp_text(o, "", a, e), item) == 0) return 1;
      }
  return 0;
}

static int ir_omp_conds_ok;              /* the directive can have lastprivate(conditional: ...) */
static void ir_omp_data(ir_omp_dir *o, const char *which, ir_omp_copy *mark)
{
  int i, tasks = 0;
  for (i = 0; i < o->ncl && !o->bad; i++) {
    ir_omp_clause *c = &o->cl[i];
    const char *op = NULL, *mod;
    int a, what, cond = 0;
    a_variable_ptr v;
    mod = ir_omp_modifier(o, c, &a);
    if (strstr(which, ir_fmt("|%s|", strcmp(mod, "inscan") == 0 ? mod : c->name)) == NULL) continue;
    if (strcmp(c->name, "reduction") == 0 && strcmp(mod, "task") == 0) { tasks = 1; continue; }
    what = strcmp(c->name, "private") == 0 ? IR_OMP_PRIVATE : strcmp(c->name, "firstprivate") == 0 ? IR_OMP_FIRST :
           strcmp(c->name, "lastprivate") == 0 ? IR_OMP_LAST : IR_OMP_REDUCE;
    if (what == IR_OMP_REDUCE || (what == IR_OMP_LAST && a + 1 < c->b && strcmp(o->tok[a + 1], ":") == 0)) {
      op = a < c->b ? o->tok[a] : "";
      {
        int e;
        for (e = a; e < c->b && strcmp(o->tok[e], ":") != 0; e++) ;      /* `+`, a name, N::name, operator+ */
        op = ir_omp_text(o, "", a, e);
        if (what == IR_OMP_LAST && e < c->b && strcmp(op, "conditional") == 0 && ir_omp_conds_ok) cond = 1;
        else if (e >= c->b || what == IR_OMP_LAST || (!ir_omp_builtin_op(op) && !nfcxx_omp_declared(op))) {
          ir_omp_refuse(o, ir_fmt("`%s(%s...)`", c->name, op));
          return;
        }
        a = e - 1;
      }
      a += 2;
    }
    while (!o->bad && a < c->b) {
      int e, br;
      if (what == IR_OMP_REDUCE && (e = ir_omp_item_end(o, a, c->b, &br), br >= 0)) {
        ir_omp_copy *n = ir_omp_privatize_section(o, a, br, e);
        if (n == NULL || !ir_omp_reduction_of(o, n, op)) return;
        n->own = ir_omp_own(o, n->item);
        a = e + 1;
        continue;
      }
      if ((v = ir_omp_next_var(o, &a, c->b)) == NULL) break;
      {
      ir_omp_copy *n = ir_omp_copy_of(v), *m;
      char *item;
      int fresh, first;
      if (v == ir_omp_no_private && what == IR_OMP_PRIVATE) continue;
      for (m = ir_omp_copies; m != mark && m != n; m = m->prev) ;
      if (m == mark) n = NULL;       /* an outer directive's copy */
      fresh = n == NULL;
      if (what == IR_OMP_FIRST && !fresh && (n->what & IR_OMP_FIRST)) continue;
      if (what == IR_OMP_FIRST && ir_omp_first_later && ir_omp_lists(o, "lastprivate", v)) continue;
      first = what == IR_OMP_LAST && fresh && (strstr(which, "|firstprivate|") != NULL || strncmp(which, "|lastprivate|", 13) == 0) && ir_omp_lists(o, "firstprivate", v);
      item = ir_omp_item_text;
      if (n == NULL) n = ir_omp_privatize(o, v, what);
      if (n == NULL) return;
      n->item = item;
      if (fresh && !first && n->cls && (what == IR_OMP_PRIVATE || what == IR_OMP_LAST)) ir_omp_class_all(o, "dflt", n, n->copy, NULL);
      n->what |= first ? IR_OMP_FIRST | IR_OMP_LAST : what;
      if (cond) {
        if (!ir_is_integer(n->t) && !ir_is_float(n->t) && !ir_is_pointer(n->t)) { ir_omp_refuse(o, ir_fmt("`lastprivate(conditional: %s)`, which is not a scalar", item)); return; }
        n->last = ir_temp(integer_type((an_integer_kind)ik_unsigned_long)).s;
        n->wrote = ir_temp(integer_type((an_integer_kind)ik_int)).s;
      }
      if (what == IR_OMP_FIRST || first) {
        ir_omp_bits_tidy(n, n->orig);
        if (!n->cls) ir_omp_move(n, n->copy, n->orig);
        else if (fresh) ir_omp_class_all(o, "copy", n, n->copy, n->orig);
        else ir_omp_class_all(o, "asgn", n, n->copy, n->orig);
      }
      if (what == IR_OMP_REDUCE) {
        if (!ir_omp_reduction_of(o, n, op)) return;
        n->own = ir_omp_own(o, n->item);
      }
      if (fresh) ir_omp_alias(o, n->item, n);
      }
    }
  }
  if (tasks && !o->bad) ir_omp_reg_begin(o);
}

/* The end of a reduction whose original each thread has for itself: they add their copies to the one of a thread, and then all add that to their
   originals. That thread stays until all have read it. */
static void ir_omp_reduce_own(ir_omp_dir *o, ir_omp_copy *c)
{
  char *pt = ir_omp_ptr(c->t), *orig = c->orig, *copy = c->copy, *got, *mine, *at, *all;
  int d = ir_depth;
  ir_omp_bits_sync(c, 0);
  ir_omp_bits_tidy(c, c->copy);
  got = ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", ir_let("(ptr void)", "(call (ptr void) &\"GOMP_single_copy_start\")")));
  mine = ir_let("bool", ir_fmt("(eq unsigned_long %s (const unsigned_long 0))", got));
  at = ir_let("(ptr void)", ir_fmt("(bitcast (ptr void) %s)", copy));
  ir_line(d, ir_fmt("(if %s", mine));
  ir_line(d + 1, "(then");
  ir_depth = d + 2;
  ir_omp_call("GOMP_single_copy_end", at);
  ir_close(1);
  ir_line(d + 1, "(else");
  ir_depth = d + 2;
  ir_omp_call("GOMP_atomic_start", "");
  c->orig = ir_let(pt, ir_fmt("(i2p %s %s)", pt, got));
  ir_omp_reduce(o, c, 1);
  ir_omp_call("GOMP_atomic_end", "");
  ir_close(2);
  ir_depth = d;
  ir_omp_call("GOMP_barrier", "");
  all = ir_o2("wadd", "unsigned_long", got, ir_o2("wmul", "unsigned_long", ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", at)), ir_cv("unsigned_long", mine)));
  c->orig = orig;
  c->copy = ir_let(pt, ir_fmt("(i2p %s %s)", pt, all));
  ir_omp_reduce(o, c, 1);
  c->copy = copy;
  ir_omp_bits_sync(c, 1);
  ir_omp_call("GOMP_barrier", "");
}

/* After the construct: the reductions into the originals, under libgomp's lock. */
static void ir_omp_reductions(ir_omp_dir *o, ir_omp_copy *mark)
{
  ir_omp_copy *c;
  int any = 0;
  for (c = ir_omp_copies; c != mark; c = c->prev) if (c->own) ir_omp_reduce_own(o, c); else if (c->what & IR_OMP_REDUCE) any = 1; else if (c->reg != NULL) ir_omp_reg_end(o, c->reg);
  if (!any) return;
  ir_omp_call("GOMP_atomic_start", "");
  for (c = ir_omp_copies; c != mark; c = c->prev) if ((c->what & IR_OMP_REDUCE) && !c->own) {
    ir_omp_bits_sync(c, 0);
    ir_omp_bits_tidy(c, c->copy);
    ir_omp_reduce(o, c, 1);
    ir_omp_bits_sync(c, 1);
  }
  ir_omp_call("GOMP_atomic_end", "");
}

/* lastprivate: flag (a bool operand) is true in the thread that ran the last iteration. */
/* A variable that is firstprivate and lastprivate: every thread has read it before the last iteration's writes it. Also one whose
   reduction has an initializer of the program's, which can read omp_orig: before a thread that is done adds to it. */
static void ir_omp_first_barrier(ir_omp_copy *mark)
{
  ir_omp_copy *c;
  for (c = ir_omp_copies; c != mark; c = c->prev)
    if (((c->what & IR_OMP_REDUCE) && (c->init != NULL || c->initx != NULL)) ||
        ((c->what & IR_OMP_LAST) && (c->what & IR_OMP_FIRST))) { ir_omp_call("GOMP_barrier", ""); return; }
}

static void ir_omp_lasts(ir_omp_copy *mark, const char *flag)
{
  ir_omp_copy *c;
  int d = ir_depth;
  for (c = ir_omp_copies; c != mark; c = c->prev) {
    if (!(c->what & IR_OMP_LAST) || c->last != NULL) continue;
    if (c->what & IR_OMP_EVEN_NONE) { ir_omp_bits_tidy(c, c->copy); ir_omp_move(c, c->orig, c->copy); ir_omp_bits_sync(c, 1); continue; }
    ir_line(d, ir_fmt("(if %s", flag));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    if (c->cls) ir_omp_class_all(&ir_omp_none, "asgn", c, c->orig, c->copy);
    else {
      ir_omp_bits_tidy(c, c->copy);
      ir_omp_move(c, c->orig, c->copy);
      ir_omp_bits_sync(c, 1);
    }
    ir_close(2);
    ir_depth = d;
  }
}

/* lastprivate(conditional: x): x gets the value of the last iteration that writes it. scripts/pathb-omp.rb sets the copy's int `wrote`
   after each store to the copy; after an iteration the program's code notes its number (ir_omp_cond_step). At the end the threads compare
   theirs under libgomp's lock, with one in memory that they share: the best number, and how many threads are done (the last one frees it). */
/* What a `loop` without `bind` belongs to, by the innermost construct around it: 1 teams, 2 parallel, 0 another one or none (the thread). */
static int ir_omp_in_teams;

#define IR_OMP_CONDS 32
static char *ir_omp_u(const char *slot);
static ir_omp_copy *ir_omp_cond_now, *ir_omp_cond_mark;      /* the copies of the loop that is being written, up to the mark */

static int ir_omp_cond_any(ir_omp_copy *c, ir_omp_copy *mark)
{
  for (; c != mark; c = c->prev) if (c->last != NULL) return 1;
  return 0;
}

/* Before the iterations: the address (an unsigned long) of the shared numbers; NULL when one thread does all (alone) or there are none. */
static char *ir_omp_cond_begin(ir_omp_copy *mark, int alone)
{
  ir_omp_copy *c;
  char *p, *b;
  int d = ir_depth;
  if (!ir_omp_cond_any(ir_omp_copies, mark)) return NULL;
  for (c = ir_omp_copies; c != mark; c = c->prev)
    if (c->last != NULL) {
      ir_emit(ir_fmt("(omp-track %s %s)", c->copy, c->wrote));
      if (c->var != NULL && ir_omp_isref(c->var)) ir_emit(ir_fmt("(omp-track-ref %s %s)", (char *)ir_tab_find(&ir_slots, c->var), c->wrote));      /* where the copy's address is */
      ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long 0))", c->last));
      ir_emit(ir_fmt("(store int %s (const int 0))", c->wrote));
    }
  if (alone) return NULL;
  b = ir_temp(integer_type((an_integer_kind)ik_unsigned_long)).s;
  ir_emit(ir_fmt("(store unsigned_long %s %s)", b, ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", ir_let("(ptr void)", "(call (ptr void) &\"GOMP_single_copy_start\")")))));
  ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(eq unsigned_long %s (const unsigned_long 0))", ir_omp_u(b)))));
  ir_line(d + 1, "(then");
  ir_depth = d + 2;
  p = ir_let("(ptr void)", ir_fmt("(call (ptr void) &\"calloc\" (const unsigned_long %d) (const unsigned_long 8))", IR_OMP_CONDS + 1));
  ir_emit(ir_fmt("(store unsigned_long %s %s)", b, ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", p))));
  ir_omp_call("GOMP_single_copy_end", p);
  ir_close(2);
  ir_depth = d;
  return b;
}

/* After iteration n (from 0). */
static void ir_omp_cond_step(ir_omp_copy *c, ir_omp_copy *mark, char *n)
{
  for (; c != mark; c = c->prev)
    if (c->last != NULL) {
      ir_emit(ir_fmt("(if %s (then (store unsigned_long %s %s)))", ir_let("bool", ir_fmt("(ne int %s (const int 0))", ir_let("int", ir_fmt("(load int %s)", c->wrote)))),
                     c->last, ir_o2("wadd", "unsigned_long", n, "(const unsigned_long 1)")));
      ir_emit(ir_fmt("(store int %s (const int 0))", c->wrote));
    }
}

static char *ir_omp_cond_at(const char *b, int i)
{
  return ir_let("(ptr unsigned_long)", ir_fmt("(i2p (ptr unsigned_long) %s)", ir_o2("wadd", "unsigned_long", ir_omp_u(b), ir_fmt("(const unsigned_long %d)", 8 * i))));
}

/* x gets this thread's value when its iteration is the last one yet (again: or the same as the one that was the last). */
static void ir_omp_cond_merge(ir_omp_dir *o, ir_omp_copy *mark, const char *b, int again)
{
  ir_omp_copy *c;
  int d = ir_depth, i = 0;
  char *p, *n, *ok;
  if (!ir_omp_cond_any(ir_omp_copies, mark)) return;
  if (b != NULL) ir_omp_call("GOMP_atomic_start", "");
  for (c = ir_omp_copies; c != mark; c = c->prev) {
    if (c->last == NULL) continue;
    if (++i > IR_OMP_CONDS) { ir_omp_refuse(o, "too many items in `lastprivate(conditional: ...)`"); return; }
    n = ir_omp_u(c->last);
    p = b != NULL ? ir_omp_cond_at(b, i) : NULL;
    ok = p != NULL ? ir_omp_u(p) : ir_dup("(const unsigned_long 0)");
    if (again) n = ir_o2("wadd", "unsigned_long", n, ir_cv("unsigned_long", ir_let("bool", ir_fmt("(ne unsigned_long %s (const unsigned_long 0))", n))));
    ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", ok, n))));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    if (p != NULL) ir_emit(ir_fmt("(store unsigned_long %s %s)", p, ir_omp_u(c->last)));
    ir_omp_bits_tidy(c, c->copy);
    ir_omp_move(c, c->orig, c->copy);
    ir_omp_bits_sync(c, 1);
    ir_close(2);
    ir_depth = d;
    ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long 0))", c->last));
  }
  if (b != NULL) ir_omp_call("GOMP_atomic_end", "");
}

static void ir_omp_cond_end(ir_omp_dir *o, ir_omp_copy *mark, const char *b, int again)
{
  int d = ir_depth;
  char *p, *left;
  if (!ir_omp_cond_any(ir_omp_copies, mark)) return;
  ir_omp_cond_merge(o, mark, b, again);
  if (b == NULL || o->bad) return;
  ir_omp_call("GOMP_atomic_start", "");
  p = ir_omp_cond_at(b, 0);
  left = ir_o2("wadd", "unsigned_long", ir_omp_u(p), "(const unsigned_long 1)");
  ir_emit(ir_fmt("(store unsigned_long %s %s)", p, left));
  ir_omp_call("GOMP_atomic_end", "");
  ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(eq unsigned_long %s %s)", left, ir_cv("unsigned_long", ir_let("int", "(call int &\"omp_get_num_threads\")"))))));
  ir_line(d + 1, "(then");
  ir_depth = d + 2;
  ir_omp_call("free", ir_let("(ptr void)", ir_fmt("(i2p (ptr void) %s)", ir_omp_u(b))));
  ir_close(2);
  ir_depth = d;
}

/* ---- the code another thread runs ---- */

#define IR_OMP_NOPAD (-1)
static int ir_omp_eh_pad(char **label)
{
#if IR_EH_TABLES
  if (ir_eh_on && exceptions_enabled) {
    ir_eh_frame *f = ir_eh_frame_at(ir_eh_region, ir_eh_cur);
    int id = ir_eh_pad_id(ir_eh_region, f);
    *label = ir_eh_node_label(ir_eh_region == null_eh_region_number && f != NULL ? f->entry_region : ir_eh_region, f);
    return id;
  }
#endif
  *label = ir_dup("eh.x");
  return 0;
}

/* The function's variables that exist around the construct, for scripts/pathb-omp.rb: how the code inside gets each one it uses.
   shared: its address. copy: its value, into an object of the outlined function (a task's implicit firstprivate; a temporary
   of the lowering). ref, nocopy: a task cannot take it (the pass refuses it, when the task uses it). */
static int ir_omp_named(ir_omp_dir *o, const char *clause, a_variable_ptr v)
{
  int i, a, depth;
  for (i = 0; i < o->ncl; i++) {
    if (strcmp(o->cl[i].name, clause) != 0) continue;
    for (a = o->cl[i].a, depth = 0; a < o->cl[i].b; a++) {
      const char *t = o->tok[a];
      if (strchr("([", t[0]) != NULL) depth++;
      else if (strchr(")]", t[0]) != NULL) depth--;
      else if (depth == 0 && (a == o->cl[i].a || strchr(",:", o->tok[a - 1][0]) != NULL)) {
        an_expr_node_ptr e;
        int ptr;
        if (v->source_corresp.name != NULL && strcmp(t, v->source_corresp.name) == 0 && ir_omp_var(t) == v) return 1;
        /* a reference to v, which the front end has replaced by v */
        if (!ir_omp_is_id((unsigned char)t[0]) || (e = ir_omp_item_node(ir_fmt("V:%s", t), &ptr)) == NULL) continue;
        if (ir_omp_address_of(e) == v && var_has_static_or_thread_storage_duration(v)) return 1;
      }
    }
  }
  return 0;
}

static int ir_omp_any_named(ir_omp_dir *o, const char *const *clauses, a_variable_ptr v)
{
  for (; *clauses != NULL; clauses++) if (ir_omp_lists(o, *clauses, v)) return 1;
  return 0;
}

/* What defaultmap says about the scalars (pointer: about the pointers): 1 when they are the program's own objects. */
static int ir_omp_defaultmap(ir_omp_dir *o, int pointer)
{
  int i, r = 0;
  for (i = 0; i < o->ncl; i++) {
    ir_omp_clause *c = &o->cl[i];
    const char *of = c->a + 2 < c->b ? o->tok[c->a + 2] : "all";
    if (strcmp(c->name, "defaultmap") != 0 || c->a >= c->b) continue;
    if (strcmp(of, "all") == 0 || strcmp(of, pointer ? "pointer" : "scalar") == 0)
      r = strstr("|alloc|storage|self|to|from|tofrom|present|", ir_fmt("|%s|", o->tok[c->a])) != NULL;
  }
  return r;
}

/* Is v named in a `declare target`, or declared between it and its end? A target region then uses the object itself. */
static int ir_omp_target_listed(a_variable_ptr v)
{
  nfcxx_omp_text *t;
  unsigned long seq = v->source_corresp.decl_position.seq, open = 0, end = 0;
  for (t = *nfcxx_omp_list(); t != NULL; t = t->next) {
    ir_omp_dir *o;
    int i;
    if (strstr(t->text, "target") == NULL || strstr(t->text, "declare") == NULL) continue;
    o = ir_omp_parse(t->text, 0);
    if (strcmp(o->name, "end declare target") == 0) { if (t->seq > seq && (end == 0 || t->seq < end)) end = t->seq; }
    else if (strcmp(o->name, "declare target") == 0 || strcmp(o->name, "begin declare target") == 0) {
      if (o->ncl == 0 || o->name[0] == 'b') { if (t->seq < seq && t->seq > open) open = t->seq; }
      for (i = 0; i < o->ntok; i++) if (v->source_corresp.name != NULL && strcmp(o->tok[i], v->source_corresp.name) == 0) return 1;
    }
  }
  if (open == 0 || end == 0) return 0;
  for (t = *nfcxx_omp_list(); t != NULL; t = t->next)      /* closed before the variable */
    if (t->seq > open && t->seq < seq && strstr(t->text, "end") != NULL && strcmp(ir_omp_parse(t->text, 0)->name, "end declare target") == 0) return 0;
  return 1;
}
static int ir_omp_holds_address(a_constant_ptr c, a_variable_ptr v)
{
  if (c->kind == ck_address) return c->variant.address.kind == abk_variable && c->variant.address.variant.variable == v;
  if (c->kind == ck_aggregate) for (c = c->variant.aggregate.first_constant; c != NULL; c = c->next) if (ir_omp_holds_address(c, v)) return 1;
  return 0;
}
/* So is what the initializer of such a variable names. */
static int ir_omp_declared_target(a_variable_ptr v)
{
  static int deep;
  a_variable_ptr w;
  int r = ir_omp_target_listed(v);
  if (deep == 8) return r;
  deep++;
  for (w = il_header.primary_scope->variables; w != NULL && !r; w = w->next)
    if (w != v && w->init_kind == (an_init_kind)initk_static && w->initializer.constant != NULL && ir_omp_holds_address(w->initializer.constant, v)) r = ir_omp_declared_target(w);
  deep--;
  return r;
}

BEGIN_EDG_NAMESPACE
int nfcxx_omp_on_target(a_variable_ptr v) { return var_has_static_or_thread_storage_duration(v) && ir_omp_declared_target(v); }
END_EDG_NAMESPACE

/* The items of a task's `firstprivate`, and their names: what the program wrote. Found before the task's code, where an object that is no
   variable of the function has its address. */
#define IR_OMP_FIRSTS 128
typedef struct ir_omp_firsts { a_variable_ptr v[IR_OMP_FIRSTS]; char *item[IR_OMP_FIRSTS]; int n; } ir_omp_firsts;
static ir_omp_firsts *ir_omp_first;

static int ir_omp_first_index(a_variable_ptr v)
{
  int i;
  for (i = 0; ir_omp_first != NULL && i < ir_omp_first->n; i++) if (ir_omp_first->v[i] == v) return i;
  return -1;
}

/* Does a task take a copy of the variable v, declared in a scope of this level, that no `firstprivate` names? */
static int ir_omp_task_copies(ir_omp_dir *o, a_variable_ptr v, int level)
{
  static const char *const own[] = { "shared", "lastprivate", "reduction", "in_reduction", NULL };
  ir_omp_copy *c = ir_omp_copy_of(v);
  const char *dk = ir_omp_default(o, v);
  int i;
  for (i = 0; own[i] != NULL; i++) if (ir_omp_lists(o, own[i], v)) return 0;
  return !(strcmp(dk, "shared") == 0 ||
           (strstr(dk, "private") == NULL && level < ir_omp_level && (c == NULL || c->level < ir_omp_level)));
}

static int ir_omp_scope_level(a_variable_ptr v)
{
  ir_omp_scope *r;
  a_variable_ptr x;
  for (r = ir_omp_scopes; r != NULL; r = r->prev) {
    for (x = r->scope->nonstatic_variables; x != NULL; x = x->next) if (x == v) return r->level;
    if (r->scope == ir_cur_scope) for (x = r->scope->variant.routine.parameters; x != NULL; x = x->next) if (x == v) return r->level;
  }
  return -1;
}

/* The objects of classes that the task takes copies of without naming them. */
static void ir_omp_implicit_firsts(ir_omp_dir *o, ir_omp_firsts *f)
{
  static const char *const priv[] = { "private", NULL };
  ir_omp_hid *h;
  char *p, *q;
  int i, level, ptr;
  for (h = ir_omp_hids; h != NULL && strncmp(h->key, "implicit:", 9) != 0; h = h->next) ;
  for (p = h != NULL ? ir_dup(h->key + 9) : NULL; p != NULL && *p != '\0'; p = q) {
    an_expr_node_ptr e;
    a_variable_ptr v;
    if ((q = strchr(p, '|')) != NULL) *q++ = '\0';
    e = ir_omp_item_node(ir_fmt("V:%s", p), &ptr);
    if (ir_omp_hid_expr(ir_fmt("VN:%s", p)) != NULL) {      /* an array of variable length */
      if ((v = ir_omp_var(p)) == NULL || (level = ir_omp_scope_level(v)) < 0 || ir_omp_any_named(o, priv, v) || !ir_omp_task_copies(o, v, level)) continue;
      for (i = 0; i < f->n && f->v[i] != v; i++) ;
      if (i < f->n || f->n == IR_OMP_FIRSTS) continue;
      f->item[f->n] = p;
      f->v[f->n++] = v;
      continue;
    }
    if (e != NULL && !ptr && e->kind == enk_operation && e->variant.operation.kind == (an_expr_operator_kind)eok_indirect) e = ir_operand(e, 0);
    if (e == NULL) continue;
    if (e->kind != enk_variable && ir_omp_address_of(e) != NULL && (v = ir_omp_var(p)) != NULL && ir_omp_isref(v)) {      /* a reference to a static object */
      if ((level = ir_omp_scope_level(v)) < 0 || ir_omp_any_named(o, priv, v) || !ir_omp_task_copies(o, v, level)) continue;
    } else if (e->kind != enk_variable) {      /* what a lambda captured is an object of the lambda's function, or one that a reference of it means */
      int k, a, said = 0;
      if (e->kind != enk_operation || ir_omp_address_of(e) != NULL) continue;
      for (i = 0; i < f->n && !said; i++) {
        ir_omp_object *x = ir_omp_object_of(f->v[i]);
        if (x != NULL && x->ptr == ptr && ir_omp_same(x->e, e)) said = 1;
      }
      for (k = 0; k < o->ncl && !said; k++)       /* named in a clause */
        if (strstr("|private|firstprivate|shared|lastprivate|reduction|in_reduction|", ir_fmt("|%s|", o->cl[k].name)) != NULL)
          for (a = o->cl[k].a; a < o->cl[k].b; a++)
            if (strcmp(o->tok[a], p) == 0 && (a + 1 == o->cl[k].b || strcmp(o->tok[a + 1], ",") == 0) && (a == o->cl[k].a || strchr(",:", o->tok[a - 1][0]) != NULL)) said = 1;
      if (said) continue;
      v = ir_omp_object_for(e, ptr, p);
      if (!ir_omp_task_copies(o, v, 0)) continue;
      {
        char *op = (char *)ir_tab_find(&ir_slots, v), *pt = ir_omp_ptr(v->type);
        ir_slots.e[ir_omp_slot_index(v)].op = ir_let(pt, ir_fmt("(bitcast %s %s)", pt, op));      /* a name of its own, as in ir_omp_find_firsts */
      }
    } else {
    v = e->variant.variable.ptr;
    if ((ptr && !ir_omp_isref(v)) || (level = ir_omp_scope_level(v)) < 0 || ir_omp_any_named(o, priv, v) || !ir_omp_task_copies(o, v, level)) continue;
    }
    for (i = 0; i < f->n && f->v[i] != v; i++) ;
    if (i < f->n) continue;
    if (f->n == IR_OMP_FIRSTS) { ir_omp_refuse(o, "too many items in `firstprivate`"); return; }
    f->item[f->n] = p;
    f->v[f->n++] = v;
  }
}

static void ir_omp_find_firsts(ir_omp_dir *o, ir_omp_firsts *f)
{
  int i;
  f->n = 0;
  for (i = 0; i < o->ncl && !o->bad; i++) {
    int a = o->cl[i].a;
    a_variable_ptr v;
    if (strcmp(o->cl[i].name, "firstprivate") != 0 && strcmp(o->cl[i].name, "detach") != 0) continue;
    while ((v = ir_omp_next_var(o, &a, o->cl[i].b)) != NULL) {
      if (f->n == IR_OMP_FIRSTS) { ir_omp_refuse(o, "too many items in `firstprivate`"); return; }
      if (ir_omp_object_of(v) != NULL) {
        char *op = (char *)ir_tab_find(&ir_slots, v), *pt = ir_omp_ptr(v->type);
        ir_slots.e[ir_omp_slot_index(v)].op = ir_let(pt, ir_fmt("(bitcast %s %s)", pt, op));      /* a name of its own */
      }
      f->item[f->n] = ir_omp_item_text;
      f->v[f->n++] = v;
    }
  }
}

enum { IR_OMP_TEAM = 0, IR_OMP_TASK = 1, IR_OMP_TARGET = 2 };    /* a parallel or teams construct; a task or taskloop; target */

/* Does default(private) or default(firstprivate) of a parallel or teams construct mean v? */
static int ir_omp_by_default(ir_omp_dir *o, a_variable_ptr v)
{
  int i;
  if (strstr(ir_omp_default(o, v), "private") == NULL) return 0;
  for (i = 0; i < o->ncl; i++)
    if (strstr("|private|firstprivate|shared|lastprivate|reduction|linear|", ir_fmt("|%s|", o->cl[i].name)) != NULL && ir_omp_named(o, o->cl[i].name, v)) return 0;
  return !var_has_static_or_thread_storage_duration(v);
}

static void ir_omp_outer_var(ir_omp_dir *o, a_variable_ptr v, int level, int kind)
{
  static const char *const mapped[] = { "map", "private", "firstprivate", "shared", "lastprivate", "reduction", "in_reduction", "linear", "is_device_ptr",
                                        "has_device_addr", "copyin", NULL };
  const char *op = ir_tab_find(&ir_slots, v), *mode = "shared", *cp = NULL;
  int fi = kind == IR_OMP_TASK ? ir_omp_first_index(v) : -1, first = fi >= 0, isref = ir_omp_isref(v), copy = 0;
  a_type_ptr rt = isref ? skip_typerefs(v->type)->variant.pointer.type : v->type, e = ir_omp_elem(rt);
  if (op == NULL && (first || kind != IR_OMP_TEAM) && var_has_static_or_thread_storage_duration(v)) op = ir_global_op(v);
  if (op == NULL || (op[0] != '$' && kind == IR_OMP_TEAM)) return;
  if (v->source_corresp.name == NULL) mode = "copy";
  else if (kind == IR_OMP_TEAM && ir_omp_by_default(o, v))      /* each thread gets the value, also for default(private) */
    mode = v->is_vla || ir_omp_copied_by_code(e) ? "nocopy" : isref ? "refcopy" : "copy";
  else if (kind == IR_OMP_TASK) {
    /* the pointer of an array section in in_reduction: the function that made the task may have ended */
    copy = first || ir_omp_task_copies(o, v, level) || (ir_is_pointer(rt) && !v->is_vla && ir_omp_named(o, "in_reduction", v));
  } else if (kind == IR_OMP_TARGET) {      /* a scalar that no clause names is firstprivate */
    a_type_ptr st = skip_typerefs(rt);
    copy = st->kind != tk_array && !v->is_vla && !(isref && ir_omp_hid_expr(ir_fmt("VN:%s", ir_name_or(v->source_corresp.name, ""))) != NULL) && !ir_is_aggregate(rt) && !ir_omp_any_named(o, mapped, v) && !ir_omp_defaultmap(o, ir_is_pointer(rt)) &&
           !(var_has_static_or_thread_storage_duration(v) && ir_omp_declared_target(v));
    if (op[0] != '$' && !copy) return;
  }
  if (kind == IR_OMP_TASK && first && ir_omp_is_cls(e) && !v->is_vla && (cp = ir_omp_fn(ir_fmt("copy:%s", ir_omp_first->item[fi]))) != NULL) mode = isref ? "refobject" : "object";
  else if (v->source_corresp.name != NULL && kind != IR_OMP_TEAM) {
    if (!copy) mode = isref ? "copy" : "shared";     /* a reference's own address may be gone when a task runs: it takes the reference */
    else if (!v->is_vla && ir_omp_copied_by_code(e)) mode = "nocopy";
    else mode = isref ? "refcopy" : "copy";
  }
  fprintf(nf_out, "\n%*s(v %s %s ", 2 * ir_depth + 2, "", op, mode);
  nf_put_type(v->type);
  fprintf(nf_out, " %llu %llu \"%s\"", ir_size_of(v->type), (unsigned long long)alignment_of_variable(v), ir_name_or(v->source_corresp.name, "tmp"));
  if (cp != NULL) fprintf(nf_out, " %s", cp);
  if (strncmp(mode, "ref", 3) == 0) {
    fprintf(nf_out, " ");
    nf_put_type(rt);
    fprintf(nf_out, " %llu %llu", ir_size_of(rt), (unsigned long long)alignment_of_type(rt));
  }
  fprintf(nf_out, ")");
}

/* The static variables of a scope and of the namespaces in it, for a target construct. */
static void ir_omp_outer_statics(ir_omp_dir *o, a_scope_ptr scope)
{
  a_variable_ptr v;
  a_namespace_ptr ns;
  for (v = scope->variables; v != NULL; v = v->next)
    if (!ignore_variable_in_back_end(v) && v->source_corresp.name != NULL && v->source_corresp.referenced && ir_omp_copy_of(v) == NULL &&
        var_has_static_or_thread_storage_duration(v) && !is_const_qualified_type(v->type))
      ir_omp_outer_var(o, v, 0, IR_OMP_TARGET);
  for (ns = scope->namespaces; ns != NULL; ns = ns->next)
    if (!ns->is_namespace_alias && ns->variant.assoc_scope != NULL) ir_omp_outer_statics(o, ns->variant.assoc_scope);
}

static void ir_nest_omp_outer(void);
static void ir_omp_outer(ir_omp_dir *o, int kind)
{
  ir_omp_scope *r;
  ir_omp_copy *c;
  a_variable_ptr v;
  int i;
  int task = kind == IR_OMP_TASK;
  ir_line(ir_depth, "(outer");
  for (r = ir_omp_scopes; r != NULL; r = r->prev) {
    if (kind == IR_OMP_TARGET) ir_omp_outer_statics(o, r->scope);
    for (v = r->scope->nonstatic_variables; v != NULL; v = v->next) if (!ignore_variable_in_back_end(v)) ir_omp_outer_var(o, v, r->level, kind);
    if (r->scope == ir_cur_scope) for (v = r->scope->variant.routine.parameters; v != NULL; v = v->next) ir_omp_outer_var(o, v, r->level, kind);
  }
  /* objects of static storage with a copy here, or that the task takes a copy of */
  for (c = ir_omp_copies; c != NULL; c = c->prev)
    if (c->var != NULL && var_has_static_or_thread_storage_duration(c->var) && ir_omp_copy_of(c->var) == c) ir_omp_outer_var(o, c->var, 0, kind);
  for (i = 0; task && i < ir_omp_first->n; i++) {
    v = ir_omp_first->v[i];
    if (ir_omp_object_of(v) != NULL || (var_has_static_or_thread_storage_duration(v) && ir_omp_copy_of(v) == NULL)) ir_omp_outer_var(o, v, 0, kind);
  }
  {     /* a bit-field that a task group around reduces: the task looks for its copy by the object's address */
    ir_omp_object *x, *y;
    for (x = ir_omp_objects; task && x != NULL; x = x->next) {
      if (!x->held || x->on || (!ir_omp_lists(o, "in_reduction", x->v) && !ir_omp_lists(o, "reduction", x->v))) continue;
      for (y = ir_omp_objects; y != x && !((y->held || y->on) && ir_omp_same(x->e, y->e)); y = y->next) ;
      if (y == x) ir_omp_outer_var(o, x->v, 0, kind);
    }
  }
  ir_nest_omp_outer();
  for (i = 0; task && i < o->ncl; i++) {      /* a static pointer to a section of in_reduction: its value now */
    int a, e, br, k;
    if (strcmp(o->cl[i].name, "in_reduction") != 0) continue;
    for (a = o->cl[i].a; a < o->cl[i].b && strcmp(o->tok[a], ":") != 0; a++) ;
    for (a++; a < o->cl[i].b; a = e + 1) {
      e = ir_omp_item_end(o, a, o->cl[i].b, &br);
      if (br != a + 1 || (v = ir_omp_var(o->tok[a])) == NULL || !var_has_static_or_thread_storage_duration(v) || !ir_is_pointer(v->type) || ir_omp_copy_of(v) != NULL) continue;
      for (k = 0; k < ir_omp_first->n && ir_omp_first->v[k] != v; k++) ;
      if (k == ir_omp_first->n) ir_omp_outer_var(o, v, 0, kind);
    }
  }
  if (kind == IR_OMP_TARGET) ir_omp_outer_statics(o, il_header.primary_scope);
  ir_close(1);
}

/* A construct that becomes a function: (omp-outline KIND (args ARGS) (body ... from open to shut. */
typedef struct ir_omp_out { int d, pad; char *label; } ir_omp_out;

static ir_omp_out ir_omp_open(ir_omp_dir *o, const char *kind, const char *args)
{
  ir_omp_out r;
  r.d = ir_depth;
  r.pad = ir_omp_eh_pad(&r.label);
  ir_line(r.d, ir_fmt("(omp-outline %s (args %s)", kind, args));
  ir_line(r.d + 1, "(body");
  ir_depth = o->d = r.d + 2;
  return r;
}

static void ir_omp_shut(ir_omp_dir *o, ir_omp_out *r, int kind)
{
  ir_close(1);
  ir_depth = r->d + 1;
  ir_omp_outer(o, kind);
  ir_line(r->d + 1, ir_fmt("(eh %d \"%s\" %s)", r->pad, r->label, !C_mode() && exceptions_enabled ? "noexcept" : "none"));
  ir_close(1);
  ir_depth = r->d;
}

/* ---- the end of a construct that is cancelled ---- */

enum { IR_OMP_C_PARALLEL = 1, IR_OMP_C_FOR = 2, IR_OMP_C_SECTIONS = 4, IR_OMP_C_TASKGROUP = 8 };     /* libgomp's numbers */
typedef struct ir_omp_ctx {
  int kind;                        /* 0: a teams or target region */
  int cu, id;                      /* the cleanups open around it; its label's number, once something jumps there */
  ir_omp_scope *scopes;
  ir_omp_copy *copies;             /* the ones dropped after its end */
#if IR_EH_TABLES
  unsigned long region;            /* what an exception thrown at its end would destroy */
  ir_eh_frame *frame;
#endif
  struct ir_omp_ctx *prev;
} ir_omp_ctx;
static ir_omp_ctx *ir_omp_ctxs;
static int ir_omp_cancels;         /* the unit has a `cancel parallel` */
static int ir_omp_nlabel;

static void ir_omp_push(ir_omp_ctx *c, int kind)
{
  c->kind = kind;
  c->cu = ir_cu_n;
  c->id = 0;
  c->scopes = ir_omp_scopes;
  c->copies = ir_omp_copies;
#if IR_EH_TABLES
  c->region = ir_eh_region;
  c->frame = ir_eh_cur;
#endif
  c->prev = ir_omp_ctxs;
  ir_omp_ctxs = c;
}

/* The end of the construct: where a cancelled thread goes on. */
static void ir_omp_pop(ir_omp_ctx *c)
{
  ir_omp_ctxs = c->prev;
  if (c->id == 0) return;
  ir_emit(ir_fmt("(label \"omp.cancel.%d\")", c->id));
#if IR_EH_TABLES
  if (ir_eh_on) ir_eh_sync();
#endif
}

/* The regions that are current here and not at the end of c, as an exception would go through them (ir_eh_pad_walk): run their
   cleanups (write), or say whether that is possible and v's is one of them. */
static int ir_omp_unwind(ir_omp_ctx *c, a_variable_ptr v, int write)
{
#if IR_EH_TABLES
  unsigned long r = ir_eh_region;
  ir_eh_frame *f = ir_eh_cur;
  int guard = 0, found = 0, j;
  for (;;) {
    unsigned long bound = f == c->frame ? c->region : f != NULL ? f->entry_region : null_eh_region_number;
    while (r != bound && r != null_eh_region_number) {
      unsigned long run[IR_EH_MAXRUN];
      int nr;
      if (guard++ > 100000 || r >= (unsigned long)ir_eh_nrt) return 0;
      nr = ir_eh_run(r, bound, run);
      for (j = nr - 1; j >= 0; j--) {
        ir_eh_rte *e = &ir_eh_rt[run[j]];
        a_constant_ptr h = e->handle;
        long long k = (e->flags & IR_RDF_ARRAY) ? ir_eh_int(h) : -1;
        if (write && !ir_eh_cleanup((int)run[j])) return 0;
        if (k >= 0 && k < ir_eh_nat) h = ir_eh_at[k].handle;
        if (h != NULL && h->kind == ck_stack_offset && h->variant.stack_offset.variable == v) found = 1;
      }
      r = ir_eh_rt[run[nr - 1]].next;
    }
    if (f == c->frame) return r == bound && (write || found);
    if (f == NULL || f->action != NULL || f->free_thr) return 0;
    if (f->cu != NULL && write) ir_cu_call(f->cu, ir_depth);
    r = f->entry_region;
    f = f->parent;
  }
#else
  (void)c; (void)v; (void)write;
  return 0;
#endif
}

/* Is the variable ir_omp_seek named in a statement? */
static a_variable_ptr ir_omp_seek;
static int ir_omp_sought;
static void ir_omp_seek_expr(an_expr_node_ptr e, an_expr_or_stmt_traversal_block_ptr tb)
{
  (void)tb;
  if (e->kind == enk_variable && e->variant.variable.ptr == ir_omp_seek) ir_omp_sought = 1;
}
static void ir_omp_seek_constant(a_constant_ptr c, an_expr_or_stmt_traversal_block_ptr tb)
{
  (void)tb;
  if (c->kind == ck_address && c->variant.address.kind == abk_variable && c->variant.address.variant.variable == ir_omp_seek) ir_omp_sought = 1;
}

/* Has one of the statements from s up to end (not end itself) the variable x in it? */
static int ir_omp_named_before(a_statement_ptr s, a_statement_ptr end, a_variable_ptr x)
{
  an_expr_or_stmt_traversal_block tb;
  clear_expr_or_stmt_traversal_block(&tb);
  tb.process_expr = ir_omp_seek_expr;
  tb.process_constant = ir_omp_seek_constant;
  ir_omp_seek = x;
  ir_omp_sought = 0;
  for (; s != NULL && s != end && !ir_omp_sought; s = s->next) traverse_statement(s, &tb);
  return ir_omp_sought;
}

/* Without exceptions there are no regions. The front end has put the destructor calls of a block's objects at its end: the ones after the
   statement at (a directive's own), in the blocks around it up to the construct, for the objects made before the directive. A temporary
   has no place of its own: it is made before when a statement of the block before that one names it. write: run them; else 1 when v has
   one. */
static a_statement_ptr ir_omp_exit_stmt;
static int ir_omp_unwind_blocks(ir_omp_dir *o, ir_omp_ctx *c, a_variable_ptr v, int write)
{
  a_statement_ptr child = ir_omp_exit_stmt, p, s;
  int found = 0;
  if (child == NULL) return 0;
  for (p = child->parent; p != NULL; child = p, p = p->parent) {
    a_scope_ptr sc;
    ir_omp_scope *r;
    if (p->kind != stmk_block) continue;
    sc = p->variant.block.extra_info != NULL ? p->variant.block.extra_info->assoc_scope : NULL;
    if (sc == NULL) continue;
    for (r = ir_omp_scopes; r != NULL && r != c->scopes && r->scope != sc; r = r->prev) ;
    if (r == NULL || r == c->scopes) break;
    for (s = child->next; s != NULL; s = s->next) {
      an_expr_node_ptr e = s->kind == stmk_expr ? s->expr : NULL, f, a;
      a_variable_ptr x;
      a_source_position *q;
      while (e != NULL && e->kind == enk_operation && e->variant.operation.kind == (an_expr_operator_kind)eok_cast) e = ir_operand(e, 0);
      if (e == NULL || e->kind != enk_operation || e->variant.operation.kind != (an_expr_operator_kind)eok_call) continue;
      f = ir_operand(e, 0);
      a = ir_operand(e, 1);
      if (f == NULL || a == NULL || f->kind != enk_routine) continue;
      if (!ir_is_cdtor_call(f, 1) && strcmp(ir_name_or(ir_rout_sym(f->variant.routine.ptr), ""), "__cxa_vec_dtor") != 0) continue;
      for (x = NULL; a != NULL && x == NULL; ) {      /* the object: &v, or the array v as a pointer */
        if (a->kind == enk_variable) x = a->variant.variable.ptr;
        else if (a->kind == enk_constant && a->variant.constant.ptr->kind == ck_address && a->variant.constant.ptr->variant.address.kind == abk_variable &&
                 a->variant.constant.ptr->variant.address.offset == 0) x = a->variant.constant.ptr->variant.address.variant.variable;
        else if (a->kind == enk_operation && (a->variant.operation.kind == (an_expr_operator_kind)eok_cast || a->variant.operation.kind == (an_expr_operator_kind)eok_address_of ||
                                              a->variant.operation.kind == (an_expr_operator_kind)eok_array_to_pointer)) a = ir_operand(a, 0);
        else break;
      }
      if (x == NULL) continue;
      q = &x->source_corresp.decl_position;
      if (x->source_corresp.name == NULL ? !ir_omp_named_before(p->variant.block.statements, child, x)
                                         : q->seq > o->at.seq || (q->seq == o->at.seq && q->column >= o->at.column)) continue;       /* made after it */
      if (x == v) found = 1;
      if (write) (void)ir_omp_hid_value(s->expr);
    }
  }
  return write || found;
}

static int ir_omp_unwind_any(ir_omp_dir *o, ir_omp_ctx *c, a_variable_ptr v, int write)
{
  return exceptions_enabled ? ir_omp_unwind(c, v, write) : ir_omp_unwind_blocks(o, c, v, write);
}

/* When b (a bool operand) is true, go to the end of the construct. */
static void ir_omp_exit(ir_omp_dir *o, ir_omp_ctx *c, const char *b)
{
  int d = ir_depth, live = 0;
  void *was;
  ir_omp_scope *r;
  a_variable_ptr v;
  for (r = ir_omp_scopes; r != NULL && r != c->scopes; r = r->prev)
    for (v = r->scope->nonstatic_variables; v != NULL; v = v->next) {
      a_source_position *q = &v->source_corresp.decl_position;
      if (ir_omp_isref(v) || !ir_omp_destroyed(v->type)) continue;
      if (q->seq > o->at.seq || (q->seq == o->at.seq && q->column >= o->at.column)) continue;       /* made after it */
      live = 1;
      if (v->source_corresp.name == NULL) continue;      /* a temporary: it may be gone; one whose life a reference extends has its region */
      if (!ir_omp_unwind_any(o, c, v, 0)) {
        ir_omp_refuse(o, ir_fmt("it can leave the scope of `%s`, whose class has a destructor, and the cleanup is not known", ir_name_or(v->source_corresp.name, "a variable")));
        return;
      }
    }
  if (c->id == 0) c->id = ++ir_omp_nlabel;
  ir_line(d, ir_fmt("(if %s", b));
  ir_line(d + 1, "(then");
  ir_depth = d + 2;
  was = live && !C_mode() && exceptions_enabled ? NULL : ir_cu_run(c->cu, d + 2);      /* (else ir_omp_unwind runs them) */
  if (live && !ir_omp_unwind_any(o, c, NULL, 1)) ir_omp_refuse(o, "a cleanup that is not supported");
  ir_omp_leave_copies(o, c->copies);
  ir_line(d + 2, ir_fmt("(goto \"omp.cancel.%d\")", c->id));
  if (was != NULL) ir_cu_back(was);
  ir_close(2);
  ir_depth = d;
}

/* A barrier, also one at the end of a construct. In a parallel construct that can be cancelled the thread may have to leave. */
static void ir_omp_barrier(ir_omp_dir *o)
{
  ir_omp_ctx *c;
  for (c = ir_omp_ctxs; c != NULL && (c->kind == IR_OMP_C_FOR || c->kind == IR_OMP_C_SECTIONS); c = c->prev) ;
  if (!ir_omp_cancels || c == NULL || c->kind != IR_OMP_C_PARALLEL) { ir_omp_call("GOMP_barrier", ""); return; }
  ir_omp_exit(o, c, ir_let("bool", "(call bool &\"GOMP_barrier_cancel\")"));
}

/* The end of a construct that `nowait` can leave without waiting; `nowait(E)`: E is evaluated before the construct (ir_omp_nowait). */
static void ir_omp_wait(ir_omp_dir *o)
{
  ir_omp_clause *c = ir_omp_find(o, "nowait");
  int d = ir_depth;
  if (c != NULL && !ir_omp_asks(c)) return;
  if (c != NULL) {
    if (o->nowait == NULL) { ir_omp_refuse(o, "the argument of `nowait`"); return; }
    ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(eq int %s (const int 0))", ir_let("int", ir_fmt("(load int %s)", o->nowait))))));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
  }
  ir_omp_barrier(o);
  if (c != NULL) { ir_close(2); ir_depth = d; }
}
static void ir_omp_nowait(ir_omp_dir *o)
{
  ir_omp_clause *c = ir_omp_find(o, "nowait");
  if (!ir_omp_asks(c) || strstr("|for|for simd|sections|single|scope|taskwait|", ir_fmt("|%s|", o->name)) == NULL) return;
  o->nowait = ir_temp(integer_type((an_integer_kind)ik_int)).s;
  ir_emit(ir_fmt("(store int %s %s)", o->nowait, ir_cv("int", ir_let("bool", ir_fmt("(ne long %s (const long 0))", ir_omp_value(o, c->a, c->b))))));
}

static void ir_omp_cancel(ir_omp_dir *o, const char *what, int point)
{
  int k = strcmp(what, "parallel") == 0 ? IR_OMP_C_PARALLEL : strcmp(what, "for") == 0 ? IR_OMP_C_FOR :
          strcmp(what, "sections") == 0 ? IR_OMP_C_SECTIONS : strcmp(what, "taskgroup") == 0 ? IR_OMP_C_TASKGROUP : 0;
  ir_omp_ctx *c;
  char *cond = ir_dup("(const bool 1)");
  if (k == 0) { ir_omp_refuse(o, "a construct that cannot be cancelled"); return; }
  for (c = ir_omp_ctxs; c != NULL && c->kind != k && (c->kind == IR_OMP_C_FOR || c->kind == IR_OMP_C_SECTIONS); c = c->prev) ;
  if (c == NULL || c->kind != k) { ir_omp_refuse(o, ir_fmt("it is not in a `%s` construct of the same function", k == IR_OMP_C_TASKGROUP ? "task" : what)); return; }
  if (!point) (void)ir_omp_if(o, "cancel", &cond);
  if (o->bad) return;
  ir_omp_exit(o, c, ir_let("bool", point ? ir_fmt("(call bool &\"GOMP_cancellation_point\" (const int %d))", k)
                                         : ir_fmt("(call bool &\"GOMP_cancel\" (const int %d) %s)", k, cond)));
}

/* ---- loops ---- */

#define IR_OMP_COLLAPSE 64      /* `ordered(n)` counts the loops too */
typedef struct ir_omp_loop {
  a_variable_ptr var;
  a_type_ptr t;                    /* var's type */
  char *lb, *step, *n;             /* the first value; the step (long, elements for a pointer); the iterations (unsigned long) */
  int unit;                        /* i < ub; i++: the variable itself can count */
  a_statement_ptr body;
  char *slot;                      /* var NULL: a loop over the tiles of a loop, whose number is here */
  struct ir_omp_tiles *tiles;
  ir_omp_dir *o;
  a_statement_ptr s, pre[4];       /* the loop, and what C++ has before it: the initialization */
  int own;                         /* var is declared in the loop: nothing can read it after the loop, and its first value is read from it */
  int between;                     /* (of the first loop) a loop has other statements than the next loop in it */
  int npre, skew;                  /* skew (of the first loop): an inner loop's bounds depend on an outer loop's variable */
} ir_omp_loop;

static an_expr_node_ptr ir_omp_strip(an_expr_node_ptr e)
{
  while (e != NULL && ((e->kind == enk_operation && e->variant.operation.kind == (an_expr_operator_kind)eok_cast) || e->kind == enk_object_lifetime))
    e = e->kind == enk_operation ? ir_operand(e, 0) : e->variant.object_lifetime.expr;
  return e;
}

static int ir_omp_is_var(an_expr_node_ptr e, a_variable_ptr v)
{
  ir_omp_object *x;
  e = ir_omp_strip(e);
  if (e != NULL && e->kind == enk_operation && v != NULL && (x = ir_omp_object_of(v)) != NULL) return ir_omp_means(x, e);
  return e != NULL && e->kind == enk_variable && e->variant.variable.ptr == v;
}

static a_variable_ptr ir_omp_named(an_expr_node_ptr e)
{
  e = ir_omp_strip(e);
  return e != NULL && e->kind == enk_variable ? e->variant.variable.ptr : NULL;
}

static int ir_omp_opk(an_expr_node_ptr e) { return e != NULL && e->kind == enk_operation ? (int)e->variant.operation.kind : -1; }

/* The variable that a loop counts in when its increment changes e. A member of an object of the program is given one (ir_omp_object). */
static a_variable_ptr ir_omp_counts(an_expr_node_ptr e)
{
  an_expr_node_ptr p;
  e = ir_omp_strip(e);
  if (e == NULL || e->kind == enk_variable) return e != NULL ? e->variant.variable.ptr : NULL;
  if (C_mode() || !(ir_is_integer(e->type) || ir_is_pointer(e->type)) || !ir_omp_same(e, e)) return NULL;
  if (ir_omp_opk(e) == (int)eok_points_to_field || ir_omp_opk(e) == (int)eok_dot_field) return ir_omp_object_for(e, 0, ir_dup("a member"));
  if (ir_omp_opk(e) != (int)eok_indirect) return NULL;
  for (p = ir_operand(e, 0); p != NULL && p->kind == enk_operation; p = ir_operand(p, 0))
    if (ir_omp_opk(p) == (int)eok_points_to_field || ir_omp_opk(p) == (int)eok_dot_field) return ir_omp_object_for(ir_operand(e, 0), 1, ir_dup("a member"));
  return NULL;
}

/* The increment of the loop s. That of a pointer to arrays of variable length, `(t = p, p += SIZE), t`, without the old value. */
static an_expr_node_ptr ir_omp_increment(a_statement_ptr s)
{
  an_expr_node_ptr e = s->variant.for_loop.extra_info != NULL ? ir_omp_strip(s->variant.for_loop.extra_info->increment) : NULL, a, t;
  if (ir_omp_opk(e) != (int)eok_comma) return e;
  a = ir_omp_strip(ir_operand(e, 0));
  t = ir_omp_strip(ir_operand(e, 1));
  if (ir_omp_opk(a) != (int)eok_comma || t == NULL || t->kind != enk_variable || t->variant.variable.ptr->source_corresp.name != NULL) return e;
  e = ir_omp_strip(ir_operand(a, 0));
  return ir_omp_opk(e) == (int)eok_assign && ir_omp_is_var(ir_operand(e, 0), t->variant.variable.ptr) ? ir_omp_strip(ir_operand(a, 1)) : e;
}

static a_variable_ptr ir_omp_loop_var(a_statement_ptr s)
{
  an_expr_node_ptr e = ir_omp_increment(s);
  if (ir_omp_opk(e) == (int)eok_comma) e = ir_omp_strip(ir_operand(e, 1));
  return e != NULL && e->kind == enk_operation ? ir_omp_counts(ir_operand(e, 0)) : NULL;
}

/* The terms added to v in e (`v + 9 - 8`, `1 - 6 + 7 + v`), v not among them: 0 when e is not such a sum. */
#define IR_OMP_TERMS 16
typedef struct ir_omp_terms { int n; an_expr_node_ptr e[IR_OMP_TERMS]; int sign[IR_OMP_TERMS]; } ir_omp_terms;
static int ir_omp_sum(an_expr_node_ptr e, a_variable_ptr v, ir_omp_terms *t)
{
  an_expr_node_ptr s = ir_omp_strip(e), a, b;
  int k = ir_omp_opk(s), sub = k == (int)eok_subtract || k == (int)eok_psubtract;
  if (ir_omp_is_var(e, v)) return 1;
  if ((!sub && k != (int)eok_add && k != (int)eok_padd) || t->n == IR_OMP_TERMS) return 0;
  a = ir_operand(s, 0);
  b = ir_operand(s, 1);
  if (!ir_omp_sum(a, v, t)) {
    if (sub || !ir_omp_sum(b, v, t)) return 0;
    b = a;
  }
  if (t->n == IR_OMP_TERMS) return 0;
  t->e[t->n] = b;
  t->sign[t->n++] = sub ? -1 : 1;
  return 1;
}

/* The canonical loop s: its variable, first value, step and number of iterations, computed here. */
/* Is e the step of a pointer to arrays of variable length, *n of them? EDG counts in their elements: `*n * (the size in a variable of its own)`. */
static int ir_omp_vla_elems(an_expr_node_ptr e, long long *n)
{
  an_expr_node_ptr a, b;
  e = ir_omp_strip(e);
  *n = 1;
  if (ir_omp_opk(e) == (int)eok_multiply) {
    a = ir_omp_strip(ir_operand(e, 0));
    b = ir_omp_strip(ir_operand(e, 1));
    if (ir_osz_const(b, n)) e = a; else if (ir_osz_const(a, n)) e = b; else return 0;
  }
  return e != NULL && e->kind == enk_variable && e->variant.variable.ptr->source_corresp.name == NULL;
}

static int ir_omp_canon(ir_omp_dir *o, a_statement_ptr s, ir_omp_loop *l)
{
  a_for_loop_ptr extra = s->variant.for_loop.extra_info;
  an_expr_node_ptr inc = ir_omp_increment(s), c = ir_omp_strip(s->expr), by = NULL, lhs, rhs, ube, first = NULL;
  ir_omp_terms sum;
  int k = ir_omp_opk(inc), sign = 1, dir, ck, up, swapped, pt, d = ir_depth;
  ir_val v0, vc, ub, slot;
  char *cond, *A, *B, *m, *diff;
  const char *bad = "the loop is not of the form `for (i = a; i < b; i += c)` with an integer or pointer variable";
  unsigned long long esize = 1;
  long long one;
  sum.n = 0;
  if (ir_omp_opk(inc) == (int)eok_comma) {      /* C++17: `i += f()` is `t = f(), i += t` */
    first = ir_omp_strip(ir_operand(inc, 0));
    inc = ir_omp_strip(ir_operand(inc, 1));
    k = ir_omp_opk(inc);
    if (ir_omp_opk(first) != (int)eok_assign || k < 0 || ir_omp_opk(ir_operand(inc, 1)) >= 0 || !ir_omp_is_var(ir_operand(inc, 1), ir_omp_named(ir_operand(first, 0)))) inc = NULL;
  }
  if (inc == NULL || c == NULL || inc->kind != enk_operation || c->kind != enk_operation) { ir_omp_refuse(o, bad); return 0; }
  if ((l->var = ir_omp_counts(ir_operand(inc, 0))) == NULL) { ir_omp_refuse(o, bad); return 0; }
  l->slot = NULL;
  l->tiles = NULL;
  l->t = l->var->type;
  pt = ir_is_pointer(l->t) && !ir_is_ref_type(l->t);
  if ((!pt && !ir_is_integer(l->t)) || ir_is_bool(l->t) || ir_is_i128(l->t)) { ir_omp_refuse(o, bad); return 0; }
  if (k == (int)eok_pre_incr || k == (int)eok_post_incr) sign = 1;
  else if (k == (int)eok_pre_decr || k == (int)eok_post_decr) sign = -1;
  else if (k == (int)eok_add_assign || k == (int)eok_padd_assign) by = ir_operand(inc, 1);
  else if (k == (int)eok_subtract_assign || k == (int)eok_psubtract_assign) { by = ir_operand(inc, 1); sign = -1; }
  else if (k == (int)eok_assign) {
    if (!ir_omp_sum(ir_operand(inc, 1), l->var, &sum) || sum.n == 0) { ir_omp_refuse(o, bad); return 0; }
    if (sum.n == 1) { by = sum.e[0]; sign = sum.sign[0]; }
  } else { ir_omp_refuse(o, bad); return 0; }
  ck = ir_omp_opk(c);
  lhs = ir_operand(c, 0);
  rhs = ir_operand(c, 1);
  swapped = !ir_omp_is_var(lhs, l->var);
  if ((swapped && !ir_omp_is_var(rhs, l->var)) || (ck != (int)eok_lt && ck != (int)eok_le && ck != (int)eok_gt && ck != (int)eok_ge && ck != (int)eok_ne)) {
    ir_omp_refuse(o, bad);
    return 0;
  }
  if (swapped) {
    ube = lhs;
    lhs = rhs;
    ck = ck == (int)eok_lt ? (int)eok_gt : ck == (int)eok_le ? (int)eok_ge : ck == (int)eok_gt ? (int)eok_lt : ck == (int)eok_ge ? (int)eok_le : ck;
  } else ube = rhs;
  if (!(ir_is_integer(lhs->type) || ir_is_pointer(lhs->type)) || ir_is_i128(lhs->type)) { ir_omp_refuse(o, bad); return 0; }
  /* the first value: the initialization's (C), or what the declaration before the loop left in the variable (C++) */
  if (extra->initialization != NULL) {
    an_expr_node_ptr ie = extra->initialization->kind == stmk_expr ? ir_omp_strip(extra->initialization->expr) : NULL;
    if (ir_omp_opk(ie) != (int)eok_assign || !ir_omp_is_var(ir_operand(ie, 0), l->var)) { ir_omp_refuse(o, bad); return 0; }
    v0 = ir_rval(ir_operand(ie, 1));
    l->own = 0;
  } else {
    l->own = 1;
    v0 = ir_load(ir_var_addr(l->var, l->t, 0));
  }
  l->lb = v0.s;
  if (pt) esize = ir_omp_pointee_size(l->t);
  if (first != NULL && by != NULL) by = ir_operand(first, 1);
  if (sum.n > 1) {
    long long all = 0;
    char *v = NULL;
    int i;
    for (i = 0; i < sum.n; i++) {
      if (ir_osz_const(ir_omp_strip(sum.e[i]), &one)) all += sum.sign[i] * one;
      else {
        char *x = ir_omp_as_long(o, ir_rval(sum.e[i]));
        v = ir_o2(sum.sign[i] > 0 ? "wadd" : "wsub", "long", v != NULL ? v : ir_dup("(const long 0)"), x);
      }
    }
    if (v == NULL && (all == 1 || all == -1)) sign = (int)all;
    else {
      l->step = ir_fmt("(const long %lld)", all);
      if (v != NULL) l->step = ir_o2("wadd", "long", v, l->step);
      by = sum.e[0];
      sign = 0;
    }
  }
  if (sign == 0) ;
  else if (ir_osz_const(ir_omp_strip(by), &one) && (one == 1 || one == -1)) { sign *= (int)one; by = NULL; }
  if (by == NULL) l->step = ir_fmt("(const long %d)", sign);
  else if (sign != 0) {
    l->step = ir_omp_as_long(o, ir_rval(by));
    if (sign < 0) l->step = ir_let("long", ir_fmt("(wneg long %s)", l->step));
  }
  ub = ir_rval(ube);
  if (o->bad) return 0;
  dir = sign;
  vc = pt || strcmp(ir_valtext(lhs->type), v0.ty) == 0 ? v0 : ir_mk_value(ir_cv(ir_valtext(lhs->type), v0.s), lhs->type);
  if (ck == (int)eok_ne && by != NULL && pt && sign != 0 && ir_omp_vla_elems(by, &one) && (one == 1 || one == -1)) { if (one < 0) dir = -sign; }
  else if (ck == (int)eok_ne && by != NULL) { ir_omp_refuse(o, "a loop that ends at `!=` with a step other than 1"); return 0; }
  up = ck == (int)eok_lt || ck == (int)eok_le || (ck == (int)eok_ne && dir > 0);
  l->unit = by == NULL && ck == (int)eok_lt && sign > 0;
  A = pt ? ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", vc.s)) : ir_cv("unsigned_long", vc.s);
  B = pt ? ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", ub.s)) : ir_cv("unsigned_long", ub.s);
  cond = ir_to_bool(ir_compare((an_expr_operator_kind)ck, vc, ub));
  slot = ir_temp(integer_type((an_integer_kind)ik_unsigned_long));
  ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long 0))", slot.s));
  ir_line(d, ir_fmt("(if %s", cond));
  ir_line(d + 1, "(then");
  ir_depth = d + 2;
  diff = up ? ir_o2("wsub", "unsigned_long", B, A) : ir_o2("wsub", "unsigned_long", A, B);
  if (by == NULL) m = ir_dup("(const unsigned_long 1)");
  else m = ir_cv("unsigned_long", up ? l->step : ir_let("long", ir_fmt("(wneg long %s)", l->step)));
  if (esize != 1) m = by == NULL ? ir_fmt("(const unsigned_long %llu)", esize) : ir_o2("wmul", "unsigned_long", m, ir_fmt("(const unsigned_long %llu)", esize));
  if (ck == (int)eok_le || ck == (int)eok_ge) diff = ir_o2("wadd", "unsigned_long", ir_o2("cdiv", "unsigned_long", diff, m), "(const unsigned_long 1)");
  else if (by != NULL || esize != 1)
    diff = ir_o2("cdiv", "unsigned_long", ir_o2("wadd", "unsigned_long", diff, ir_o2("wsub", "unsigned_long", m, "(const unsigned_long 1)")), m);
  ir_emit(ir_fmt("(store unsigned_long %s %s)", slot.s, diff));
  ir_close(2);
  ir_depth = d;
  l->n = ir_let("unsigned_long", ir_fmt("(load unsigned_long %s)", slot.s));
  l->body = s->variant.for_loop.statement;
  return !o->bad;
}

/* Is v named in e? */
static int ir_omp_expr_names(an_expr_node_ptr e, a_variable_ptr v)
{
  an_expr_or_stmt_traversal_block tb;
  if (e == NULL) return 0;
  clear_expr_or_stmt_traversal_block(&tb);
  tb.process_expr = ir_omp_seek_expr;
  tb.process_constant = ir_omp_seek_constant;
  ir_omp_seek = v;
  ir_omp_sought = 0;
  traverse_expr(e, &tb);
  return ir_omp_sought;
}

/* The value of the loop variable in iteration k (an unsigned long). */
static char *ir_omp_at(ir_omp_loop *l, const char *k)
{
  char *off = strcmp(l->step, "(const long 1)") == 0 ? ir_cv("long", k) : ir_let("long", ir_fmt("(wmul long %s %s)", ir_cv("long", k), l->step));
  if (ir_is_pointer(l->t)) return ir_ptr_add(l->lb, off, l->t, skip_typerefs(l->t)->variant.pointer.type).s;
  return ir_cv(ir_valtext(l->t), ir_let("long", ir_fmt("(wadd long %s %s)", ir_cv("long", l->lb), off)));
}

/* Is s the front end's `for` that sets a loop's class iterator (nfcxx_omp_put_var)? What is before it in its block is its initialization. */
static int ir_omp_is_setting(a_statement_ptr s)
{
  an_expr_node_ptr e = s->kind == stmk_for ? ir_omp_strip(s->expr) : NULL;
  const char *n = e != NULL && e->kind == enk_variable ? e->variant.variable.ptr->source_corresp.name : NULL;
  return n != NULL && strncmp(n, "__nfcxx_omp_o", 13) == 0;
}

/* The only loop of a body (through blocks): collapse's inner loop. Its blocks' scopes are entered, its variable is made
   private, and the initialization C++ has before the loop is lowered. */
static int ir_omp_loops_in(a_statement_ptr s)      /* the loops in s, not counting those in loops */
{
  int n = 0;
  if (s == NULL) return 0;
  if (s->kind == stmk_for) return ir_omp_is_setting(s) ? ir_omp_loops_in(s->variant.for_loop.statement) : 1;
  if (s->kind == stmk_block) for (s = s->variant.block.statements; s != NULL; s = s->next) n += ir_omp_loops_in(s);
  return n;
}
static a_statement_ptr ir_omp_inner(ir_omp_dir *o, a_statement_ptr s, ir_omp_loop *l)
{
  a_statement_ptr pre[64], t, only;
  ir_omp_scope *mark = ir_omp_scopes, *c;
  a_variable_ptr v, x;
  int n = 0, i;
  l->between = l->npre = 0;
  while (s != NULL && (s->kind == stmk_block || ir_omp_is_setting(s))) {
    if (s->kind == stmk_for) { s = s->variant.for_loop.statement; continue; }
    only = NULL;
    for (t = s->variant.block.statements; t != NULL && !ir_omp_is_setting(t); t = t->next) ;
    (void)ir_omp_enter(s->variant.block.extra_info != NULL ? s->variant.block.extra_info->assoc_scope : NULL);
    if (t != NULL) { s = t; continue; }
    if (ir_omp_loops_in(s) != 1) return NULL;
    for (t = s->variant.block.statements; t != NULL; t = t->next) {
      if (t->kind == stmk_empty || t->kind == stmk_decl || (t->kind == stmk_label && t->next == NULL)) continue;
      if (ir_omp_loops_in(t) != 0) only = t;
      else if (only != NULL || (t->kind != stmk_init && t->kind != stmk_expr) || t->has_associated_pragma) l->between = 1;
      else if (n == 64) return NULL;
      else pre[n++] = t;               /* the initialization, or what is done between the loops */
    }
    s = only;
  }
  if (s == NULL || s->kind != stmk_for || s->has_associated_pragma || (v = ir_omp_loop_var(s)) == NULL) return NULL;
  for (i = 0; i < n; i++) {
    if (pre[i]->kind == stmk_init ? pre[i]->variant.dynamic_init == NULL || pre[i]->variant.dynamic_init->variable != v
                                  : ir_omp_opk(ir_omp_strip(pre[i]->expr)) != (int)eok_assign || !ir_omp_is_var(ir_operand(ir_omp_strip(pre[i]->expr), 0), v))
      l->between = 1;
    else if (l->npre == 4) return NULL;
    else l->pre[l->npre++] = pre[i];
  }
  if (l->between) {                    /* the bounds are read before any of it is done */
    an_expr_node_ptr init = s->variant.for_loop.extra_info != NULL && s->variant.for_loop.extra_info->initialization != NULL ? s->variant.for_loop.extra_info->initialization->expr : NULL;
    for (c = ir_omp_scopes; c != mark; c = c->prev)
      for (x = c->scope->nonstatic_variables; x != NULL; x = x->next) {
        int on = x != v && (ir_omp_expr_names(s->expr, x) || ir_omp_expr_names(init, x));
        for (i = 0; i < l->npre; i++) on |= x != v && ir_omp_named_before(l->pre[i], l->pre[i]->next, x);
        if (on) { ir_omp_refuse(o, ir_fmt("a loop whose bounds depend on `%s`, which is set between the loops", x->source_corresp.name != NULL ? x->source_corresp.name : "?")); return s; }
      }
  }
  if (ir_omp_privatize(o, v, IR_OMP_PRIVATE) == NULL) return NULL;
  for (i = 0; i < l->npre; i++) ir_stmt(l->pre[i], ir_depth);
  return s;
}

static char *ir_omp_u(const char *slot) { return ir_let("unsigned_long", ir_fmt("(load unsigned_long %s)", slot)); }

/* Iterations [from, to) (addresses of unsigned long objects) of the loops, by one thread. */
/* tile sizes(N, ...): the n loops of a nest; outer: the loops over the tiles, whose numbers of iterations are n / N, rounded up. The first
   `shared` of these belong to the loop directive before it. unroll partial(N) is this for one loop. */
typedef struct ir_omp_tiles {
  ir_omp_loop l[IR_OMP_COLLAPSE], outer[IR_OMP_COLLAPSE];
  char *size[IR_OMP_COLLAPSE];
  int n, shared;
  int nl;                          /* the loops l: n, but for `fuse` */
  int kind, perm[IR_OMP_COLLAPSE]; /* which directive; the numbers of `interchange` */
  a_statement_ptr rest;            /* `fuse` with `looprange`: what is after its loops */
  unsigned char back[2][IR_OMP_COLLAPSE];      /* `apply`: the loops that run backwards; [0]: outer (the parts of `split`), [1]: those in a tile */
  char *no[IR_OMP_COLLAPSE];       /* for such an outer one, the slot with the number of its tile */
  char *cut[IR_OMP_COLLAPSE + 1];  /* the first iterations of the parts of `split`, and the end */
  int parts;
  struct ir_omp_tiles *under;      /* l are the first loops over the tiles of this one */
} ir_omp_tiles;

/* The one whose l are loops of the program. */
enum { IR_OMP_TILE, IR_OMP_STRIPE, IR_OMP_REVERSE, IR_OMP_INTERCHANGE, IR_OMP_FUSE, IR_OMP_SPLIT };
static int ir_omp_reorder(const char *name)      /* the kind of a directive that makes other loops of the ones after it; -1: another directive */
{
  static const char *const names[] = { "tile", "stripe", "reverse", "interchange", "fuse", "split" };
  int i;
  for (i = 0; i < 6; i++) if (strcmp(name, names[i]) == 0) return i;
  return strcmp(name, "unroll") == 0 ? IR_OMP_TILE : -1;
}

static ir_omp_tiles *ir_omp_tiles_base(ir_omp_tiles *t)
{
  while (t->under != NULL) t = t->under;
  return t;
}

static char *ir_omp_loop_at(ir_omp_loop *l) { return l->var == NULL ? l->slot : ir_var_addr(l->var, l->t, 0).s; }

/* a - 1 - b */
static char *ir_omp_mirror(char *a, char *b) { return ir_o2("wsub", "unsigned_long", ir_o2("wsub", "unsigned_long", a, "(const unsigned_long 1)"), b); }

/* The number of the tile that the outer loop i of t is at; ir_omp_tile_turn makes it for one that runs backwards. */
static char *ir_omp_tile_no(ir_omp_tiles *t, int i) { return ir_omp_u(t->back[0][i] && t->kind != IR_OMP_SPLIT ? t->no[i] : t->outer[i].slot); }
static void ir_omp_tile_turn(ir_omp_tiles *t, int i)
{
  if (!t->back[0][i] || t->kind == IR_OMP_SPLIT) return;
  t->no[i] = ir_temp(integer_type((an_integer_kind)ik_unsigned_long)).s;
  ir_emit(ir_fmt("(store unsigned_long %s %s)", t->no[i], ir_omp_mirror(t->outer[i].n, ir_omp_u(t->outer[i].slot))));
}

/* The iteration that `split` runs as its x-th: another one only in the parts that run backwards. */
static char *ir_omp_split_at(ir_omp_tiles *t, char *x)
{
  char *at = NULL;
  int i;
  for (i = 0; i < t->parts; i++) {
    if (!t->back[0][i]) continue;
    if (at == NULL) { at = ir_temp(integer_type((an_integer_kind)ik_unsigned_long)).s; ir_emit(ir_fmt("(store unsigned_long %s %s)", at, x)); }
    ir_emit(ir_fmt("(if %s (then (store unsigned_long %s %s)))",
                   ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", ir_o2("wsub", "unsigned_long", x, t->cut[i]), ir_o2("wsub", "unsigned_long", t->cut[i + 1], t->cut[i]))),
                   at, ir_o2("wadd", "unsigned_long", t->cut[i], ir_omp_mirror(t->cut[i + 1], x))));
  }
  return at != NULL ? ir_omp_u(at) : x;
}

/* The loops of t from level k on: first the ones over the tiles, then those over the iterations of a tile. */
static void ir_omp_tile_run(ir_omp_tiles *t, int k)
{
  int d = ir_depth, i = k < t->n ? k : k - t->n;
  char *end, *x, *at, *turn = NULL, *by = ir_dup("(const unsigned_long 1)");
  if (k == 2 * t->n && t->under != NULL) { ir_omp_tile_run(t->under, 0); return; }
  if (k == 2 * t->n) {
    ir_loop_push(t->l[t->n - 1].body);
    ir_stmt(t->l[t->n - 1].body, d);
    ir_loop_pop();
    ir_depth = d;
    return;
  }
  if (k < t->shared) { for (i = 0; i < t->shared; i++) ir_omp_tile_turn(t, i); ir_omp_tile_run(t, t->shared); return; }
  if (k == t->n && t->kind == IR_OMP_FUSE) {      /* the iteration of each loop that has so many */
    x = ir_omp_tile_no(t, 0);
    for (i = 0; i < t->nl; i++) {
      ir_val once = ir_temp(integer_type((an_integer_kind)ik_int));
      ir_emit(ir_fmt("(store int %s (const int 0))", once.s));
      ir_line(d, "(loop");           /* once: a `continue` of the body goes on with the next loop's */
      ir_line(d + 1, "(body");
      ir_depth = d + 2;
      ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(eq int %s (const int 0))", ir_let("int", ir_fmt("(load int %s)", once.s))))));
      ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", x, t->l[i].n))));
      ir_emit(ir_fmt("(store int %s (const int 1))", once.s));
      ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(t->l[i].t), ir_omp_loop_at(&t->l[i]), ir_omp_at(&t->l[i], x)));
      ir_loop_push(t->l[i].body);
      ir_stmt(t->l[i].body, d + 2);
      ir_loop_pop();
      ir_close(1);
      ir_line(d + 1, "(step)");
      ir_close(1);
      ir_depth = d;
    }
    return;
  }
  if (k == t->n && t->kind >= IR_OMP_REVERSE) {
    for (i = 0; i < t->n; i++) {
      ir_omp_loop *l = &t->l[t->kind == IR_OMP_INTERCHANGE ? t->perm[i] : i];
      x = ir_omp_tile_no(t, i);
      if (t->kind == IR_OMP_REVERSE) x = ir_omp_mirror(l->n, x);
      if (t->kind == IR_OMP_SPLIT) x = ir_omp_split_at(t, x);
      ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(l->t), ir_omp_loop_at(l), ir_omp_at(l, x)));
    }
    ir_omp_tile_run(t, 2 * t->n);
    return;
  }
  if (k < t->n) {
    at = t->outer[i].slot;
    end = t->outer[i].n;
    ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long 0))", at));
  } else if (t->kind == IR_OMP_STRIPE) {      /* each size-th iteration, from the one that the loop outside is at */
    at = ir_temp(integer_type((an_integer_kind)ik_unsigned_long)).s;
    x = ir_omp_tile_no(t, i);
    ir_emit(ir_fmt("(store unsigned_long %s %s)", at, x));
    end = t->l[i].n;
    by = t->size[i];
    if (t->back[1][i]) {      /* the first and the last one, together */
      char *left = ir_omp_mirror(end, x);
      turn = ir_o2("wadd", "unsigned_long", ir_o2("wadd", "unsigned_long", x, x), ir_o2("wsub", "unsigned_long", left, ir_o2("crem", "unsigned_long", left, by)));
    }
  } else {
    char *b = ir_o2("wmul", "unsigned_long", ir_omp_tile_no(t, i), t->size[i]), *left = ir_o2("wsub", "unsigned_long", t->l[i].n, b);
    ir_val e = ir_temp(integer_type((an_integer_kind)ik_unsigned_long));
    at = ir_temp(integer_type((an_integer_kind)ik_unsigned_long)).s;
    ir_emit(ir_fmt("(store unsigned_long %s %s)", at, b));
    ir_emit(ir_fmt("(store unsigned_long %s %s)", e.s, t->l[i].n));
    ir_emit(ir_fmt("(if %s (then (store unsigned_long %s %s)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", t->size[i], left)), e.s, ir_o2("wadd", "unsigned_long", b, t->size[i])));
    end = ir_omp_u(e.s);
    if (t->back[1][i]) turn = ir_o2("wsub", "unsigned_long", ir_o2("wadd", "unsigned_long", b, end), "(const unsigned_long 1)");
  }
  ir_line(d, "(loop");
  ir_line(d + 1, "(body");
  ir_depth = d + 2;
  x = ir_omp_u(at);
  ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", x, end))));
  if (turn != NULL) x = ir_o2("wsub", "unsigned_long", turn, x);
  if (k >= t->n) ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(t->l[i].t), ir_omp_loop_at(&t->l[i]), ir_omp_at(&t->l[i], x)));
  else ir_omp_tile_turn(t, i);
  ir_omp_tile_run(t, k + 1);
  ir_close(1);
  ir_line(d + 1, "(step");
  ir_depth = d + 2;
  ir_emit(ir_fmt("(store unsigned_long %s %s)", at, ir_o2("wadd", "unsigned_long", ir_omp_u(at), by)));
  ir_close(2);
  ir_depth = d;
}

/* linear(LIST: STEP) of a loop whose iterations are shared out: the copies, and their values before the loop */
#define IR_OMP_LINEARS 32
typedef struct ir_omp_lin { ir_omp_copy *c; char *start, *step; } ir_omp_lin;
static ir_omp_lin ir_omp_lins[IR_OMP_LINEARS];
static int ir_omp_nlin;

static void ir_omp_lin_set(const char *k)
{
  int i;
  for (i = 0; i < ir_omp_nlin; i++) {
    ir_omp_lin *x = &ir_omp_lins[i];
    a_type_ptr t = x->c->t;
    char *by = ir_o2("wmul", "long", ir_cv("long", k), x->step);
    ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(t), x->c->copy, ir_is_pointer(t) ? ir_ptr_add(x->start, by, t, skip_typerefs(t)->variant.pointer.type).s
                                                                                   : ir_cv(ir_valtext(t), ir_o2("wadd", "long", ir_cv("long", x->start), by))));
  }
}

typedef struct ir_omp_scanning ir_omp_scanning;
static ir_omp_scanning *ir_omp_scan_now;
static void ir_omp_scan_step(const char *from, int after);
/* The iterations from..to of a nest with other statements between its loops, as loops in each other: what is between them is done once for
   each iteration of the loop outside, and again where another thread or chunk goes on with that iteration. */
typedef struct ir_omp_walk { ir_omp_loop *l; int nl, k; const char *from, *to; char *in[IR_OMP_COLLAPSE], *count; } ir_omp_walk;
static ir_omp_walk ir_omp_walking;
static a_statement_ptr ir_omp_walk_at;       /* the loop in the body of the one that is being printed; NULL: none */
static void ir_omp_skewed(ir_omp_loop *l, int nl, int k, const char *cnt, const char *from, const char *to);
static void ir_omp_walk_body(ir_omp_walk *w, ir_omp_loop *l)
{
  ir_omp_copy *cond = ir_omp_cond_now, *cond_mark = ir_omp_cond_mark;
  int last = w->k == w->nl - 1, lins = ir_omp_nlin;
  if (last) {
    ir_omp_nlin = 0;
    ir_omp_cond_now = ir_omp_cond_mark = NULL;
  } else {
    ir_omp_walking = *w;
    ir_omp_walking.k++;
    ir_omp_walk_at = w->l[w->k + 1].s;
  }
  ir_loop_push(l->body);
  ir_stmt(l->body, ir_depth);
  ir_loop_pop();
  if (last) {
    ir_omp_nlin = lins;
    ir_omp_cond_now = cond;
    ir_omp_cond_mark = cond_mark;
  } else if (ir_omp_walk_at != NULL) {
    ir_omp_walk_at = NULL;
    ir_omp_refuse(l->o, "`collapse` of loops that are not directly inside each other");
  }
}

/* The same when bounds depend on the variables of loops outside: count is the number of iterations before this one, and an iteration of an
   outer loop is left out when none of its own are in from..to (or it has none). */
static void ir_omp_walk_skewed(void)
{
  ir_omp_walk w = ir_omp_walking;
  ir_omp_loop q = w.l[w.k];
  a_type_ptr ul = integer_type((an_integer_kind)ik_unsigned_long);
  int d = ir_depth, last = w.k == w.nl - 1;
  char *at, *x, *base, *sub = NULL, *all, *now;
  ir_omp_walk_at = NULL;
  if (w.k > 0 && !ir_omp_canon(q.o, q.s, &q)) return;
  at = ir_temp(ul).s;
  ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long 0))", at));
  base = ir_omp_u(w.count);
  if (last) {
    char *f = ir_omp_u(w.from);
    ir_emit(ir_fmt("(store unsigned_long %s %s)", w.count, ir_o2("wadd", "unsigned_long", base, q.n)));
    ir_emit(ir_fmt("(if %s (then (store unsigned_long %s %s)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", base, f)), at, ir_o2("wsub", "unsigned_long", f, base)));
  }
  ir_line(d, "(loop");
  ir_line(d + 1, "(body");
  ir_depth = d + 2;
  x = ir_omp_u(at);
  ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", x, q.n))));
  now = last ? ir_o2("wadd", "unsigned_long", base, x) : ir_omp_u(w.count);
  ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", now, ir_omp_u(w.to)))));
  ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(q.t), ir_omp_loop_at(&q), ir_omp_at(&q, x)));
  if (last) {
    if (ir_omp_nlin > 0) ir_omp_lin_set(now);
    ir_omp_walk_body(&w, &q);
  } else {
    sub = ir_temp(ul).s;
    ir_emit(ir_fmt("(store unsigned_long %s %s)", sub, now));
    ir_omp_skewed(w.l, w.nl, w.k + 1, sub, NULL, NULL);
    all = ir_omp_u(sub);
    ir_line(ir_depth, ir_fmt("(if %s", ir_let("bool", ir_fmt("(and bool %s %s)", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", ir_omp_u(w.from), all)),
                                                              ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", now, all))))));
    ir_line(d + 3, "(then");
    ir_depth = d + 4;
    ir_omp_walk_body(&w, &q);
    ir_close(1);
    ir_line(d + 3, ir_fmt("(else (store unsigned_long %s %s)))", w.count, all));
  }
  ir_depth = d + 2;
  ir_close(1);
  ir_line(d + 1, "(step");
  ir_depth = d + 2;
  if (last && ir_omp_cond_any(ir_omp_cond_now, ir_omp_cond_mark)) ir_omp_cond_step(ir_omp_cond_now, ir_omp_cond_mark, ir_o2("wadd", "unsigned_long", base, ir_omp_u(at)));
  ir_emit(ir_fmt("(store unsigned_long %s %s)", at, ir_o2("wadd", "unsigned_long", ir_omp_u(at), "(const unsigned_long 1)")));
  ir_close(2);
  ir_depth = d;
}

static void ir_omp_walk_loop(void)
{
  ir_omp_walk w = ir_omp_walking;
  ir_omp_loop *l = &w.l[w.k];
  ir_omp_copy *cond = ir_omp_cond_now, *cond_mark = ir_omp_cond_mark;
  int d = ir_depth, last = w.k == w.nl - 1;
  char *at = ir_temp(integer_type((an_integer_kind)ik_unsigned_long)).s, *x = ir_omp_u(w.from), *now;
  if (w.count != NULL) { ir_omp_walk_skewed(); return; }
  ir_omp_walk_at = NULL;
  if (!last) x = ir_o2("cdiv", "unsigned_long", x, w.in[w.k]);
  if (w.k > 0) x = ir_o2("crem", "unsigned_long", x, l->n);
  ir_emit(ir_fmt("(store unsigned_long %s %s)", at, x));
  ir_line(d, "(loop");
  ir_line(d + 1, "(body");
  ir_depth = d + 2;
  x = ir_omp_u(at);
  now = ir_omp_u(w.from);
  ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", x, l->n))));
  ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", now, ir_omp_u(w.to)))));
  ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(l->t), ir_omp_loop_at(l), ir_omp_at(l, x)));
  if (last && ir_omp_nlin > 0) ir_omp_lin_set(now);
  ir_omp_walk_body(&w, l);
  ir_depth = d + 2;
  ir_close(1);
  ir_line(d + 1, "(step");
  ir_depth = d + 2;
  if (last) {
    if (ir_omp_cond_any(cond, cond_mark)) ir_omp_cond_step(cond, cond_mark, ir_omp_u(w.from));
    ir_emit(ir_fmt("(store unsigned_long %s %s)", w.from, ir_o2("wadd", "unsigned_long", ir_omp_u(w.from), "(const unsigned_long 1)")));
  }
  ir_emit(ir_fmt("(store unsigned_long %s %s)", at, ir_o2("wadd", "unsigned_long", ir_omp_u(at), "(const unsigned_long 1)")));
  ir_close(2);
  ir_depth = d;
}
static void ir_omp_walk_start(ir_omp_loop *l, int nl, const char *from, const char *to)
{
  ir_omp_walk was = ir_omp_walking;
  char *n = NULL;
  int k;
  ir_omp_walking.count = NULL;
  if (l[0].skew) {
    ir_omp_walking.count = ir_temp(integer_type((an_integer_kind)ik_unsigned_long)).s;
    ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long 0))", ir_omp_walking.count));
  }
  for (k = nl - 1; k >= 0 && !l[0].skew; k--) {
    ir_omp_walking.in[k] = n;
    if (k > 0) n = n != NULL ? ir_o2("wmul", "unsigned_long", n, l[k].n) : l[k].n;
  }
  ir_omp_walking.l = l;
  ir_omp_walking.nl = nl;
  ir_omp_walking.k = 0;
  ir_omp_walking.from = from;
  ir_omp_walking.to = to;
  ir_omp_walk_loop();
  ir_omp_walking = was;
}

/* Loops l[k] ... whose inner bounds depend on the outer variables: the bounds are computed again in each iteration of the loops around.
   cnt: how many iterations came before. from NULL: count them; else run those from `from` up to `to` (the innermost loop goes directly to
   its first one, the others step through what comes before). */
static void ir_omp_skewed(ir_omp_loop *l, int nl, int k, const char *cnt, const char *from, const char *to)
{
  a_type_ptr ul = integer_type((an_integer_kind)ik_unsigned_long);
  int d = ir_depth, i, lins;
  ir_omp_loop q = l[k];
  ir_omp_copy *cond = ir_omp_cond_now, *cond_mark = ir_omp_cond_mark;
  ir_val at;
  char *x, *base = NULL;
  if (k > 0) {
    for (i = 0; i < l[k].npre; i++) ir_stmt(l[k].pre[i], d);
    ir_depth = d;
    if (!ir_omp_canon(l[k].o, l[k].s, &q)) return;
  }
  if (k == nl - 1) {
    base = ir_omp_u(cnt);
    ir_emit(ir_fmt("(store unsigned_long %s %s)", cnt, ir_o2("wadd", "unsigned_long", base, q.n)));
    if (from == NULL) return;
  }
  at = ir_temp(ul);
  ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long 0))", at.s));
  if (base != NULL) {
    char *f = ir_omp_u(from);
    ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", base, f))));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    ir_emit(ir_fmt("(store unsigned_long %s %s)", at.s, ir_o2("wsub", "unsigned_long", f, base)));
    ir_close(2);
    ir_depth = d;
  }
  ir_line(d, "(loop");
  ir_line(d + 1, "(body");
  ir_depth = d + 2;
  x = ir_omp_u(at.s);
  ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", x, q.n))));
  if (from != NULL) {
    char *now = base != NULL ? ir_o2("wadd", "unsigned_long", base, x) : ir_omp_u(cnt);
    ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", now, ir_omp_u(to)))));
    if (base != NULL && ir_omp_nlin > 0) ir_omp_lin_set(now);
  }
  ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(q.t), ir_omp_loop_at(&q), ir_omp_at(&q, x)));
  if (base == NULL) ir_omp_skewed(l, nl, k + 1, cnt, from, to);
  else {
    lins = ir_omp_nlin;
    ir_omp_nlin = 0;
    ir_omp_cond_now = ir_omp_cond_mark = NULL;
    ir_loop_push(q.body);
    ir_stmt(q.body, d + 2);
    ir_loop_pop();
    ir_omp_nlin = lins;
    ir_omp_cond_now = cond;
    ir_omp_cond_mark = cond_mark;
  }
  ir_close(1);
  ir_line(d + 1, "(step");
  ir_depth = d + 2;
  if (base != NULL && ir_omp_cond_any(cond, cond_mark)) ir_omp_cond_step(cond, cond_mark, ir_o2("wadd", "unsigned_long", base, ir_omp_u(at.s)));
  ir_emit(ir_fmt("(store unsigned_long %s %s)", at.s, ir_o2("wadd", "unsigned_long", ir_omp_u(at.s), "(const unsigned_long 1)")));
  ir_close(2);
  ir_depth = d;
}

static void ir_omp_run(ir_omp_loop *l, int nl, const char *from, const char *to)
{
  int d = ir_depth, i, lins;
  a_statement_ptr body = l[nl - 1].body;
  ir_omp_scanning *scan = ir_omp_scan_now;
  char *var0 = ir_omp_loop_at(&l[0]), *vt = ir_valtext(l[0].t), *e = NULL, *end = NULL, *k = NULL;
  ir_omp_copy *cond = ir_omp_cond_now, *cond_mark = ir_omp_cond_mark;
  int unit;
  if (l[0].between) {
    if (ir_omp_scan_now != NULL) { ir_omp_refuse(l[0].o, "`scan` in loops with something else between them"); return; }
    ir_omp_walk_start(l, nl, from, to);
    return;
  }
  if (l[0].skew) {
    ir_val c;
    if (ir_omp_scan_now != NULL) { ir_omp_refuse(l[0].o, "`scan` in loops whose bounds depend on each other"); return; }
    c = ir_temp(integer_type((an_integer_kind)ik_unsigned_long));
    ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long 0))", c.s));
    ir_omp_skewed(l, nl, 0, c.s, from, to);
    return;
  }
  unit = nl == 1 && l[0].unit && !ir_is_pointer(l[0].t) && ir_omp_scan_now == NULL && ir_omp_nlin == 0 && !ir_omp_cond_any(cond, cond_mark);
  if (nl == 1) ir_emit(ir_fmt("(store %s %s %s)", vt, var0, ir_omp_at(&l[0], ir_omp_u(from))));
  if (unit) end = ir_omp_at(&l[0], ir_omp_u(to));
  else e = ir_omp_u(to);
  ir_line(d, "(loop");
  ir_line(d + 1, "(body");
  ir_depth = d + 2;
  if (unit) {
    ir_val x = ir_load(ir_mk_addr(var0, l[0].t, 0));
    ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.%s %s %s %s)", ir_is_signed(l[0].t) ? "s" : "u", vt, x.s, end))));
  } else {
    k = ir_omp_u(from);
    ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", k, e))));
  }
  if (ir_omp_nlin > 0) ir_omp_lin_set(k);
  lins = ir_omp_nlin;
  ir_omp_nlin = 0;
  ir_omp_cond_now = ir_omp_cond_mark = NULL;
  for (i = nl - 1; nl > 1 && i >= 0; i--) {    /* the last loop's variable goes round fastest */
    char *q = i > 0 ? ir_o2("cdiv", "unsigned_long", k, l[i].n) : NULL;
    char *r = i > 0 ? ir_o2("wsub", "unsigned_long", k, ir_o2("wmul", "unsigned_long", q, l[i].n)) : k;
    ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(l[i].t), ir_omp_loop_at(&l[i]), ir_omp_at(&l[i], r)));
    k = q;
  }
  if (scan != NULL) ir_omp_scan_step(from, 0);
  ir_omp_scan_now = NULL;
  if (l[0].tiles != NULL) ir_omp_tile_run(l[0].tiles, 0);
  else {
    ir_loop_push(body);
    ir_stmt(body, d + 2);
    ir_loop_pop();
  }
  ir_omp_nlin = lins;
  ir_close(1);
  ir_line(d + 1, "(step");
  ir_depth = d + 2;
  if ((ir_omp_scan_now = scan) != NULL) ir_omp_scan_step(from, 1);
  ir_omp_cond_now = cond;
  ir_omp_cond_mark = cond_mark;
  if (ir_omp_cond_any(cond, cond_mark)) ir_omp_cond_step(cond, cond_mark, ir_omp_u(from));
  if (!unit) ir_emit(ir_fmt("(store unsigned_long %s %s)", from, ir_o2("wadd", "unsigned_long", ir_omp_u(from), "(const unsigned_long 1)")));
  if (nl == 1) {
    ir_val x = ir_load(ir_mk_addr(var0, l[0].t, 0));
    char *nx = ir_is_pointer(l[0].t) ? ir_ptr_add(x.s, l[0].step, l[0].t, skip_typerefs(l[0].t)->variant.pointer.type).s
               : ir_o2("wadd", vt, x.s, strncmp(l[0].step, "(const long ", 12) == 0 ? ir_fmt("(const %s %s", vt, l[0].step + 12) : ir_cv(vt, l[0].step));
    ir_emit(ir_fmt("(store %s %s %s)", vt, var0, nx));
  }
  ir_close(2);
  ir_depth = d;
}

/* ---- scan ---- */

/* The loop of a reduction(inscan, ...) shared out among threads runs twice: first the part of the body that adds to the variables, each
   iteration into an element of a buffer; then one thread makes the running totals; then the other part, which reads them. */
#define IR_OMP_SCANS 16
struct ir_omp_scanning {
  ir_omp_dir *o;
  int pass, inclusive, n;
  ir_omp_copy *c[IR_OMP_SCANS];
  char *buf[IR_OMP_SCANS];         /* slots with the buffers' addresses */
};      /* ir_omp_scan_now: the one that ir_omp_run is to do so */
static int ir_omp_scan_serial;               /* in a loop whose iterations run in order: the body does it as it is written */

static char *ir_omp_scan_at(ir_omp_scanning *q, int i, const char *k)
{
  char *pt = ir_omp_ptr(q->c[i]->t);
  char *b = ir_let("unsigned_long", ir_fmt("(load unsigned_long %s)", q->buf[i]));
  return ir_let(pt, ir_fmt("(i2p %s %s)", pt, ir_o2("wadd", "unsigned_long", b, ir_o2("wmul", "unsigned_long", k, ir_fmt("(const unsigned_long %llu)", ir_size_of(q->c[i]->t))))));
}

static void ir_omp_scan_set(ir_omp_scanning *q, int i, const char *fn, char *dst, char *src)
{
  if (q->c[i]->cls) ir_omp_class_op(q->o, fn, q->c[i]->item, dst, src);
  else ir_omp_assign(q->c[i]->t, dst, src);
}

/* What an iteration (its number is in from) does before its part of the body, or after it. */
static void ir_omp_scan_step(const char *from, int after)
{
  ir_omp_scanning *q = ir_omp_scan_now;
  int i;
  for (i = 0; i < q->n; i++) {
    ir_omp_copy *c = q->c[i];
    if (q->pass == 1 && !after) {
      if (c->cls) ir_omp_class_op(q->o, "dtor", c->item, c->copy, NULL);
      ir_omp_reduce(q->o, c, 0);
    } else if (q->pass == 1) ir_omp_scan_set(q, i, "copy", ir_omp_scan_at(q, i, ir_omp_u(from)), c->copy);
    else if (!after) ir_omp_scan_set(q, i, "asgn", c->copy, ir_omp_scan_at(q, i, ir_omp_u(from)));
    else if (c->cls) ir_omp_class_op(q->o, "dtor", c->item, ir_omp_scan_at(q, i, ir_omp_u(from)), NULL);
  }
}

/* The statement of the loop's body that `omp scan` is on, prev: the one before; or NULL. */
static a_statement_ptr ir_omp_scan_point(a_statement_ptr body, a_statement_ptr *prev, int *inclusive);

/* The nl loops of a nest that starts at s, computed here; an inner loop's variable gets its private copy. */
static int ir_omp_nest(ir_omp_dir *o, a_statement_ptr s, ir_omp_loop *l, int nl, const char *clause)
{
  int i, k, j, skew = 0;
  if (s == NULL || s->kind != stmk_for) { ir_omp_refuse(o, "no `for` loop of a supported form follows"); return 0; }
  l[0].npre = l[0].between = 0;
  for (i = 0; i < nl && !o->bad; i++) {
    for (k = 0; k < i; k++) {
      an_expr_node_ptr init = s->variant.for_loop.extra_info != NULL && s->variant.for_loop.extra_info->initialization != NULL ? s->variant.for_loop.extra_info->initialization->expr : NULL;
      int on = ir_omp_expr_names(s->expr, l[k].var) || ir_omp_expr_names(init, l[k].var);
      for (j = 0; j < l[i].npre; j++) on |= ir_omp_named_before(l[i].pre[j], l[i].pre[j]->next, l[k].var);
      skew |= on;
    }
    if (!ir_omp_canon(o, s, &l[i])) break;
    l[i].o = o;
    l[i].s = s;
    l[i].skew = 0;
    if (i + 1 < nl) {
      a_statement_ptr in;
      in = ir_omp_inner(o, l[i].body, &l[i + 1]);
      if (in == NULL) ir_omp_refuse(o, ir_fmt("`%s` of loops that are not directly inside each other", clause));
      else if (l[i + 1].between && strcmp(clause, "collapse") != 0) ir_omp_refuse(o, ir_fmt("`%s` of loops with something else between them", clause));
      else l[0].between |= l[i + 1].between;
      s = in;
    }
  }
  if (skew && !o->bad) {
    ir_omp_copy *c;
    if (strcmp(clause, "collapse") != 0) { ir_omp_refuse(o, ir_fmt("`%s` of loops whose bounds depend on each other", clause)); return 0; }
    l[0].skew = 1;
    for (c = ir_omp_copies; c != NULL && !(c->var == l[0].var && c->level == ir_omp_level); c = c->prev) ;
    if (c == NULL) (void)ir_omp_privatize(o, l[0].var, IR_OMP_PRIVATE);      /* the iterations are counted with it */
  }
  return !o->bad;
}

static int ir_omp_count(ir_omp_dir *o, const char *clause)
{
  ir_omp_clause *cl = ir_omp_find(o, clause);
  int n;
  if (cl == NULL || cl->a == cl->b) return cl == NULL ? 1 : 0;
  n = cl->b == cl->a + 1 ? atoi(o->tok[cl->a]) : 0;
  {
    an_expr_node_ptr e = ir_omp_hid_expr(ir_omp_text(o, "E:", cl->a, cl->b));
    long long v;
    while (e != NULL && e->kind == enk_operation && e->variant.operation.kind == (an_expr_operator_kind)eok_cast) e = ir_operand(e, 0);
    if (e != NULL && ir_osz_const(e, &v)) n = (int)v;
  }
  if (n < 1 || n > IR_OMP_COLLAPSE) { ir_omp_refuse(o, ir_fmt("`%s` with this argument", clause)); return 1; }
  return n;
}

static void ir_omp_skewed(ir_omp_loop *l, int nl, int k, const char *cnt, const char *from, const char *to);

/* The variable's value after the loops, in the thread that ran the last iteration. With bounds that depend on each other: a step after it. */
static char *ir_omp_after_loop(ir_omp_loop *first, ir_omp_loop *l, ir_omp_copy *c)
{
  char *x;
  if (!first->skew) return ir_omp_at(l, l->n);
  x = ir_load(ir_mk_addr(c->copy, l->t, 0)).s;
  if (ir_is_pointer(l->t)) return ir_ptr_add(x, l->step, l->t, skip_typerefs(l->t)->variant.pointer.type).s;
  return ir_cv(ir_valtext(l->t), ir_o2("wadd", "long", ir_cv("long", x), l->step));
}

static char *ir_omp_total(ir_omp_loop *l, int nl)
{
  char *n = l[0].n;
  int i;
  if (l[0].skew) {
    ir_val c = ir_temp(integer_type((an_integer_kind)ik_unsigned_long));
    ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long 0))", c.s));
    ir_omp_skewed(l, nl, 0, c.s, NULL, NULL);
    return ir_omp_u(c.s);
  }
  for (i = 1; i < nl; i++) n = ir_o2("wmul", "unsigned_long", n, l[i].n);
  return n;
}

/* An object of n longs in the function's frame. */
static char *ir_omp_longs(const char *name, int n)
{
  char *a = (char *)ir_tab_add(&ir_slots, NULL, name, "$");
  ir_buf_begin(&ir_slot_buf);
  fprintf(nf_out, "\n  (slot %s (array %d long) %d 8)", a + 1, n, 8 * n);
  ir_buf_end(&ir_slot_buf);
  return a;
}

static char *ir_omp_long_at(const char *a, int i) { return i == 0 ? ir_dup(a) : ir_let("(ptr long)", ir_fmt("(offset %s %d)", a, 8 * i)); }

/* The part of a combined distribute that the parallel loop inside shares out: the addresses of its bounds, or NULL. */
static const char *ir_omp_part_from, *ir_omp_part_to;

typedef struct ir_omp_share {
  ir_omp_loop *l;
  int nl;
  const char *from, *to, *base;    /* base: what the numbers of the iterations start at, or NULL */
  ir_omp_dir *o;                   /* of the parallel loop inside a distribute */
  a_statement_ptr s;
  a_pragma_ptr *p;                 /* the n directives between them */
  int n;
} ir_omp_share;

static void ir_omp_run_share(ir_omp_share *h)
{
  if (h->base != NULL) {
    ir_emit(ir_fmt("(store unsigned_long %s %s)", h->from, ir_o2("wadd", "unsigned_long", ir_omp_u(h->from), h->base)));
    ir_emit(ir_fmt("(store unsigned_long %s %s)", h->to, ir_o2("wadd", "unsigned_long", ir_omp_u(h->to), h->base)));
  }
  ir_omp_run(h->l, h->nl, h->from, h->to);
}

/* The static share of member tid of nth of n iterations: run is called once, where from and to hold it. chunk: or NULL. */
static void ir_omp_static(const char *n, char *nth, char *tid, char *chunk, const char *from, const char *to, const char *lastf,
                          void (*run)(ir_omp_share *), ir_omp_share *h)
{
  int d = ir_depth;
  if (chunk == NULL) {               /* one block each: the first n % nth of them have one more */
    char *q = ir_o2("cdiv", "unsigned_long", n, nth), *r = ir_o2("crem", "unsigned_long", n, nth), *lt, *f, *some, *at_end;
    lt = ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", tid, r));
    ir_emit(ir_fmt("(store unsigned_long %s %s)", from, ir_o2("wadd", "unsigned_long", ir_o2("wmul", "unsigned_long", q, tid), r)));
    ir_emit(ir_fmt("(store unsigned_long %s %s)", to, q));
    ir_line(d, ir_fmt("(if %s", lt));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    f = ir_o2("wadd", "unsigned_long", q, "(const unsigned_long 1)");
    ir_emit(ir_fmt("(store unsigned_long %s %s)", from, ir_o2("wmul", "unsigned_long", f, tid)));
    ir_emit(ir_fmt("(store unsigned_long %s %s)", to, f));
    ir_close(2);
    ir_depth = d;
    f = ir_o2("wadd", "unsigned_long", ir_omp_u(from), ir_omp_u(to));
    ir_emit(ir_fmt("(store unsigned_long %s %s)", to, f));
    some = ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", ir_omp_u(from), f));
    at_end = ir_let("bool", ir_fmt("(eq unsigned_long %s %s)", f, n));
    ir_emit(ir_fmt("(store int %s %s)", lastf, ir_let("int", ir_fmt("(and int %s %s)", ir_cv("int", some), ir_cv("int", at_end)))));
    ir_line(d, ir_fmt("(if %s", some));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    run(h);
    ir_close(2);
  } else {
    ir_val at = ir_temp(integer_type((an_integer_kind)ik_unsigned_long));         /* the first iteration of the next chunk */
    char *c1 = ir_cv("unsigned_long", chunk), *a, *e, *lt;
    ir_emit(ir_fmt("(store unsigned_long %s %s)", at.s, ir_o2("wmul", "unsigned_long", tid, c1)));
    ir_line(d, "(loop");
    ir_line(d + 1, "(body");
    ir_depth = d + 2;
    a = ir_omp_u(at.s);
    ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", a, n))));
    e = ir_o2("wadd", "unsigned_long", a, c1);
    ir_emit(ir_fmt("(store unsigned_long %s %s)", from, a));
    ir_emit(ir_fmt("(store unsigned_long %s %s)", to, e));
    lt = ir_let("bool", ir_fmt("(le.u unsigned_long %s %s)", n, e));
    ir_emit(ir_fmt("(if %s (then (store unsigned_long %s %s) (store int %s (const int 1))))", lt, to, n, lastf));
    run(h);
    ir_close(1);
    ir_line(d + 1, "(step");
    ir_depth = d + 2;
    ir_emit(ir_fmt("(store unsigned_long %s %s)", at.s, ir_o2("wadd", "unsigned_long", ir_omp_u(at.s), ir_o2("wmul", "unsigned_long", nth, c1))));
    ir_close(2);
  }
  ir_depth = d;
}

/* dist_schedule(static[, CHUNK]) */
static char *ir_omp_dist_chunk(ir_omp_dir *o)
{
  ir_omp_clause *cl = ir_omp_find(o, "dist_schedule");
  if (cl == NULL) return NULL;
  if (cl->a >= cl->b || strcmp(o->tok[cl->a], "static") != 0) { ir_omp_refuse(o, "`dist_schedule` of this kind"); return NULL; }
  return cl->a + 2 < cl->b ? ir_omp_value(o, cl->a + 2, cl->b) : NULL;
}

/* The loops of an ordered(N) construct, for the `ordered depend(...)` directives in it. The first nl are collapsed: libgomp counts them
   as one, so that it has n - nl + 1 loops. */
typedef struct ir_omp_across { ir_omp_loop *l; int n, nl; char *vec; } ir_omp_across;
static ir_omp_across *ir_omp_doacross;

/* The number of the iteration that loop l is at (long). */
static char *ir_omp_iter(ir_omp_loop *l)
{
  ir_val x = ir_load(ir_var_addr(l->var, l->t, 0));
  int pt = ir_is_pointer(l->t);
  char *v = pt ? ir_let("long", ir_fmt("(p2i long %s)", x.s)) : ir_cv("long", x.s);
  char *b = pt ? ir_let("long", ir_fmt("(p2i long %s)", l->lb)) : ir_cv("long", l->lb);
  char *st = pt ? ir_o2("wmul", "long", l->step, ir_fmt("(const long %llu)", ir_omp_pointee_size(l->t))) : l->step;
  return ir_o2("cdiv", "long", ir_o2("wsub", "long", v, b), st);
}

/* The iterations at of x's loops, made those of libgomp's loops. */
static void ir_omp_across_join(ir_omp_across *x, char **at)
{
  int i;
  for (i = 1; i < x->nl; i++) at[0] = ir_o2("wadd", "long", ir_o2("wmul", "long", at[0], ir_cv("long", x->l[i].n)), at[i]);
  for (i = x->nl; i < x->n; i++) at[i - x->nl + 1] = at[i];
}

/* Is name what the loop l counts? step: NULL, or the step of the iterator name, whose iterations l numbers (nfcxx_omp_rewrite_loop). */
static int ir_omp_sink_names(ir_omp_loop *l, const char *name, char **step)
{
  const char *n = l->var->source_corresp.name;
  a_variable_ptr s;
  *step = NULL;
  if (n == NULL || strncmp(n, "__nfcxx_omp_i", 13) != 0 || n[13] == '\0' || n[14] != '_') return ir_omp_var(name) == l->var;
  if (strcmp(n + 15, name) != 0) return 0;
  if ((s = ir_omp_var(ir_fmt("__nfcxx_omp_s%c", n[13]))) != NULL) *step = ir_load(ir_var_addr(s, s->type, 0)).s;
  return 1;
}

/* ordered depend(source), ordered depend(sink: i - 1, j) */
static void ir_omp_order_point(ir_omp_dir *o)
{
  ir_omp_across *x = ir_omp_doacross;
  char *at[IR_OMP_COLLAPSE];
  int k, i, d = ir_depth;
  if (x == NULL) { ir_omp_refuse(o, "it is not in a loop with `ordered(n)` of the same function"); return; }
  for (k = 0; k < o->ncl && !o->bad; k++) {
    ir_omp_clause *c = &o->cl[k];
    int a = c->a;
    char *all = NULL, *args = ir_dup("");
    if (strcmp(c->name, "depend") != 0 && strcmp(c->name, "doacross") != 0) continue;
    if (a < c->b && strcmp(o->tok[a], "source") == 0) {
      for (i = 0; i < x->n; i++) at[i] = ir_omp_iter(&x->l[i]);
      ir_omp_across_join(x, at);
      for (i = 0; i <= x->n - x->nl; i++) ir_emit(ir_fmt("(store long %s %s)", ir_omp_long_at(x->vec, i), at[i]));
      ir_omp_call("GOMP_doacross_post", x->vec);
      continue;
    }
    if (a + 1 >= c->b || strcmp(o->tok[a], "sink") != 0 || strcmp(o->tok[a + 1], ":") != 0) { ir_omp_refuse(o, "`depend` of this kind"); return; }
    a += 2;
    if (a < c->b && strcmp(o->tok[a], "omp_cur_iteration") == 0) {      /* the iteration before this one, of all the loops */
      char *v;
      if (c->b != a + 3 || strcmp(o->tok[a + 1], "-") != 0 || strcmp(o->tok[a + 2], "1") != 0) { ir_omp_refuse(o, "a `sink` that is not `omp_cur_iteration - 1`"); return; }
      for (i = 0, v = NULL; i < x->n; i++) {
        char *y = ir_omp_iter(&x->l[i]);
        v = v == NULL ? y : ir_o2("wadd", "long", ir_o2("wmul", "long", v, ir_cv("long", x->l[i].n)), y);
      }
      all = ir_cv("int", ir_let("bool", ir_fmt("(lt.s long (const long 0) %s)", v)));
      v = ir_cv("unsigned_long", ir_o2("wsub", "long", v, "(const long 1)"));
      for (i = x->n - 1; i >= x->nl; i--) {      /* outside of the `if`: a loop that runs has no zero for its count */
        char *q = ir_o2("cdiv", "unsigned_long", v, x->l[i].n);
        at[i - x->nl + 1] = ir_cv("long", ir_o2("wsub", "unsigned_long", v, ir_o2("wmul", "unsigned_long", q, x->l[i].n)));
        v = q;
      }
      at[0] = ir_cv("long", v);
      a = c->b;
    } else for (i = 0; i < x->n && !o->bad; i++) {
      char *ok, *by;
      int e, depth = 0;
      if (a >= c->b || !ir_omp_sink_names(&x->l[i], o->tok[a], &by)) { ir_omp_refuse(o, "a `sink` that is not `VARIABLE` or `VARIABLE +- N` for each loop"); return; }
      at[i] = ir_omp_iter(&x->l[i]);
      ok = ir_dup("(const int 1)");
      for (e = ++a; e < c->b && (depth > 0 || strcmp(o->tok[e], ",") != 0); e++) depth += strcmp(o->tok[e], "(") == 0 ? 1 : strcmp(o->tok[e], ")") == 0 ? -1 : 0;
      if (e > a) {
        char *off;
        if (strcmp(o->tok[a], "+") != 0 && strcmp(o->tok[a], "-") != 0) { ir_omp_refuse(o, "a `sink` that is not `VARIABLE` or `VARIABLE +- N` for each loop"); return; }
        off = ir_omp_value(o, a, e);
        if (o->bad) return;
        if (by == NULL) by = x->l[i].step;
        /* no iteration has a value between two steps */
        ok = ir_cv("int", ir_let("bool", ir_fmt("(eq long %s (const long 0))", ir_o2("crem", "long", off, by))));
        at[i] = ir_o2("wadd", "long", at[i], ir_o2("cdiv", "long", off, by));
      }
      ok = ir_let("int", ir_fmt("(and int %s %s)", ok, ir_cv("int", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", ir_cv("unsigned_long", at[i]), x->l[i].n)))));
      all = all == NULL ? ok : ir_let("int", ir_fmt("(and int %s %s)", all, ok));
      a = e + 1;
      if (i + 1 == x->n) ir_omp_across_join(x, at);
    }
    if (o->bad) return;
    if (a < c->b) { ir_omp_refuse(o, "a `sink` with more items than `ordered(n)` has loops"); return; }
    for (i = 0; i <= x->n - x->nl; i++) args = ir_fmt("%s %s", args, at[i]);
    ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(ne int %s (const int 0))", all))));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    ir_emit(ir_fmt("(eval (call void &\"GOMP_doacross_wait\" (variadic 1)%s))", args));
    ir_close(2);
    ir_depth = d;
  }
}

/* The iterations of a loop with reduction(inscan, ...), on the static schedule: see ir_omp_scanning. mark: the copies of the construct. */
static void ir_omp_scan_for(ir_omp_dir *o, ir_omp_loop *l, int nl, char *n, char *chunk, ir_val from, ir_val to, ir_val lastf, ir_omp_copy *mark, const char *conds, int *again)
{
  ir_omp_scanning q;
  ir_omp_share h;
  ir_omp_copy *c;
  a_statement_ptr body = l[nl - 1].body, prev, at, first;
  a_variable_ptr v;
  char *nth = ir_cv("unsigned_long", ir_let("int", "(call int &\"omp_get_num_threads\")"));
  char *tid = ir_cv("unsigned_long", ir_let("int", "(call int &\"omp_get_thread_num\")"));
  int i, d = ir_depth;
  memset(&q, 0, sizeof q);
  q.o = o;
  at = ir_omp_scan_point(body, &prev, &q.inclusive);
  if (at == NULL) { ir_omp_refuse(o, "`reduction(inscan, ...)` without an `omp scan` directly in the loop's body"); return; }
  for (v = body->variant.block.extra_info != NULL && body->variant.block.extra_info->assoc_scope != NULL ? body->variant.block.extra_info->assoc_scope->nonstatic_variables : NULL; v != NULL; v = v->next)
    if (v->source_corresp.name != NULL && ir_omp_copied_by_code(ir_omp_elem(v->type))) { ir_omp_refuse(o, ir_fmt("an object of a class (`%s`) in the block that `omp scan` divides", v->source_corresp.name)); return; }
  for (c = ir_omp_copies; c != mark; c = c->prev) {
    if (!(c->what & IR_OMP_REDUCE)) continue;
    if (c->count != NULL) { ir_omp_refuse(o, "an array section in `reduction(inscan, ...)`"); return; }
    if (q.n == IR_OMP_SCANS) { ir_omp_refuse(o, "too many items in `reduction(inscan, ...)`"); return; }
    c->what &= ~IR_OMP_REDUCE;
    q.c[q.n] = c;
    q.buf[q.n++] = ir_temp(integer_type((an_integer_kind)ik_unsigned_long)).s;
  }
  for (i = 0; i < q.n; i++) {      /* one thread makes the buffer, the others get its address */
    char *p;
    ir_emit(ir_fmt("(store unsigned_long %s %s)", q.buf[i], ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", ir_let("(ptr void)", "(call (ptr void) &\"GOMP_single_copy_start\")")))));
    ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(eq unsigned_long %s (const unsigned_long 0))", ir_omp_u(q.buf[i])))));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    p = ir_let("(ptr void)", ir_fmt("(call (ptr void) &\"malloc\" %s)", ir_o2("wadd", "unsigned_long", ir_o2("wmul", "unsigned_long", n, ir_fmt("(const unsigned_long %llu)", ir_size_of(q.c[i]->t))), "(const unsigned_long 16)")));
    ir_emit(ir_fmt("(store unsigned_long %s %s)", q.buf[i], ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", p))));
    ir_omp_call("GOMP_single_copy_end", p);
    ir_close(2);
    ir_depth = d;
  }
  memset(&h, 0, sizeof h);
  h.l = l;
  h.nl = nl;
  h.from = from.s;
  h.to = to.s;
  first = body->variant.block.statements;
  for (q.pass = 1; q.pass <= 2; q.pass++) {
    if ((q.pass == 1) == q.inclusive) { if (prev != NULL) prev->next = NULL; else body->variant.block.statements = NULL; }      /* before the directive */
    else body->variant.block.statements = at;
    ir_omp_scan_now = &q;
    ir_omp_scan_serial++;
    ir_emit(ir_fmt("(store int %s (const int 0))", lastf.s));
    ir_omp_static(n, nth, tid, chunk, from.s, to.s, lastf.s, ir_omp_run_share, &h);
    ir_omp_scan_serial--;
    ir_omp_scan_now = NULL;
    body->variant.block.statements = first;
    if (prev != NULL) prev->next = at;
    if (q.pass == 1) ir_omp_cond_merge(o, mark, conds, 0);      /* the second pass writes what is after the first in an iteration when inclusive */
    *again = q.inclusive;
    ir_omp_call("GOMP_barrier", "");
    if (q.pass == 2) break;
    ir_line(d, ir_fmt("(if %s", ir_let("bool", "(call bool &\"GOMP_single_start\")")));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    for (i = 0; i < q.n; i++) {
      int e = ir_depth;
      char *k;
      ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long 0))", from.s));
      ir_line(e, "(loop");
      ir_line(e + 1, "(body");
      ir_depth = e + 2;
      k = ir_omp_u(from.s);
      ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", k, n))));
      c = q.c[i];
      k = ir_omp_scan_at(&q, i, k);
      if (q.inclusive) {
        char *mine = c->copy;
        c->copy = k;
        ir_omp_reduce(o, c, 1);
        c->copy = mine;
        ir_omp_scan_set(&q, i, "asgn", k, c->orig);
      } else {
        ir_omp_scan_set(&q, i, "asgn", c->copy, k);
        ir_omp_scan_set(&q, i, "asgn", k, c->orig);
        ir_omp_reduce(o, c, 1);
      }
      ir_close(1);
      ir_line(e + 1, "(step");
      ir_depth = e + 2;
      ir_emit(ir_fmt("(store unsigned_long %s %s)", from.s, ir_o2("wadd", "unsigned_long", ir_omp_u(from.s), "(const unsigned_long 1)")));
      ir_close(2);
      ir_depth = e;
    }
    ir_close(2);
    ir_depth = d;
    ir_omp_call("GOMP_barrier", "");
  }
  ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(eq unsigned_long %s (const unsigned_long 0))", tid))));
  ir_line(d + 1, "(then");
  ir_depth = d + 2;
  for (i = 0; i < q.n; i++) ir_omp_call("free", ir_let("(ptr void)", ir_fmt("(i2p (ptr void) %s)", ir_omp_u(q.buf[i]))));
  ir_close(2);
  ir_depth = d;
}

static void ir_omp_plain(a_statement_ptr s, a_pragma_ptr *p, int n, int d);

/* The directive between a loop directive and its loop. */
static a_pragma_ptr *ir_omp_under;
static int ir_omp_nunder;

/* The greater one of two numbers of iterations, or the other */
static char *ir_omp_pick(int greater, char *a, char *b)
{
  char *t = ir_temp(integer_type((an_integer_kind)ik_unsigned_long)).s;
  ir_emit(ir_fmt("(store unsigned_long %s %s)", t, a));
  ir_emit(ir_fmt("(if %s (then (store unsigned_long %s %s)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", greater ? a : b, greater ? b : a)), t, b));
  return ir_omp_u(t);
}

/* o: a loop of n iterations that x makes */
static void ir_omp_made(ir_omp_loop *o, ir_omp_tiles *x, char *n)
{
  o->t = integer_type((an_integer_kind)ik_unsigned_long);
  o->lb = ir_dup("(const long 0)");
  o->step = ir_dup("(const long 1)");
  o->n = n;
  o->body = x->l[x->nl - 1].body;
  o->slot = ir_temp(o->t).s;
  o->tiles = x;
}

/* The numbers of a clause, 1 or more each; how many, or 0 when it has something else. */
static int ir_omp_numbers(ir_omp_dir *t, ir_omp_clause *c, long *v, int max)
{
  int a, n = 0;
  for (a = c->a; a < c->b; a += 2) {
    if (n == max || !ir_omp_is_digit((unsigned char)t->tok[a][0]) || (v[n++] = strtol(t->tok[a], NULL, 0)) < 1 || (a + 1 < c->b && strcmp(t->tok[a + 1], ",") != 0)) return 0;
  }
  return n;
}
static int ir_omp_permutation(ir_omp_dir *t, ir_omp_clause *c, ir_omp_tiles *x)
{
  long v[IR_OMP_COLLAPSE];
  int i, k, n = ir_omp_numbers(t, c, v, IR_OMP_COLLAPSE);
  for (i = 0; i < n; i++) {
    for (k = 0; k < i && v[k] != v[i]; k++) ;
    if (k < i || v[i] > n) n = 0;
  }
  if (n < 2) { ir_omp_refuse(t, "`permutation` that is not a list of the numbers of the loops"); return 0; }
  x->n = n;
  for (i = 0; i < n; i++) x->perm[i] = (int)v[i] - 1;
  return 1;
}

/* fuse: the loops of the block s, one after the other in it, as one loop. */
static int ir_omp_fuse_alone;       /* no directive takes the loop */
static int ir_omp_fuse(ir_omp_dir *t, a_statement_ptr s, int n, ir_omp_tiles *x)
{
  a_statement_ptr q, in;
  int d = ir_depth;
  char *most = NULL;
  ir_omp_clause *c = ir_omp_find(t, "looprange");
  long range[2] = { 1, 0 };
  int at = 0;
  ir_omp_only(t, "|looprange|apply|");
  if (!t->bad && c != NULL && ir_omp_numbers(t, c, range, 2) != 2) ir_omp_refuse(t, "`looprange` that is not two numbers");
  if (t->bad) return 0;
  if (n > 0 || s == NULL || s->kind != stmk_block) { ir_omp_refuse(t, "no block of loops follows"); return 0; }
  (void)ir_omp_enter(s->variant.block.extra_info != NULL ? s->variant.block.extra_info->assoc_scope : NULL);
  for (q = s->variant.block.statements; q != NULL; q = q->next) {
    if (q->kind == stmk_empty || q->kind == stmk_decl || q->kind == stmk_label) continue;
    if (c != NULL && (++at < range[0] || at >= range[0] + range[1])) {
      if (!ir_omp_fuse_alone) { ir_omp_refuse(t, "`looprange` that leaves loops, after another directive"); return 0; }
      if (ir_omp_loops_in(q) != 1) { ir_omp_refuse(t, "something else than loops in its block"); return 0; }
      if (at >= range[0]) { x->rest = q; break; }
      ir_stmt(q, d);
      ir_depth = d;
      continue;
    }
    if (x->nl == IR_OMP_COLLAPSE) { ir_omp_refuse(t, "too many loops"); return 0; }
    in = q->has_associated_pragma ? NULL : ir_omp_inner(t, q, &x->l[x->nl]);
    if (in == NULL || x->l[x->nl].between) { ir_omp_refuse(t, "something else than loops in its block"); return 0; }
    if (!ir_omp_canon(t, in, &x->l[x->nl])) return 0;
    x->l[x->nl].o = t;
    x->l[x->nl].s = in;
    most = most == NULL ? x->l[x->nl].n
         : ir_omp_pick(1, most, x->l[x->nl].n);
    x->nl++;
  }
  if (x->nl == 0 || (c != NULL && x->nl != range[1])) { ir_omp_refuse(t, x->nl == 0 ? "no loops in its block" : "`looprange` of more loops than there are"); return 0; }
  x->n = 1;
  ir_omp_made(&x->outer[0], x, most);
  return 1;
}

/* apply([LOOP[(NUMBERS)]:] DIRECTIVES): the directives for the loops that t makes. For each of them, use(t, x, inner, i, directive). */
typedef int ir_omp_apply_use(ir_omp_dir *t, ir_omp_tiles *x, int inner, int i, ir_omp_dir *d);
static int ir_omp_applies(ir_omp_dir *t, ir_omp_tiles *x, ir_omp_apply_use *use)
{
  static const char *const names[][2] = { { "grid", "intratile" }, { "offsets", "grid" }, { "reversed", NULL }, { "interchanged", NULL }, { "fused", NULL }, { "split", NULL } };
  int q, kind = ir_omp_reorder(t->name), unroll = strcmp(t->name, "unroll") == 0, some = 0;
  for (q = 0; q < t->ncl && !t->bad; q++) {
    ir_omp_clause *c = &t->cl[q], nums;
    int a = c->a, e, depth = 0, inner = 0, i, n = 0;
    long at[IR_OMP_COLLAPSE];
    if (strcmp(c->name, "apply") != 0) continue;
    for (e = a; e < c->b && (depth > 0 || strcmp(t->tok[e], ":") != 0); e++) depth += strcmp(t->tok[e], "(") == 0 ? 1 : strcmp(t->tok[e], ")") == 0 ? -1 : 0;
    if (e < c->b) {
      if (unroll ? strcmp(t->tok[a], "unrolled") == 0 : strcmp(t->tok[a], names[kind][0]) == 0) inner = 0;
      else if (!unroll && names[kind][1] != NULL && strcmp(t->tok[a], names[kind][1]) == 0) inner = 1;
      else { ir_omp_refuse(t, ir_fmt("`apply` to `%s`, which is no loop that it makes", t->tok[a])); return 0; }
      if (a + 1 < e) {
        nums = *c;
        nums.a = a + 2;
        nums.b = e - 1;
        if (strcmp(t->tok[a + 1], "(") != 0 || (n = ir_omp_numbers(t, &nums, at, IR_OMP_COLLAPSE)) == 0) { ir_omp_refuse(t, "the numbers of the loops in `apply`"); return 0; }
      }
      a = e + 1;
    } else if (!unroll && names[kind][1] != NULL) { ir_omp_refuse(t, "`apply` without the name of a loop"); return 0; }
    if (a >= c->b) { ir_omp_refuse(t, "`apply` without a directive"); return 0; }
    for (i = 0; a < c->b && !t->bad; a = e + 1, i++) {
      char *text = ir_dup("omp");
      ir_omp_dir *d;
      if (i == IR_OMP_COLLAPSE || (n > 0 && i == n)) { ir_omp_refuse(t, "`apply` with more directives than loops"); return 0; }
      for (e = a, depth = 0; e < c->b && (depth > 0 || strcmp(t->tok[e], ",") != 0); e++) {
        depth += strcmp(t->tok[e], "(") == 0 ? 1 : strcmp(t->tok[e], ")") == 0 ? -1 : 0;
        text = ir_fmt("%s %s", text, t->tok[e]);
      }
      d = ir_omp_parse(text, t->d);
      if (d->bad) { t->bad = 1; return 0; }
      some |= use(t, x, inner, n > 0 ? (int)at[i] - 1 : i, d);
      if (d->bad) t->bad = 1;
    }
  }
  return some;
}

/* What directive d does to one loop: 1: it runs backwards, 0: the order of the iterations is the same, -1: more than that. */
static int ir_omp_turns_n;
static int ir_omp_turns(ir_omp_dir *d);
static int ir_omp_turns_more(ir_omp_dir *t, ir_omp_tiles *x, int inner, int i, ir_omp_dir *d)
{
  int k = ir_omp_turns(d);
  (void)x;
  (void)inner;
  if (i != 0) ir_omp_refuse(t, "`apply` with more directives than loops");
  ir_omp_turns_n = k < 0 || ir_omp_turns_n < 0 ? -1 : ir_omp_turns_n ^ k;
  return 1;
}
static int ir_omp_turns(ir_omp_dir *d)
{
  int kind = ir_omp_reorder(d->name), k, was = ir_omp_turns_n;
  ir_omp_clause *c;
  if (strcmp(d->name, "nothing") == 0) { ir_omp_only(d, "|"); return 0; }
  if (kind < 0 || kind == IR_OMP_FUSE || kind == IR_OMP_SPLIT) { ir_omp_refuse(d, "this directive in `apply`"); return 0; }
  if (strcmp(d->name, "unroll") == 0) { ir_omp_only(d, "|full|partial|apply|"); return ir_omp_find(d, "apply") != NULL ? -1 : 0; }
  if (kind == IR_OMP_TILE && ir_omp_find(d, "apply") == NULL && (c = ir_omp_find(d, "sizes")) != NULL) {
    int depth = 0, a;
    for (a = c->a; a < c->b && (depth > 0 || strcmp(d->tok[a], ",") != 0); a++) depth += strcmp(d->tok[a], "(") == 0 ? 1 : strcmp(d->tok[a], ")") == 0 ? -1 : 0;
    ir_omp_only(d, "|sizes|");
    return a < c->b ? -1 : 0;
  }
  if (kind != IR_OMP_REVERSE) return -1;
  ir_omp_only(d, "|apply|");
  ir_omp_turns_n = 1;
  if (!d->bad) (void)ir_omp_applies(d, NULL, ir_omp_turns_more);
  k = ir_omp_turns_n;
  ir_omp_turns_n = was;
  return k;
}

/* The directive for the first of the outer loops that is more than a turn: it takes them as one written before t does. */
static ir_omp_dir *ir_omp_over;
static int ir_omp_apply_first(ir_omp_dir *t, ir_omp_tiles *x, int inner, int i, ir_omp_dir *d)
{
  (void)x;
  if (inner || i != 0 || ir_omp_reorder(t->name) == IR_OMP_SPLIT || ir_omp_turns(d) >= 0) return 0;
  if (ir_omp_over != NULL) ir_omp_refuse(t, "two directives in `apply` for the same loop");
  ir_omp_over = d;
  return 1;
}
static int ir_omp_apply_turn(ir_omp_dir *t, ir_omp_tiles *x, int inner, int i, ir_omp_dir *d)
{
  int k = ir_omp_turns(d);
  if (i >= (x->kind == IR_OMP_SPLIT ? x->parts : x->n)) { ir_omp_refuse(t, "`apply` with more directives than loops"); return 0; }
  if (k < 0 && !inner && i == 0 && x->kind != IR_OMP_SPLIT) return 0;      /* done */
  if (k < 0) { ir_omp_refuse(t, ir_fmt("`%s` in `apply` for this loop", d->name)); return 0; }
  x->back[inner][i] ^= (unsigned char)k;
  return 1;
}

/* split counts(N, omp_fill, ...): the parts of a loop, one after the other */
static void ir_omp_split_parts(ir_omp_dir *t, ir_omp_clause *c, ir_omp_tiles *x)
{
  int a, e, i, depth, fill = -1;
  char *n = x->l[0].n;
  char *count[IR_OMP_COLLAPSE];
  for (a = c->a; a < c->b; a = e + 1) {
    for (e = a, depth = 0; e < c->b && (depth > 0 || strcmp(t->tok[e], ",") != 0); e++) depth += strcmp(t->tok[e], "(") == 0 ? 1 : strcmp(t->tok[e], ")") == 0 ? -1 : 0;
    if (x->parts == IR_OMP_COLLAPSE) { ir_omp_refuse(t, "too many parts"); return; }
    if (e == a + 1 && strcmp(t->tok[a], "omp_fill") == 0) {
      if (fill >= 0) { ir_omp_refuse(t, "more than one `omp_fill`"); return; }
      fill = x->parts++;
    } else count[x->parts++] = ir_cv("unsigned_long", ir_omp_value(t, a, e));
  }
  if (fill < 0) ir_omp_refuse(t, "`counts` without `omp_fill`");
  if (t->bad) return;
  x->cut[0] = ir_dup("(const unsigned_long 0)");
  x->cut[x->parts] = n;
  for (i = 0; i < fill; i++) x->cut[i + 1] = ir_o2("wadd", "unsigned_long", x->cut[i], ir_omp_pick(0, count[i], ir_o2("wsub", "unsigned_long", n, x->cut[i])));
  for (i = x->parts - 1; i > fill; i--) x->cut[i] = ir_o2("wsub", "unsigned_long", x->cut[i + 1], ir_omp_pick(0, count[i], ir_o2("wsub", "unsigned_long", x->cut[i + 1], x->cut[fill])));
}

/* The nest of n loops that starts at s, for `tile` or `unroll`. */
static int ir_omp_tile(ir_omp_dir *t, a_statement_ptr s, a_pragma_ptr *p, int n, ir_omp_tiles *x)
{
  int kind = ir_omp_reorder(t->name), unroll = strcmp(t->name, "unroll") == 0, alone = ir_omp_fuse_alone;
  ir_omp_clause *c = ir_omp_find(t, unroll ? "partial" : kind == IR_OMP_INTERCHANGE ? "permutation" : kind == IR_OMP_SPLIT ? "counts" : "sizes");
  a_type_ptr ul = integer_type((an_integer_kind)ik_unsigned_long);
  int a, e, i, depth = 0;
  memset(x, 0, sizeof *x);
  x->kind = kind;
  ir_omp_only(t, unroll ? "|partial|apply|" : kind == IR_OMP_FUSE ? "|looprange|apply|" : kind == IR_OMP_REVERSE ? "|apply|" : kind == IR_OMP_INTERCHANGE ? "|permutation|apply|"
                 : kind == IR_OMP_SPLIT ? "|counts|apply|" : "|sizes|apply|");
  if (t->bad) return 0;
  if (!t->applied) {
    ir_omp_dir *over;
    ir_omp_over = NULL;
    (void)ir_omp_applies(t, NULL, ir_omp_apply_first);
    over = ir_omp_over;
    if (t->bad) return 0;
    t->applied = 1;
    if (over != NULL) {
      over->under = t;
      ir_omp_fuse_alone = 0;
      i = ir_omp_tile(over, s, p, n, x);
      ir_omp_fuse_alone = alone;
      if (over->bad) t->bad = 1;
      return i && !t->bad;
    }
  }
  if (kind == IR_OMP_FUSE && t->under == NULL) {
    if (!ir_omp_fuse(t, s, n, x)) return 0;
    (void)ir_omp_applies(t, x, ir_omp_apply_turn);
    return !t->bad;
  }
  if (kind == IR_OMP_SPLIT) {
    if (!alone) { ir_omp_refuse(t, "`split` makes several loops: no other directive can take them"); return 0; }
    if (c == NULL) { ir_omp_refuse(t, "no `counts`"); return 0; }
    x->n = 1;
  } else if (kind == IR_OMP_REVERSE || kind == IR_OMP_INTERCHANGE) {
    x->n = kind == IR_OMP_REVERSE ? 1 : 2;
    x->perm[0] = 1;
    if (c != NULL && !ir_omp_permutation(t, c, x)) return 0;
  } else
  if (c == NULL) { ir_omp_refuse(t, !unroll ? "no `sizes`" : "it leaves no loop for the directive before it"); return 0; }
  else if (c->a == c->b) x->size[x->n++] = ir_dup("(const unsigned_long 1)");       /* unroll partial: any number will do */
  for (a = c != NULL && kind <= IR_OMP_STRIPE ? c->a : 0; c != NULL && kind <= IR_OMP_STRIPE && a < c->b && !t->bad; a = e + 1) {
    for (e = a; e < c->b && (depth > 0 || strcmp(t->tok[e], ",") != 0); e++) depth += strcmp(t->tok[e], "(") == 0 ? 1 : strcmp(t->tok[e], ")") == 0 ? -1 : 0;
    if (x->n == IR_OMP_COLLAPSE) { ir_omp_refuse(t, "too many loops"); return 0; }
    x->size[x->n++] = ir_cv("unsigned_long", ir_omp_value(t, a, e));
  }
  if (t->bad) return 0;
  if (n > 0 || t->under != NULL) {         /* the directives p between it and the loop: it takes the loops over their tiles */
    ir_omp_dir *in = t->under != NULL ? t->under : ir_omp_parse(p[0]->pragma_text, ir_depth);
    if (ir_omp_reorder(in->name) < 0) { ir_omp_refuse(t, "another directive between it and its loop"); return 0; }
    if ((x->under = (ir_omp_tiles *)calloc(1, sizeof *x->under)) == NULL) abort();
    ir_omp_fuse_alone = 0;
    i = t->under != NULL ? ir_omp_tile(in, s, p, n, x->under) : ir_omp_tile(in, s, p + 1, n - 1, x->under);
    ir_omp_fuse_alone = alone;
    if (!i) { t->bad = 1; return 0; }
    if (x->n > x->under->n) { ir_omp_refuse(t, ir_fmt("more loops than `%s` makes", in->name)); return 0; }
    x->under->shared = x->n;
    memcpy(x->l, x->under->outer, sizeof x->l);
    for (i = 0; i < x->n; i++) x->l[i].tiles = NULL;
  } else if (!ir_omp_nest(t, s, x->l, x->n, t->name)) return 0;
  x->nl = x->n;
  if (kind == IR_OMP_SPLIT) ir_omp_split_parts(t, c, x);
  if (!t->bad) (void)ir_omp_applies(t, x, ir_omp_apply_turn);
  if (t->bad) return 0;
  for (i = 0; i < x->n; i++) {
    ir_omp_loop *o = &x->outer[i];
    if (kind >= IR_OMP_REVERSE) { ir_omp_made(o, x, x->l[kind == IR_OMP_INTERCHANGE ? x->perm[i] : i].n); continue; }
    ir_val sz = ir_temp(ul);         /* a size of 0 or less would never end */
    ir_emit(ir_fmt("(store unsigned_long %s %s)", sz.s, x->size[i]));
    ir_emit(ir_fmt("(if %s (then (store unsigned_long %s (const unsigned_long 1))))", ir_let("bool", ir_fmt("(le.s long %s (const long 0))", ir_cv("long", x->size[i]))), sz.s));
    x->size[i] = ir_omp_u(sz.s);
    if (kind == IR_OMP_STRIPE)
      ir_omp_made(o, x, ir_omp_pick(0, x->size[i], x->l[i].n));
    else
      ir_omp_made(o, x, ir_o2("wadd", "unsigned_long", ir_o2("cdiv", "unsigned_long", x->l[i].n, x->size[i]),
                              ir_cv("unsigned_long", ir_let("bool", ir_fmt("(ne unsigned_long %s (const unsigned_long 0))", ir_o2("crem", "unsigned_long", x->l[i].n, x->size[i]))))));
  }
  return 1;
}

/* Numbers of tiles of their own for the task that the loops run in. */
static void ir_omp_tiles_fresh(ir_omp_tiles *t)
{
  int i;
  for (; t != NULL; t = t->under) {
    for (i = 0; i < t->n; i++) t->outer[i].slot = ir_temp(integer_type((an_integer_kind)ik_unsigned_long)).s;
  }
}
static void ir_omp_tiles_join(ir_omp_tiles *t)
{
  int i;
  for (; t != NULL && t->under != NULL; t = t->under) for (i = 0; i < t->n; i++) t->l[i].slot = t->under->outer[i].slot;
}

/* The nl loops l of directive o on s, with the directives p, tile and unroll, between them. *real, *nreal: the program's loops. */
static int ir_omp_loops(ir_omp_dir *o, a_statement_ptr s, a_pragma_ptr *p, int n, ir_omp_loop *l, int nl, ir_omp_tiles *x, ir_omp_loop **real, int *nreal)
{
  ir_omp_dir *t;
  *real = l;
  *nreal = nl;
  if (n == 0) return ir_omp_nest(o, s, l, nl, "collapse");
  t = ir_omp_parse(p[0]->pragma_text, ir_depth);
  if (ir_omp_reorder(t->name) < 0) { ir_omp_refuse(o, "another directive between it and its loop"); return 0; }
  if (!ir_omp_tile(t, s, p + 1, n - 1, x)) { o->bad = 1; return 0; }
  if (nl > x->n) { ir_omp_refuse(o, ir_fmt("`collapse` of more loops than `%s` makes", t->name)); return 0; }
  x->shared = nl;
  memcpy(l, x->outer, (size_t)nl * sizeof *l);
  *real = ir_omp_tiles_base(x)->l;
  *nreal = ir_omp_tiles_base(x)->nl;
  return 1;
}

/* `tile` or `unroll` on its own */
static void ir_omp_transform(ir_omp_dir *o, a_statement_ptr s, a_pragma_ptr *p, int n)
{
  ir_omp_tiles x, *b;
  ir_omp_copy *mark = ir_omp_copies;
  ir_omp_scope *scopes = ir_omp_scopes;
  a_statement_ptr rest;
  int i, d = ir_depth;
  if (strcmp(o->name, "unroll") == 0 && ir_omp_find(o, "apply") == NULL) {      /* the loop as it is does the same */
    ir_omp_only(o, "|full|partial|");
    if (!o->bad) ir_omp_plain(s, p, n, ir_depth);
    return;
  }
  ir_omp_fuse_alone = 1;
  i = !o->bad && ir_omp_tile(o, s, p, n, &x);
  ir_omp_fuse_alone = 0;
  if (i) {
    ir_omp_drop(mark);         /* the program's variables count: their values after the loops are the ones of the loops as written */
    ir_omp_tile_run(&x, 0);
    b = ir_omp_tiles_base(&x);
    for (i = 0; i < b->nl; i++) ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(b->l[i].t), ir_omp_loop_at(&b->l[i]), ir_omp_at(&b->l[i], b->l[i].n)));
    for (rest = b == &x ? x.rest : NULL; rest != NULL; rest = rest->next) {
      ir_stmt(rest, d);
      ir_depth = d;
    }
  }
  ir_omp_drop(mark);
  ir_omp_leave(scopes);
}

/* The number of the iteration, which the front end's code for `induction` uses (nfcxx_omp_rewrite_induction) */
static int ir_omp_is_index(a_variable_ptr v) { return v->source_corresp.name != NULL && strncmp(v->source_corresp.name, "__nfcxx_omp_ix", 14) == 0; }

/* The copies for the linear clauses of a loop. only: distribute takes no other variable than the loop's. 1: some of them are the program's. */
static int ir_omp_linear(ir_omp_dir *o, ir_omp_loop *l, int nl, int only)
{
  int i, k, n = 0, own = 0;
  for (i = 0; i < o->ncl && !o->bad; i++) {
    ir_omp_clause *c = &o->cl[i];
    int a = c->a, b = c->b, e, depth = 0;
    char *step;
    a_variable_ptr v;
    if (strcmp(c->name, "linear") != 0) continue;
    for (e = a; e < b && (depth > 0 || strcmp(o->tok[e], ":") != 0); e++) depth += strcmp(o->tok[e], "(") == 0 ? 1 : strcmp(o->tok[e], ")") == 0 ? -1 : 0;
    step = e < b ? ir_omp_value(o, e + 1, b) : ir_dup("(const long 1)");
    while (!o->bad && (v = ir_omp_next_var(o, &a, e)) != NULL) {
      ir_omp_copy *y;
      a_type_ptr t = ir_omp_isref(v) ? skip_typerefs(v->type)->variant.pointer.type : v->type;
      for (k = 0; k < nl && l[k].var != v; k++) ;
      if (k < nl) { for (y = ir_omp_copies; y != NULL && y->var != v; y = y->prev) ; if (y != NULL) y->what |= IR_OMP_LAST; continue; }
      if (ir_omp_is_index(v)) {
        if (n == IR_OMP_LINEARS) { ir_omp_refuse(o, "too many items in `linear`"); return own; }
        if ((y = ir_omp_privatize(o, v, IR_OMP_PRIVATE)) == NULL) return own;
        ir_omp_lins[n].c = y;
        ir_omp_lins[n].step = ir_dup("(const long 1)");
        ir_omp_lins[n++].start = ir_dup("(const long 0)");
        continue;
      }
      own = 1;
      if (only) { ir_omp_refuse(o, ir_fmt("`linear(%s)`, which is not the loop's variable", ir_omp_item_text)); return own; }
      if (!ir_is_pointer(t) && !is_integral_type(skip_typerefs(t))) { ir_omp_refuse(o, ir_fmt("`linear(%s)`, which is not an integer or a pointer", ir_omp_item_text)); return own; }
      if (n == IR_OMP_LINEARS) { ir_omp_refuse(o, "too many items in `linear`"); return own; }
      if ((y = ir_omp_privatize(o, v, IR_OMP_LAST)) == NULL) return own;
      y->item = ir_omp_item_text;
      ir_omp_lins[n].c = y;
      ir_omp_lins[n].step = step;
      ir_omp_bits_tidy(y, y->orig);
      ir_omp_lins[n++].start = ir_load(ir_mk_addr(y->orig, t, 0)).s;
    }
  }
  if (own) ir_omp_call("GOMP_barrier", "");      /* the last iteration writes the variables: all threads have read them */
  ir_omp_nlin = n;
  return own;
}

/* A loop with its iterations shared out among the team (share 1), among the teams (share 2), or all of them here (simd).
   combined: the end of a parallel construct follows, which is the barrier. */
#define IR_OMP_NEST 16
static int ir_omp_pragmas(a_statement_ptr s, a_pragma_ptr *out);

/* Does the loop s have `ordered depend(...)` or `ordered doacross(...)` in it, and no `ordered` with a block? */
static int ir_omp_points, ir_omp_order_blocks;
static void ir_omp_count_point(const char *t)
{
  if (t == NULL || strstr(t, "ordered") == NULL || strcmp(ir_omp_parse(t, ir_depth)->name, "ordered") != 0) return;
  if (strstr(t, "depend") != NULL || strstr(t, "doacross") != NULL) ir_omp_points++;
  else ir_omp_order_blocks++;
}
static void ir_omp_count_points(a_statement_ptr s, an_expr_or_stmt_traversal_block_ptr tb)
{
  a_pragma_ptr p, q[IR_OMP_NEST];
  int i;
  (void)tb;
  for (i = s->has_associated_pragma ? ir_omp_pragmas(s, q) : 0; i > 0; i--) ir_omp_count_point(q[i - 1]->pragma_text);
  if (s->kind == stmk_block && s->variant.block.extra_info != NULL && s->variant.block.extra_info->assoc_scope != NULL)
    for (p = s->variant.block.extra_info->assoc_scope->pragmas; p != NULL; p = p->next) ir_omp_count_point(p->pragma_text);
}
static int ir_omp_has_points(a_statement_ptr s)
{
  an_expr_or_stmt_traversal_block tb;
  clear_expr_or_stmt_traversal_block(&tb);
  tb.process_statement = ir_omp_count_points;
  ir_omp_points = ir_omp_order_blocks = 0;
  if (s != NULL) traverse_statement(s, &tb);
  return ir_omp_points > 0 && ir_omp_order_blocks == 0;
}

static void ir_omp_for(ir_omp_dir *o, a_statement_ptr s, int share, int combined)
{
  ir_omp_loop l[IR_OMP_COLLAPSE], *real = l;       /* real: the program's loops */
  ir_omp_tiles tiles;
  a_pragma_ptr *under = ir_omp_under;
  int nunder = ir_omp_nunder, nreal;
  ir_omp_copy *mark = ir_omp_copies, *c;
  ir_omp_scope *scopes = ir_omp_scopes;
  ir_omp_clause *cl;
  ir_omp_share h;
  ir_omp_ctx ctx;
  ir_omp_across across, *outer_across = ir_omp_doacross;
  a_type_ptr ul = integer_type((an_integer_kind)ik_unsigned_long);
  int nl, i, d = ir_depth, ordered = share == 1 && ir_omp_find(o, "ordered") != NULL, dims, scan = ir_omp_inscan(o);
  const char *sched = "static", *pf = ir_omp_part_from, *pt = ir_omp_part_to;
  char *n, *all, *chunk = NULL, *last, *conds = NULL;
  int again = 0, teams = ir_omp_in_teams, lins = 0;
  ir_val from, to, lastf;
  ir_omp_part_from = ir_omp_part_to = NULL;
  ir_omp_nunder = 0;
  ir_omp_nlin = 0;
  nl = ir_omp_count(o, "collapse");
  if (nl == 0) ir_omp_refuse(o, "`collapse` with this argument");
  dims = ordered ? ir_omp_count(o, "ordered") : 0;       /* 0: `ordered` alone */
  if (ordered && dims == 0 && ir_omp_has_points(s)) dims = 1;      /* `ordered` with `ordered doacross(...)` inside is `ordered(1)` */
  else if (dims > 0 && dims == nl && !ir_omp_has_points(s) && ir_omp_order_blocks > 0) dims = 0;      /* and `ordered(1)` with an `ordered` block is `ordered` */
  if (dims > 0 && dims < nl) ir_omp_refuse(o, "`collapse` of more loops than `ordered(n)` has");
  if (o->bad) return;
  if (share == 2) chunk = ir_omp_dist_chunk(o);
  else if ((cl = ir_omp_find(o, "schedule")) != NULL) {
    int a = cl->a;
    while (a + 1 < cl->b && (strcmp(o->tok[a], "monotonic") == 0 || strcmp(o->tok[a], "nonmonotonic") == 0 || strcmp(o->tok[a], "simd") == 0)) a += 2;
    sched = a < cl->b ? o->tok[a] : "";
    if (a + 2 < cl->b) chunk = ir_omp_value(o, a + 2, cl->b);
    if (strstr("|static|dynamic|guided|runtime|auto|", ir_fmt("|%s|", sched)) == NULL) ir_omp_refuse(o, ir_fmt("`schedule(%s)`", sched));
    if (strcmp(sched, "auto") == 0) sched = "static";
  }
  /* the same iterations go to the same threads in each such loop */
  if ((cl = ir_omp_find(o, "order")) != NULL && cl->a < cl->b && strcmp(o->tok[cl->a], "reproducible") == 0 && !ordered) sched = "static";
  nreal = nl;
  if (!o->bad && nunder > 0) {
    ir_omp_dir *t = ir_omp_parse(under[0]->pragma_text, d);
    if (ir_omp_reorder(t->name) < 0) ir_omp_refuse(o, "another directive between it and its loop");
    else if (dims > 0 || scan) ir_omp_refuse(o, ir_fmt("`%s` under a loop directive with this clause", t->name));
    else if (!ir_omp_tile(t, s, under + 1, nunder - 1, &tiles)) o->bad = 1;
    else if (nl > tiles.n) ir_omp_refuse(o, ir_fmt("`collapse` of more loops than `%s` makes", t->name));
    else {
      tiles.shared = nl;
      memcpy(l, tiles.outer, sizeof l);
      real = ir_omp_tiles_base(&tiles)->l;
      nreal = ir_omp_tiles_base(&tiles)->nl;
    }
  } else if (!o->bad) (void)ir_omp_nest(o, s, l, dims > nl ? dims : nl, dims > nl ? "ordered(n)" : "collapse");
  if (o->bad) { ir_omp_drop(mark); ir_omp_leave(scopes); return; }
  n = all = ir_omp_total(l, nl);
  for (i = 0; i < nreal; i++) {
    for (c = ir_omp_copies; c != mark && c->var != real[i].var; c = c->prev) ;   /* ir_omp_inner made an inner loop's */
    if (c == mark) c = ir_omp_privatize(o, real[i].var, IR_OMP_PRIVATE);
    /* with `simd` and `loop` the variable has its value after the loops */
    if (c != NULL && (strstr(o->name, "simd") != NULL || strstr(o->name, "loop") != NULL) && !real[i].own && !ir_omp_named(o, "private", real[i].var)) c->what |= IR_OMP_LAST | (!share && nreal == 1 && !c->cls ? IR_OMP_EVEN_NONE : 0);
  }
  ir_omp_conds_ok = share != 2 && pf == NULL && nunder == 0;
  ir_omp_data(o, share && !combined ? "|private|firstprivate|lastprivate|reduction|inscan|" : share ? "|lastprivate|inscan|" : "|private|lastprivate|", mark);
  ir_omp_conds_ok = 0;
  if (!o->bad && share == 1) ir_omp_first_barrier(mark);
  if (!o->bad && share) lins = ir_omp_linear(o, real, nreal, share == 2);
  if (o->bad) { ir_omp_drop(mark); ir_omp_leave(scopes); return; }
  if (ir_omp_nlin > 0 && (nunder > 0 || (lins && pf != NULL) || scan)) ir_omp_refuse(o, "`linear` on this directive");
  from = ir_temp(ul);
  to = ir_temp(ul);
  lastf = ir_temp(integer_type((an_integer_kind)ik_int));
  ir_emit(ir_fmt("(store int %s (const int 0))", lastf.s));
  memset(&h, 0, sizeof h);
  h.l = l;
  h.nl = nl;
  h.from = from.s;
  h.to = to.s;
  if (pf != NULL) {
    h.base = ir_omp_u(pf);
    n = ir_o2("wsub", "unsigned_long", ir_omp_u(pt), h.base);
  }
  if (scan && (pf != NULL || share == 2 || ordered)) ir_omp_refuse(o, "`reduction(inscan, ...)` on this directive");
  if (!o->bad) conds = ir_omp_cond_begin(mark, !share);
  if (share == 1) ir_omp_push(&ctx, IR_OMP_C_FOR);
  ir_omp_in_teams = 0;
  ir_omp_cond_now = ir_omp_copies;
  ir_omp_cond_mark = mark;
  if (o->bad) ;
  else if (scan && share) {
    ir_omp_scan_for(o, l, nl, n, strcmp(sched, "static") == 0 ? chunk : NULL, from, to, lastf, mark, conds, &again);
    sched = "static";
  } else if (!share) {
    ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long 0))", from.s));
    ir_emit(ir_fmt("(store unsigned_long %s %s)", to.s, n));
    ir_emit(ir_fmt("(store int %s %s)", lastf.s, ir_cv("int", ir_let("bool", ir_fmt("(ne unsigned_long %s (const unsigned_long 0))", n)))));
    ir_omp_scan_serial += scan;
    ir_omp_run(l, nl, from.s, to.s);
    ir_omp_scan_serial -= scan;
  } else if (strcmp(sched, "static") == 0 && !ordered) {
    char *nth = ir_cv("unsigned_long", ir_let("int", share == 2 ? "(call int &\"omp_get_num_teams\")" : "(call int &\"omp_get_num_threads\")"));
    char *tid = ir_cv("unsigned_long", ir_let("int", share == 2 ? "(call int &\"omp_get_team_num\")" : "(call int &\"omp_get_thread_num\")"));
    ir_omp_static(n, nth, tid, chunk, from.s, to.s, lastf.s, ir_omp_run_share, &h);
  } else {
    int rt = strcmp(sched, "runtime") == 0;
    char *more, *args = ir_dup("");
    ir_val go = ir_temp(integer_type((an_integer_kind)ik_int));
    if (!rt) args = ir_fmt(" %s", chunk != NULL ? chunk : strcmp(sched, "static") == 0 ? "(const long 0)" : "(const long 1)");
    if (dims > 0) {
      int own = dims - nl + 1;
      char *counts = ir_omp_longs("omp.counts", own);
      across.l = l;
      across.n = dims;
      across.nl = nl;
      across.vec = ir_omp_longs("omp.iter", own);
      ir_omp_doacross = &across;
      for (i = 0; i < own; i++) ir_emit(ir_fmt("(store long %s %s)", ir_omp_long_at(counts, i), ir_cv("long", i == 0 ? n : l[nl - 1 + i].n)));
      more = ir_fmt("(call bool &\"GOMP_loop_doacross_%s_start\" (const unsigned_int %d) %s%s %s %s)", sched, own, counts, args, from.s, to.s);
    } else {
      more = ir_fmt("(call bool &\"GOMP_loop_%s%s_start\" (const long 0) %s (const long 1)%s %s %s)", ordered ? "ordered_" : "", sched, ir_cv("long", n), args, from.s, to.s);
    }
    ir_emit(ir_fmt("(store int %s %s)", go.s, ir_cv("int", ir_let("bool", more))));
    ir_line(d, "(loop");
    ir_line(d + 1, "(body");
    ir_depth = d + 2;
    ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(ne int %s (const int 0))", ir_let("int", ir_fmt("(load int %s)", go.s))))));
    ir_emit(ir_fmt("(if %s (then (store int %s (const int 1))))", ir_let("bool", ir_fmt("(eq unsigned_long %s %s)", ir_omp_u(to.s), n)), lastf.s));
    ir_omp_run_share(&h);
    ir_close(1);
    ir_line(d + 1, "(step");
    ir_depth = d + 2;
    ir_emit(ir_fmt("(store int %s %s)", go.s, ir_cv("int", ir_let("bool", ir_fmt("(call bool &\"GOMP_loop_%s%s_next\" %s %s)", ordered && dims == 0 ? "ordered_" : "", sched, from.s, to.s)))));
    ir_close(2);
    ir_depth = d;
    ir_omp_doacross = outer_across;
  }
  ir_omp_nlin = 0;
  ir_omp_cond_now = ir_omp_cond_mark = NULL;
  ir_omp_in_teams = teams;
  if (share == 1) ir_omp_pop(&ctx);
  if (share == 1 && (strcmp(sched, "static") != 0 || ordered)) ir_omp_call("GOMP_loop_end_nowait", "");
  last = ir_let("bool", ir_fmt("(ne int %s (const int 0))", ir_let("int", ir_fmt("(load int %s)", lastf.s))));
  if (pf != NULL) {        /* the last iteration of the last team's part */
    char *e = ir_let("bool", ir_fmt("(eq unsigned_long %s %s)", ir_omp_u(pt), all));
    last = ir_let("bool", ir_fmt("(ne int %s (const int 0))", ir_let("int", ir_fmt("(and int %s %s)", ir_cv("int", last), ir_cv("int", e)))));
  }
  for (c = ir_omp_copies; c != mark; c = c->prev)        /* the variable's value after the loop */
    for (i = 0; i < nreal; i++)
      if (c->var == real[i].var && (c->what & IR_OMP_LAST)) ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(real[i].t), c->copy, ir_omp_after_loop(&real[0], &real[i], c)));
  ir_omp_lasts(mark, last);
  ir_omp_cond_end(o, mark, conds, again);
  if (share) ir_omp_reductions(o, mark);
  ir_omp_drop(mark);
  ir_omp_leave(scopes);
  if (share == 1 && !combined) ir_omp_wait(o);
}

/* ---- pragmas and statements ---- */

static a_pragma_ptr ir_omp_pragma_in(a_scope_ptr scope, a_statement_ptr s, a_pragma_ptr after)
{
  a_pragma_ptr p;
  for (p = after != NULL ? after->next : scope != NULL ? scope->pragmas : NULL; p != NULL; p = p->next)
    if (p->entity.ptr == (char *)s && p->pragma_text != NULL && strncmp(p->pragma_text, "omp", 3) == 0) return p;
  return NULL;
}

static int ir_omp_pragmas(a_statement_ptr s, a_pragma_ptr *out)
{
  ir_omp_scope *r;
    a_pragma_ptr p = ir_omp_pragma_in(ir_cur_scope, s, NULL);
  int n = 0;
  for (r = ir_omp_scopes; p == NULL && r != NULL; r = r->prev) p = ir_omp_pragma_in(r->scope, s, NULL);
  for (; p != NULL && n < IR_OMP_NEST; p = ir_omp_pragma_in(NULL, s, p)) out[n++] = p;
  return n;
}

static a_statement_ptr ir_omp_scan_point(a_statement_ptr body, a_statement_ptr *prev, int *inclusive)
{
  a_statement_ptr t;
  a_pragma_ptr p[IR_OMP_NEST];
  a_pragma_ptr q;
  *prev = NULL;
  (void)p;
  if (body == NULL || body->kind != stmk_block) return NULL;
  for (t = body->variant.block.statements; t != NULL; *prev = t, t = t->next) {
    q = t->has_associated_pragma && body->variant.block.extra_info != NULL ? ir_omp_pragma_in(body->variant.block.extra_info->assoc_scope, t, NULL) : NULL;
    if (q == NULL && t->has_associated_pragma && ir_omp_pragmas(t, p) > 0) q = p[0];
    if (q != NULL) {
      ir_omp_dir *o = ir_omp_parse(q->pragma_text, ir_depth);
      if (strcmp(o->name, "scan") != 0) continue;
      *inclusive = ir_omp_find(o, "inclusive") != NULL;
      return t;
    }
  }
  return NULL;
}

/* C++: the front end puts the declaration in the head of a `for` or `while` before the loop, in a block of its own making (it
   has no position), and the pragma stays with the loop. A construct is all of that. The loop in such a block, or NULL. The block
   made for a statement that depends on another has none either, but there the statements hidden for the clauses come first, and they
   are not of the construct. */
static a_statement_ptr ir_omp_inside(a_statement_ptr s)
{
  a_statement_ptr t, r;
  if (s->kind != stmk_block || s->position.seq != 0) return NULL;
  for (t = s->variant.block.statements; t != NULL; t = t->next) if (ir_omp_hidden_of(t) != NULL) return NULL;
  for (t = s->variant.block.statements; t != NULL; t = t->next) {
    if ((t->kind == stmk_for || t->kind == stmk_while || t->kind == stmk_range_based_for || t->kind == stmk_end_test_while || t->kind == stmk_if || t->kind == stmk_switch) &&
        t->has_associated_pragma) return t;
    if ((r = ir_omp_inside(t)) != NULL) return r;
  }
  return NULL;
}

/* The directives of a statement or of the loop inside its block. */
static int ir_omp_directives(a_statement_ptr s, a_pragma_ptr *out)
{
  a_statement_ptr in = ir_omp_inside(s);
  if (in != NULL) s = in;
  return s->has_associated_pragma ? ir_omp_pragmas(s, out) : 0;
}

static int ir_omp_is_loop(const char *text)
{
  const char *n = ir_omp_parse(text, 0)->name;
  if (strncmp(n, "ordered", 7) == 0 || strncmp(n, "declare", 7) == 0) return 0;
  return strstr(n, "for") != NULL || strstr(n, "simd") != NULL || strstr(n, "loop") != NULL || strstr(n, "distribute") != NULL || (ir_omp_reorder(n) >= 0 && strcmp(n, "fuse") != 0);
}

/* declare variant(TO) match(SELECTOR) before the declaration of a function: its calls where the selector matches call TO. */
typedef struct ir_omp_variant { a_routine_ptr base, to; char *match; nfcxx_omp_text *line; int instance; struct ir_omp_variant *next; } ir_omp_variant;
static ir_omp_variant *ir_omp_variants;
static char *ir_omp_traits;              /* "|parallel|for|": the constructs around the code being lowered, in its function */

static char *ir_omp_dispatch_traits;      /* the constructs around that call */
static char *ir_omp_undispatched(char *t)
{
  char *p = t != NULL ? strstr(t, "|dispatch|") : NULL, *q;
  if (p == NULL) return t;
  while ((q = strstr(p + 1, "|dispatch|")) != NULL) p = q;
  return ir_fmt("%.*s%s", (int)(p - t), t, p + 9);
}
static int ir_omp_dispatching;           /* the next call is the one of a `dispatch` construct: 1, or 2 with novariants */

/* Is there a function whose calls could need the variant of line t, which is not among ir_omp_variants? (An instance of a template that
   nothing uses, and the template itself, have no calls.) */
static int ir_omp_unvaried(nfcxx_omp_text *t)
{
  nfcxx_omp_varied *x;
  ir_omp_variant *v;
  const char *m;
  char *traits;
  long score;
  int seen = 0;
  for (x = *nfcxx_omp_varieds(); x != NULL; x = x->next) {
    a_routine_ptr r = (a_routine_ptr)x->routine;
    if (x->seq != t->seq) continue;
    seen = 1;
    if (r->is_prototype_instantiation || (r->assoc_template != NULL && !r->source_corresp.referenced)) continue;
    for (v = ir_omp_variants; v != NULL && !(v->line == t && v->base == r); v = v->next) ;
    if (v == NULL && x->settled != NULL && (m = strstr(x->settled, "match")) != NULL && (m = strchr(m, '(')) != NULL &&
        nfcxx_omp_matches(nfcxx_omp_trim(m + 1, nfcxx_omp_upto(m + 1, "", 0)), &traits, &score, NULL, nfcxx_omp_any_construct, NULL) == 0) continue;      /* not for this instance */
    if (v == NULL) return 1;
  }
  return !seen && !t->generic;
}

/* The name of a function as the program wrote it. */
static const char *ir_omp_written(a_routine_ptr r)
{
  return r->source_corresp.name_has_been_mangled ? r->source_corresp.unmangled_name_or_mangled_encoding : r->source_corresp.name;
}

/* Is the variant one for the clones of `simd` loops: `construct={simd(CLAUSES)}`? Its arguments are vectors. gcc calls it from no other code. */
static int ir_omp_simd_variant(const char *match)
{
  const char *p = strstr(match, "construct");
  for (p = p != NULL ? strstr(p, "simd") : NULL; p != NULL; p = strstr(p + 4, "simd")) if (!ir_omp_is_id((unsigned char)p[-1]) && p[4 + strspn(p + 4, " \t")] == '(') return 1;
  return 0;
}

/* The instruction sets that the function being lowered is compiled for: those of the unit, and what its `target` attribute adds and takes away. */
static char *ir_omp_function_isas(void)
{
  static const char *const needs[] = { "avx512bw", "avx512f", "avx512cd", "avx512f", "avx512dq", "avx512f", "avx512vl", "avx512f", "avx512er", "avx512f", "avx512pf", "avx512f",
    "avx512ifma", "avx512f", "avx512vbmi", "avx512bw", "avx512vbmi2", "avx512bw", "avx512vnni", "avx512f", "avx512bitalg", "avx512bw", "avx512vpopcntdq", "avx512f", "avx512bf16", "avx512bw",
    "avx512fp16", "avx512bw", "avx512f", "avx2", "avx512f", "fma", "avx512f", "f16c", "avxvnni", "avx2", "vaes", "avx", "vaes", "aes", "vpclmulqdq", "avx", "vpclmulqdq", "pclmul", "avx2", "avx",
    "fma", "avx", "f16c", "avx", "fma4", "avx", "xop", "fma4", "avx", "sse4.2", "avx", "xsave", "sse4.2", "sse4.1", "sse4.2", "popcnt", "sse4.2", "crc32", "sse4", "sse4.2", "sse4.1", "ssse3",
    "ssse3", "sse3", "sse4a", "sse3", "sse3", "sse2", "sse2", "sse", "aes", "sse2", "pclmul", "sse2", "sha", "sse2", "gfni", "sse2", NULL };
  char *isas = nfcxx_omp_isas(), *t = ir_vh_target(), *p, *e;
  int i, again;
  if (isas == NULL || *t == '\0') return isas;
  for (p = t; *p != '\0'; p = e) {
    int off = 0;
    char *w;
    p += strspn(p, "\", \t");
    e = p + strcspn(p, "\", \t");
    if (e == p) break;
    if (strncmp(p, "no-", 3) == 0) { off = 1; p += 3; }
    w = ir_fmt("|%.*s|", (int)(e - p), p);
    if (strchr(w, '=') != NULL) return ir_dup("?");      /* arch=CPU */
    if (!off && strstr(isas, w) == NULL) isas = ir_fmt("%s%s", isas, w + 1);
    for (; off && (p = strstr(isas, w)) != NULL; ) isas = ir_fmt("%.*s%s", (int)(p - isas), isas, p + strlen(w) - 1);
    for (again = 1; again; )
      for (again = i = 0; needs[i] != NULL; i += 2) {
        char *more = ir_fmt("|%s|", needs[i]), *less = ir_fmt("|%s|", needs[i + 1]);
        if (strstr(isas, more) == NULL || strstr(isas, less) != NULL) continue;
        again = 1;
        if (!off) isas = ir_fmt("%s%s", isas, less + 1);
        else { p = strstr(isas, more); isas = ir_fmt("%.*s%s", (int)(p - isas), isas, p + strlen(more) - 1); }
      }
  }
  return isas;
}

/* The constructs around all of the function being lowered: `target` between `declare target` and its end, and those that it is a variant for. */
static char *ir_omp_function_traits(void)
{
  static a_routine_ptr last;
  static char *traits;
  a_routine_ptr r = ir_cur_rout;
  nfcxx_omp_text *t;
  ir_omp_variant *v;
  int in = 0;
  if (r == last && traits != NULL) return traits;
  for (t = *nfcxx_omp_list(); t != NULL && r != NULL; t = t->next) {
    const char *k = nfcxx_omp_key("", t->text);
    if (t->seq >= r->source_corresp.decl_position.seq) continue;
    if (strcmp(k, "ompdeclaretarget") == 0 || strncmp(k, "ompbegindeclaretarget", 21) == 0) in++;
    else if (strcmp(k, "ompenddeclaretarget") == 0) in--;
  }
  traits = ir_dup(in > 0 ? "|target|" : "|");
  for (v = ir_omp_variants; v != NULL && v->to != r; v = v->next) ;
  if (v != NULL) {
    char *has, *p;
    long score;
    (void)nfcxx_omp_matches(v->match, &has, &score, NULL, nfcxx_omp_any_construct, NULL);
    for (p = has; (p = strstr(p, "|construct/")) != NULL; ) { p += 11; traits = ir_fmt("%s%.*s|", traits, (int)strcspn(p, "/"), p); }
  }
  last = r;
  return traits;
}

/* The function that a call of r calls here: as in gcc, the variant whose selector matches and is no part of another one that does, with the
   highest score; of equal ones the last line, for an instance of a template the first. */
static a_routine_ptr ir_omp_variant_of(a_routine_ptr r)
{
  ir_omp_variant *v, *m[64];
  a_routine_ptr best = r;
  long top = -1, score[64];
  char *traits[64], *around = ir_omp_traits, *isas;
  int way = ir_omp_dispatching, n = 0, i, k;
  if (way == 0 && ir_omp_variants == NULL) return r;
  if (way != 0) {      /* the construct is around this call, not around those in its arguments */
    ir_omp_dispatching = 0;
    ir_omp_traits = ir_omp_undispatched(around);
    if (way == 2) return r;
    around = ir_omp_dispatch_traits;
  }
  for (v = ir_omp_variants; v != NULL && v->base != r; v = v->next) ;
  if (v == NULL) return r;
  isas = nfcxx_omp_isas();
  nfcxx_omp_isas() = ir_omp_function_isas();
  around = ir_fmt("%s%s", ir_omp_function_traits(), around != NULL ? around + 1 : "");
  for (; v != NULL; v = v->next) {
    if (v->base != r) continue;
    k = nfcxx_omp_matches(v->match, &traits[n], &score[n], NULL, around, NULL);
    if (k < 0 || n == 63) {
      ir_emit(ir_fmt("(unsupported openmp \"a call of `%s`, whose variant is not known when the program is compiled\")", ir_name_or(ir_omp_written(r), "?")));
      break;
    }
    if (k > 0) m[n++] = v;
  }
  nfcxx_omp_isas() = isas;
  for (i = 0; i < n; i++) {
    for (k = 0; k < n && !(k != i && nfcxx_omp_part_of(traits[i], traits[k])); k++) ;
    if (k == n && (score[i] > top || (score[i] == top && m[i]->instance))) { top = score[i]; best = m[i]->to; }
  }
  return best;
}

/* The scopes inside scope where functions are declared: those of its namespaces and classes. */
static void ir_omp_each_scope(a_scope_ptr scope, void (*one)(a_scope_ptr scope))
{
  a_namespace_ptr ns;
  a_type_ptr t;
  if (scope == NULL) return;
  one(scope);
  for (ns = scope->namespaces; ns != NULL; ns = ns->next) if (!ns->is_namespace_alias) ir_omp_each_scope(ns->variant.assoc_scope, one);
  for (t = scope->types; t != NULL; t = t->next)
    if (skip_typerefs(t) == t && is_class_struct_union_type(t) && t->variant.class_struct_union.extra_info != NULL && !is_template_dependent_type(t))
      ir_omp_each_scope(t->variant.class_struct_union.extra_info->assoc_scope, one);
}

/* The function with this name (the last part of N::f) for base: in C++ the one with its type, in its namespace or class when several
   have that. NULL: there is not one such. */
static const char *ir_omp_routine_name, *ir_omp_routine_qual;
static a_routine_ptr ir_omp_routine_base, ir_omp_routine_found, ir_omp_routine_near;
static int ir_omp_routine_n, ir_omp_routine_nn;
static void ir_omp_routine_in(a_scope_ptr scope)
{
  a_routine_ptr r, base = ir_omp_routine_base;
  int cxx = C_dialect == C_dialect_cplusplus;
  for (r = scope->routines; r != NULL; r = r->next) {
    const char *w = ir_omp_written(r);
    if (r == base || w == NULL || strcmp(w, ir_omp_routine_name) != 0) continue;
    if (base == NULL) { ir_omp_routine_found = r; ir_omp_routine_n++; continue; }
    if (cxx && (r->type == NULL || base->type == NULL || !identical_types(r->type, base->type) || r->is_template_function != base->is_template_function)) continue;
    ir_omp_routine_found = r;
    ir_omp_routine_n++;
    {      /* the one that the name means: by the encoded names, `_ZN1N1M2inEi` for N::M::in */
      const char *rs = ir_name_or(ir_rout_sym(r), ""), *bs = ir_name_or(ir_rout_sym(base), ""), *bw = ir_omp_written(base);
      const char *rp = strstr(rs, ir_fmt("%d%s", (int)strlen(w), w)), *bp = bw != NULL ? strstr(bs, ir_fmt("%d%s", (int)strlen(bw), bw)) : NULL;
      if (ir_omp_routine_qual != NULL ? strstr(rs, ir_omp_routine_qual) != NULL
                                      : rp != NULL && bp != NULL && rp - rs == bp - bs && strncmp(rs, bs, (size_t)(rp - rs)) == 0) { ir_omp_routine_near = r; ir_omp_routine_nn++; }
    }
  }
}

static a_routine_ptr ir_omp_routine(const char *name, a_routine_ptr base)
{
  const char *q;
  char *qual = NULL;
  while ((q = strstr(name, "::")) != NULL) {
    if (q > name) qual = ir_fmt("%s%d%.*s", qual != NULL ? qual : "", (int)(q - name), (int)(q - name), name);
    name = q + 2;
  }
  ir_omp_routine_qual = qual != NULL ? ir_fmt("%s%d%s", qual, (int)strlen(name), name) : NULL;
  ir_omp_routine_name = name;
  ir_omp_routine_base = base;
  ir_omp_routine_found = ir_omp_routine_near = NULL;
  ir_omp_routine_n = ir_omp_routine_nn = 0;
  ir_omp_each_scope(il_header.primary_scope, ir_omp_routine_in);
  return ir_omp_routine_nn == 1 ? ir_omp_routine_near : ir_omp_routine_n == 1 ? ir_omp_routine_found : NULL;
}

/* The function called in e that name (N::f<T>) means: not one that makes an argument. */
static a_routine_ptr ir_omp_callee_named(an_expr_node_ptr e, char *name)
{
  a_routine_ptr r = NULL;
  an_expr_node_ptr p;
  char *t = strchr(name, '<');
  const char *q, *w;
  if (t != NULL) *t = '\0';
  while ((q = strstr(name, "::")) != NULL) name = (char *)q + 2;
  if (e == NULL) return NULL;
  if (e->kind == enk_object_lifetime) return ir_omp_callee_named(e->variant.object_lifetime.expr, name);
  if (e->kind == enk_routine) return (w = ir_omp_written(e->variant.routine.ptr)) != NULL && strcmp(w, name) == 0 ? e->variant.routine.ptr : NULL;
  if (e->kind != enk_operation) return NULL;
  for (p = e->variant.operation.operands; p != NULL && r == NULL; p = p->next) r = ir_omp_callee_named(p, name);
  return r;
}

/* The variants that directives declare. */
static void ir_omp_find_variants(void)
{
  nfcxx_omp_varied *x;
  for (x = *nfcxx_omp_varieds(); x != NULL; x = x->next) {
    ir_omp_dir *o = ir_omp_parse(x->text, 0);
    ir_omp_clause *c;
    ir_omp_variant *v, **at;
    a_routine_ptr base = (a_routine_ptr)x->routine, to;
    const char *m;
    nfcxx_omp_text *t;
    nfcxx_omp_hidden *h;
    char *traits, *match, *key = ir_fmt("DV:%lu", x->seq);
    long score;
    if (o->bad || strcmp(o->name, "declare") != 0 || (c = ir_omp_find(o, "variant")) == NULL) continue;
    for (t = *nfcxx_omp_list(); t != NULL && t->seq != x->seq; t = t->next) ;      /* the line */
    m = strstr(x->settled != NULL ? x->settled : x->text, "match");
    m = m != NULL ? strchr(m, '(') : NULL;
    if (t == NULL || m == NULL || c->a >= c->b || ir_omp_find(o, "append_args") != NULL) continue;      /* adjust_args: a device pointer of the host is the pointer */
    match = nfcxx_omp_trim(m + 1, nfcxx_omp_upto(m + 1, "", 0));
    if (nfcxx_omp_matches(match, &traits, &score, NULL, "|", NULL) < 0) continue;
    for (h = *nfcxx_omp_hiddens(); h != NULL && !(h->routine == (void *)base && strcmp(h->key, key) == 0); h = h->next) ;
    to = x->to != NULL ? (a_routine_ptr)x->to : h != NULL ? ir_omp_callee_named(((a_statement_ptr)h->stmt)->expr, ir_omp_text(o, "", c->a, c->b)) : strchr(ir_omp_text(o, "", c->a, c->b), '<') != NULL ? NULL
         : ir_omp_routine(ir_omp_text(o, "", c->a, c->b), base);
    if (to == NULL || to->type == NULL || !(C_dialect == C_dialect_cplusplus ? identical_types(to->type, base->type) : types_are_compatible(to->type, base->type))) continue;      /* ir_omp_unvaried */
    v = (ir_omp_variant *)calloc(1, sizeof *v);
    if (v == NULL) abort();
    v->base = base;
    v->to = to;
    v->match = match;
    v->line = t;
    v->instance = x->settled != NULL;
    for (at = &ir_omp_variants; *at != NULL; at = &(*at)->next) ;
    *at = v;
  }
}

static a_statement_ptr ir_omp_skip_in;   /* the loop inside the block being lowered, and how many of its directives are done */
static int ir_omp_skip;

static a_statement_ptr ir_omp_done;      /* the label after a construct's loop, lowered with it */

static void ir_omp_do(a_statement_ptr s, a_pragma_ptr *p, int n, int d);

static void ir_omp_plain(a_statement_ptr s, a_pragma_ptr *p, int n, int d)
{
  a_statement_ptr in = ir_omp_inside(s);
  if (n > 0 && (in == NULL || !ir_omp_is_loop(p[0]->pragma_text))) { ir_omp_do(s, p, n, d); return; }
  if (in != NULL) {                   /* a loop directive goes to the loop: its variable is private */
    a_pragma_ptr all[IR_OMP_NEST];
    ir_omp_skip_in = in;
    ir_omp_skip = ir_omp_pragmas(in, all) - n;
  }
  ir_omp_raw = s;
  ir_stmt(s, d);
  ir_depth = d;
  /* the label the front end makes after a loop for its `break`s: the jumps to it stay in the construct */
  if (s->next != NULL && s->next->kind == stmk_label && s->next->position.seq == 0 && s->next != ir_omp_done) {
    ir_stmt(s->next, d);
    ir_depth = d;
    ir_omp_done = s->next;
  }
}

static void ir_omp_sections(ir_omp_dir *o, a_statement_ptr s, int combined)
{
  ir_omp_copy *mark = ir_omp_copies;
  ir_omp_scope *scopes = ir_omp_scopes;
  a_statement_ptr t;
  a_pragma_ptr p[IR_OMP_NEST];
  int d = ir_depth, n = 0, k = 0, open = 0;
  char *conds;
  ir_val id, lastf;
  ir_omp_ctx ctx;
  if (s->kind != stmk_block) { ir_omp_refuse(o, "no block follows"); return; }
  for (t = s->variant.block.statements; t != NULL; t = t->next) {
    int np = ir_omp_directives(t, p);
    if (np > 0 && strcmp(ir_omp_parse(p[0]->pragma_text, d)->name, "section") == 0) n++;
    else if (n == 0 && t->kind != stmk_empty) n = 1;
  }
  ir_omp_conds_ok = 1;
  ir_omp_data(o, combined ? "|lastprivate|" : "|private|firstprivate|lastprivate|reduction|", mark);
  ir_omp_conds_ok = 0;
  if (o->bad) { ir_omp_drop(mark); return; }
  ir_omp_first_barrier(mark);
  (void)ir_omp_enter(s->variant.block.extra_info != NULL ? s->variant.block.extra_info->assoc_scope : NULL);
  id = ir_temp(integer_type((an_integer_kind)ik_int));
  lastf = ir_temp(integer_type((an_integer_kind)ik_int));
  ir_emit(ir_fmt("(store int %s (const int 0))", lastf.s));
  conds = ir_omp_cond_begin(mark, 0);
  ir_emit(ir_fmt("(store int %s %s)", id.s, ir_let("int", ir_fmt("(call int &\"GOMP_sections_start\" (const int %d))", n))));
  ir_omp_push(&ctx, IR_OMP_C_SECTIONS);
  ir_line(d, "(loop");
  ir_line(d + 1, "(body");
  ir_depth = d + 2;
  {
    char *v = ir_let("int", ir_fmt("(load int %s)", id.s));
    ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(ne int %s (const int 0))", v))));
    ir_emit(ir_fmt("(if %s (then (store int %s (const int 1))))", ir_let("bool", ir_fmt("(eq int %s (const int %d))", v, n)), lastf.s));
    for (t = s->variant.block.statements; t != NULL; t = t->next) {
      int np = ir_omp_directives(t, p);
      int here = np > 0 && strcmp(ir_omp_parse(p[0]->pragma_text, d)->name, "section") == 0;
      if (here || (!open && t->kind != stmk_empty)) {
        if (open) ir_close(2);
        ir_depth = d + 2;
        ir_line(d + 2, ir_fmt("(if %s", ir_let("bool", ir_fmt("(eq int %s (const int %d))", v, ++k))));
        ir_line(d + 3, "(then");
        open = 1;
      }
      ir_depth = d + 4;
      ir_omp_plain(t, here ? p + 1 : p, here ? np - 1 : np, d + 4);
    }
    if (open) ir_close(2);
  }
  ir_close(1);
  ir_line(d + 1, "(step");
  ir_depth = d + 2;
  if (ir_omp_cond_any(ir_omp_copies, mark)) ir_omp_cond_step(ir_omp_copies, mark, ir_cv("unsigned_long", ir_let("int", ir_fmt("(load int %s)", id.s))));
  ir_emit(ir_fmt("(store int %s %s)", id.s, ir_let("int", "(call int &\"GOMP_sections_next\")")));
  ir_close(2);
  ir_depth = d;
  ir_omp_pop(&ctx);
  ir_omp_call("GOMP_sections_end_nowait", "");
  ir_omp_lasts(mark, ir_let("bool", ir_fmt("(ne int %s (const int 0))", ir_let("int", ir_fmt("(load int %s)", lastf.s)))));
  ir_omp_cond_end(o, mark, conds, 0);
  ir_omp_reductions(o, mark);
  ir_omp_drop(mark);
  ir_omp_leave(scopes);
  if (!combined) ir_omp_wait(o);
}

/* ---- atomic ---- */

/* The nodes of the statement that stand for the object, or for a value computed before: ir_lval and ir_rval ask here first. */
typedef struct ir_omp_sub { an_expr_node_ptr e; int addr; ir_val v; } ir_omp_sub;
static ir_omp_sub ir_omp_subs[32];

static int ir_omp_sub_of(an_expr_node_ptr e, int addr, ir_val *v)
{
  int i;
  ir_omp_object *x;
  for (x = ir_omp_objects; x != NULL; x = x->next)
    if (x->on > 0 && x->ptr && !addr && ir_omp_same(x->e, e)) {      /* the reference's own value, as for the object of a call */
      *v = ir_mk_value((char *)ir_tab_find(&ir_slots, x->v), e->type);
      return 1;
    } else if (x->on > 0 && ir_omp_means(x, e)) {
      *v = x->bits ? ir_omp_bits_at(x, ir_tab_find(&ir_slots, x->v)) : ir_mk_addr((char *)ir_tab_find(&ir_slots, x->v), x->v->type, 0);
      if (!addr) *v = ir_load(*v);
      return 1;
    }
  for (i = 0; i < ir_omp_nsub; i++) {
    if (ir_omp_subs[i].e != e) continue;
    if (ir_omp_subs[i].addr == addr) *v = ir_omp_subs[i].v;
    else if (ir_omp_subs[i].addr) *v = ir_load(ir_omp_subs[i].v);
    else return 0;
    return 1;
  }
  return 0;
}

static int ir_omp_same_calls;            /* in an atomic: `p[f()] = p[f()] + 1` names one object; f is called for each mention, before the loop */
static int ir_omp_same(an_expr_node_ptr a, an_expr_node_ptr b)
{
  an_expr_node_ptr x, y;
  if (a == NULL || b == NULL) return a == b;
  if (a == b && ir_omp_same_calls) return 1;
  if (a->kind != b->kind) return 0;
  switch (a->kind) {
    case enk_variable: return a->variant.variable.ptr == b->variant.variable.ptr;
    case enk_field: return a->variant.field.ptr == b->variant.field.ptr;
    case enk_routine: return ir_omp_same_calls && a->variant.routine.ptr == b->variant.routine.ptr;
    case enk_constant: return strcmp(ir_const_value(a->variant.constant.ptr, a->type).s, ir_const_value(b->variant.constant.ptr, b->type).s) == 0;
    case enk_operation:
      if (a->variant.operation.kind != b->variant.operation.kind || (a->variant.operation.kind == (an_expr_operator_kind)eok_call && !ir_omp_same_calls)) return 0;
      if (a->variant.operation.kind == (an_expr_operator_kind)eok_cast && !identical_types(skip_typerefs(a->type), skip_typerefs(b->type))) return 0;
      for (x = a->variant.operation.operands, y = b->variant.operation.operands; x != NULL && y != NULL; x = x->next, y = y->next)
        if (!ir_omp_same(x, y)) return 0;
      return x == NULL && y == NULL;
    default: return 0;
  }
}

static int ir_omp_calls(an_expr_node_ptr e)
{
  an_expr_node_ptr p;
  if (e == NULL || e->kind != enk_operation) return 0;
  if (ir_omp_opk(e) == (int)eok_call) return 1;
  for (p = e->variant.operation.operands; p != NULL; p = p->next) if (ir_omp_calls(p)) return 1;
  return 0;
}

static int ir_omp_holds(an_expr_node_ptr e, an_expr_node_ptr x)
{
  an_expr_node_ptr p;
  if (e == x) return 1;
  if (e != NULL && e->kind == enk_operation) for (p = e->variant.operation.operands; p != NULL; p = p->next) if (ir_omp_holds(p, x)) return 1;
  return 0;
}

/* Every node equal to x below e stands for the object at address `at`. The calls in such a node are made here, but for x's own, made already. */
static void ir_omp_replace(an_expr_node_ptr e, an_expr_node_ptr x, ir_val at)
{
  an_expr_node_ptr p;
  if (e == NULL || ir_omp_nsub >= 31) return;
  if (ir_omp_same(e, x)) {
    if (ir_omp_same_calls && ir_omp_calls(e) && !ir_omp_holds(e, x)) (void)(e->is_lvalue ? ir_lval(e) : ir_rval(e));
    ir_omp_subs[ir_omp_nsub].e = e;
    ir_omp_subs[ir_omp_nsub].addr = 1;
    ir_omp_subs[ir_omp_nsub++].v = at;
    return;
  }
  if (e->kind == enk_object_lifetime) ir_omp_replace(e->variant.object_lifetime.expr, x, at);
  if (e->kind == enk_operation) for (p = e->variant.operation.operands; p != NULL; p = p->next) ir_omp_replace(p, x, at);
}

static int ir_omp_is_upd(int k)
{
  int ok = 1;
  if (k < 0) return 0;
  if (k == (int)eok_pre_incr || k == (int)eok_post_incr || k == (int)eok_pre_decr || k == (int)eok_post_decr) return 1;
  (void)ir_compound_base((an_expr_operator_kind)k, &ok);
  return ok;
}

/* The object an update statement's expression changes, or NULL. *rhs: the operand that does not involve it, when there is one. */
static an_expr_node_ptr ir_omp_target(an_expr_node_ptr e, an_expr_node_ptr *rhs)
{
  int k = ir_omp_opk(e);
  an_expr_node_ptr x = e != NULL ? ir_operand(e, 0) : NULL;
  if (e == NULL || e->kind != enk_operation) return NULL;
  if (ir_omp_is_upd(k)) {
    if (k != (int)eok_pre_incr && k != (int)eok_post_incr && k != (int)eok_pre_decr && k != (int)eok_post_decr) *rhs = ir_operand(e, 1);
    return x;
  }
  if (k == (int)eok_assign) {
    an_expr_node_ptr r = ir_omp_strip(ir_operand(e, 1));
    if (ir_omp_opk(r) >= 0 && r->variant.operation.kind != (an_expr_operator_kind)eok_call && ir_operand(r, 1) != NULL && ir_operand(r, 1)->next == NULL) {
      if (ir_omp_same(ir_omp_strip(ir_operand(r, 0)), x)) { *rhs = ir_operand(r, 1); return x; }
      if (ir_omp_same(ir_omp_strip(ir_operand(r, 1)), x)) { *rhs = ir_operand(r, 0); return x; }
    }
  }
  return NULL;
}

/* The front end writes `x += f()` as `t = f(), x += t`, and the destructors of the operand's temporaries after that. The
   update is the last assignment of the list; what is before it is lowered here, what is after it waits for the end. */
#define IR_OMP_AFTER 32
static an_expr_node_ptr ir_omp_after[IR_OMP_AFTER];
static int ir_omp_nafter, ir_omp_split;       /* split: a part of the statement has been lowered */

static int ir_omp_flat(an_expr_node_ptr e, an_expr_node_ptr *out, int n)
{
  an_expr_node_ptr x = ir_omp_strip(e);
  if (ir_omp_opk(x) != (int)eok_comma) {
    if (n < IR_OMP_AFTER) out[n] = e;
    return n + 1;
  }
  return ir_omp_flat(ir_operand(x, 1), out, ir_omp_flat(ir_operand(x, 0), out, n));
}

/* Is e the front end's note of whether a temporary has to be destroyed, `t = 0`? */
static int ir_omp_is_note(an_expr_node_ptr e)
{
  an_expr_node_ptr v = ir_omp_opk(e) == (int)eok_assign ? ir_omp_strip(ir_operand(e, 0)) : NULL, c = v != NULL ? ir_omp_strip(ir_operand(e, 1)) : NULL;
  return v != NULL && v->kind == enk_variable && v->variant.variable.ptr->source_corresp.name == NULL && c != NULL && c->kind == enk_constant;
}

static an_expr_node_ptr ir_omp_comma(an_expr_node_ptr e)
{
  an_expr_node_ptr list[IR_OMP_AFTER];
  int n = ir_omp_flat(e, list, 0), i, at = -1;
  if (n == 1 || n > IR_OMP_AFTER) return ir_omp_strip(e);
  for (i = 0; i < n; i++) {
    int k = ir_omp_opk(ir_omp_strip(list[i]));
    if ((k == (int)eok_assign || ir_omp_is_upd(k)) && (at < 0 || !ir_omp_is_note(ir_omp_strip(list[i])))) at = i;
  }
  if (at < 0) return ir_omp_strip(e);
  if (at > 0) ir_omp_split = 1;
  for (i = 0; i < at; i++) (void)ir_rval(list[i]);
  for (i = at + 1; i < n && ir_omp_nafter < IR_OMP_AFTER; i++) ir_omp_after[ir_omp_nafter++] = list[i];
  return ir_omp_strip(list[at]);
}

/* The expressions of the statement s: `x = e;`, `if (c) x = d; else v = x;`, or a block of such. */
#define IR_OMP_ROOTS 8
static int ir_omp_roots(a_statement_ptr s, an_expr_node_ptr *out, int n)
{
  a_statement_ptr t;
  if (s == NULL || n < 0) return n;
  if (s->kind == stmk_empty) return n;
  if (s->kind == stmk_block) {
    for (t = s->variant.block.statements; t != NULL; t = t->next) n = ir_omp_roots(t, out, n);
    return n;
  }
  if ((s->kind != stmk_expr && s->kind != stmk_if) || n == IR_OMP_ROOTS) return -1;
  out[n++] = s->expr;
  return s->kind == stmk_expr ? n : ir_omp_roots(s->variant.if_stmt.else_statement, out, ir_omp_roots(s->variant.if_stmt.then_statement, out, n));
}

/* The object that the innermost assignment in e changes; NULL: there is none. */
static an_expr_node_ptr ir_omp_changed(an_expr_node_ptr e)
{
  an_expr_node_ptr p, x;
  int k;
  if (e == NULL) return NULL;
  if (e->kind == enk_object_lifetime) return ir_omp_changed(e->variant.object_lifetime.expr);
  if (e->kind != enk_operation) return NULL;
  k = ir_omp_opk(e);
  if (k == (int)eok_call) return NULL;
  for (p = e->variant.operation.operands; p != NULL; p = p->next) if ((x = ir_omp_changed(p)) != NULL) return x;
  if (k != (int)eok_assign && !ir_omp_is_upd(k)) return NULL;
  x = ir_operand(e, 0);
  return x != NULL && x->kind == enk_variable && x->variant.variable.ptr->source_corresp.name == NULL ? NULL : x;      /* not a temporary of the front end */
}

static int ir_omp_has(an_expr_node_ptr e, an_expr_node_ptr x)
{
  an_expr_node_ptr p;
  if (e == NULL) return 0;
  if (ir_omp_same(e, x)) return 1;
  if (e->kind == enk_object_lifetime) return ir_omp_has(e->variant.object_lifetime.expr, x);
  if (e->kind == enk_operation) for (p = e->variant.operation.operands; p != NULL; p = p->next) if (ir_omp_has(p, x)) return 1;
  return 0;
}

/* What the statement assigns: a value that depends on it is no value from before. */
static an_expr_node_ptr ir_omp_set[16];
static int ir_omp_nset;

static void ir_omp_sets(an_expr_node_ptr e)
{
  an_expr_node_ptr p;
  if (e == NULL) return;
  if (e->kind == enk_object_lifetime) { ir_omp_sets(e->variant.object_lifetime.expr); return; }
  if (e->kind != enk_operation) return;
  if (ir_omp_opk(e) == (int)eok_assign || ir_omp_is_upd(ir_omp_opk(e))) {
    if (ir_omp_nset < 16) ir_omp_set[ir_omp_nset] = ir_operand(e, 0);
    ir_omp_nset++;
  }
  for (p = e->variant.operation.operands; p != NULL; p = p->next) ir_omp_sets(p);
}

static int ir_omp_depends(an_expr_node_ptr e)
{
  int i;
  if (ir_omp_nset > 16) return 1;
  for (i = 0; i < ir_omp_nset; i++) if (ir_omp_has(e, ir_omp_set[i])) return 1;
  return 0;
}

/* The values in e that x is not part of, computed once and before: the largest such expressions that are more than a name. */
static void ir_omp_before(an_expr_node_ptr e, an_expr_node_ptr x)
{
  an_expr_node_ptr p;
  int k = ir_omp_opk(e);
  if (e == NULL || ir_omp_same(e, x)) return;
  if (e->kind == enk_object_lifetime) { ir_omp_before(e->variant.object_lifetime.expr, x); return; }
  if (e->kind != enk_operation) return;
  if (!ir_omp_has(e, x) && !e->is_lvalue && (ir_is_integer(e->type) || ir_is_float(e->type) || ir_is_pointer(e->type)) && !ir_omp_depends(e) && ir_omp_nsub < 31) {
    ir_omp_subs[ir_omp_nsub].v = ir_rval(e);
    ir_omp_subs[ir_omp_nsub].addr = 0;
    ir_omp_subs[ir_omp_nsub++].e = e;
    return;
  }
  p = e->variant.operation.operands;
  if (k == (int)eok_assign && p != NULL && !ir_omp_same(p, x)) p = p->next;      /* v = ... */
  for (; p != NULL; p = p->next) ir_omp_before(p, x);
}

/* The `if` of an atomic compare: C has a block around it. */
static a_statement_ptr ir_omp_the_if(a_statement_ptr s)
{
  a_statement_ptr t, r;
  if (s->kind == stmk_if) return s;
  if (s->kind == stmk_block) for (t = s->variant.block.statements; t != NULL; t = t->next) if ((r = ir_omp_the_if(t)) != NULL) return r;
  return NULL;
}

/* `x == e` of an atomic compare compares the bytes, as the machine's operation does, also for floating point: 0.0 is not -0.0. The value of
   each such comparison of x, whose value is at `at`, is computed here. */
static void ir_omp_bits(an_expr_node_ptr e, an_expr_node_ptr x, ir_val at)
{
  an_expr_node_ptr p, a, b;
  if (e == NULL) return;
  if (e->kind == enk_object_lifetime) { ir_omp_bits(e->variant.object_lifetime.expr, x, at); return; }
  if (e->kind != enk_operation) return;
  a = ir_operand(e, 0);
  b = ir_operand(e, 1);
  if (ir_omp_opk(e) == (int)eok_eq && a != NULL && b != NULL && (ir_is_float(a->type) || ir_is_x87(a->type)) && (ir_omp_same(a, x) || ir_omp_same(b, x)) && ir_omp_nsub < 31) {
    ir_val o = ir_temp(at.t), v = ir_rval(ir_omp_same(a, x) ? b : a);
    int i, n = (int)ir_size_of(at.t);
    char *r = NULL;
#if !defined(__aarch64__)
    if (ir_is_x87(at.t)) n = 10;      /* the rest is padding */
#endif
    ir_store(at.t, o.s, v.s, 0);
    for (i = 0; i < n; i += 8) {
      const char *ut = ir_uty(n - i >= 8 ? 8 : n - i), *pt = ir_fmt("(ptr %s)", ut);
      char *w[2], *q;
      int k;
      for (k = 0; k < 2; k++) {
        const char *s = k ? o.s : at.s;
        if (i > 0) s = ir_let(pt, ir_fmt("(i2p %s %s)", pt, ir_o2("wadd", "unsigned_long", ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", s)), ir_fmt("(const unsigned_long %d)", i))));
        w[k] = ir_let(ut, ir_fmt("(load %s %s)", ut, s));
      }
      q = ir_let("int", ir_fmt("(iconv int %s)", ir_let("bool", ir_fmt("(eq %s %s %s)", ut, w[0], w[1]))));
      r = r == NULL ? q : ir_o2("and", "int", r, q);
    }
    ir_omp_subs[ir_omp_nsub].v = ir_mk_value(strcmp(ir_valtext(e->type), "bool") == 0 ? ir_let("bool", ir_fmt("(ne int %s (const int 0))", r)) : ir_cv(ir_valtext(e->type), r), e->type);
    ir_omp_subs[ir_omp_nsub].addr = 0;
    ir_omp_subs[ir_omp_nsub++].e = e;
    return;
  }
  for (p = e->variant.operation.operands; p != NULL; p = p->next) ir_omp_bits(p, x, at);
}

/* An atomic of any other form that changes one object: the statement runs with a copy of the object until nothing else has changed it in between. */
static int ir_omp_atomic_any(ir_omp_dir *o, a_statement_ptr s)
{
  int d = ir_depth, n, i, k, sz, cmp = ir_omp_find(o, "compare") != NULL;
  an_expr_node_ptr e[IR_OMP_ROOTS], x = NULL;
  const char *ut;
  char *was, *now;
  ir_val at, tmp, found;
  a_type_ptr et;
  n = ir_omp_roots(s, e, 0);
  
  if (n <= 0 || ir_omp_split || ir_omp_nafter != 0) return 0;
  if (n > 1) {                        /* { r = x == e; if (r) x = d; } and the like: x is what the `if` changes */
    a_statement_ptr t = ir_omp_the_if(s);
    if (t != NULL) {
      an_expr_node_ptr in[IR_OMP_ROOTS];
      if (!cmp || ir_omp_roots(t->variant.if_stmt.then_statement, in, 0) != 1) return 0;
      x = ir_omp_changed(in[0]);
    } else if (n == 2) {                /* { v = x; x = ...; } or { x = ...; v = x; } */
      an_expr_node_ptr a = ir_omp_changed(e[0]), b = ir_omp_changed(e[1]), t0 = ir_omp_strip(e[0]), t1 = ir_omp_strip(e[1]);
      if (a == NULL || b == NULL) return 0;
      if (ir_omp_opk(t0) == (int)eok_assign && ir_omp_same(ir_omp_strip(ir_operand(t0, 1)), b)) x = b;
      else if (ir_omp_opk(t1) == (int)eok_assign && ir_omp_same(ir_omp_strip(ir_operand(t1, 1)), a)) x = a;
    }
  } else x = ir_omp_changed(e[0]);
  if (x == NULL || (x->kind != enk_variable && x->kind != enk_operation)) return 0;
  at = ir_lval(x);
  et = at.t;
  sz = (int)ir_size_of(et);
  if (at.bf_unit != 0 || !(ir_is_integer(et) || ir_is_float(et) || ir_is_pointer(et)) || ir_is_i128(et) || (sz != 1 && sz != 2 && sz != 4 && sz != 8)) {
    if (ir_is_aggregate(et)) return 0;
    ir_omp_call("GOMP_atomic_start", "");
    ir_omp_nsub = 0;
    if (cmp && ir_is_x87(et)) for (i = 0; i < n; i++) ir_omp_bits(e[i], x, at);
    ir_omp_plain(s, NULL, 0, d);
    ir_omp_nsub = 0;
    ir_omp_call("GOMP_atomic_end", "");
    return 1;
  }
  ut = ir_uty(sz);
  ir_omp_nsub = 0;
  ir_omp_nset = 0;
  for (i = 0; i < n; i++) ir_omp_sets(e[i]);
  for (i = 0; i < n; i++) ir_omp_before(e[i], x);
  k = ir_omp_nsub;
  tmp = ir_temp(et);
  for (i = 0; i < n; i++) ir_omp_replace(e[i], x, ir_mk_addr(tmp.s, et, 0));
  if (ir_omp_nsub == k || ir_omp_nsub >= 31) { ir_omp_nsub = 0; return 0; }
  found = ir_temp(integer_type((an_integer_kind)(sz == 1 ? ik_unsigned_char : sz == 2 ? ik_unsigned_short : sz == 4 ? ik_unsigned_int : ik_unsigned_long)));
  ir_emit(ir_fmt("(store %s %s %s)", ut, found.s, ir_let(ut, ir_fmt("(call %s &\"__atomic_load_%d\" %s (const int 5))", ut, sz, at.s))));
  ir_line(d, "(loop");
  ir_line(d + 1, "(body");
  ir_depth = d + 2;
  was = ir_let(ut, ir_fmt("(load %s %s)", ut, found.s));
  ir_emit(ir_fmt("(store %s %s %s)", ut, tmp.s, was));
  if (cmp && ir_is_float(et)) for (i = 0; i < n; i++) ir_omp_bits(e[i], x, tmp);
  ir_omp_plain(s, NULL, 0, d + 2);
  ir_depth = d + 2;
  now = ir_let(ut, ir_fmt("(load %s %s)", ut, tmp.s));
  if (cmp) ir_emit(ir_fmt("(if %s (then (break)) (else))", ir_let("bool", ir_fmt("(eq %s %s %s)", ut, was, now))));      /* a read is enough */
  ir_emit(ir_fmt("(if %s (then (break)) (else))",
                 ir_let("bool", ir_fmt("(call bool &\"__atomic_compare_exchange_%d\" %s %s %s (const int 0) (const int 5) (const int 5))", sz, at.s, found.s, now))));
  ir_close(1);
  ir_line(d + 1, "(step)");
  ir_close(1);
  ir_depth = d;
  ir_omp_nsub = 0;
  return 1;
}

static void ir_omp_atomic_do(ir_omp_dir *o, a_statement_ptr s)
{
  int d = ir_depth, cap = ir_omp_find(o, "capture") != NULL, rd = ir_omp_find(o, "read") != NULL, wr = ir_omp_find(o, "write") != NULL;
  int sz, n = 0, i, k;
  an_expr_node_ptr st[2] = { NULL, NULL }, x = NULL, rhs = NULL;
  const char *ut, *form = "the statement is not one of the forms of `atomic`";
  ir_val at, tmp, val, found;
  a_type_ptr et;
  if (ir_omp_find(o, "compare") != NULL) { if (!ir_omp_atomic_any(o, s) && !o->bad) ir_omp_refuse(o, form); return; }
  if (s->kind == stmk_block) {
    a_statement_ptr t;
    for (t = s->variant.block.statements; t != NULL; t = t->next) {
      if (t->kind == stmk_empty) continue;
      if (t->kind != stmk_expr || n == 2) { ir_omp_refuse(o, form); return; }
      st[n++] = ir_omp_strip(t->expr);
    }
  } else if (s->kind == stmk_expr) st[n++] = ir_omp_strip(s->expr);
  if (n == 0 || (n == 2 && !cap)) { ir_omp_refuse(o, form); return; }
  for (i = 0; i < n && !rd && !wr; i++) if (ir_omp_opk(st[i]) == (int)eok_comma || (ir_omp_opk(st[i]) == (int)eok_assign && ir_omp_opk(ir_omp_strip(ir_operand(st[i], 1))) == (int)eok_comma)) {
    if (ir_omp_atomic_any(o, s)) return;
    break;
  }
  for (i = 0; i < n; i++) st[i] = ir_omp_comma(st[i]);
  if (rd) { if (ir_omp_opk(st[0]) == (int)eok_assign) x = ir_omp_strip(ir_operand(st[0], 1)); }
  else if (wr) { if (ir_omp_opk(st[0]) == (int)eok_assign) { x = ir_operand(st[0], 0); rhs = ir_operand(st[0], 1); } }
  else {
    for (i = 0; i < n && x == NULL; i++) {
      x = ir_omp_target(st[i], &rhs);
      if (x == NULL && cap && n == 1 && ir_omp_opk(st[i]) == (int)eok_assign) x = ir_omp_target(ir_omp_strip(ir_operand(st[i], 1)), &rhs);   /* v = x++; v = x += e */
    }
    if (x == NULL && cap && n == 2 && ir_omp_opk(st[0]) == (int)eok_assign && ir_omp_opk(st[1]) == (int)eok_assign &&
        ir_omp_same(ir_omp_strip(ir_operand(st[0], 1)), ir_operand(st[1], 0))) {   /* { v = x; x = e; } */
      x = ir_operand(st[1], 0);
      rhs = ir_operand(st[1], 1);
    }
  }
  if (x == NULL && !rd && !wr && ir_omp_atomic_any(o, s)) return;
  if (x == NULL || (x->kind != enk_variable && x->kind != enk_operation)) { ir_omp_refuse(o, form); return; }
  at = ir_lval(x);
  et = at.t;
  sz = (int)ir_size_of(et);
  if (at.bf_unit != 0 || !(ir_is_integer(et) || ir_is_float(et) || ir_is_pointer(et)) || ir_is_i128(et) || (sz != 1 && sz != 2 && sz != 4 && sz != 8)) {
    /* a bit-field, or wider than the machine's atomic operations: libgomp's lock, for every access to such an object */
    if (ir_is_aggregate(et)) { ir_omp_refuse(o, "an object of this type"); return; }
    ir_omp_call("GOMP_atomic_start", "");
    for (i = 0; i < n; i++) (void)ir_rval(st[i]);
    ir_omp_call("GOMP_atomic_end", "");
    return;
  }
  ut = ir_uty(sz);
  ir_omp_nsub = 0;
  tmp = ir_temp(et);
  if (rhs != NULL) {                  /* the operand, once, before the object is read */
    val = ir_rval(rhs);
    ir_omp_subs[ir_omp_nsub].e = rhs;
    ir_omp_subs[ir_omp_nsub].addr = 0;
    ir_omp_subs[ir_omp_nsub++].v = val;
  }
  k = ir_omp_nsub;
  for (i = 0; i < n; i++) {
    an_expr_node_ptr p;
    for (p = st[i]->variant.operation.operands; p != NULL; p = p->next) if (p != rhs) ir_omp_replace(p, x, ir_mk_addr(tmp.s, et, 0));
  }
  if (ir_omp_nsub == k) { ir_omp_refuse(o, form); ir_omp_nsub = 0; return; }
  if (rd || wr) {
    if (rd) ir_emit(ir_fmt("(store %s %s %s)", ut, tmp.s, ir_let(ut, ir_fmt("(call %s &\"__atomic_load_%d\" %s (const int 5))", ut, sz, at.s))));
    (void)ir_rval(st[0]);
    if (wr) ir_emit(ir_fmt("(eval (call void &\"__atomic_store_%d\" %s %s (const int 5)))", sz, at.s, ir_let(ut, ir_fmt("(load %s %s)", ut, tmp.s))));
    ir_omp_nsub = 0;
    return;
  }
  found = ir_temp(integer_type((an_integer_kind)(sz == 1 ? ik_unsigned_char : sz == 2 ? ik_unsigned_short : sz == 4 ? ik_unsigned_int : ik_unsigned_long)));
  ir_emit(ir_fmt("(store %s %s %s)", ut, found.s, ir_let(ut, ir_fmt("(call %s &\"__atomic_load_%d\" %s (const int 5))", ut, sz, at.s))));
  ir_line(d, "(loop");
  ir_line(d + 1, "(body");
  ir_depth = d + 2;
  ir_emit(ir_fmt("(store %s %s %s)", ut, tmp.s, ir_let(ut, ir_fmt("(load %s %s)", ut, found.s))));
  for (i = 0; i < n; i++) (void)ir_rval(st[i]);
  {
    char *nv = ir_let(ut, ir_fmt("(load %s %s)", ut, tmp.s));
    char *ok = ir_let("bool", ir_fmt("(call bool &\"__atomic_compare_exchange_%d\" %s %s %s (const int 0) (const int 5) (const int 5))", sz, at.s, found.s, nv));
    ir_emit(ir_fmt("(if %s (then (break)) (else))", ok));
  }
  ir_close(1);
  ir_line(d + 1, "(step)");
  ir_close(1);
  ir_depth = d;
  ir_omp_nsub = 0;
}

/* The temporaries of the statement live until its end. */
static a_statement_ptr ir_omp_last;      /* the update statement inside a block, and its directive */
static ir_omp_dir *ir_omp_last_dir;

static void ir_omp_atomic(ir_omp_dir *o, a_statement_ptr s)
{
  ir_tmp_scope tmps;
  int d = ir_depth, i;
  if (s->kind == stmk_block) {        /* the front end's block for a temporary with a destructor: { T t = ...; x += e; } */
    a_statement_ptr t = s->variant.block.statements, last = NULL;
    int inits = 0;
    for (; t != NULL; last = t, t = t->next) inits += t->kind == stmk_init;
    if (inits > 0 && last->kind == stmk_expr) {
      ir_omp_last = last;
      ir_omp_last_dir = o;
      ir_omp_raw = s;
      ir_stmt(s, d);
      ir_depth = d;
      return;
    }
  }
  ir_tmp_begin(&tmps);
  ir_omp_nafter = ir_omp_split = 0;
  ir_omp_same_calls++;
  ir_omp_atomic_do(o, s);
  ir_omp_same_calls--;
  for (i = 0; i < ir_omp_nafter; i++) (void)ir_rval(ir_omp_after[i]);
  ir_tmp_flush(&tmps, d);
  ir_tmp_end(&tmps, d);
  ir_depth = d;
}

/* ---- directives ---- */

/* copyin(LIST): each thread's copy of a threadprivate variable starts as the one of the thread that meets the construct. */
#define IR_OMP_COPYIN 64
static int ir_omp_copyin(ir_omp_dir *o, char **from, int inside)
{
  int i, k = 0, d;
  a_variable_ptr v;
  for (i = 0; i < o->ncl && !o->bad; i++) {
    int a = o->cl[i].a;
    if (strcmp(o->cl[i].name, "copyin") != 0) continue;
    while (a < o->cl[i].b) {
      char *item, *mine, *pt;
      an_expr_node_ptr at;
      a_type_ptr t;
      int e;
      for (e = a; e < o->cl[i].b && strcmp(o->tok[e], ",") != 0; e++) ;
      item = ir_omp_text(o, "", a, e);
      /* C++: the address as the program's code gets it: a thread's object is made at its first use */
      at = ir_omp_hid_expr(ir_fmt("C:%s", item));
      if (k == IR_OMP_COPYIN || (at == NULL && ((v = ir_omp_next_var(o, &a, o->cl[i].b)) == NULL || !ir_var_is_thread(v) || ir_omp_isref(v)))) {
        ir_omp_refuse(o, ir_fmt("`copyin(%s)`, which is not threadprivate", item));
        return 0;
      }
      a = e + 1;
      if (at != NULL) {
        while (at->kind == enk_operation && at->variant.operation.kind == (an_expr_operator_kind)eok_cast && ir_is_void(at->type)) at = ir_operand(at, 0);
        t = skip_typerefs(at->type)->variant.pointer.type;
        mine = ir_omp_hid_value(at).s;
      } else {
        t = v->type;
        mine = ir_var_addr(v, t, 0).s;
      }
      pt = ir_omp_ptr(t);
      if (!inside) from[k] = ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", mine));
      else {
        d = ir_depth;
        ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(ne unsigned_long %s %s)", ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", mine)), from[k]))));
        ir_line(d + 1, "(then");
        ir_depth = d + 2;
        if (ir_omp_is_cls(ir_omp_elem(t))) ir_omp_class_op(o, "asgn", item, mine, ir_let(pt, ir_fmt("(i2p %s %s)", pt, from[k])));
        else ir_omp_assign(t, mine, ir_let(pt, ir_fmt("(i2p %s %s)", pt, from[k])));
        ir_close(2);
        ir_depth = d;
      }
      k++;
    }
  }
  return k;
}


static void ir_omp_dir_do(ir_omp_dir *o, a_statement_ptr s, a_pragma_ptr *p, int n);

enum { IR_OMP_LEVELS = 64 };

/* in: the rest of a combined directive (parallel master ...), done inside, or NULL */
static void ir_omp_parallel_with(ir_omp_dir *o, ir_omp_dir *in, a_statement_ptr s, a_pragma_ptr *p, int n)
{
  int teams = ir_omp_in_teams, k, strict = 0, warn = 0, inner = 0;      /* inner: the numbers for the regions inside (be/nfcxx_ompnest.c) */
  char *want = NULL, *next[IR_OMP_LEVELS], *args;
  char *said = NULL;      /* num_threads(strict: N): the message when there are not so many */
  char *nth = ir_dup("(const unsigned_int 0)"), *c = NULL, *from[IR_OMP_COPYIN];
  ir_omp_clause *cl;
  ir_omp_copy *mark = ir_omp_copies;
  ir_omp_ctx ctx;
  ir_omp_out out;
  if ((cl = ir_omp_find(o, "num_threads")) != NULL) {
    int a = cl->a, i, depth = 0;
    if (a + 1 < cl->b && strcmp(o->tok[a + 1], ":") == 0 && (strcmp(o->tok[a], "strict") == 0 || strcmp(o->tok[a], "relaxed") == 0)) {
      strict = strcmp(o->tok[a], "strict") == 0;
      a += 2;
    }
    for (i = a; i < cl->b; i++) {
      if (depth == 0 && strcmp(o->tok[i], ",") == 0) {
        if (inner == IR_OMP_LEVELS) { ir_omp_refuse(o, "`num_threads` with so many numbers"); return; }
        if (inner == 0) nth = ir_cv("unsigned_int", ir_omp_value(o, a, i)); else next[inner - 1] = ir_cv("long", ir_omp_value(o, a, i));
        inner++;
        a = i + 1;
      }
      depth += strchr("([{", o->tok[i][0]) != NULL ? 1 : strchr(")]}", o->tok[i][0]) != NULL ? -1 : 0;
    }
    if (inner == 0) nth = ir_cv("unsigned_int", ir_omp_value(o, a, cl->b)); else next[inner - 1] = ir_cv("long", ir_omp_value(o, a, cl->b));
    want = nth;
  }
  if ((cl = ir_omp_find(o, "severity")) != NULL) {
    if (cl->a + 1 != cl->b || (strcmp(o->tok[cl->a], "warning") != 0 && strcmp(o->tok[cl->a], "fatal") != 0)) { ir_omp_refuse(o, "`severity` that is not `warning` or `fatal`"); return; }
    warn = strcmp(o->tok[cl->a], "warning") == 0;
  }
  if ((cl = ir_omp_find(o, "message")) != NULL) {
    an_expr_node_ptr e = ir_omp_hid_expr(ir_omp_text(o, "A:", cl->a, cl->b));
    if (e == NULL) { ir_omp_refuse(o, "its message"); return; }
    if (strict) said = ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", ir_omp_hid_value(e).s));
  }
  if (ir_omp_if(o, "parallel", &c)) {
    ir_val t = ir_temp(integer_type((an_integer_kind)ik_unsigned_int));
    ir_emit(ir_fmt("(store unsigned_int %s (const unsigned_int 1))", t.s));
    ir_emit(ir_fmt("(if %s (then (store unsigned_int %s %s)))", c, t.s, nth));
    nth = ir_let("unsigned_int", ir_fmt("(load unsigned_int %s)", t.s));
  }
  k = ir_omp_copyin(o, from, 0);
  if (o->bad) return;
  ir_omp_find_sections(o);
  args = nth;
  if (inner > 0) {
    char *arr = ir_omp_longs("num_threads", inner);
    int i;
    for (i = 0; i < inner; i++) ir_emit(ir_fmt("(store long %s %s)", ir_omp_long_at(arr, i), next[i]));
    args = ir_fmt("%s %s (const long %d)", nth, arr, inner);
  }
  out = ir_omp_open(o, "parallel", args);
  ir_omp_level++;
  ir_omp_in_teams = 2;
  ir_omp_push(&ctx, IR_OMP_C_PARALLEL);
  if (strict) {      /* no thread goes on before the first one has said so */
    int d = ir_depth;
    ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(ne unsigned_int %s %s)", ir_cv("unsigned_int", ir_let("int", "(call int &\"omp_get_num_threads\")")), want))));
    ir_line(d + 1, "(then");
    ir_line(d + 2, ir_fmt("(if %s", ir_let("bool", ir_fmt("(eq int %s (const int 0))", ir_let("int", "(call int &\"omp_get_thread_num\")")))));
    ir_line(d + 3, "(then");
    ir_depth = d + 4;
    ir_omp_call(warn ? "GOMP_warning" : "GOMP_error", ir_fmt("%s (const unsigned_long %s)", said != NULL ? ir_let("(ptr void)", ir_fmt("(i2p (ptr void) %s)", said)) : "(null (ptr void))", said != NULL ? "18446744073709551615" : "0"));
    ir_close(2);
    ir_depth = d + 2;
    ir_omp_call("GOMP_barrier", "");
    ir_close(2);
    ir_depth = d;
  }
  if (k > 0) {
    (void)ir_omp_copyin(o, from, 1);
    ir_omp_call("GOMP_barrier", "");
  }
  /* a loop's bounds are read before its variable is private: the clauses of the loop are applied by ir_omp_for */
  ir_omp_no_private = strcmp(o->name, "parallel") != 0 && s->kind == stmk_for ? ir_omp_loop_var(s) : NULL;
  ir_omp_first_later = in == NULL && strcmp(o->name, "parallel") != 0;
  ir_omp_data(o, "|private|firstprivate|reduction|", mark);
  ir_omp_first_later = 0;
  if (!o->bad) ir_omp_first_barrier(mark);
  ctx.copies = ir_omp_copies;
  ir_omp_no_private = NULL;
  if (!o->bad) {
    if (in != NULL) { in->d = ir_depth; ir_omp_dir_do(in, s, p, n); }
    else if (strcmp(o->name, "parallel") == 0) ir_omp_plain(s, p, n, ir_depth);
    else if (n > 0 && strcmp(o->name, "parallel sections") == 0) ir_omp_refuse(o, "another directive between it and its statement");
    else {
      ir_omp_under = p;
      ir_omp_nunder = n;
      if (strcmp(o->name, "parallel sections") == 0) ir_omp_sections(o, s, 1);
      else ir_omp_for(o, s, 1, 1);
    }
  }
  ir_depth = out.d + 2;
  ir_omp_pop(&ctx);
  if (!o->bad) ir_omp_reductions(o, mark);
  ir_omp_drop(mark);
  ir_omp_level--;
  ir_omp_in_teams = teams;
  ir_omp_shut(o, &out, IR_OMP_TEAM);
}

static void ir_omp_parallel(ir_omp_dir *o, a_statement_ptr s, a_pragma_ptr *p, int n) { ir_omp_parallel_with(o, NULL, s, p, n); }

/* The items of the depend clauses, or of depobj(ITEM); the kinds are those of an omp_depend_t (IR_OMP_DEPOBJ: the item is one). */
#define IR_OMP_DEPS 128
enum { IR_OMP_DEPOBJ = 0, IR_OMP_DEP_IN = 1, IR_OMP_DEP_OUT = 2, IR_OMP_DEP_INOUT = 3, IR_OMP_DEP_MUTEX = 4, IR_OMP_DEP_SET = 5 };
typedef struct ir_omp_dep { int kind; char *addr; } ir_omp_dep;

static int ir_omp_dep_kind(const char *s)
{
  static const char *const k[] = { "depobj", "in", "out", "inout", "mutexinoutset", "inoutset" };
  int i;
  for (i = 0; i < 6; i++) if (strcmp(k[i], s) == 0) return i;
  return -1;
}

static int ir_omp_depends(ir_omp_dir *o, const char *name, ir_omp_dep *dep)
{
  int i, n = 0;
  for (i = 0; i < o->ncl && !o->bad; i++) {
    ir_omp_clause *c = &o->cl[i];
    int a = c->a, w = 0;
    if (strcmp(c->name, name) != 0) continue;
    if (strcmp(name, "depend") == 0) {
      w = a + 1 < c->b && strcmp(o->tok[a + 1], ":") == 0 ? ir_omp_dep_kind(o->tok[a]) : -1;
      if (w < 0) { ir_omp_refuse(o, "`depend` of this kind"); return 0; }
      a += 2;
    }
    while (a < c->b && !o->bad) {
      a_variable_ptr v = ir_omp_var(o->tok[a]);
      a_type_ptr t;
      char *p;
      an_expr_node_ptr he;
      int e = a, depth = 0;
      for (; e < c->b && (depth > 0 || strcmp(o->tok[e], ",") != 0); e++) depth += strchr("([", o->tok[e][0]) != NULL ? 1 : strchr(")]", o->tok[e][0]) != NULL ? -1 : 0;
      if ((he = ir_omp_hid_expr(ir_omp_text(o, "A:", a, e))) != NULL) {
        if (n == IR_OMP_DEPS) { ir_omp_refuse(o, "too many items in `depend`"); return 0; }
        dep[n].kind = w;
        dep[n++].addr = ir_omp_hid_value(he).s;
        a = e + 1;
        continue;
      }
      if (strcmp(ir_omp_text(o, "", a, e), "omp_all_memory") == 0 && (w == IR_OMP_DEP_OUT || w == IR_OMP_DEP_INOUT)) {
        if (n == IR_OMP_DEPS) { ir_omp_refuse(o, "too many items in `depend`"); return 0; }
        dep[n].kind = w;
        dep[n++].addr = ir_dup("(null (ptr void))");
        a = e + 1;
        continue;
      }
      if (v == NULL) { ir_omp_refuse(o, ir_fmt("`%s` is not a variable of the function or the file", o->tok[a])); return 0; }
      t = v->type;
      p = ir_var_addr(v, t, 0).s;
      if (ir_is_ref_type(t)) { p = ir_load(ir_mk_addr(p, t, 0)).s; t = skip_typerefs(t)->variant.pointer.type; }
      a++;
      while (a < c->b && strcmp(o->tok[a], "[") == 0) {
        int colon = -1;      /* an array section [FIRST:COUNT]: the address of its first element, as in gcc */
        a_type_ptr st = skip_typerefs(t);
        for (e = a + 1, depth = 0; e < c->b; e++) {
          if (strcmp(o->tok[e], "[") == 0) depth++;
          else if (strcmp(o->tok[e], "]") == 0 && depth-- == 0) break;
          else if (strcmp(o->tok[e], ":") == 0 && depth == 0 && colon < 0) colon = e;
        }
        if (st->kind == tk_pointer) { p = ir_load(ir_mk_addr(p, t, 0)).s; t = st->variant.pointer.type; }
        else if (st->kind == tk_array) t = st->variant.array.element_type;
        else { ir_omp_refuse(o, "an item of `depend`"); return 0; }
        p = ir_elem_addr(p, colon == a + 1 ? ir_dup("(const long 0)") : ir_omp_value(o, a + 1, colon < 0 ? e : colon), t, 0).s;
        a = e + 1;
      }
      if (a < c->b && strcmp(o->tok[a], ",") != 0) { ir_omp_refuse(o, "an item of `depend`"); return 0; }
      a++;
      if (n == IR_OMP_DEPS) { ir_omp_refuse(o, "too many items in `depend`"); return 0; }
      dep[n].kind = w;
      dep[n++].addr = p;
    }
  }
  return o->bad ? 0 : n;
}

/* depend(KIND: ITEM, ...): libgomp's array: the number of items, of the out and inout ones, and the addresses, those first. With other
   kinds: 0, the numbers of all items and of the out and inout, the mutexinoutset and the in ones, the addresses in this order, and
   then those of omp_depend_t objects, one made here for an inoutset item. */
static char *ir_omp_depend_made;       /* the array that the last ir_omp_depend made with malloc, for ir_omp_depend_end */

static void ir_omp_depend_end(char *made)
{
  if (made != NULL) ir_omp_call(C_dialect == C_dialect_cplusplus ? "_ZdlPv" : "free", made);
}

static char *ir_omp_depend(ir_omp_dir *o)
{
  ir_omp_dep dep[IR_OMP_DEPS];
  int cnt[5] = { 0, 0, 0, 0, 0 }, n, i, k, j = 0, head;
  char *arr, *key = ir_dup("DI:");
  ir_omp_depend_made = NULL;
  for (i = k = 0; i < o->ncl; i++) {       /* with an iterator: the front end's code makes the array (nfcxx_omp_depend_iterators) */
    ir_omp_clause *c = &o->cl[i];
    if (strcmp(c->name, "depend") != 0) continue;
    key = ir_fmt("%s|", ir_omp_text(o, key, c->a, c->b));
    if (c->a + 1 < c->b && strcmp(o->tok[c->a], "iterator") == 0 && strcmp(o->tok[c->a + 1], "(") == 0) k = 1;
  }
  if (k) {
    an_expr_node_ptr he = ir_omp_hid_expr(key);
    if (he == NULL) { ir_omp_refuse(o, "`depend` with an iterator that is not understood"); return NULL; }
    ir_omp_depend_made = ir_let("(ptr void)", ir_fmt("(bitcast (ptr void) %s)", ir_omp_hid_value(he).s));
    return ir_omp_depend_made;
  }
  n = ir_omp_depends(o, "depend", dep);
  if (n == 0) return NULL;
  for (i = 0; i < n; i++) {        /* out, mutexinoutset, in, inoutset, depobj */
    k = dep[i].kind;
    dep[i].kind = k == IR_OMP_DEP_IN ? 2 : k == IR_OMP_DEP_MUTEX ? 1 : k == IR_OMP_DEP_SET ? 3 : k == IR_OMP_DEPOBJ ? 4 : 0;
    cnt[dep[i].kind]++;
  }
  head = cnt[1] + cnt[3] + cnt[4] > 0 ? 5 : 2;
  for (i = 0; head == 5 && i < n; i++)
    if (dep[i].kind == 0 && strcmp(dep[i].addr, "(null (ptr void))") == 0) { dep[i].kind = 3; cnt[0]--; cnt[3]++; }      /* omp_all_memory: here only as an omp_depend_t */
  arr = ir_omp_longs("depend", n + head);
  if (head == 5) ir_emit(ir_fmt("(store long %s (const long 0))", ir_omp_long_at(arr, j++)));
  ir_emit(ir_fmt("(store long %s (const long %d))", ir_omp_long_at(arr, j++), n));
  for (k = 0; k < (head == 5 ? 3 : 1); k++) ir_emit(ir_fmt("(store long %s (const long %d))", ir_omp_long_at(arr, j++), cnt[k]));
  for (k = 0; k < 5; k++)
    for (i = 0; i < n; i++) {
      char *a;
      if (dep[i].kind != k) continue;
      a = ir_let("long", ir_fmt("(p2i long %s)", dep[i].addr));
      if (k == 3) {
        char *obj = ir_omp_longs("depobj", 2);
        ir_emit(ir_fmt("(store long %s %s)", ir_omp_long_at(obj, 0), a));
        ir_emit(ir_fmt("(store long %s (const long %d))", ir_omp_long_at(obj, 1), strcmp(dep[i].addr, "(null (ptr void))") == 0 ? IR_OMP_DEP_INOUT : IR_OMP_DEP_SET));
        a = ir_let("long", ir_fmt("(p2i long %s)", obj));
      }
      ir_emit(ir_fmt("(store long %s %s)", ir_omp_long_at(arr, j++), a));
    }
  return arr;
}

/* depobj(O) depend(KIND: X), update(KIND) or destroy: an omp_depend_t is an address and a kind */
static void ir_omp_depobj(ir_omp_dir *o)
{
  ir_omp_dep obj[IR_OMP_DEPS], dep[IR_OMP_DEPS];
  ir_omp_clause *u = ir_omp_find(o, "update");
  char *at, *pl = ir_dup("(ptr long)");
  int n = ir_omp_depends(o, "()", obj), k = 0, has = ir_omp_find(o, "depend") != NULL;
  ir_omp_only(o, "|()|depend|update|destroy|");
  if (o->bad) return;
  if (n != 1 || has + (u != NULL) + (ir_omp_find(o, "destroy") != NULL) != 1) { ir_omp_refuse(o, "not one of `depend`, `update` and `destroy` for one object"); return; }
  at = ir_let(pl, ir_fmt("(bitcast (ptr long) %s)", obj[0].addr));
  if (has) {
    n = ir_omp_depends(o, "depend", dep);
    if (o->bad) return;
    if (n != 1 || (k = dep[0].kind) == IR_OMP_DEPOBJ) { ir_omp_refuse(o, "`depend` of this kind"); return; }
    ir_emit(ir_fmt("(store long %s %s)", at, ir_let("long", ir_fmt("(p2i long %s)", dep[0].addr))));
  } else if (u != NULL && (u->a + 1 != u->b || (k = ir_omp_dep_kind(o->tok[u->a])) <= 0)) { ir_omp_refuse(o, "`update` of this kind"); return; }
  ir_emit(ir_fmt("(store long %s (const long %d))", ir_let("(ptr long)", ir_fmt("(offset %s 8)", at)), k));
}

/* The address of v's object, as a value. */
static char *ir_omp_home(a_variable_ptr v)
{
  char *op = ir_slots.e[ir_omp_slot_index(v)].op, *pt;
  if (ir_omp_isref(v)) return ir_load(ir_mk_addr(op, v->type, 0)).s;
  pt = ir_omp_ptr(v->type);
  return ir_let(pt, ir_fmt("(bitcast %s %s)", pt, op));
}

/* task, and taskloop: the loop s, whose iterations libgomp divides into tasks that each run a range of them. */
static void ir_omp_task(ir_omp_dir *o, a_statement_ptr s, a_pragma_ptr *p, int n, int loop)
{
  ir_omp_lin lins[IR_OMP_LINEARS];
  a_variable_ptr linv[IR_OMP_LINEARS];
  int nlins = 0;
  int d = ir_depth, i, flags, nl = 1, teams = ir_omp_in_teams;
  char *ifc = ir_dup("(const bool 1)"), *dep, *made, *fl, *prio = ir_dup("(const int 0)"), *num = NULL, *total = NULL, *range = NULL, *args;
  ir_omp_clause *cl;
  ir_omp_copy *mark = ir_omp_copies, *c;
  ir_omp_scope *scopes = ir_omp_scopes;
  ir_omp_loop l[IR_OMP_COLLAPSE], *real = l;       /* real: the program's loops */
  ir_omp_tiles tiles;
  int nreal = 0;
  ir_omp_ctx ctx;
  ir_omp_out out;
  ir_omp_firsts firsts;
  ir_omp_reg reds, ins;
  char *home[IR_OMP_FIRSTS], *back[IR_OMP_COLLAPSE];
  ir_omp_copy array[IR_OMP_FIRSTS];
  (void)ir_omp_if(o, loop ? "taskloop" : "task", &ifc);
  dep = ir_omp_depend(o);
  made = ir_omp_depend_made;
  flags = (ir_omp_find(o, "untied") != NULL ? 1 : 0) | (ir_omp_find(o, "mergeable") != NULL ? 4 : 0) | (dep != NULL ? 8 : 0) | (ir_omp_find(o, "detach") != NULL ? 1 << 13 : 0);
  if (loop) {
    flags |= 1 << 8;                                                  /* the numbers of the iterations go up */
    if ((ir_omp_find(o, "nogroup") != NULL && !ir_omp_asks(ir_omp_find(o, "nogroup"))) || ir_omp_find(o, "reduction") != NULL) flags |= 1 << 11;       /* with reduction the group is made here */
    cl = ir_omp_find(o, "grainsize");
    if (cl != NULL) flags |= 1 << 9;
    else cl = ir_omp_find(o, "num_tasks");
    num = ir_dup("(const unsigned_long 0)");
    if (cl != NULL) {
      int a = cl->a;
      if (a + 1 < cl->b && strcmp(o->tok[a], "strict") == 0 && strcmp(o->tok[a + 1], ":") == 0) { flags |= 1 << 14; a += 2; }
      num = ir_cv("unsigned_long", ir_omp_value(o, a, cl->b));
    }
  }
  fl = ir_fmt("(const unsigned_int %d)", flags);
  if (loop && !(flags & 1 << 11) && ir_omp_asks(cl = ir_omp_find(o, "nogroup")))
    fl = ir_o2("or", "unsigned_int", ir_o2("wmul", "unsigned_int", ir_cv("unsigned_int", ir_let("bool", ir_fmt("(ne long %s (const long 0))", ir_omp_value(o, cl->a, cl->b)))), "(const unsigned_int 2048)"), fl);
  if ((cl = ir_omp_find(o, "final")) != NULL) {
    char *b = ir_let("bool", ir_fmt("(ne long %s (const long 0))", ir_omp_value(o, cl->a, cl->b)));
    fl = ir_o2("or", "unsigned_int", ir_o2("wmul", "unsigned_int", ir_cv("unsigned_int", b), "(const unsigned_int 2)"), fl);
  }
  if ((cl = ir_omp_find(o, "priority")) != NULL) {
    prio = ir_cv("int", ir_omp_value(o, cl->a, cl->b));
    fl = ir_o2("or", "unsigned_int", fl, "(const unsigned_int 16)");
  }
  if (loop) fl = ir_o2("or", "unsigned_int", ir_o2("wmul", "unsigned_int", ir_cv("unsigned_int", ifc), "(const unsigned_int 1024)"), fl);
  if ((cl = ir_omp_find(o, "default")) != NULL && cl->a < cl->b && strcmp(o->tok[cl->a], "shared") != 0 && strcmp(o->tok[cl->a], "none") != 0 &&
      strstr(o->tok[cl->a], "private") == NULL) ir_omp_refuse(o, ir_fmt("`default(%s)`", o->tok[cl->a]));
  if (loop && !o->bad) {
    nl = ir_omp_count(o, "collapse");
    if (nl == 0) ir_omp_refuse(o, "`collapse` with this argument");
    if (!o->bad && ir_omp_loops(o, s, p, n, l, nl, &tiles, &real, &nreal)) total = ir_omp_total(l, nl);
    ir_omp_drop(mark);               /* the tasks have the copies of the loops' variables */
    range = ir_omp_longs("omp.range", 2);
  }
  ir_omp_find_firsts(o, &firsts);
  for (i = 0; loop && i < o->ncl && !o->bad; i++) {      /* linear(x): each task has x's value from before the loop, and sets it in each iteration */
    ir_omp_clause *q = &o->cl[i];
    int a = q->a, b, k;
    char *step;
    a_variable_ptr v;
    a_type_ptr vt;
    if (strcmp(q->name, "linear") != 0) continue;
    for (b = a; b < q->b && strcmp(o->tok[b], ":") != 0; b++) ;
    step = b < q->b ? ir_omp_value(o, b + 1, q->b) : ir_dup("(const long 1)");
    while (!o->bad && (v = ir_omp_next_var(o, &a, b)) != NULL) {
      for (k = 0; k < nreal && real[k].var != v; k++) ;
      if (k < nreal) continue;
      if (firsts.n == IR_OMP_FIRSTS || nlins == IR_OMP_LINEARS) { ir_omp_refuse(o, "too many items in `linear`"); break; }
      vt = skip_typerefs(ir_omp_isref(v) ? skip_typerefs(v->type)->variant.pointer.type : v->type);
      if (!ir_is_pointer(vt) && !is_integral_type(vt)) { ir_omp_refuse(o, ir_fmt("`linear(%s)`, which is not an integer or a pointer", ir_omp_item_text)); break; }
      lins[nlins].step = step;
      lins[nlins++].start = NULL;
      linv[nlins - 1] = v;
      firsts.item[firsts.n] = ir_omp_item_text;
      firsts.v[firsts.n++] = v;
    }
  }
  ir_omp_implicit_firsts(o, &firsts);
  if (o->bad) { ir_omp_leave(scopes); return; }
  if (loop) args = ir_fmt("%s %s %s %s %s", fl, num, prio, ir_cv("long", total), range);
  else args = ir_fmt("%s %s %s %s", ifc, fl, dep != NULL ? dep : "(null (ptr void))", prio);
  if ((cl = ir_omp_find(o, "detach")) != NULL) {      /* the task's data starts with the event (scripts/pathb-omp.rb) */
    int a = cl->a;
    a_variable_ptr v = ir_omp_next_var(o, &a, cl->b);
    if (v == NULL || a < cl->b) { ir_omp_refuse(o, "`detach` with this argument"); ir_omp_leave(scopes); return; }
    if (ir_omp_isref(v)) { ir_omp_refuse(o, "`detach` of a reference"); ir_omp_leave(scopes); return; }
    args = ir_fmt("%s %s", args, ir_var_addr(v, v->type, 0).s);
  }
  ir_omp_find_sections(o);
  /* where the last task writes a variable of which the tasks also have copies: its address is taken here */
  memset(home, 0, sizeof home);
  memset(back, 0, sizeof back);
  for (i = 0; loop && i < firsts.n; i++) if (ir_omp_lists(o, "lastprivate", firsts.v[i]) || (ir_omp_lists(o, "linear", firsts.v[i]) && !ir_omp_is_index(firsts.v[i]))) home[i] = ir_omp_home(firsts.v[i]);
  /* an array of variable length is copied by the thread that makes the task; the task frees the copy. (A taskloop's tasks share the data,
     so each of them copies.) */
  memset(array, 0, sizeof array);
  for (i = 0; i < firsts.n; i++)
    if ((array[i].count = ir_omp_vla(firsts.item[i])) != NULL) {
      ir_omp_copy *a = &array[i];
      a->t = ir_omp_vla_elem(firsts.v[i]);
      a->orig = a->copy = ir_omp_vla_at(firsts.v[i], ir_slots.e[ir_omp_slot_index(firsts.v[i])].op);
      a->cls = ir_omp_is_cls(a->t);
      a->item = firsts.item[i];
      if (loop) continue;
      a->copy = ir_omp_vla_new(o, a, firsts.item[i]);
      if (a->cls) ir_omp_class_all(o, "copy", a, a->copy, a->orig); else ir_omp_move(a, a->copy, a->orig);
    }
  for (i = 0; i < nreal; i++)
    if (strstr(o->name, "simd") != NULL && !real[i].own && !ir_omp_named(o, "private", real[i].var) && (ir_omp_scope_level(real[i].var) >= 0 || ir_omp_object_of(real[i].var) != NULL)) back[i] = ir_omp_home(real[i].var);
  memset(&reds, 0, sizeof reds);
  memset(&ins, 0, sizeof ins);
  if (loop) ir_omp_reg_items(o, "reduction", 0, &reds);
  ir_omp_reg_items(o, "in_reduction", 0, &ins);
  if (o->bad) { ir_omp_leave(scopes); return; }
  if (reds.n > 0) {
    ir_omp_reg_group(&reds);
    for (i = 0; i < reds.n && ins.n < IR_OMP_REGS; i++) {
      ins.it[ins.n] = reds.it[i];
      ins.vt[ins.n] = reds.vt[i];
      ins.vla[ins.n] = reds.vla[i];
      ins.size[ins.n++] = reds.size[i];
    }
  }
  out = ir_omp_open(o, loop ? "taskloop" : "task", args);
  ir_omp_in_teams = 0;
  ir_omp_push(&ctx, IR_OMP_C_TASKGROUP);
  if (loop && n > 0) {
    ir_omp_tiles_fresh(&tiles);
    ir_omp_tiles_join(&tiles);
    memcpy(l, tiles.outer, (size_t)nl * sizeof *l);
  }
  for (i = 0; i < nreal; i++) {
    c = ir_omp_privatize(o, real[i].var, IR_OMP_PRIVATE);
    if (c != NULL && back[i] != NULL) { c->what |= IR_OMP_LAST; c->orig = back[i]; }
  }
  /* firstprivate(x): x's value is in the task's data (ir_omp_outer), and x is a private variable to what is inside */
  for (i = 0; i < firsts.n; i++) {
    a_variable_ptr v = firsts.v[i];
    ir_omp_object *x = ir_omp_object_of(v);
    if (array[i].count != NULL) {
      char *slot, *vt = ir_valtext(v->type);
      if ((c = ir_omp_privatize(o, v, IR_OMP_SECTION)) == NULL) break;
      c->what = IR_OMP_FIRST;
      c->item = firsts.item[i];
      c->cls = array[i].cls;
      c->t = array[i].t;
      c->count = array[i].count;
      c->orig = c->copy = array[i].copy;
      c->alloc = array[i].alloc;
      if (loop) {
        c->copy = ir_omp_vla_new(o, c, firsts.item[i]);
        if (c->cls) ir_omp_class_all(o, "copy", c, c->copy, c->orig); else ir_omp_move(c, c->copy, c->orig);
      }
      slot = (char *)ir_slot_op((char *)malloc(1), ir_name_or(v->source_corresp.name, "tmp"), v->type, 0);
      ir_emit(ir_fmt("(store %s %s %s)", vt, slot, ir_let(vt, ir_fmt("(bitcast %s %s)", vt, c->copy))));
      ir_slots.e[c->slot].op = slot;
      if (home[i] != NULL) c->what |= IR_OMP_LAST;
      continue;
    }
    if ((c = (ir_omp_copy *)calloc(1, sizeof *c)) == NULL) abort();
    c->var = v;
    c->slot = ir_omp_slot_index(v);
    c->old = c->orig = c->copy = ir_slots.e[c->slot].op;
    c->t = v->type;
    if (ir_omp_isref(v)) {
      c->t = skip_typerefs(v->type)->variant.pointer.type;
      c->orig = c->copy = ir_load(ir_mk_addr(c->old, v->type, 0)).s;
    }
    c->what = IR_OMP_FIRST;
    c->item = firsts.item[i];
    c->cls = ir_omp_is_cls(ir_omp_elem(c->t));
    if (x != NULL) { x->on++; ir_omp_nobj++; }
    c->level = ir_omp_level;
    c->prev = ir_omp_copies;
    ir_omp_copies = c;
    if (ir_omp_allocated(o, v->source_corresp.name)) {      /* a second copy, in the memory asked for */
      if ((c = ir_omp_privatize(o, v, IR_OMP_FIRST)) == NULL) break;
      c->item = firsts.item[i];
      if (c->cls) ir_omp_class_op(o, "copy", c->item, c->copy, c->orig);
      else ir_omp_assign(c->t, c->copy, c->orig);
    }
    if (home[i] != NULL) { c->what |= IR_OMP_LAST; c->orig = home[i]; }
    ir_omp_alias(o, c->item, c);
  }
  if (!o->bad) ir_omp_data(o, loop ? "|private|lastprivate|" : "|private|", mark);
  ir_omp_reg_remap(o, &ins);
  ctx.copies = ir_omp_copies;
  if (!o->bad && !loop) ir_omp_plain(s, p, n, d + 2);
  if (!o->bad && loop) {
    a_type_ptr ul = integer_type((an_integer_kind)ik_unsigned_long);
    ir_val from = ir_temp(ul), to = ir_temp(ul);
    char *e = ir_cv("unsigned_long", ir_let("long", ir_fmt("(load long %s)", ir_omp_long_at(range, 1)))), *last;
    ir_emit(ir_fmt("(store unsigned_long %s %s)", from.s, ir_cv("unsigned_long", ir_let("long", ir_fmt("(load long %s)", range)))));
    ir_emit(ir_fmt("(store unsigned_long %s %s)", to.s, e));
    for (i = 0; i < nlins; i++) {
      for (c = ir_omp_copies; c != mark && c->var != linv[i]; c = c->prev) ;
      if (c == mark) continue;
      lins[i].c = c;
      lins[i].start = ir_omp_is_index(linv[i]) ? ir_dup("(const long 0)") : ir_load(ir_mk_addr(c->copy, c->t, 0)).s;
      ir_omp_lins[ir_omp_nlin++] = lins[i];
    }
    ir_omp_run(l, nl, from.s, to.s);
    ir_omp_nlin = 0;
    last = ir_let("bool", ir_fmt("(eq unsigned_long %s %s)", e, total));
    for (c = ir_omp_copies; c != mark; c = c->prev)
      for (i = 0; i < nreal; i++)
        if (c->var == real[i].var && (c->what & IR_OMP_LAST)) ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(real[i].t), c->copy, ir_omp_after_loop(&real[0], &real[i], c)));
    ir_omp_lasts(mark, last);
  }
  ir_depth = d + 2;
  ir_omp_pop(&ctx);
  if (!o->bad) ir_omp_reductions(o, mark);
  ir_omp_drop(mark);
  ir_omp_leave(scopes);
  ir_omp_in_teams = teams;
  ir_omp_first = &firsts;
  ir_omp_shut(o, &out, IR_OMP_TASK);
  ir_omp_first = NULL;
  if (reds.n > 0 && !o->bad) ir_omp_reg_group_end(o, &reds);
  ir_omp_depend_end(made);
}

/* single copyprivate(LIST): the others copy from the thread that ran the statement. */
static void ir_omp_copyprivate(ir_omp_dir *o, a_statement_ptr s, a_pragma_ptr *p, int n)
{
  a_variable_ptr v[64];
  char *item[64];
  ir_omp_copy *mark = ir_omp_copies, bits;
  char *got, *list;
  int i, k = 0, d = ir_depth;
  for (i = 0; i < o->ncl && !o->bad; i++) {
    int a = o->cl[i].a;
    a_variable_ptr x;
    if (strcmp(o->cl[i].name, "copyprivate") != 0) continue;
    while ((x = ir_omp_next_var(o, &a, o->cl[i].b)) != NULL) {
      if (k == 64) ir_omp_refuse(o, "too many items in `copyprivate`");
      else { item[k] = ir_omp_item_text; v[k++] = x; }
    }
  }
  if (ir_omp_find(o, "nowait") != NULL) ir_omp_refuse(o, "`copyprivate` together with `nowait`");
  if (o->bad) return;
  list = ir_omp_longs("omp.copies", k > 0 ? k : 1);
  got = ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", ir_let("(ptr void)", "(call (ptr void) &\"GOMP_single_copy_start\")")));
  ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(eq unsigned_long %s (const unsigned_long 0))", got))));
  ir_line(d + 1, "(then");
  for (i = -1; i < 2 * k; i++) {
    int j = i < k ? i : i - k;
    char *a;
    if (i == -1) {
      ir_depth = o->d = d + 2;
      ir_omp_data(o, "|private|firstprivate|", mark);
      if (!o->bad) ir_omp_plain(s, p, n, d + 2);
      ir_depth = d + 2;
    } else {
      a = ir_var_addr(v[j], v[j]->type, 0).s;
      if (ir_omp_isref(v[j])) a = ir_load(ir_mk_addr(a, v[j]->type, 0)).s;
      memset(&bits, 0, sizeof bits);      /* a bit-field goes from one full object to another: the thread's copy, or one made here */
      bits.var = v[j];
      bits.prev = mark;
      bits.orig = a;
      ir_omp_bits_sync(&bits, 0);
      a = bits.orig;
      if (i < k) ir_emit(ir_fmt("(store long %s %s)", ir_omp_long_at(list, j), ir_let("long", ir_fmt("(p2i long %s)", a))));
      else {
        a_type_ptr t = ir_omp_isref(v[j]) ? skip_typerefs(v[j]->type)->variant.pointer.type : v[j]->type;
        char *at = ir_let("(ptr long)", ir_fmt("(i2p (ptr long) %s)", ir_o2("wadd", "unsigned_long", got, ir_fmt("(const unsigned_long %d)", 8 * j))));
        char *pt = ir_omp_ptr(t);
        at = ir_let(pt, ir_fmt("(i2p %s %s)", pt, ir_let("long", ir_fmt("(load long %s)", at))));
        if (ir_omp_is_cls(ir_omp_elem(t))) ir_omp_class_op(o, "asgn", item[j], a, at);
        else ir_omp_assign(t, a, at);
        ir_omp_bits_sync(&bits, 1);
      }
    }
    if (i == k - 1) {
      ir_omp_call("GOMP_single_copy_end", list);
      ir_omp_drop(mark);
      ir_close(1);
      ir_line(d + 1, "(else");
      ir_depth = d + 2;
    }
  }
  ir_close(2);
  ir_depth = d;
  ir_omp_barrier(o);
}

/* o without the clauses in drop, as directive name: what is left of a combined directive for the construct inside. */
static ir_omp_dir *ir_omp_rest(ir_omp_dir *o, const char *name, const char *drop)
{
  ir_omp_dir *r = (ir_omp_dir *)malloc(sizeof *r);
  int i;
  if (r == NULL) abort();
  *r = *o;
  r->name = ir_dup(name);
  r->d = ir_depth;
  r->ncl = 0;
  for (i = 0; i < o->ncl; i++) {
    const char *c = o->cl[i].name;
    if (strstr(drop, ir_fmt("|%s|", c)) != NULL) continue;
    if (strcmp(c, "nontemporal") == 0 && strstr(name, "simd") == NULL) continue;      /* a hint for `simd` */
    if (strcmp(c, "allocate") == 0 && (strcmp(name, "master") == 0 || strcmp(name, "masked") == 0)) continue;      /* they have no copies */
    r->cl[r->ncl++] = o->cl[i];
  }
  return r;
}

/* What a construct with the rest of a combined directive inside runs: that, or the statement. */
static void ir_omp_inside_of(ir_omp_dir *o, const char *rest, const char *drop, a_statement_ptr s, a_pragma_ptr *p, int n)
{
  if (o->bad) return;
  if (rest == NULL) ir_omp_plain(s, p, n, ir_depth);
  else {
    ir_omp_dir *r = ir_omp_rest(o, rest, drop);
    ir_omp_dir_do(r, s, p, n);
    if (r->bad) o->bad = 1;
  }
}

/* The device that libgomp is asked for, as gcc numbers them: -1 the default one, -2 the host, which the program's -1 (omp_initial_device)
   means and an `if` that does not hold. The region runs on the host in any case, but not with OMP_TARGET_OFFLOAD=mandatory for another device. */
static char *ir_omp_device(ir_omp_dir *o, int cond)
{
  ir_omp_clause *cl = ir_omp_find(o, "device");
  char *d = ir_dup("(const int -1)"), *b;
  int i, a;
  if (cl != NULL) {
    for (a = i = cl->a; i < cl->b; i++) if (strcmp(o->tok[i], ":") == 0 && i == cl->a + 1) a = i + 1;      /* device(device_num: N) */
    d = ir_cv("int", ir_omp_value(o, a, cl->b));
    if (a > cl->a && strcmp(o->tok[cl->a], "ancestor") == 0) d = ir_dup("(const int -2)");
    else {
      b = ir_cv("int", ir_let("bool", ir_fmt("(lt.u unsigned_int %s (const unsigned_int 4294967294))", ir_cv("unsigned_int", d))));
      d = ir_o2("wadd", "int", ir_o2("wadd", "int", d, "(const int -1)"), b);
    }
  }
  if (cond && ir_omp_if(o, "target", &b)) d = ir_o2("wadd", "int", ir_o2("wmul", "int", ir_o2("wadd", "int", d, "(const int 2)"), ir_cv("int", b)), "(const int -2)");
  return d;
}

/* target: the region runs on the host, by libgomp's own fallback (there is no code for another device). */
static void ir_omp_target_do(ir_omp_dir *o, const char *rest, a_statement_ptr s, a_pragma_ptr *p, int n)
{
  const char *drop = "|__nfcxx_omp_first|map|device|is_device_ptr|has_device_addr|defaultmap|nowait|depend|in_reduction|allocate|uses_allocators|";
  char *dep = ir_omp_depend(o), *made = ir_omp_depend_made, *limit = NULL, *dev;
  ir_omp_clause *cl;
  ir_omp_copy *mark = ir_omp_copies;
  int teams = ir_omp_in_teams, cond = 0, i;
  ir_omp_reg ins;
  ir_omp_copy *inner;
  ir_omp_out out;
  ir_omp_ctx ctx;
  if (rest == NULL)
    ir_omp_only(o, "|map|device|is_device_ptr|has_device_addr|defaultmap|nowait|depend|in_reduction|allocate|uses_allocators|if|private|firstprivate|thread_limit|");
  if (o->bad) return;
  ir_omp_find_sections(o);
  memset(&ins, 0, sizeof ins);
  ir_omp_reg_items(o, "in_reduction", 0, &ins);
  ir_omp_reg_remap(o, &ins);
  if (o->bad) { ir_omp_drop(mark); return; }
  inner = ir_omp_copies;
  if ((cl = ir_omp_find(o, "thread_limit")) != NULL) limit = ir_cv("long", ir_omp_value(o, cl->a, cl->b));
  /* an `if` that the construct inside has too is evaluated there */
  for (i = 0; i < o->ncl; i++) cond |= strcmp(o->cl[i].name, "if") == 0 && ((rest == NULL || (strstr(rest, "parallel") == NULL && strstr(rest, "simd") == NULL)) || strcmp(o->tok[o->cl[i].a], "target") == 0);
  dev = ir_omp_device(o, cond);
  if (o->bad) { ir_omp_drop(mark); return; }
  out = ir_omp_open(o, "target", ir_fmt("%s %s%s%s", dep != NULL ? dep : "(null (ptr void))", dev, limit != NULL ? " " : "", limit != NULL ? limit : ""));
  ir_omp_level++;
  ir_omp_in_teams = 0;
  ir_omp_push(&ctx, 0);
  if (rest != NULL && ir_omp_find(o, "__nfcxx_omp_first") != NULL) {      /* what `defaultmap` makes copies of */
    ir_omp_dir *f = ir_omp_rest(o, o->name, "|firstprivate|");
    for (i = 0; i < f->ncl; i++) if (strcmp(f->cl[i].name, "__nfcxx_omp_first") == 0) f->cl[i].name = "firstprivate";
    ir_omp_data(f, "|firstprivate|", inner);
    o->bad |= f->bad;
  }
  ir_omp_data(o, rest == NULL ? "|private|firstprivate|" : strcmp(rest, "simd") == 0 ? "|firstprivate|" : "|", inner);
  if (rest != NULL && strcmp(rest, "simd") == 0) drop = ir_fmt("%sfirstprivate|", drop);      /* simd has no such clause */
  if (rest != NULL && strstr(rest, "teams") == NULL) drop = ir_fmt("%sthread_limit|", drop);
  if (rest != NULL && strstr(rest, "parallel") == NULL && strstr(rest, "simd") == NULL) drop = ir_fmt("%sif|", drop);
  ir_omp_inside_of(o, rest, drop, s, p, n);
  ir_depth = out.d + 2;
  ir_omp_pop(&ctx);
  if (!o->bad) ir_omp_reductions(o, inner);
  ir_omp_drop(inner);
  ir_omp_level--;
  ir_omp_in_teams = teams;
  ir_omp_shut(o, &out, IR_OMP_TARGET);
  ir_omp_drop(mark);
  ir_omp_depend_end(made);
}

static void ir_omp_teams(ir_omp_dir *o, const char *rest, a_statement_ptr s, a_pragma_ptr *p, int n)
{
  char *num = ir_dup("(const unsigned_int 0)"), *limit = num, *yes;
  ir_omp_clause *cl;
  ir_omp_copy *mark = ir_omp_copies;
  int teams = ir_omp_in_teams, i, a;
  ir_omp_out out;
  ir_omp_ctx ctx;
  if (rest == NULL) ir_omp_only(o, "|num_teams|thread_limit|default|private|firstprivate|shared|reduction|allocate|if|");
  if ((cl = ir_omp_find(o, "num_teams")) != NULL) {
    for (a = i = cl->a; i < cl->b; i++) if (strcmp(o->tok[i], ":") == 0) a = i + 1;     /* num_teams(LOWER: UPPER) */
    num = ir_cv("unsigned_int", ir_omp_value(o, a, cl->b));
  }
  for (i = 0; i < o->ncl; i++)      /* `if` that is false: one team */
    if (strcmp(o->cl[i].name, "if") == 0 && (rest == NULL || strcmp(o->tok[o->cl[i].a], "teams") == 0) && ir_omp_if(o, "teams", &yes)) {
      char *v = ir_temp(integer_type((an_integer_kind)ik_unsigned_int)).s;
      ir_emit(ir_fmt("(store unsigned_int %s %s)", v, num));
      ir_emit(ir_fmt("(if %s (then) (else (store unsigned_int %s (const unsigned_int 1))))", yes, v));
      num = ir_let("unsigned_int", ir_fmt("(load unsigned_int %s)", v));
      break;
    }
  if ((cl = ir_omp_find(o, "thread_limit")) != NULL) limit = ir_cv("unsigned_int", ir_omp_value(o, cl->a, cl->b));
  if (o->bad) return;
  ir_omp_find_sections(o);
  out = ir_omp_open(o, "teams", ir_fmt("%s %s", num, limit));
  ir_omp_level++;
  ir_omp_in_teams = 1;
  ir_omp_push(&ctx, 0);
  if (rest == NULL) ir_omp_data(o, "|private|firstprivate|reduction|", mark);
  ir_omp_inside_of(o, rest, rest != NULL && strstr(rest, "parallel") == NULL ? "|num_teams|thread_limit|shared|default|allocate|" : "|num_teams|thread_limit|allocate|", s, p, n);
  ir_depth = out.d + 2;
  ir_omp_pop(&ctx);
  if (!o->bad) ir_omp_reductions(o, mark);
  ir_omp_drop(mark);
  ir_omp_level--;
  ir_omp_in_teams = teams;
  ir_omp_shut(o, &out, IR_OMP_TEAM);
}

static void ir_omp_run_parallel(ir_omp_share *h)
{
  ir_omp_part_from = h->from;
  ir_omp_part_to = h->to;
  h->o->d = ir_depth;
  ir_omp_dir_do(h->o, h->s, h->p, h->n);
  ir_omp_part_from = ir_omp_part_to = NULL;
}

/* distribute parallel for: each team's part of the iterations is shared out among the threads of its parallel region. */
static void ir_omp_distribute(ir_omp_dir *o, const char *rest, a_statement_ptr s, a_pragma_ptr *p, int np)
{
  ir_omp_loop l[IR_OMP_COLLAPSE], *real;
  ir_omp_tiles tiles;
  int nreal;
  ir_omp_copy *mark = ir_omp_copies;
  ir_omp_scope *scopes = ir_omp_scopes;
  a_type_ptr ul = integer_type((an_integer_kind)ik_unsigned_long);
  ir_omp_share h;
  char *n, *nth, *tid, *chunk = ir_omp_dist_chunk(o);
  ir_val from, to, lastf;
  int nl = ir_omp_count(o, "collapse");
  if (ir_omp_find(o, "ordered") != NULL) ir_omp_refuse(o, "`ordered` on this directive");
  if (o->bad || !ir_omp_loops(o, s, p, np, l, nl, &tiles, &real, &nreal)) { ir_omp_drop(mark); ir_omp_leave(scopes); return; }
  n = ir_omp_total(l, nl);
  ir_omp_drop(mark);
  ir_omp_leave(scopes);
  memset(&h, 0, sizeof h);
  from = ir_temp(ul);
  to = ir_temp(ul);
  lastf = ir_temp(integer_type((an_integer_kind)ik_int));
  h.from = from.s;
  h.to = to.s;
  h.o = ir_omp_rest(o, rest, "|dist_schedule|");
  h.s = s;
  h.p = p;
  h.n = np;
  nth = ir_cv("unsigned_long", ir_let("int", "(call int &\"omp_get_num_teams\")"));
  tid = ir_cv("unsigned_long", ir_let("int", "(call int &\"omp_get_team_num\")"));
  ir_omp_static(n, nth, tid, chunk, from.s, to.s, lastf.s, ir_omp_run_parallel, &h);
  if (h.o->bad) o->bad = 1;
}

static const char *ir_omp_after_word(const char *name, const char *w)
{
  size_t n = strlen(w);
  return strncmp(name, w, n) == 0 && name[n] == ' ' ? name + n + 1 : NULL;
}

/* The statement s under pragmas p[0..n): the first of them, around or before the rest. */
static void ir_omp_do(a_statement_ptr s, a_pragma_ptr *p, int n, int d)
{
  ir_omp_dir *o;
  char *traits = ir_omp_traits;
  a_statement_ptr at = ir_omp_exit_stmt;
  const char *w, *e;
  ir_depth = d;
  if (n == 0) { ir_omp_plain(s, p, 0, d); return; }
  o = ir_omp_parse(p[0]->pragma_text, d);
  if (o->bad) return;
  for (w = o->name; *w != '\0'; w = *e == ' ' ? e + 1 : e) {      /* the constructs that the statement is in, for the variants of the functions it calls */
    e = w + strcspn(w, " ");
    if (strstr("|target|teams|parallel|for|simd|dispatch|", ir_fmt("|%.*s|", (int)(e - w), w)) != NULL) ir_omp_traits = ir_fmt("%s%.*s|", ir_omp_traits != NULL ? ir_omp_traits : "|", (int)(e - w), w);
  }
  ir_emit("(omp-directive)");    /* tells scripts/pathb-omp.rb that ids here can be used after a label of the statement */
  ir_omp_exit_stmt = s;
  ir_omp_nowait(o);
  ir_omp_dir_do(o, s, p + 1, n - 1);
  ir_omp_exit_stmt = at;
  ir_omp_traits = traits;
}

typedef struct ir_omp_allocd { a_variable_ptr mark, var; a_routine_ptr in; int vla; char *slot, *al; struct ir_omp_allocd *next; } ir_omp_allocd;
static ir_omp_allocd *ir_omp_allocds;

/* `allocate` for an object that is made or copied by code: its memory is there before its constructor runs, so the directive after the
   declaration is looked up at the declaration (ir_omp_declared), and there does nothing. That is right as long as the allocator has the same
   value in both places: only declarations of the directive's own variables may stand between, unless it is a constant. */
static ir_omp_allocd *ir_omp_allocd_of(a_variable_ptr v)
{
  ir_omp_allocd *r;
  for (r = ir_omp_allocds; r != NULL && (r->var != v || r->in != ir_cur_rout); r = r->next) ;
  return r;
}

/* `allocate` with an allocator of the program's for the local variable at the tokens [a, e): from the directive on, the variable is memory
   from libgomp, which is given back where its scope ends (ir_cu_run; an exception too). s: the statement after the directive. */
static int ir_omp_allocd_free(a_variable_ptr v, int d)
{
  ir_omp_allocd *r;
  int was = ir_depth;
  for (r = ir_omp_allocds; r != NULL && r->mark != v; r = r->next) ;
  if (r == NULL) return 0;
  ir_depth = d;
  ir_omp_call("GOMP_free", ir_fmt("%s %s", ir_let("(ptr void)", ir_fmt("(i2p (ptr void) %s)", ir_omp_u(r->slot))), ir_omp_u(r->al)));
  ir_depth = was;
  return 1;
}

static void ir_omp_allocate_var(ir_omp_dir *o, int a, int e, char *al, a_statement_ptr s, int made)
{
  char *name = ir_omp_text(o, "", a, e), *was, *pt, *p;
  a_variable_ptr v = e == a + 1 ? ir_omp_var(o->tok[a]) : NULL, x;
  a_type_ptr ul = integer_type((an_integer_kind)ik_unsigned_long);
  ir_omp_allocd *r;
  a_statement_ptr t;
  int n, vla;
  for (x = (ir_omp_scopes != NULL ? ir_omp_scopes->scope : ir_cur_scope)->nonstatic_variables; x != NULL && x != v; x = x->next) ;
  if (v == NULL || x == NULL || v->is_parameter) { ir_omp_refuse(o, ir_fmt("`%s` is not a variable of the block that the directive is in", name)); return; }
  if (ir_is_ref_type(v->type)) { ir_omp_refuse(o, ir_fmt("`%s`, a reference", name)); return; }
  if (!made && ir_omp_copied_by_code(ir_omp_elem(v->is_vla && ir_is_pointer(v->type) ? skip_typerefs(v->type)->variant.pointer.type : v->type))) {
    if ((r = ir_omp_allocd_of(v)) != NULL) {      /* what makes the object has changed the allocator: stop */
      ir_emit(ir_fmt("(if %s (then (eval (call void &\"abort\"))))", ir_let("bool", ir_fmt("(ne unsigned_long %s %s)", ir_omp_u(r->al), al))));
      return;
    }
    ir_omp_refuse(o, ir_fmt("`%s`, an object made by code, with something else than declarations of the directive's variables between them", name));
    return;
  }
  if ((r = (ir_omp_allocd *)calloc(1, sizeof *r)) == NULL || (r->mark = (a_variable_ptr)calloc(1, sizeof *r->mark)) == NULL) abort();
  vla = v->is_vla && ir_is_pointer(v->type);
  if (!vla && (v->is_vla || ir_type_is_variable(v->type))) { ir_omp_refuse(o, ir_fmt("`%s`, an array of variable length of another form", name)); return; }
  if (vla) {                           /* the variable is a pointer to the elements */
    a_type_ptr el = ir_omp_elem(skip_typerefs(v->type)->variant.pointer.type);
    p = ir_let("(ptr void)", ir_fmt("(call (ptr void) &\"GOMP_alloc\" (const unsigned_long %llu) %s %s)", (unsigned long long)(alignment_of_variable(v) > skip_typerefs(el)->alignment ? alignment_of_variable(v) : skip_typerefs(el)->alignment),
                                    ir_let("unsigned_long", ir_fmt("(call unsigned_long &\"__vla_bytes\" %s)", ir_let("(ptr void)", ir_fmt("(bitcast (ptr void) %s)", ir_var_addr(v, v->type, 0).s)))), al));
  } else
    p = ir_let("(ptr void)", ir_fmt("(call (ptr void) &\"GOMP_alloc\" (const unsigned_long %llu) (const unsigned_long %llu) %s)",
                                    (unsigned long long)alignment_of_variable(v), ir_size_of(v->type), al));
  n = ir_omp_slot_index(v);
  was = ir_slots.e[n].op;
  pt = ir_omp_ptr(v->type);
  if (made) {
    ir_omp_allocd *old = ir_omp_allocd_of(v);      /* the block is lowered twice: the landing pads are not */
    r->var = v;
    r->vla = vla;
    r->in = ir_cur_rout;
    if (old != NULL) { r->slot = old->slot; r->al = old->al; }
  }
  if (r->slot == NULL) {
    r->slot = ir_temp(ul).s;
    r->al = ir_temp(ul).s;
  }
  ir_emit(ir_fmt("(store unsigned_long %s %s)", r->slot, ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", p))));
  ir_emit(ir_fmt("(store unsigned_long %s %s)", r->al, al));
  r->next = ir_omp_allocds;
  ir_omp_allocds = r;
  if (vla) ir_omp_call("__vla_move", ir_fmt("%s %s", ir_let("(ptr void)", ir_fmt("(bitcast (ptr void) %s)", was)), p));
  else {
    ir_slots.e[n].op = ir_let(pt, ir_fmt("(bitcast %s %s)", pt, p));
    if (!made) ir_omp_assign(v->type, ir_slots.e[n].op, was);        /* what it was initialized with */
  }
  ir_cu_push(r->mark);
  n = ir_cu_n;
  for (t = s; t != NULL; t = t->next) ir_cu_scan(t, &n);       /* the labels after it are inside of its scope */
}

/* The variable that the statement s starts to initialize: `K::K(&v, ...)`, `v.member = 1`. */
static a_variable_ptr ir_omp_makes(a_statement_ptr s)
{
  an_expr_node_ptr e = s->expr;
  if (s->kind == stmk_init) return s->variant.dynamic_init != NULL ? s->variant.dynamic_init->variable : NULL;
  if (s->kind != stmk_expr || e == NULL || e->kind != enk_operation) return NULL;
  while (e != NULL && (e->kind == enk_operation || e->kind == enk_routine)) e = e->kind == enk_routine ? e->next : e->variant.operation.operands;
  return e != NULL && e->kind == enk_variable ? e->variant.variable.ptr : NULL;
}

/* Does the statement s only declare, or make variables of the list l and temporaries? */
static int ir_omp_only_makes(a_statement_ptr s, ir_omp_dir *o, ir_omp_clause *l)
{
  a_variable_ptr v;
  a_statement_ptr t;
  int k;
  if (s->kind == stmk_decl || s->kind == stmk_empty || ir_omp_hidden_of(s) != NULL) return 1;
  if (s->kind == stmk_block) {
    for (t = s->variant.block.statements; t != NULL; t = t->next) if (!ir_omp_only_makes(t, o, l)) return 0;
    return 1;
  }
  if (s->kind == stmk_expr && s->expr != NULL && s->expr->kind == enk_lowered_eh_construct) return 1;
  if ((v = ir_omp_makes(s)) == NULL) return 0;
  if (v->source_corresp.name == NULL) return 1;
  for (k = l->a; k < l->b; k++) if (strcmp(o->tok[k], v->source_corresp.name) == 0) return 1;
  return 0;
}

/* At the declaration s of v. */
static void ir_omp_declared(a_statement_ptr s, a_variable_ptr v)
{
  ir_omp_hid *hids = ir_omp_hids;
  a_statement_ptr t;
  a_pragma_ptr p[IR_OMP_NEST];
  int i, a, e, n, other = 0;
  if (v->source_corresp.name == NULL || ir_is_ref_type(v->type) || (v->is_vla && !ir_is_pointer(v->type)) ||
      !ir_omp_copied_by_code(ir_omp_elem(v->is_vla ? skip_typerefs(v->type)->variant.pointer.type : v->type)) || var_has_static_or_thread_storage_duration(v)) return;
  for (t = s->next; t != NULL; t = t->next) {
    if (ir_omp_hidden(t)) continue;
    n = ir_omp_directives(t, p);
    for (i = 0; i < n; i++) {
      const char *w = p[i]->pragma_text;
      ir_omp_dir *o;
      ir_omp_clause *c, *l;
      if (w == NULL || strstr(w, "allocate") == NULL || strstr(w, "allocator") == NULL) break;
      o = ir_omp_parse(w, ir_depth);
      if (o->bad || strcmp(o->name, "allocate") != 0) break;
      c = ir_omp_find(o, "allocator");
      l = ir_omp_find(o, "()");
      if (c == NULL || l == NULL || (c->a + 1 == c->b && ir_omp_allocator(o->tok[c->a]))) continue;
      for (a = l->a; a < l->b; a = e + 1) {
        for (e = a; e < l->b && strcmp(o->tok[e], ",") != 0; e++) ;
        if (e != a + 1 || ir_omp_var(o->tok[a]) != v || ir_omp_hid_expr(ir_omp_text(o, "L:", a, e)) == NULL) continue;
        for (; other == 0 && s != t; s = s->next) other = !ir_omp_only_makes(s, o, l);      /* what is between them */
        if (!other || (ir_omp_hid_expr(ir_omp_text(o, "E:", c->a, c->b)) != NULL && ir_omp_hid_expr(ir_omp_text(o, "E:", c->a, c->b))->kind == enk_constant))
          ir_omp_allocate_var(o, a, e, ir_cv("unsigned_long", ir_omp_value(o, c->a, c->b)), t, 1);
        ir_omp_hids = hids;
        return;
      }
    }
    if (n > 0 && i < n) break;
  }
  ir_omp_hids = hids;
}

static void ir_omp_declares(a_statement_ptr s, int d)
{
  an_il_entity_list_entry_ptr entry;
  if (!ir_omp || C_mode()) return;
  ir_depth = d;
  for (entry = s->variant.decl.entities; entry != NULL; entry = entry->next)
    if (entry->entity.kind == iek_variable && !((a_variable_ptr)entry->entity.ptr)->is_vla) ir_omp_declared(s, (a_variable_ptr)entry->entity.ptr);
}

/* An array of variable length has its memory after the call that makes it: __vla_alloc(&v, SIZE), the statement s. */
static void ir_omp_declares_vla(a_statement_ptr s, int d)
{
  an_expr_node_ptr e = s->expr, a;
  const char *w;
  if (!ir_omp || C_mode() || e == NULL || e->kind != enk_operation || (a = e->variant.operation.operands) == NULL || a->kind != enk_routine) return;
  w = a->variant.routine.ptr->source_corresp.name;
  if (w == NULL || strcmp(w, "__vla_alloc") != 0) return;
  for (a = a->next; a != NULL && a->kind == enk_operation; ) a = a->variant.operation.operands;
  if (a == NULL || a->kind != enk_variable || !a->variant.variable.ptr->is_vla) return;
  ir_depth = d;
  ir_omp_declared(s, a->variant.variable.ptr);
}

/* In a landing pad: the address of v. */
static char *ir_omp_allocd_at(a_variable_ptr v)
{
  ir_omp_allocd *r = ir_omp ? ir_omp_allocd_of(v) : NULL;
  return r == NULL || r->vla ? NULL : ir_let("(ptr void)", ir_fmt("(i2p (ptr void) %s)", ir_omp_u(r->slot)));
}

/* The call of a `dispatch` construct. off: nocontext and novariants; when: their values where the program finds them, with a call for each. */
static void ir_omp_dispatch(a_statement_ptr s, a_pragma_ptr *p, int n, int d, char **when, int *off)
{
  int i = when[0] != NULL ? 0 : 1, k;
  char *c = when[i];
  if (c == NULL) {
    char *traits = ir_omp_traits;
    ir_omp_dispatch_traits = off[0] ? ir_omp_undispatched(ir_omp_traits) : ir_omp_traits;
    ir_omp_dispatching = 1 + off[1];
    ir_omp_plain(s, p, n, d);
    ir_omp_traits = traits;            /* the call has changed it */
    ir_omp_dispatching = 0;
    ir_depth = d;
    return;
  }
  when[i] = NULL;
  ir_line(d, ir_fmt("(if %s", c));
  for (k = 1; k >= 0; k--) {
    ir_line(d + 1, k ? "(then" : "(else");
    off[i] = k;
    ir_depth = d + 2;
    ir_omp_dispatch(s, p, n, d + 2, when, off);
    ir_close(1);
  }
  ir_close(1);
  when[i] = c;
  ir_depth = d;
}

/* Directive o on statement s, which has the n directives p after it. */
static void ir_omp_dir_do(ir_omp_dir *o, a_statement_ptr s, a_pragma_ptr *p, int n)
{
  const char *name = o->name, *rest;
  int i, d = ir_depth, across;
  o->at = s->position;
#define IS(w) (strcmp(name, w) == 0)
  if (ir_omp_inscan(o) && strstr(name, "for") == NULL && strstr(name, "simd") == NULL) { ir_omp_refuse(o, "`reduction(inscan, ...)` on this directive"); return; }
  if (IS("scan")) {
    if (ir_omp_scan_serial == 0) ir_omp_refuse(o, "it is not in a loop with `reduction(inscan, ...)`");
    else if ((ir_omp_find(o, "inclusive") == NULL) == (ir_omp_find(o, "exclusive") == NULL)) ir_omp_refuse(o, "neither `inclusive` nor `exclusive`");
    else ir_omp_plain(s, p, n, d);
    return;
  }
  if (IS("declare") || IS("declare simd") || IS("declare target") || IS("end declare target") || IS("begin declare target")) { ir_omp_plain(s, p, n, d); return; }      /* a reduction of the block: the front end has declared it */
  across = IS("ordered") && (ir_omp_find(o, "depend") != NULL || ir_omp_find(o, "doacross") != NULL);
  if (IS("barrier") || IS("taskwait") || IS("taskyield") || IS("flush") || IS("nothing") || IS("threadprivate") || across || strncmp(name, "cancel", 6) == 0 ||
      IS("target update") || IS("target enter data") || IS("target exit data")) {   /* stand-alone: before the statement */
    int upd = strncmp(name, "target", 6) == 0;
    ir_omp_only(o, IS("threadprivate") ? "|()|" : IS("flush") ? "|()|seq_cst|acq_rel|acquire|release|" : IS("taskwait") ? "|depend|nowait|" : across ? "|depend|doacross|" :
                   strncmp(name, "cancel ", 7) == 0 ? "|if|" : upd ? "|map|to|from|device|if|nowait|depend|" : "|");
    if (o->bad) return;
    if (IS("barrier")) ir_omp_barrier(o);
    else if (IS("taskwait") || upd) {      /* one memory: there is nothing to move, only tasks to wait for */
      char *dep = ir_omp_depend(o);
      if (IS("taskwait") && ir_omp_find(o, "nowait") != NULL) {       /* a task that does nothing, for the tasks after it to depend on */
        if (dep == NULL) ir_omp_refuse(o, "`nowait` without `depend`");
        else if (o->nowait != NULL) {
          ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(ne int %s (const int 0))", ir_let("int", ir_fmt("(load int %s)", o->nowait))))));
          ir_line(d + 1, "(then");
          ir_depth = d + 2;
          ir_omp_call("GOMP_taskwait_depend_nowait", dep);
          ir_close(1);
          ir_line(d + 1, "(else");
          ir_omp_call("GOMP_taskwait_depend", dep);
          ir_close(2);
          ir_depth = d;
        } else ir_omp_call("GOMP_taskwait_depend_nowait", dep);
      } else if (dep != NULL) ir_omp_call("GOMP_taskwait_depend", dep);
      else if (!upd) ir_omp_call("GOMP_taskwait", "");
      ir_omp_depend_end(ir_omp_depend_made);
    } else if (IS("taskyield")) ir_omp_call("GOMP_taskyield", "");
    else if (IS("flush")) ir_full_fence();
    else if (across) ir_omp_order_point(o);
    else if ((rest = ir_omp_after_word(name, "cancellation point")) != NULL) ir_omp_cancel(o, rest, 1);
    else if ((rest = ir_omp_after_word(name, "cancel")) != NULL) ir_omp_cancel(o, rest, 0);
    else if (!IS("nothing") && !IS("threadprivate")) ir_omp_refuse(o, "unknown directive");
    if (!o->bad) ir_omp_plain(s, p, n, d);
    return;
  }
  if (s->kind == stmk_empty && ir_omp_is_loop(ir_fmt("omp %s", name))) {
    ir_omp_refuse(o, "no statement follows");
    return;
  }
  if (IS("target data")) {
    ir_omp_only(o, "|map|device|if|use_device_ptr|use_device_addr|");
    if (!o->bad) ir_omp_plain(s, p, n, d);
  } else if (IS("target")) ir_omp_target_do(o, NULL, s, p, n);
  else if ((rest = ir_omp_after_word(name, "target")) != NULL) {
    if (strncmp(rest, "teams", 5) != 0 && strncmp(rest, "parallel", 8) != 0 && strcmp(rest, "simd") != 0) ir_omp_refuse(o, "this directive is not supported on Path B");
    else ir_omp_target_do(o, rest, s, p, n);
  } else if (IS("teams")) ir_omp_teams(o, NULL, s, p, n);
  else if ((rest = ir_omp_after_word(name, "teams")) != NULL) {
    if (strncmp(rest, "distribute", 10) != 0 && strcmp(rest, "loop") != 0) ir_omp_refuse(o, "this directive is not supported on Path B");
    else ir_omp_teams(o, rest, s, p, n);
  } else if ((rest = ir_omp_after_word(name, "distribute")) != NULL && strncmp(rest, "parallel for", 12) == 0) {
    ir_omp_distribute(o, rest, s, p, n);
  } else if (IS("parallel master") || IS("parallel masked") || strncmp(name, "parallel master ", 16) == 0 || strncmp(name, "parallel masked ", 16) == 0) {
    static const char *const mine = "|if|num_threads|message|severity|default|private|firstprivate|shared|reduction|proc_bind|copyin|";
    int only = IS("parallel master") || IS("parallel masked");
    ir_omp_dir *par = ir_omp_rest(o, "parallel", only ? "|filter|" : "|filter|private|firstprivate|lastprivate|reduction|in_reduction|grainsize|num_tasks|collapse|final|priority|untied|"
                                                                      "mergeable|nogroup|simdlen|safelen|aligned|order|linear|");
    ir_omp_dir *in = ir_omp_rest(o, name + 9, only ? mine : "|num_threads|message|severity|proc_bind|copyin|");
    ir_omp_only(par, mine);
    if (!par->bad) ir_omp_parallel_with(par, in, s, p, n);
  } else if (IS("parallel") || IS("parallel for") || IS("parallel for simd") || IS("parallel sections") || IS("parallel loop")) {
    ir_omp_only(o, IS("parallel") ? "|if|num_threads|message|severity|default|private|firstprivate|shared|reduction|proc_bind|copyin|"
                   : IS("parallel sections") ? "|if|num_threads|message|severity|default|private|firstprivate|shared|reduction|proc_bind|copyin|lastprivate|"
                   : "|if|num_threads|message|severity|default|private|firstprivate|shared|reduction|proc_bind|copyin|lastprivate|schedule|ordered|collapse|simdlen|safelen|aligned|order|bind|linear|");
    if (o->bad) return;
    ir_omp_parallel(o, s, p, n);
  } else if (IS("for") || IS("for simd") || IS("loop") || IS("simd") || IS("distribute") || IS("distribute simd")) {
    ir_omp_clause *bind = ir_omp_find(o, "bind");
    const char *to = bind != NULL && bind->a < bind->b ? o->tok[bind->a] : ir_omp_in_teams == 1 ? "teams" : ir_omp_in_teams == 2 ? "parallel" : "thread";
    int share = IS("simd") || (IS("loop") && strcmp(to, "thread") == 0) ? 0 : !IS("loop") ? name[0] == 'd' ? 2 : 1 : strcmp(to, "teams") == 0 ? 2 : 1;
    ir_omp_only(o, IS("simd") ? "|private|lastprivate|reduction|collapse|simdlen|safelen|aligned|linear|order|nontemporal|if|"
                   : name[0] == 'd' ? "|private|firstprivate|lastprivate|reduction|dist_schedule|collapse|simdlen|safelen|aligned|order|if|linear|"
                   : IS("for simd") ? "|private|firstprivate|lastprivate|reduction|schedule|ordered|collapse|nowait|simdlen|safelen|aligned|order|linear|nontemporal|if|"
                   : "|private|firstprivate|lastprivate|reduction|schedule|ordered|collapse|nowait|simdlen|safelen|aligned|order|bind|linear|");
    if (o->bad) return;
    if (share == 0 && n > 0 && ir_omp_reorder(ir_omp_parse(p[0]->pragma_text, d)->name) < 0) {
      ir_omp_refuse(o, "another directive between it and its loop");
      return;
    }
    ir_omp_under = p;
    ir_omp_nunder = n;
    /* one thread runs a simd loop's iterations in order: its reduction and linear variables are the program's own */
    if (share == 0 && ir_omp_find(o, "private") == NULL && ir_omp_find(o, "lastprivate") == NULL) {
      int scan = ir_omp_inscan(o);
      ir_omp_scan_serial += scan;
      ir_omp_nunder = 0;
      ir_omp_plain(s, p, n, d);
      ir_omp_scan_serial -= scan;
    }
    else ir_omp_for(o, s, share, 0);
  } else if (IS("sections")) {
    ir_omp_only(o, "|private|firstprivate|lastprivate|reduction|nowait|");
    if (!o->bad && n > 0) ir_omp_refuse(o, "another directive between it and its block");
    if (!o->bad) ir_omp_sections(o, s, 0);
  } else if (IS("single") && ir_omp_find(o, "copyprivate") != NULL) {
    ir_omp_only(o, "|private|firstprivate|copyprivate|nowait|");
    if (!o->bad) ir_omp_copyprivate(o, s, p, n);
  } else if (IS("single") || IS("master") || IS("masked") || strncmp(name, "master ", 7) == 0 || strncmp(name, "masked ", 7) == 0) {
    ir_omp_copy *mark = ir_omp_copies;
    ir_omp_clause *f = name[2] == 's' && name[3] == 'k' ? ir_omp_find(o, "filter") : NULL;
    int k;
    char *c;
    rest = strchr(name, ' ') != NULL ? strchr(name, ' ') + 1 : NULL;
    if (rest == NULL) ir_omp_only(o, IS("single") ? "|private|firstprivate|nowait|" : IS("masked") ? "|filter|" : "|");
    if (o->bad) return;
    c = IS("single") ? ir_let("bool", "(call bool &\"GOMP_single_start\")")
                     : ir_let("bool", ir_fmt("(eq int %s %s)", ir_let("int", "(call int &\"omp_get_thread_num\")"),
                                             f != NULL ? ir_cv("int", ir_omp_value(o, f->a, f->b)) : "(const int 0)"));
    ir_line(d, ir_fmt("(if %s", c));
    ir_line(d + 1, "(then");
    ir_depth = o->d = d + 2;
    if (rest == NULL) ir_omp_data(o, "|private|firstprivate|", mark);
    k = ir_omp_in_teams;
    if (rest == NULL) ir_omp_in_teams = 0;
    ir_omp_inside_of(o, rest, "|filter|", s, p, n);
    ir_omp_in_teams = k;
    ir_omp_drop(mark);
    ir_close(2);
    ir_depth = d;
    if (IS("single")) ir_omp_wait(o);
  } else if (IS("scope")) {
    ir_omp_copy *mark = ir_omp_copies;
    ir_omp_only(o, "|private|firstprivate|reduction|nowait|");
    if (o->bad) return;
    ir_omp_data(o, "|private|firstprivate|reduction|", mark);
    if (!o->bad) ir_omp_first_barrier(mark);
    if (!o->bad) ir_omp_plain(s, p, n, d);
    ir_depth = d;
    if (!o->bad) ir_omp_reductions(o, mark);
    ir_omp_drop(mark);
    if (!o->bad) ir_omp_wait(o);
  } else if (IS("ordered")) {
    int simd = ir_omp_find(o, "simd") != NULL && ir_omp_find(o, "threads") == NULL;     /* its iterations are in order */
    ir_omp_only(o, "|threads|simd|");
    if (o->bad) return;
    if (!simd) ir_omp_call("GOMP_ordered_start", "");
    ir_omp_plain(s, p, n, d);
    if (!simd) ir_omp_call("GOMP_ordered_end", "");
  } else if (IS("ordered simd")) ir_omp_plain(s, p, n, d);
  else if (IS("critical")) {
    ir_omp_clause *c = ir_omp_find(o, "()");
    const char *lock = "";
    ir_omp_only(o, "|()|hint|");
    if (o->bad) return;
    if (c != NULL && c->a < c->b) {    /* gcc's symbol for the name, so that its objects use the same lock */
      const char *sym = ir_fmt(".gomp_critical_user_%s", o->tok[c->a]);
      static char *made[256];
      static int nmade;
      for (i = 0; i < nmade && strcmp(made[i], sym) != 0; i++) ;
      if (i == nmade && nmade < 256) {
        made[nmade++] = ir_dup(sym);
        ir_buf_begin(&ir_out_globals);
        fprintf(nf_out, "(global \"%s\" (ptr void) 8 8 (weak attr) (init (zero 0 8)))\n", sym);
        ir_buf_end(&ir_out_globals);
      }
      lock = ir_fmt("@\"%s\"", sym);
    }
    ir_omp_call(lock[0] != '\0' ? "GOMP_critical_name_start" : "GOMP_critical_start", lock);
    ir_omp_plain(s, p, n, d);
    ir_omp_call(lock[0] != '\0' ? "GOMP_critical_name_end" : "GOMP_critical_end", lock);
  } else if (IS("atomic")) {
    ir_omp_only(o, "|read|write|update|capture|compare|weak|fail|seq_cst|acq_rel|acquire|release|relaxed|hint|");
    if (!o->bad) ir_omp_atomic(o, s);
  } else if (IS("task")) {
    ir_omp_only(o, "|if|final|untied|mergeable|default|private|firstprivate|shared|depend|priority|affinity|in_reduction|detach|");
    if (!o->bad) ir_omp_task(o, s, p, n, 0);
  } else if (IS("taskloop") || IS("taskloop simd")) {
    ir_omp_only(o, "|if|final|untied|mergeable|default|private|firstprivate|lastprivate|shared|reduction|in_reduction|priority|grainsize|num_tasks|collapse|nogroup|"
                   "simdlen|safelen|aligned|order|linear|");
    if (IS("taskloop") && ir_omp_find(o, "linear") != NULL && strncmp(o->tok[ir_omp_find(o, "linear")->a], "__nfcxx_omp_ix", 14) != 0) ir_omp_refuse(o, "clause `linear` is not supported");
    if (!o->bad) ir_omp_task(o, s, p, n, 1);
  } else if (ir_omp_reorder(name) >= 0) ir_omp_transform(o, s, p, n);
  else if (IS("assume")) ir_omp_plain(s, p, n, d);       /* a promise of the program */
  else if (IS("metadirective")) ir_omp_refuse(o, "a selector that is not known when the program is compiled");
  else if (IS("error")) {      /* the front end has given the message of one that is not at(execution) */
    ir_omp_clause *at = ir_omp_find(o, "at"), *sev = ir_omp_find(o, "severity"), *m = ir_omp_find(o, "message");
    ir_omp_only(o, "|at|severity|message|");
    if (o->bad) return;
    if (at != NULL && at->a < at->b && strcmp(o->tok[at->a], "execution") == 0) {
      an_expr_node_ptr e = m != NULL ? ir_omp_hid_expr(ir_omp_text(o, "A:", m->a, m->b)) : NULL;
      if (m != NULL && e == NULL) { ir_omp_refuse(o, "its message"); return; }
      ir_omp_call(sev != NULL && sev->a < sev->b && strcmp(o->tok[sev->a], "warning") == 0 ? "GOMP_warning" : "GOMP_error",
                  ir_fmt("%s (const unsigned_long %s)", e != NULL ? ir_omp_hid_value(e).s : "(null (ptr void))", e != NULL ? "18446744073709551615" : "0"));
    }
    ir_omp_plain(s, p, n, d);
  } else if (IS("dispatch")) {      /* a call, on the host */
    static const char *const which[] = { "nocontext", "novariants" };
    int off[2] = { 0, 0 };
    char *dep, *when[2] = { NULL, NULL };
    ir_omp_only(o, "|depend|device|is_device_ptr|has_device_addr|nowait|novariants|nocontext|");
    if (o->bad) return;
    if ((dep = ir_omp_depend(o)) != NULL) ir_omp_call("GOMP_taskwait_depend", dep);
    ir_omp_depend_end(ir_omp_depend_made);
    for (i = 0; i < 2; i++) {
      ir_omp_clause *c = ir_omp_find(o, which[i]);
      const char *t = c != NULL && c->a + 1 == c->b ? o->tok[c->a] : "";
      if (c == NULL) continue;
      if (strcmp(t, "true") == 0 || (ir_omp_is_digit((unsigned char)t[0]) && strtoul(t, NULL, 0) != 0)) off[i] = 1;
      else if (strcmp(t, "false") != 0 && !ir_omp_is_digit((unsigned char)t[0]) && ir_omp_variants != NULL)
        when[i] = ir_let("bool", ir_fmt("(ne long %s (const long 0))", ir_omp_value(o, c->a, c->b)));
    }
    if (!o->bad) ir_omp_dispatch(s, p, n, d, when, off);
  } else if (IS("allocate")) {
    ir_omp_clause *c = ir_omp_find(o, "allocator"), *l = ir_omp_find(o, "()");
    int a, e;
    ir_omp_only(o, "|()|allocator|align|");
    if (o->bad) return;
    int own = c != NULL && (c->a + 1 != c->b || !ir_omp_allocator(o->tok[c->a]));      /* an allocator of the program's */
    char *al = NULL;
    if (own) al = ir_cv("unsigned_long", ir_omp_value(o, c->a, c->b));
    if (l == NULL) ir_omp_refuse(o, "no list");
    for (a = l != NULL ? l->a : 0; l != NULL && a < l->b && !o->bad; a = e + 1) {
      for (e = a; e < l->b && strcmp(o->tok[e], ",") != 0; e++) ;
      if (ir_omp_hid_expr(ir_omp_text(o, "L:", a, e)) == NULL) ir_omp_refuse(o, ir_fmt("the alignment of `%s`", ir_omp_text(o, "", a, e)));
      else if (own) ir_omp_allocate_var(o, a, e, al, s, 0);
    }
    if (!o->bad) ir_omp_plain(s, p, n, d);
  } else if (IS("depobj")) {
    ir_omp_depobj(o);
    ir_omp_plain(s, p, n, d);
  } else if (IS("taskgraph")) {      /* its tasks are made each time: nothing is recorded */
    ir_omp_only(o, "|graph_id|graph_reset|if|nogroup|");
    if (o->bad) return;
    if (ir_omp_find(o, "nogroup") == NULL) ir_omp_call("GOMP_taskgroup_start", "");
    ir_omp_plain(s, p, n, d);
    ir_depth = d;
    if (ir_omp_find(o, "nogroup") == NULL) ir_omp_call("GOMP_taskgroup_end", "");
  } else if (IS("taskgroup")) {
    ir_omp_reg g;
    ir_omp_only(o, "|task_reduction|allocate|");
    if (o->bad) return;
    memset(&g, 0, sizeof g);
    ir_omp_find_sections(o);
    ir_omp_reg_items(o, "task_reduction", 0, &g);
    if (o->bad) return;
    for (i = 0; i < g.n; i++) (void)ir_omp_alloc_of(o, g.it[i].item, &g.al[i]);      /* the memory is libgomp's, whatever the allocator, as with gcc */
    if (g.n > 0) ir_omp_reg_group(&g); else ir_omp_call("GOMP_taskgroup_start", "");
    ir_omp_plain(s, p, n, d);
    ir_depth = d;
    if (g.n > 0) ir_omp_reg_group_end(o, &g); else ir_omp_call("GOMP_taskgroup_end", "");
  } else {
    ir_omp_refuse(o, "this directive is not supported on Path B");
  }
#undef IS
}

/* ir_stmt's hook: 1 when s has OpenMP pragmas, and has been lowered with them. */
static int ir_omp_stmt(a_statement_ptr s, int d)
{
  a_pragma_ptr p[IR_OMP_NEST];
  int n;
  if (ir_omp_hidden(s)) return 1;
  if (ir_omp_walk_at == s) { ir_omp_walk_loop(); return 1; }
  if (ir_omp_done == s) { ir_omp_done = NULL; return 1; }
  if (ir_omp_last == s) {
    ir_omp_last = NULL;
    ir_depth = d;
    ir_omp_atomic(ir_omp_last_dir, s);
    return 1;
  }
  if (ir_omp_raw == s) { ir_omp_raw = NULL; return 0; }
  n = ir_omp_directives(s, p);
  if (n == 0) return 0;
  if (ir_omp_skip_in != NULL && ir_omp_inside(s) == ir_omp_skip_in) return 0;   /* a block between them */
  if (ir_omp_skip_in == s) {
    ir_omp_skip_in = NULL;
    if (ir_omp_skip == n) return 0;
    n -= ir_omp_skip;
    memmove(p, p + ir_omp_skip, (size_t)n * sizeof *p);
  } else if (!s->has_associated_pragma && ir_omp_is_loop(p[0]->pragma_text)) return 0;
  ir_loc_stmt(s, d);
  ir_omp_do(s, p, n, d);
  ir_depth = d;
  return 1;
}

/* threadprivate(LIST), anywhere in the file: the variables have thread storage, as gcc gives them. Before any variable is printed. */
static int ir_omp_make_threadprivate(ir_omp_dir *o, a_variable_ptr v)
{
  if (v->is_thread_local) return 1;      /* C++: the front end did it (nfcxx_omp_thread_vars) */
  if (!C_mode() && (v->init_kind == initk_dynamic || ir_omp_copied_by_code(ir_omp_elem(v->type)))) {
    ir_omp_refuse(o, ir_fmt("`%s` is initialized or destroyed by code", v->source_corresp.name));
    return 0;
  }
  v->decl_modifiers |= DM_THREAD;
  return 1;
}

static void ir_omp_module(void)
{
  nfcxx_omp_hidden *h;
  nfcxx_omp_text *t;
  a_pragma_ptr p;
  const char *e = getenv("NFCXX_IR_OPENMP");
  ir_omp = e != NULL && strcmp(e, "1") == 0;
  if (!ir_omp) return;
  ir_buf_begin(&ir_out_funcs);
  ir_omp_find_variants();
  {
    nfcxx_omp_between *b;
    for (b = *nfcxx_omp_betweens(); b != NULL; b = b->next) {      /* the functions defined between `begin declare variant` and its end */
      ir_omp_variant *v;
      nfcxx_omp_pair *of;
      for (of = b->pairs; of != NULL; of = of->next) {      /* the instances of a template */
        if (of->to == NULL || b->special) continue;
        if ((v = (ir_omp_variant *)calloc(1, sizeof *v)) == NULL) abort();
        v->base = (a_routine_ptr)of->base;
        v->to = (a_routine_ptr)of->to;
        v->match = b->match;
        v->instance = 1;
        v->next = ir_omp_variants;
        ir_omp_variants = v;
      }
      if (b->generic) continue;
      if ((v = (ir_omp_variant *)calloc(1, sizeof *v)) == NULL) abort();
      ir_omp_routine_name = b->fresh;
      ir_omp_routine_base = ir_omp_routine_found = NULL;
      ir_omp_routine_n = 0;
      ir_omp_each_scope(il_header.primary_scope, ir_omp_routine_in);
      v->to = ir_omp_routine_found;
      v->base = b->special ? (b->pairs != NULL ? (a_routine_ptr)b->pairs->base : NULL) : ir_omp_routine_n == 1 ? ir_omp_routine(b->base, v->to) : NULL;
      if (v->base == NULL) { ir_omp_refuse(ir_omp_parse("omp begin declare variant", 0), ir_fmt("no function `%s` of this type outside of it", b->base)); break; }
      v->match = b->match;
      v->next = ir_omp_variants;
      ir_omp_variants = v;
    }
  }
  for (t = *nfcxx_omp_list(); t != NULL; t = t->next) {
    ir_omp_dir *o = ir_omp_parse(t->text, 0);
    if (strcmp(o->name, "cancel parallel") == 0) ir_omp_cancels = 1;
    ir_omp_clause *c = ir_omp_find(o, "()");
    char *parts[4];
    int a;
    /* (`declare simd` has nothing to do; a `declare reduction` of a template without instances neither: one that a clause does not find is refused there) */
    if (t->passed && !t->bound && strcmp(o->name, "requires") != 0 && strcmp(o->name, "declare simd") != 0 && !(strcmp(o->name, "allocate") == 0 && (t->local || ir_omp_find(o, "align") == NULL)) && !(strcmp(o->name, "declare") == 0 && ir_omp_find(o, "reduction") != NULL)) ir_omp_refuse(o, "it is not before a statement or a declaration");
    if (strcmp(o->name, "declare") == 0 && !nfcxx_omp_reduction_parts(t->text, &parts[0], &parts[1], &parts[2], &parts[3]) && ir_omp_find(o, "reduction") != NULL) ir_omp_refuse(o, "a reduction with a syntax that is not understood");
    if (strcmp(o->name, "declare") == 0 && ir_omp_find(o, "induction") != NULL)
      if (!nfcxx_omp_induction_parts(t->text, &parts[0], &parts[1], &parts[2], &parts[3])) ir_omp_refuse(o, "an induction with a syntax that is not understood");
    if (strcmp(o->name, "declare") == 0 && ir_omp_find(o, "variant") != NULL) {      /* a mapper has nothing to do: one memory */
      const char *m = strstr(t->text, "match");
      char *traits;
      long score;
      m = m != NULL ? strchr(m, '(') : NULL;
      if (ir_omp_unvaried(t) && (m == NULL || !ir_omp_simd_variant(m)) && (m == NULL || nfcxx_omp_matches(nfcxx_omp_trim(m + 1, nfcxx_omp_upto(m + 1, "", 0)), &traits, &score, NULL, nfcxx_omp_any_construct, NULL) != 0))
        ir_omp_refuse(o, ir_fmt("a variant that the program may have to call here, and that is not found or not supported: `%s`", ir_omp_text(o, "", ir_omp_find(o, "variant")->a, ir_omp_find(o, "variant")->b)));
    }
    if (strcmp(o->name, "allocate") == 0 && !t->local && (c == NULL || ir_omp_find(o, "align") != NULL)) ir_omp_refuse(o, "`align` outside of a function that is not a power of two, or for what is not a variable of the file");
    if (strcmp(o->name, "allocate") == 0 && t->local != 1 && (c = ir_omp_find(o, "allocator")) != NULL && (c->a + 1 != c->b || !ir_omp_allocator(o->tok[c->a]))) ir_omp_refuse(o, "an allocator that is not predefined");
    if (strcmp(o->name, "threadprivate") != 0 || c == NULL || t->local) continue;
    for (a = c->a; a < c->b; a += 2) {
      a_variable_ptr v = ir_omp_in_list(il_header.primary_scope->variables, o->tok[a]);
      if (v == NULL || (a + 1 < c->b && strcmp(o->tok[a + 1], ",") != 0)) { ir_omp_refuse(o, ir_fmt("`%s` is not a variable of the file", o->tok[a])); break; }
      if (!ir_omp_make_threadprivate(o, v)) break;
    }
  }
  for (h = *nfcxx_omp_hiddens(); h != NULL; h = h->next) {     /* static variables of functions */
    an_expr_node_ptr x = ((a_statement_ptr)h->stmt)->expr;
    ir_omp_dir *o;
    if (strncmp(h->key, "T:", 2) != 0) continue;
    o = ir_omp_parse("omp threadprivate", 0);
    while (x != NULL && x->kind == enk_operation) x = ir_operand(x, 0);
    if (x == NULL || x->kind != enk_variable || x->variant.variable.ptr->storage_class == (a_storage_class)sc_auto ||
        x->variant.variable.ptr->storage_class == (a_storage_class)sc_register || x->variant.variable.ptr->is_parameter)
      ir_omp_refuse(o, ir_fmt("`%s` is not a static variable", h->key + 2));
    else ir_omp_make_threadprivate(o, x->variant.variable.ptr);
  }
  for (p = il_header.primary_scope->pragmas; p != NULL; p = p->next) {
    if (p->pragma_text != NULL && strncmp(p->pragma_text, "omp", 3) == 0 && p->entity.kind != (an_il_entry_kind)iek_statement) {
      ir_omp_dir *o = ir_omp_parse(p->pragma_text, 0);
      if (!o->bad && strstr("|threadprivate|declare|declare simd|declare target|begin declare target|end declare target|requires|assumes|begin assumes|end assumes|nothing|allocate|",
                            ir_fmt("|%s|", o->name)) == NULL)
        ir_omp_refuse(o, "no statement of a function follows");
    }
  }
  ir_buf_end(&ir_out_funcs);
}
