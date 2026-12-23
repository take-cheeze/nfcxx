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
    if (r->scope == ir_cur_scope && (v = ir_omp_in_list(r->scope->variant.routine.parameters, name)) != NULL) return v;
  }
  return ir_omp_in_list(il_header.primary_scope->variables, name);
}

/* ---- the text of a directive ---- */

#define IR_OMP_TOK 512
#define IR_OMP_CL 64
typedef struct ir_omp_clause {
  const char *name;
  int a, b;                        /* the tokens between its parentheses: [a, b); a == b when it has none */
} ir_omp_clause;
typedef struct ir_omp_dir {
  char *tok[IR_OMP_TOK];
  int ntok;
  char *name;                      /* the directive's words: "parallel for" */
  ir_omp_clause cl[IR_OMP_CL];
  int ncl;
  int d;                           /* the depth its statements are written at */
  int bad;                         /* it has been refused */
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
    "teams", "distribute", "cancel", "cancellation", "loop", "scope", "scan", "tile", "unroll", "requires", "assume", "assumes", "begin",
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
    t = (char *)malloc((size_t)(q - p) + 1);
    if (t == NULL) abort();
    memcpy(t, p, (size_t)(q - p));
    t[q - p] = '\0';
    if (o->ntok == IR_OMP_TOK) { ir_omp_refuse(o, "the line is too long"); return o; }
    o->tok[o->ntok++] = t;
    p = q;
  }
  i = o->ntok > 0 && strcmp(o->tok[0], "omp") == 0 ? 1 : 0;
  for (; i < o->ntok && ir_omp_word(o->tok[i]); i++) o->name = o->name[0] == '\0' ? ir_dup(o->tok[i]) : ir_fmt("%s %s", o->name, o->tok[i]);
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

/* Refuse the clauses that are not in the list ok ("|a|b|"). */
static void ir_omp_only(ir_omp_dir *o, const char *ok)
{
  int i;
  for (i = 0; i < o->ncl && !o->bad; i++)
    if (strstr(ok, ir_fmt("|%s|", o->cl[i].name)) == NULL) ir_omp_refuse(o, ir_fmt("clause `%s` is not supported", o->cl[i].name));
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

enum { IR_OMP_PRIVATE = 1, IR_OMP_FIRST = 2, IR_OMP_LAST = 4, IR_OMP_REDUCE = 8 };
typedef struct ir_omp_copy {
  a_variable_ptr var;
  int slot;                        /* its entry in ir_slots */
  char *old;                       /* what the entry held */
  a_type_ptr t;                    /* the object's type (a reference's referent) */
  char *orig, *copy;               /* the addresses of the object and of the thread's copy */
  int what, level;
  const char *op;                  /* of a reduction */
  struct ir_omp_copy *prev;
} ir_omp_copy;
static ir_omp_copy *ir_omp_copies;     /* the variables that have a copy here, the most recent first */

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

/* From here to ir_omp_drop the function's code for v uses a fresh object. NULL when its type is not supported. */
static ir_omp_copy *ir_omp_privatize(ir_omp_dir *o, a_variable_ptr v, int what)
{
  ir_omp_copy *c;
  a_type_ptr e;
  const char *nm = v->source_corresp.name;
  a_type_ptr t = ir_is_ref_type(v->type) ? skip_typerefs(v->type)->variant.pointer.type : v->type;
  e = ir_omp_elem(t);
  if (v->is_vla || ir_type_is_variable(t)) { ir_omp_refuse(o, ir_fmt("a copy of `%s`, an array of variable length", nm)); return NULL; }
  if (!C_mode() && (e->kind == tk_struct || e->kind == tk_union || e->kind == tk_class) &&
      (!is_trivially_copyable_type(e) || type_has_nontrivial_default_constructor(e))) {
    ir_omp_refuse(o, ir_fmt("a copy of `%s`, whose class has a constructor, destructor or copy operation of its own", nm));
    return NULL;
  }
  c = (ir_omp_copy *)calloc(1, sizeof *c);
  if (c == NULL) abort();
  c->var = v;
  c->t = t;
  c->what = what;
  c->level = ir_omp_level;
  c->slot = ir_omp_slot_index(v);
  c->old = ir_slots.e[c->slot].op;
  c->orig = ir_is_ref_type(v->type) ? ir_load(ir_mk_addr(c->old, v->type, 0)).s : c->old;
  {
    char *key = (char *)malloc(1);     /* a slot of its own, named after the variable */
    c->copy = (char *)ir_slot_op(key, ir_name_or(nm, "tmp"), t, ir_is_ref_type(v->type) ? 0 : (unsigned long long)alignment_of_variable(v));
    if (ir_is_ref_type(v->type)) {
      char *pkey = (char *)malloc(1);
      const char *ps = ir_slot_op(pkey, ir_name_or(nm, "tmp"), v->type, 0);
      ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(v->type), ps, c->copy));
      ir_slots.e[c->slot].op = (char *)ps;
    } else {
      ir_slots.e[c->slot].op = c->copy;
    }
  }
  c->prev = ir_omp_copies;
  ir_omp_copies = c;
  return c;
}

static void ir_omp_assign(a_type_ptr t, const char *dst, const char *src)
{
  if (ir_is_aggregate(t) || ir_is_memval(t)) ir_copy(t, dst, src);
  else ir_store(t, dst, ir_load(ir_mk_addr((char *)src, t, 0)).s, 0);
}

static void ir_omp_drop(ir_omp_copy *mark)
{
  while (ir_omp_copies != mark) {
    ir_omp_copy *c = ir_omp_copies;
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

/* Start the copy (combine 0) or add it to the original (combine 1), element by element for an array. */
static void ir_omp_reduce(ir_omp_dir *o, ir_omp_copy *c, int combine)
{
  a_type_ptr e = ir_omp_elem(c->t);
  unsigned long long n = ir_size_of(c->t) / ir_size_of(e);
  int d = ir_depth;
  char *dst = combine ? c->orig : c->copy, *src = c->copy;
  ir_val k;
  char *i;
  if (skip_typerefs(c->t)->kind != tk_array) {
    if (combine) ir_omp_combine(o, c->op, e, dst, src);
    else ir_store(e, dst, ir_omp_identity(c->op, e).s, 0);
    return;
  }
  k = ir_temp(ir_omp_long());
  ir_emit(ir_fmt("(store long %s (const long 0))", k.s));
  ir_line(d, "(loop");
  ir_line(d + 1, "(body");
  ir_depth = d + 2;
  i = ir_let("long", ir_fmt("(load long %s)", k.s));
  ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.s long %s (const long %llu))", i, n))));
  dst = ir_elem_addr(dst, i, e, 0).s;
  if (combine) ir_omp_combine(o, c->op, e, dst, ir_elem_addr(src, i, e, 0).s);
  else ir_store(e, dst, ir_omp_identity(c->op, e).s, 0);
  ir_close(1);
  ir_line(d + 1, "(step");
  ir_emit(ir_fmt("(store long %s %s)", k.s, ir_let("long", ir_fmt("(wadd long %s (const long 1))", ir_let("long", ir_fmt("(load long %s)", k.s))))));
  ir_close(2);
  ir_depth = d;
}

static void ir_omp_call(const char *name, const char *args)
{
  ir_emit(ir_fmt("(eval (call void &\"%s\"%s%s))", name, args[0] != '\0' ? " " : "", args));
}

/* The variables in the list of tokens [a, b), one by one: NULL at the end or when it is refused. */
static a_variable_ptr ir_omp_next_var(ir_omp_dir *o, int *a, int b)
{
  a_variable_ptr v;
  if (o->bad || *a >= b) return NULL;
  if (*a + 1 < b && strcmp(o->tok[*a + 1], ",") != 0) { ir_omp_refuse(o, "an item of a clause's list that is not the name of a variable"); return NULL; }
  v = ir_omp_var(o->tok[*a]);
  if (v == NULL) ir_omp_refuse(o, ir_fmt("`%s` is not a variable of the function or the file", o->tok[*a]));
  *a += 2;
  return v;
}

static a_variable_ptr ir_omp_no_private; /* a combined construct's loop variable: the loop makes its copy, after its start is read */

/* The firstprivate copy of v that the same combined construct made before n: they are at one level, in one region. */
static ir_omp_copy *ir_omp_combined;     /* the copies made by the parallel part of the combined construct being lowered, up to ... */
static ir_omp_copy *ir_omp_combined_end; /* ... this one */
static ir_omp_copy *ir_omp_first_of(a_variable_ptr v, ir_omp_copy *n)
{
  ir_omp_copy *c;
  for (c = ir_omp_combined; c != NULL && c != ir_omp_combined_end; c = c->prev)
    if (c != n && c->var == v && (c->what & IR_OMP_FIRST)) return c;
  return NULL;
}

/* The copies the clauses ask for: which is a list of the clause names that count. The construct has made the copies after mark. */
static void ir_omp_data(ir_omp_dir *o, const char *which, ir_omp_copy *mark)
{
  int i;
  for (i = 0; i < o->ncl && !o->bad; i++) {
    ir_omp_clause *c = &o->cl[i];
    const char *op = NULL;
    int a = c->a, what;
    a_variable_ptr v;
    if (strstr(which, ir_fmt("|%s|", c->name)) == NULL) continue;
    what = strcmp(c->name, "private") == 0 ? IR_OMP_PRIVATE : strcmp(c->name, "firstprivate") == 0 ? IR_OMP_FIRST :
           strcmp(c->name, "lastprivate") == 0 ? IR_OMP_LAST : IR_OMP_REDUCE;
    if (what == IR_OMP_REDUCE || (what == IR_OMP_LAST && a + 1 < c->b && strcmp(o->tok[a + 1], ":") == 0)) {
      op = a < c->b ? o->tok[a] : "";
      if (a + 1 >= c->b || strcmp(o->tok[a + 1], ":") != 0 || what == IR_OMP_LAST ||
          strstr("|+|-|*|&|^|min|max|&&|", ir_fmt("|%s|", op)) == NULL) {
        if (what != IR_OMP_REDUCE || (strcmp(op, "|") != 0 && strcmp(op, "||") != 0) || strcmp(o->tok[a + 1], ":") != 0) {
          ir_omp_refuse(o, ir_fmt("`%s(%s...)`", c->name, op));
          return;
        }
      }
      a += 2;
    }
    while ((v = ir_omp_next_var(o, &a, c->b)) != NULL) {
      ir_omp_copy *n = ir_omp_copy_of(v), *m;
      if (v == ir_omp_no_private && what == IR_OMP_PRIVATE) continue;
      for (m = ir_omp_copies; m != mark && m != n; m = m->prev) ;
      if (m == mark) n = NULL;       /* an outer directive's copy */
      if (n == NULL) n = ir_omp_privatize(o, v, what);
      if (n == NULL) return;
      if (what == IR_OMP_LAST && m == mark && (m = ir_omp_first_of(v, n)) != NULL) {
        /* parallel for firstprivate(x) lastprivate(x): starts as the thread's copy, ends in the program's x */
        ir_omp_assign(n->t, n->copy, m->copy);
        n->orig = m->orig;
      }
      n->what |= what;
      if (what == IR_OMP_FIRST) ir_omp_assign(n->t, n->copy, n->orig);
      if (what == IR_OMP_REDUCE) {
        a_type_ptr e = ir_omp_elem(n->t);
        n->op = op;
        if (!ir_is_integer(e) && !ir_is_float(e) && !ir_is_fobj(e)) { ir_omp_refuse(o, ir_fmt("reduction of `%s`, which is not arithmetic", v->source_corresp.name)); return; }
        ir_omp_reduce(o, n, 0);
      }
    }
  }
}

/* After the construct: the reductions into the originals, under libgomp's lock. */
static void ir_omp_reductions(ir_omp_dir *o, ir_omp_copy *mark)
{
  ir_omp_copy *c;
  int any = 0;
  for (c = ir_omp_copies; c != mark; c = c->prev) if (c->what & IR_OMP_REDUCE) any = 1;
  if (!any) return;
  ir_omp_call("GOMP_atomic_start", "");
  for (c = ir_omp_copies; c != mark; c = c->prev) if (c->what & IR_OMP_REDUCE) ir_omp_reduce(o, c, 1);
  ir_omp_call("GOMP_atomic_end", "");
}

/* lastprivate: flag (a bool operand) is true in the thread that ran the last iteration. */
static void ir_omp_lasts(ir_omp_copy *mark, const char *flag)
{
  ir_omp_copy *c;
  int d = ir_depth;
  for (c = ir_omp_copies; c != mark; c = c->prev) {
    if (!(c->what & IR_OMP_LAST)) continue;
    ir_line(d, ir_fmt("(if %s", flag));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    ir_omp_assign(c->t, c->orig, c->copy);
    ir_close(2);
    ir_depth = d;
  }
}

/* ---- the code another thread runs ---- */

#define IR_OMP_NOPAD (-1)
static int ir_omp_eh_pad(char **label)
{
#if IR_EH_TABLES
  if (ir_eh_on) {
    int id = ir_eh_pad_id(ir_eh_region, ir_eh_cur);
    *label = ir_eh_node_label(ir_eh_region == null_eh_region_number && ir_eh_cur != NULL ? ir_eh_cur->entry_region : ir_eh_region, ir_eh_cur);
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
  int i, a;
  for (i = 0; i < o->ncl; i++)
    if (strcmp(o->cl[i].name, clause) == 0)
      for (a = o->cl[i].a; a < o->cl[i].b; a++)
        if (v->source_corresp.name != NULL && strcmp(o->tok[a], v->source_corresp.name) == 0 && ir_omp_var(o->tok[a]) == v) return 1;
  return 0;
}

static void ir_omp_outer_var(ir_omp_dir *o, a_variable_ptr v, int level, int task)
{
  const char *op = ir_tab_find(&ir_slots, v), *mode = "shared";
  int first = task && ir_omp_named(o, "firstprivate", v);
  if (op == NULL && first && var_has_static_or_thread_storage_duration(v)) op = ir_global_op(v);
  if (op == NULL || (op[0] != '$' && !task)) return;
  if (v->source_corresp.name == NULL) mode = "copy";
  else if (task) {
    ir_omp_copy *c = ir_omp_copy_of(v);
    ir_omp_clause *def = ir_omp_find(o, "default");
    const char *dk = def != NULL && def->a < def->b ? o->tok[def->a] : "";
    int shared = !first && (ir_omp_named(o, "shared", v) || strcmp(dk, "shared") == 0 ||
                            (strcmp(dk, "firstprivate") != 0 && level < ir_omp_level && (c == NULL || c->level < ir_omp_level)));
    if (!shared) {
      a_type_ptr e = ir_omp_elem(v->type);
      mode = ir_is_ref_type(v->type) ? "ref" :
             !v->is_vla && !C_mode() && (e->kind == tk_struct || e->kind == tk_union || e->kind == tk_class) && !is_trivially_copyable_type(e) ? "nocopy" : "copy";
    }
  }
  fprintf(nf_out, "\n%*s(v %s %s ", 2 * ir_depth + 2, "", op, mode);
  nf_put_type(v->type);
  fprintf(nf_out, " %llu %llu \"%s\")", ir_size_of(v->type), (unsigned long long)alignment_of_variable(v), ir_name_or(v->source_corresp.name, "tmp"));
}

static void ir_omp_outer(ir_omp_dir *o, int task)
{
  ir_omp_scope *r;
  ir_omp_copy *c;
  a_variable_ptr v;
  int i, a;
  ir_line(ir_depth, "(outer");
  for (r = ir_omp_scopes; r != NULL; r = r->prev) {
    for (v = r->scope->nonstatic_variables; v != NULL; v = v->next) if (!ignore_variable_in_back_end(v)) ir_omp_outer_var(o, v, r->level, task);
    if (r->scope == ir_cur_scope) for (v = r->scope->variant.routine.parameters; v != NULL; v = v->next) ir_omp_outer_var(o, v, r->level, task);
  }
  /* objects of static storage with a copy here, or that the task takes a copy of */
  for (c = ir_omp_copies; c != NULL; c = c->prev)
    if (var_has_static_or_thread_storage_duration(c->var) && ir_omp_copy_of(c->var) == c) ir_omp_outer_var(o, c->var, 0, task);
  for (i = 0; task && i < o->ncl; i++) {
    if (strcmp(o->cl[i].name, "firstprivate") != 0) continue;
    for (a = o->cl[i].a; a < o->cl[i].b; a++)
      if ((v = ir_omp_var(o->tok[a])) != NULL && var_has_static_or_thread_storage_duration(v) && ir_omp_copy_of(v) == NULL) ir_omp_outer_var(o, v, 0, task);
  }
  ir_close(1);
}

/* ---- loops ---- */

#define IR_OMP_COLLAPSE 8
typedef struct ir_omp_loop {
  a_variable_ptr var;
  a_type_ptr t;                    /* var's type */
  char *lb, *step, *n;             /* the first value; the step (long, elements for a pointer); the iterations (unsigned long) */
  int unit;                        /* i < ub; i++: the variable itself can count */
  a_statement_ptr body;
} ir_omp_loop;

static an_expr_node_ptr ir_omp_strip(an_expr_node_ptr e)
{
  while (e != NULL && ((e->kind == enk_operation && e->variant.operation.kind == (an_expr_operator_kind)eok_cast) || e->kind == enk_object_lifetime))
    e = e->kind == enk_operation ? ir_operand(e, 0) : e->variant.object_lifetime.expr;
  return e;
}

static int ir_omp_is_var(an_expr_node_ptr e, a_variable_ptr v)
{
  e = ir_omp_strip(e);
  return e != NULL && e->kind == enk_variable && e->variant.variable.ptr == v;
}

static int ir_omp_opk(an_expr_node_ptr e) { return e != NULL && e->kind == enk_operation ? (int)e->variant.operation.kind : -1; }

static a_variable_ptr ir_omp_loop_var(a_statement_ptr s)
{
  an_expr_node_ptr e = s->variant.for_loop.extra_info != NULL ? ir_omp_strip(s->variant.for_loop.extra_info->increment) : NULL;
  if (e != NULL && e->kind == enk_operation) e = ir_omp_strip(ir_operand(e, 0));
  return e != NULL && e->kind == enk_variable ? e->variant.variable.ptr : NULL;
}

/* The canonical loop s: its variable, first value, step and number of iterations, computed here. */
static int ir_omp_canon(ir_omp_dir *o, a_statement_ptr s, ir_omp_loop *l)
{
  a_for_loop_ptr extra = s->variant.for_loop.extra_info;
  an_expr_node_ptr inc = extra != NULL ? ir_omp_strip(extra->increment) : NULL, c = ir_omp_strip(s->expr), a0, by = NULL, lhs, rhs, ube;
  int k = ir_omp_opk(inc), sign = 1, ck, up, swapped, pt, d = ir_depth;
  ir_val v0, vc, ub, slot;
  char *cond, *A, *B, *m, *diff;
  const char *bad = "the loop is not of the form `for (i = a; i < b; i += c)` with an integer or pointer variable";
  unsigned long long esize = 1;
  long long one;
  if (inc == NULL || c == NULL || inc->kind != enk_operation || c->kind != enk_operation) { ir_omp_refuse(o, bad); return 0; }
  a0 = ir_omp_strip(ir_operand(inc, 0));
  if (a0 == NULL || a0->kind != enk_variable) { ir_omp_refuse(o, bad); return 0; }
  l->var = a0->variant.variable.ptr;
  l->t = l->var->type;
  pt = ir_is_pointer(l->t) && !ir_is_ref_type(l->t);
  if ((!pt && !ir_is_integer(l->t)) || ir_is_bool(l->t) || ir_is_i128(l->t)) { ir_omp_refuse(o, bad); return 0; }
  if (k == (int)eok_pre_incr || k == (int)eok_post_incr) sign = 1;
  else if (k == (int)eok_pre_decr || k == (int)eok_post_decr) sign = -1;
  else if (k == (int)eok_add_assign || k == (int)eok_padd_assign) by = ir_operand(inc, 1);
  else if (k == (int)eok_subtract_assign || k == (int)eok_psubtract_assign) { by = ir_operand(inc, 1); sign = -1; }
  else if (k == (int)eok_assign) {
    an_expr_node_ptr r = ir_omp_strip(ir_operand(inc, 1));
    int rk = ir_omp_opk(r);
    if (rk == (int)eok_add || rk == (int)eok_padd) by = ir_omp_is_var(ir_operand(r, 0), l->var) ? ir_operand(r, 1) :
                                                        ir_omp_is_var(ir_operand(r, 1), l->var) ? ir_operand(r, 0) : NULL;
    else if ((rk == (int)eok_subtract || rk == (int)eok_psubtract) && ir_omp_is_var(ir_operand(r, 0), l->var)) { by = ir_operand(r, 1); sign = -1; }
    if (by == NULL) { ir_omp_refuse(o, bad); return 0; }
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
  } else {
    v0 = ir_load(ir_var_addr(l->var, l->t, 0));
  }
  l->lb = v0.s;
  if (pt) esize = ir_size_of(skip_typerefs(l->t)->variant.pointer.type);
  if (by == NULL) l->step = ir_fmt("(const long %d)", sign);
  else {
    l->step = ir_omp_as_long(o, ir_rval(by));
    if (sign < 0) l->step = ir_let("long", ir_fmt("(wneg long %s)", l->step));
  }
  ub = ir_rval(ube);
  if (o->bad) return 0;
  vc = pt || strcmp(ir_valtext(lhs->type), v0.ty) == 0 ? v0 : ir_mk_value(ir_cv(ir_valtext(lhs->type), v0.s), lhs->type);
  if (ck == (int)eok_ne && by != NULL && !(ir_osz_const(by, &one) && one == 1)) { ir_omp_refuse(o, "a loop that ends at `!=` with a step other than 1"); return 0; }
  up = ck == (int)eok_lt || ck == (int)eok_le || (ck == (int)eok_ne && sign > 0);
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

/* The value of the loop variable in iteration k (an unsigned long). */
static char *ir_omp_at(ir_omp_loop *l, const char *k)
{
  char *off = strcmp(l->step, "(const long 1)") == 0 ? ir_cv("long", k) : ir_let("long", ir_fmt("(wmul long %s %s)", ir_cv("long", k), l->step));
  if (ir_is_pointer(l->t)) return ir_ptr_add(l->lb, off, l->t, skip_typerefs(l->t)->variant.pointer.type).s;
  return ir_cv(ir_valtext(l->t), ir_let("long", ir_fmt("(wadd long %s %s)", ir_cv("long", l->lb), off)));
}

/* The only loop of a body (through blocks): collapse's inner loop. Its blocks' scopes are entered, its variable is made
   private, and the initialization C++ has before the loop is lowered. */
static a_statement_ptr ir_omp_inner(ir_omp_dir *o, a_statement_ptr s)
{
  a_statement_ptr pre[16], t, only;
  a_variable_ptr v;
  int n = 0, i;
  while (s != NULL && s->kind == stmk_block) {
    only = NULL;
    (void)ir_omp_enter(s->variant.block.extra_info != NULL ? s->variant.block.extra_info->assoc_scope : NULL);
    for (t = s->variant.block.statements; t != NULL; t = t->next) {
      if (t->kind == stmk_empty || t->kind == stmk_decl || (t->kind == stmk_label && t->next == NULL)) continue;
      if (only != NULL) {              /* what came before is the initialization, when it is a plain statement */
        if (n == 16 || (only->kind != stmk_init && only->kind != stmk_expr) || only->has_associated_pragma) return NULL;
        pre[n++] = only;
      }
      only = t;
    }
    s = only;
  }
  if (s == NULL || s->kind != stmk_for || s->has_associated_pragma || (v = ir_omp_loop_var(s)) == NULL) return NULL;
  for (i = 0; i < n; i++)             /* nothing but the loop variable's: another statement is not part of a loop nest */
    if (pre[i]->kind == stmk_init ? pre[i]->variant.dynamic_init == NULL || pre[i]->variant.dynamic_init->variable != v
                                  : ir_omp_opk(ir_omp_strip(pre[i]->expr)) != (int)eok_assign || !ir_omp_is_var(ir_operand(ir_omp_strip(pre[i]->expr), 0), v))
      return NULL;
  if (ir_omp_privatize(o, v, IR_OMP_PRIVATE) == NULL) return NULL;
  for (i = 0; i < n; i++) ir_stmt(pre[i], ir_depth);
  return s;
}

static char *ir_omp_u(const char *slot) { return ir_let("unsigned_long", ir_fmt("(load unsigned_long %s)", slot)); }

/* Iterations [from, to) (addresses of unsigned long objects) of the loops, by one thread. */
static void ir_omp_run(ir_omp_loop *l, int nl, const char *from, const char *to)
{
  int d = ir_depth, i;
  a_statement_ptr body = l[nl - 1].body;
  char *var0 = ir_var_addr(l[0].var, l[0].t, 0).s, *vt = ir_valtext(l[0].t), *e = NULL, *end = NULL, *k = NULL;
  int unit = nl == 1 && l[0].unit && !ir_is_pointer(l[0].t);
  if (nl == 1) ir_emit(ir_fmt("(store %s %s %s)", vt, var0, ir_omp_at(&l[0], ir_omp_u(from))));
  if (unit) end = ir_omp_at(&l[0], ir_omp_u(to));
  else e = ir_omp_u(to);
  ir_line(d, "(loop");
  ir_line(d + 1, "(body");
  ir_depth = d + 2;
  if (unit) {
    ir_val x = ir_load(ir_var_addr(l[0].var, l[0].t, 0));
    ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.%s %s %s %s)", ir_is_signed(l[0].t) ? "s" : "u", vt, x.s, end))));
  } else {
    k = ir_omp_u(from);
    ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", k, e))));
  }
  for (i = nl - 1; nl > 1 && i >= 0; i--) {    /* the last loop's variable goes round fastest */
    char *q = i > 0 ? ir_o2("cdiv", "unsigned_long", k, l[i].n) : NULL;
    char *r = i > 0 ? ir_o2("wsub", "unsigned_long", k, ir_o2("wmul", "unsigned_long", q, l[i].n)) : k;
    ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(l[i].t), ir_var_addr(l[i].var, l[i].t, 0).s, ir_omp_at(&l[i], r)));
    k = q;
  }
  ir_loop_push(body);
  ir_stmt(body, d + 2);
  ir_loop_pop();
  ir_close(1);
  ir_line(d + 1, "(step");
  ir_depth = d + 2;
  if (!unit) ir_emit(ir_fmt("(store unsigned_long %s %s)", from, ir_o2("wadd", "unsigned_long", ir_omp_u(from), "(const unsigned_long 1)")));
  if (nl == 1) {
    ir_val x = ir_load(ir_var_addr(l[0].var, l[0].t, 0));
    char *nx = ir_is_pointer(l[0].t) ? ir_ptr_add(x.s, l[0].step, l[0].t, skip_typerefs(l[0].t)->variant.pointer.type).s
               : ir_o2("wadd", vt, x.s, strncmp(l[0].step, "(const long ", 12) == 0 ? ir_fmt("(const %s %s", vt, l[0].step + 12) : ir_cv(vt, l[0].step));
    ir_emit(ir_fmt("(store %s %s %s)", vt, var0, nx));
  }
  ir_close(2);
  ir_depth = d;
}

/* A loop with its iterations shared out among the team (share), or all of them here (simd). combined: the end of a
   parallel construct follows, which is the barrier. */
static void ir_omp_for(ir_omp_dir *o, a_statement_ptr s, int share, int combined)
{
  ir_omp_loop l[IR_OMP_COLLAPSE];
  ir_omp_copy *mark = ir_omp_copies, *c;
  ir_omp_scope *scopes = ir_omp_scopes;
  ir_omp_clause *cl;
  a_type_ptr ul = integer_type((an_integer_kind)ik_unsigned_long);
  int nl = 1, i, d = ir_depth, chunked = 0;
  const char *sched = "static";
  char *n, *chunk = NULL, *last;
  ir_val from, to, lastf;
  if ((cl = ir_omp_find(o, "collapse")) != NULL) nl = cl->b == cl->a + 1 ? atoi(o->tok[cl->a]) : 0;
  if (nl < 1 || nl > IR_OMP_COLLAPSE) { ir_omp_refuse(o, "`collapse` with this argument"); return; }
  if (s == NULL || s->kind != stmk_for) { ir_omp_refuse(o, "no `for` loop of a supported form follows"); return; }
  if ((cl = ir_omp_find(o, "schedule")) != NULL) {
    int a = cl->a;
    while (a + 1 < cl->b && (strcmp(o->tok[a], "monotonic") == 0 || strcmp(o->tok[a], "nonmonotonic") == 0 || strcmp(o->tok[a], "simd") == 0)) a += 2;
    sched = a < cl->b ? o->tok[a] : "";
    if (a + 2 < cl->b) chunk = ir_omp_value(o, a + 2, cl->b);
    if (strstr("|static|dynamic|guided|runtime|auto|", ir_fmt("|%s|", sched)) == NULL) ir_omp_refuse(o, ir_fmt("`schedule(%s)`", sched));
    if (strcmp(sched, "auto") == 0) sched = "static";
  }
  for (i = 0; i < nl && !o->bad; i++) {
    if (!ir_omp_canon(o, s, &l[i])) break;
    if (i + 1 < nl) {
      a_statement_ptr in = ir_omp_inner(o, l[i].body);
      if (in == NULL) ir_omp_refuse(o, "`collapse` of loops that are not directly inside each other");
      s = in;
    }
  }
  if (o->bad) { ir_omp_drop(mark); ir_omp_leave(scopes); return; }
  n = l[0].n;
  for (i = 1; i < nl; i++) n = ir_o2("wmul", "unsigned_long", n, l[i].n);
  for (i = 0; i < nl; i++) {
    for (c = ir_omp_copies; c != mark && c->var != l[i].var; c = c->prev) ;   /* ir_omp_inner made an inner loop's */
    if (c == mark) (void)ir_omp_privatize(o, l[i].var, IR_OMP_PRIVATE);
  }
  ir_omp_data(o, share && !combined ? "|private|firstprivate|lastprivate|reduction|" : share ? "|lastprivate|" : "|private|lastprivate|", mark);
  if (o->bad) { ir_omp_drop(mark); ir_omp_leave(scopes); return; }
  ir_omp_combined = NULL;
  from = ir_temp(ul);
  to = ir_temp(ul);
  lastf = ir_temp(integer_type((an_integer_kind)ik_int));
  ir_emit(ir_fmt("(store int %s (const int 0))", lastf.s));
  if (!share) {
    ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long 0))", from.s));
    ir_emit(ir_fmt("(store unsigned_long %s %s)", to.s, n));
    ir_emit(ir_fmt("(store int %s %s)", lastf.s, ir_cv("int", ir_let("bool", ir_fmt("(ne unsigned_long %s (const unsigned_long 0))", n)))));
    ir_omp_run(l, nl, from.s, to.s);
  } else if (strcmp(sched, "static") == 0) {
    char *nth = ir_cv("unsigned_long", ir_let("int", "(call int &\"omp_get_num_threads\")"));
    char *tid = ir_cv("unsigned_long", ir_let("int", "(call int &\"omp_get_thread_num\")"));
    if (chunk == NULL) {               /* one block a thread: the first n % nth of them have one more */
      char *q = ir_o2("cdiv", "unsigned_long", n, nth), *r = ir_o2("crem", "unsigned_long", n, nth), *lt, *f;
      lt = ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", tid, r));
      ir_emit(ir_fmt("(store unsigned_long %s %s)", from.s, ir_o2("wadd", "unsigned_long", ir_o2("wmul", "unsigned_long", q, tid), r)));
      ir_emit(ir_fmt("(store unsigned_long %s %s)", to.s, q));
      ir_line(d, ir_fmt("(if %s", lt));
      ir_line(d + 1, "(then");
      ir_depth = d + 2;
      f = ir_o2("wadd", "unsigned_long", q, "(const unsigned_long 1)");
      ir_emit(ir_fmt("(store unsigned_long %s %s)", from.s, ir_o2("wmul", "unsigned_long", f, tid)));
      ir_emit(ir_fmt("(store unsigned_long %s %s)", to.s, f));
      ir_close(2);
      ir_depth = d;
      f = ir_o2("wadd", "unsigned_long", ir_omp_u(from.s), ir_omp_u(to.s));
      ir_emit(ir_fmt("(store unsigned_long %s %s)", to.s, f));
      {
        char *some = ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", ir_omp_u(from.s), f));
        char *at_end = ir_let("bool", ir_fmt("(eq unsigned_long %s %s)", f, n));
        ir_emit(ir_fmt("(store int %s %s)", lastf.s, ir_let("int", ir_fmt("(and int %s %s)", ir_cv("int", some), ir_cv("int", at_end)))));
        ir_line(d, ir_fmt("(if %s", some));
        ir_line(d + 1, "(then");
        ir_depth = d + 2;
        ir_omp_run(l, nl, from.s, to.s);
        ir_close(2);
        ir_depth = d;
      }
    } else chunked = 1;
    if (chunked) {
      ir_val at = ir_temp(ul);         /* the first iteration of the thread's next chunk */
      char *c1 = ir_cv("unsigned_long", chunk), *a, *e, *lt;
      ir_emit(ir_fmt("(store unsigned_long %s %s)", at.s, ir_o2("wmul", "unsigned_long", tid, c1)));
      ir_line(d, "(loop");
      ir_line(d + 1, "(body");
      ir_depth = d + 2;
      a = ir_omp_u(at.s);
      ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(lt.u unsigned_long %s %s)", a, n))));
      e = ir_o2("wadd", "unsigned_long", a, c1);
      ir_emit(ir_fmt("(store unsigned_long %s %s)", from.s, a));
      ir_emit(ir_fmt("(store unsigned_long %s %s)", to.s, e));
      lt = ir_let("bool", ir_fmt("(le.u unsigned_long %s %s)", n, e));
      ir_emit(ir_fmt("(if %s (then (store unsigned_long %s %s) (store int %s (const int 1))))", lt, to.s, n, lastf.s));
      ir_omp_run(l, nl, from.s, to.s);
      ir_close(1);
      ir_line(d + 1, "(step");
      ir_emit(ir_fmt("(store unsigned_long %s %s)", at.s, ir_o2("wadd", "unsigned_long", ir_omp_u(at.s), ir_o2("wmul", "unsigned_long", nth, c1))));
      ir_close(2);
      ir_depth = d;
    }
  } else {
    int rt = strcmp(sched, "runtime") == 0;
    char *more = ir_let("bool", rt ? ir_fmt("(call bool &\"GOMP_loop_runtime_start\" (const long 0) %s (const long 1) %s %s)", ir_cv("long", n), from.s, to.s)
                                   : ir_fmt("(call bool &\"GOMP_loop_%s_start\" (const long 0) %s (const long 1) %s %s %s)", sched, ir_cv("long", n),
                                            chunk != NULL ? chunk : "(const long 1)", from.s, to.s));
    ir_val go = ir_temp(integer_type((an_integer_kind)ik_int));
    ir_emit(ir_fmt("(store int %s %s)", go.s, ir_cv("int", more)));
    ir_line(d, "(loop");
    ir_line(d + 1, "(body");
    ir_depth = d + 2;
    ir_emit(ir_fmt("(if %s (then) (else (break)))", ir_let("bool", ir_fmt("(ne int %s (const int 0))", ir_let("int", ir_fmt("(load int %s)", go.s))))));
    ir_emit(ir_fmt("(if %s (then (store int %s (const int 1))))", ir_let("bool", ir_fmt("(eq unsigned_long %s %s)", ir_omp_u(to.s), n)), lastf.s));
    ir_omp_run(l, nl, from.s, to.s);
    ir_close(1);
    ir_line(d + 1, "(step");
    ir_emit(ir_fmt("(store int %s %s)", go.s, ir_cv("int", ir_let("bool", ir_fmt("(call bool &\"GOMP_loop_%s_next\" %s %s)", sched, from.s, to.s)))));
    ir_close(2);
    ir_depth = d;
    ir_omp_call("GOMP_loop_end_nowait", "");
  }
  last = ir_let("bool", ir_fmt("(ne int %s (const int 0))", ir_let("int", ir_fmt("(load int %s)", lastf.s))));
  for (c = ir_omp_copies; c != mark; c = c->prev)        /* the variable's value after the loop */
    for (i = 0; i < nl; i++)
      if (c->var == l[i].var && (c->what & IR_OMP_LAST)) ir_emit(ir_fmt("(store %s %s %s)", ir_valtext(l[i].t), c->copy, ir_omp_at(&l[i], l[i].n)));
  ir_omp_lasts(mark, last);
  if (share) ir_omp_reductions(o, mark);
  ir_omp_drop(mark);
  ir_omp_leave(scopes);
  if (share && !combined && ir_omp_find(o, "nowait") == NULL) ir_omp_call("GOMP_barrier", "");
}

/* ---- pragmas and statements ---- */

static a_pragma_ptr ir_omp_pragma_in(a_scope_ptr scope, a_statement_ptr s, a_pragma_ptr after)
{
  a_pragma_ptr p;
  for (p = after != NULL ? after->next : scope != NULL ? scope->pragmas : NULL; p != NULL; p = p->next)
    if (p->entity.ptr == (char *)s && p->pragma_text != NULL && strncmp(p->pragma_text, "omp", 3) == 0) return p;
  return NULL;
}

#define IR_OMP_NEST 16
static int ir_omp_pragmas(a_statement_ptr s, a_pragma_ptr *out)
{
  ir_omp_scope *r;
    a_pragma_ptr p = ir_omp_pragma_in(ir_cur_scope, s, NULL);
  int n = 0;
  for (r = ir_omp_scopes; p == NULL && r != NULL; r = r->prev) p = ir_omp_pragma_in(r->scope, s, NULL);
  for (; p != NULL && n < IR_OMP_NEST; p = ir_omp_pragma_in(NULL, s, p)) out[n++] = p;
  return n;
}

/* C++: the front end puts the declaration in the head of a `for` or `while` before the loop, in a block of its own making (it
   has no position), and the pragma stays with the loop. A construct is all of that. The loop in such a block, or NULL. */
static a_statement_ptr ir_omp_inside(a_statement_ptr s)
{
  a_statement_ptr t, r;
  if (s->kind != stmk_block || s->position.seq != 0) return NULL;
  for (t = s->variant.block.statements; t != NULL; t = t->next) {
    if ((t->kind == stmk_for || t->kind == stmk_while || t->kind == stmk_range_based_for) && t->has_associated_pragma) return t;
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
  return strstr(n, "for") != NULL || strstr(n, "simd") != NULL || strstr(n, "loop") != NULL;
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
  ir_val id, lastf;
  if (s->kind != stmk_block) { ir_omp_refuse(o, "no block follows"); return; }
  for (t = s->variant.block.statements; t != NULL; t = t->next) {
    int np = ir_omp_directives(t, p);
    if (np > 0 && strcmp(ir_omp_parse(p[0]->pragma_text, d)->name, "section") == 0) n++;
    else if (n == 0 && t->kind != stmk_empty) n = 1;
  }
  ir_omp_data(o, combined ? "|lastprivate|" : "|private|firstprivate|lastprivate|reduction|", mark);
  if (o->bad) { ir_omp_drop(mark); return; }
  ir_omp_combined = NULL;
  (void)ir_omp_enter(s->variant.block.extra_info != NULL ? s->variant.block.extra_info->assoc_scope : NULL);
  id = ir_temp(integer_type((an_integer_kind)ik_int));
  lastf = ir_temp(integer_type((an_integer_kind)ik_int));
  ir_emit(ir_fmt("(store int %s (const int 0))", lastf.s));
  ir_emit(ir_fmt("(store int %s %s)", id.s, ir_let("int", ir_fmt("(call int &\"GOMP_sections_start\" (const int %d))", n))));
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
  ir_emit(ir_fmt("(store int %s %s)", id.s, ir_let("int", "(call int &\"GOMP_sections_next\")")));
  ir_close(2);
  ir_depth = d;
  ir_omp_call("GOMP_sections_end_nowait", "");
  ir_omp_lasts(mark, ir_let("bool", ir_fmt("(ne int %s (const int 0))", ir_let("int", ir_fmt("(load int %s)", lastf.s)))));
  ir_omp_reductions(o, mark);
  ir_omp_drop(mark);
  ir_omp_leave(scopes);
  if (!combined && ir_omp_find(o, "nowait") == NULL) ir_omp_call("GOMP_barrier", "");
}

/* ---- atomic ---- */

/* The nodes of the statement that stand for the object, or for a value computed before: ir_lval and ir_rval ask here first. */
typedef struct ir_omp_sub { an_expr_node_ptr e; int addr; ir_val v; } ir_omp_sub;
static ir_omp_sub ir_omp_subs[32];

static int ir_omp_sub_of(an_expr_node_ptr e, int addr, ir_val *v)
{
  int i;
  for (i = 0; i < ir_omp_nsub; i++) {
    if (ir_omp_subs[i].e != e) continue;
    if (ir_omp_subs[i].addr == addr) *v = ir_omp_subs[i].v;
    else if (ir_omp_subs[i].addr) *v = ir_load(ir_omp_subs[i].v);
    else return 0;
    return 1;
  }
  return 0;
}

static int ir_omp_same(an_expr_node_ptr a, an_expr_node_ptr b)
{
  an_expr_node_ptr x, y;
  if (a == NULL || b == NULL) return a == b;
  if (a->kind != b->kind) return 0;
  switch (a->kind) {
    case enk_variable: return a->variant.variable.ptr == b->variant.variable.ptr;
    case enk_field: return a->variant.field.ptr == b->variant.field.ptr;
    case enk_constant: return strcmp(ir_const_value(a->variant.constant.ptr, a->type).s, ir_const_value(b->variant.constant.ptr, b->type).s) == 0;
    case enk_operation:
      if (a->variant.operation.kind != b->variant.operation.kind || a->variant.operation.kind == (an_expr_operator_kind)eok_call) return 0;
      for (x = a->variant.operation.operands, y = b->variant.operation.operands; x != NULL && y != NULL; x = x->next, y = y->next)
        if (!ir_omp_same(x, y)) return 0;
      return x == NULL && y == NULL;
    default: return 0;
  }
}

/* Every node equal to x below e stands for the object at address `at`. */
static void ir_omp_replace(an_expr_node_ptr e, an_expr_node_ptr x, ir_val at)
{
  an_expr_node_ptr p;
  if (e == NULL || ir_omp_nsub >= 31) return;
  if (ir_omp_same(e, x)) {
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
static int ir_omp_nafter;

static int ir_omp_flat(an_expr_node_ptr e, an_expr_node_ptr *out, int n)
{
  an_expr_node_ptr x = ir_omp_strip(e);
  if (ir_omp_opk(x) != (int)eok_comma) {
    if (n < IR_OMP_AFTER) out[n] = e;
    return n + 1;
  }
  return ir_omp_flat(ir_operand(x, 1), out, ir_omp_flat(ir_operand(x, 0), out, n));
}

static an_expr_node_ptr ir_omp_comma(an_expr_node_ptr e)
{
  an_expr_node_ptr list[IR_OMP_AFTER];
  int n = ir_omp_flat(e, list, 0), i, at = -1;
  if (n == 1 || n > IR_OMP_AFTER) return ir_omp_strip(e);
  for (i = 0; i < n; i++) {
    int k = ir_omp_opk(ir_omp_strip(list[i]));
    if (k == (int)eok_assign || ir_omp_is_upd(k)) at = i;
  }
  if (at < 0) return ir_omp_strip(e);
  for (i = 0; i < at; i++) (void)ir_rval(list[i]);
  for (i = at + 1; i < n && ir_omp_nafter < IR_OMP_AFTER; i++) ir_omp_after[ir_omp_nafter++] = list[i];
  return ir_omp_strip(list[at]);
}

static void ir_omp_atomic_do(ir_omp_dir *o, a_statement_ptr s)
{
  int d = ir_depth, cap = ir_omp_find(o, "capture") != NULL, rd = ir_omp_find(o, "read") != NULL, wr = ir_omp_find(o, "write") != NULL;
  int sz, n = 0, i, k;
  an_expr_node_ptr st[2] = { NULL, NULL }, x = NULL, rhs = NULL, y;
  const char *ut, *form = "the statement is not one of the forms of `atomic`";
  ir_val at, tmp, val, found;
  a_type_ptr et;
  if (s->kind == stmk_block) {
    a_statement_ptr t;
    for (t = s->variant.block.statements; t != NULL; t = t->next) {
      if (t->kind == stmk_empty) continue;
      if (t->kind != stmk_expr || n == 2) { ir_omp_refuse(o, form); return; }
      st[n++] = ir_omp_strip(t->expr);
    }
  } else if (s->kind == stmk_expr) st[n++] = ir_omp_strip(s->expr);
  if (n == 0 || (n == 2 && !cap)) { ir_omp_refuse(o, form); return; }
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
  if (x == NULL || (x->kind != enk_variable && x->kind != enk_operation)) { ir_omp_refuse(o, form); return; }
  at = ir_lval(x);
  et = at.t;
  sz = (int)ir_size_of(et);
  if (at.bf_unit != 0 || !(ir_is_integer(et) || ir_is_float(et) || ir_is_pointer(et)) || ir_is_i128(et) || (sz != 1 && sz != 2 && sz != 4 && sz != 8)) {
    /* wider than the machine's atomic operations: libgomp's lock, for every access to such an object */
    if (at.bf_unit != 0 || ir_is_aggregate(et)) { ir_omp_refuse(o, "an object of this type"); return; }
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
  y = rhs;
  for (i = 0; i < n; i++) {
    an_expr_node_ptr p;
    (void)y;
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
  ir_omp_nafter = 0;
  ir_omp_atomic_do(o, s);
  for (i = 0; i < ir_omp_nafter; i++) (void)ir_rval(ir_omp_after[i]);
  ir_tmp_flush(&tmps, d);
  ir_tmp_end(&tmps, d);
  ir_depth = d;
}

/* ---- directives ---- */

static void ir_omp_parallel(ir_omp_dir *o, a_statement_ptr s, a_pragma_ptr *p, int n)
{
  int d = ir_depth, pad;
  char *nth = ir_dup("(const unsigned_int 0)"), *c = NULL, *label;
  ir_omp_clause *cl;
  ir_omp_copy *mark = ir_omp_copies;
  if ((cl = ir_omp_find(o, "num_threads")) != NULL) nth = ir_cv("unsigned_int", ir_omp_value(o, cl->a, cl->b));
  if (ir_omp_if(o, "parallel", &c)) {
    ir_val t = ir_temp(integer_type((an_integer_kind)ik_unsigned_int));
    ir_emit(ir_fmt("(store unsigned_int %s (const unsigned_int 1))", t.s));
    ir_emit(ir_fmt("(if %s (then (store unsigned_int %s %s)))", c, t.s, nth));
    nth = ir_let("unsigned_int", ir_fmt("(load unsigned_int %s)", t.s));
  }
  if (o->bad) return;
  pad = ir_omp_eh_pad(&label);
  ir_line(d, ir_fmt("(omp-outline parallel (args %s)", nth));
  ir_line(d + 1, "(body");
  ir_depth = d + 2;
  o->d = d + 2;
  ir_omp_level++;
  /* a loop's bounds are read before its variable is private: the clauses of the loop are applied by ir_omp_for */
  ir_omp_no_private = strcmp(o->name, "parallel") != 0 && s->kind == stmk_for ? ir_omp_loop_var(s) : NULL;
  ir_omp_data(o, "|private|firstprivate|reduction|", mark);
  ir_omp_no_private = NULL;
  if (!o->bad) {
    if (strcmp(o->name, "parallel") == 0) ir_omp_plain(s, p, n, d + 2);
    else if (n > 0) ir_omp_refuse(o, "another directive between it and its statement");
    else {
      ir_omp_combined = ir_omp_copies;
      ir_omp_combined_end = mark;
      if (strcmp(o->name, "parallel sections") == 0) ir_omp_sections(o, s, 1);
      else ir_omp_for(o, s, 1, 1);
    }
  }
  ir_depth = d + 2;
  if (!o->bad) ir_omp_reductions(o, mark);
  ir_omp_drop(mark);
  ir_omp_level--;
  ir_close(1);
  ir_depth = d + 1;
  ir_omp_outer(o, 0);
  ir_line(d + 1, ir_fmt("(eh %d \"%s\" %s)", pad, label, !C_mode() && exceptions_enabled ? "noexcept" : "none"));
  ir_close(1);
  ir_depth = d;
}

/* depend(KIND: ITEM, ...): libgomp's array: the number of items, of the out and inout ones, and the addresses, those first. */
static char *ir_omp_depend(ir_omp_dir *o)
{
  char *addr[2][64];
  int cnt[2] = { 0, 0 }, i, k, j = 2;
  struct { char *s; } arr;
  for (i = 0; i < o->ncl && !o->bad; i++) {
    ir_omp_clause *c = &o->cl[i];
    int a = c->a, w;
    if (strcmp(c->name, "depend") != 0) continue;
    if (a + 1 >= c->b || strcmp(o->tok[a + 1], ":") != 0 || strstr("|in|out|inout|", ir_fmt("|%s|", o->tok[a])) == NULL) {
      ir_omp_refuse(o, "`depend` of this kind");
      return NULL;
    }
    w = strcmp(o->tok[a], "in") != 0;
    a += 2;
    while (a < c->b && !o->bad) {
      a_variable_ptr v = ir_omp_var(o->tok[a]);
      a_type_ptr t;
      char *p;
      if (v == NULL) { ir_omp_refuse(o, ir_fmt("`%s` is not a variable of the function or the file", o->tok[a])); return NULL; }
      t = v->type;
      p = ir_var_addr(v, t, 0).s;
      if (ir_is_ref_type(t)) { p = ir_load(ir_mk_addr(p, t, 0)).s; t = skip_typerefs(t)->variant.pointer.type; }
      a++;
      while (a < c->b && strcmp(o->tok[a], "[") == 0) {
        int e = a + 1, depth = 0;
        a_type_ptr st = skip_typerefs(t);
        for (; e < c->b; e++) {
          if (strcmp(o->tok[e], "[") == 0) depth++;
          else if (strcmp(o->tok[e], "]") == 0 && depth-- == 0) break;
          else if (strcmp(o->tok[e], ":") == 0) { ir_omp_refuse(o, "an array section in `depend`"); return NULL; }
        }
        if (st->kind == tk_pointer) { p = ir_load(ir_mk_addr(p, t, 0)).s; t = st->variant.pointer.type; }
        else if (st->kind == tk_array) t = st->variant.array.element_type;
        else { ir_omp_refuse(o, "an item of `depend`"); return NULL; }
        p = ir_elem_addr(p, ir_omp_value(o, a + 1, e), t, 0).s;
        a = e + 1;
      }
      if (a < c->b && strcmp(o->tok[a], ",") != 0) { ir_omp_refuse(o, "an item of `depend`"); return NULL; }
      a++;
      if (cnt[w] == 64) { ir_omp_refuse(o, "too many items in `depend`"); return NULL; }
      addr[w][cnt[w]++] = p;
    }
  }
  if (o->bad || cnt[0] + cnt[1] == 0) return NULL;
  arr.s = (char *)ir_tab_add(&ir_slots, NULL, "depend", "$");
  ir_buf_begin(&ir_slot_buf);
  fprintf(nf_out, "\n  (slot %s (array %d long) %d 8)", arr.s + 1, cnt[0] + cnt[1] + 2, 8 * (cnt[0] + cnt[1] + 2));
  ir_buf_end(&ir_slot_buf);
  ir_emit(ir_fmt("(store long %s (const long %d))", arr.s, cnt[0] + cnt[1]));
  ir_emit(ir_fmt("(store long %s (const long %d))", ir_let("(ptr long)", ir_fmt("(offset %s 8)", arr.s)), cnt[1]));
  for (k = 1; k >= 0; k--)
    for (i = 0; i < cnt[k]; i++, j++)
      ir_emit(ir_fmt("(store long %s %s)", ir_let("(ptr long)", ir_fmt("(offset %s %d)", arr.s, 8 * j)), ir_let("long", ir_fmt("(p2i long %s)", addr[k][i]))));
  return arr.s;
}

static void ir_omp_task(ir_omp_dir *o, a_statement_ptr s, a_pragma_ptr *p, int n)
{
  int d = ir_depth, pad, flags, i;
  char *ifc = ir_dup("(const bool 1)"), *prio = ir_dup("(const int 0)"), *fl, *dep, *label;
  ir_omp_clause *cl;
  ir_omp_copy *mark = ir_omp_copies;
  (void)ir_omp_if(o, "task", &ifc);
  dep = ir_omp_depend(o);
  flags = (ir_omp_find(o, "untied") != NULL ? 1 : 0) | (ir_omp_find(o, "mergeable") != NULL ? 4 : 0) | (dep != NULL ? 8 : 0);
  fl = ir_fmt("(const unsigned_int %d)", flags);
  if ((cl = ir_omp_find(o, "final")) != NULL) {
    char *b = ir_let("bool", ir_fmt("(ne long %s (const long 0))", ir_omp_value(o, cl->a, cl->b)));
    fl = ir_o2("or", "unsigned_int", ir_o2("wmul", "unsigned_int", ir_cv("unsigned_int", b), "(const unsigned_int 2)"), fl);
  }
  if ((cl = ir_omp_find(o, "priority")) != NULL) {
    prio = ir_cv("int", ir_omp_value(o, cl->a, cl->b));
    fl = ir_o2("or", "unsigned_int", fl, "(const unsigned_int 16)");
  }
  if ((cl = ir_omp_find(o, "default")) != NULL && cl->a < cl->b && strcmp(o->tok[cl->a], "shared") != 0 && strcmp(o->tok[cl->a], "none") != 0 &&
      strcmp(o->tok[cl->a], "firstprivate") != 0) ir_omp_refuse(o, ir_fmt("`default(%s)`", o->tok[cl->a]));
  if (o->bad) return;
  pad = ir_omp_eh_pad(&label);
  ir_line(d, ir_fmt("(omp-outline task (args %s %s %s %s)", ifc, fl, dep != NULL ? dep : "(null (ptr void))", prio));
  ir_line(d + 1, "(body");
  ir_depth = d + 2;
  o->d = d + 2;
  ir_omp_data(o, "|private|", mark);
  /* firstprivate(x): x's value is in the task's data (ir_omp_outer), and x is a private variable to what is inside */
  for (i = 0; i < o->ncl && !o->bad; i++) {
    int a = o->cl[i].a;
    a_variable_ptr v;
    if (strcmp(o->cl[i].name, "firstprivate") != 0) continue;
    while ((v = ir_omp_next_var(o, &a, o->cl[i].b)) != NULL) {
      ir_omp_copy *c = (ir_omp_copy *)calloc(1, sizeof *c);
      if (c == NULL) abort();
      c->var = v;
      c->slot = ir_omp_slot_index(v);
      c->old = c->orig = c->copy = ir_slots.e[c->slot].op;
      c->t = v->type;
      c->what = IR_OMP_FIRST;
      c->level = ir_omp_level;
      c->prev = ir_omp_copies;
      ir_omp_copies = c;
    }
  }
  if (!o->bad) ir_omp_plain(s, p, n, d + 2);
  ir_omp_drop(mark);
  ir_close(1);
  ir_depth = d + 1;
  ir_omp_outer(o, 1);
  ir_line(d + 1, ir_fmt("(eh %d \"%s\" %s)", pad, label, !C_mode() && exceptions_enabled ? "noexcept" : "none"));
  ir_close(1);
  ir_depth = d;
}

/* The statement s under pragmas p[0..n): the first of them, around or before the rest. */
static void ir_omp_do(a_statement_ptr s, a_pragma_ptr *p, int n, int d)
{
  ir_omp_dir *o;
  const char *name;
  int i;
  ir_depth = d;
  if (n == 0) { ir_omp_plain(s, p, 0, d); return; }
  o = ir_omp_parse(p[0]->pragma_text, d);
  name = o->name;
#define IS(w) (strcmp(name, w) == 0)
  if (o->bad) return;
  ir_emit("(omp-directive)");    /* tells scripts/pathb-omp.rb that ids here can be used after a label of the statement */
  if (IS("barrier") || IS("taskwait") || IS("taskyield") || IS("flush") || IS("nothing")) {   /* stand-alone: before the statement */
    ir_omp_only(o, IS("flush") ? "|()|seq_cst|acq_rel|acquire|release|" : "|");
    if (o->bad) return;
    if (IS("barrier")) ir_omp_call("GOMP_barrier", "");
    else if (IS("taskwait")) ir_omp_call("GOMP_taskwait", "");
    else if (IS("taskyield")) ir_omp_call("GOMP_taskyield", "");
    else if (IS("flush")) ir_full_fence();
    ir_omp_plain(s, p + 1, n - 1, d);
    return;
  }
  if (s->kind == stmk_empty && !IS("parallel") && !IS("single") && !IS("critical") && !IS("master") && !IS("task") && !IS("taskgroup")) {
    ir_omp_refuse(o, "no statement follows");
    return;
  }
  if (IS("parallel") || IS("parallel for") || IS("parallel for simd") || IS("parallel sections") || IS("parallel loop")) {
    ir_omp_only(o, IS("parallel") ? "|if|num_threads|default|private|firstprivate|shared|reduction|proc_bind|"
                   : IS("parallel sections") ? "|if|num_threads|default|private|firstprivate|shared|reduction|proc_bind|lastprivate|"
                   : "|if|num_threads|default|private|firstprivate|shared|reduction|proc_bind|lastprivate|schedule|collapse|simdlen|safelen|aligned|order|bind|");
    if (o->bad) return;
    if (ir_omp_find(o, "default") != NULL && strcmp(o->tok[ir_omp_find(o, "default")->a], "shared") != 0 &&
        strcmp(o->tok[ir_omp_find(o, "default")->a], "none") != 0) {
      ir_omp_refuse(o, "`default` other than shared and none");
      return;
    }
    ir_omp_parallel(o, s, p + 1, n - 1);
  } else if (IS("for") || IS("for simd") || IS("loop") || IS("simd")) {
    ir_omp_only(o, IS("simd") ? "|private|lastprivate|reduction|collapse|simdlen|safelen|aligned|linear|order|nontemporal|if|"
                              : "|private|firstprivate|lastprivate|reduction|schedule|collapse|nowait|simdlen|safelen|aligned|order|bind|");
    if (!o->bad && n > 1) ir_omp_refuse(o, "another directive between it and its loop");
    if (o->bad) return;
    /* one thread runs a simd loop's iterations in order: its reduction and linear variables are the program's own */
    if (IS("simd") && ir_omp_find(o, "private") == NULL && ir_omp_find(o, "lastprivate") == NULL) ir_omp_plain(s, p, 0, d);
    else ir_omp_for(o, s, !IS("simd"), 0);
  } else if (IS("sections")) {
    ir_omp_only(o, "|private|firstprivate|lastprivate|reduction|nowait|");
    if (!o->bad && n > 1) ir_omp_refuse(o, "another directive between it and its block");
    if (!o->bad) ir_omp_sections(o, s, 0);
  } else if (IS("single") || IS("master") || IS("masked")) {
    ir_omp_copy *mark = ir_omp_copies;
    char *c;
    ir_omp_only(o, IS("single") ? "|private|firstprivate|nowait|" : "|");
    if (o->bad) return;
    c = IS("single") ? ir_let("bool", "(call bool &\"GOMP_single_start\")")
                     : ir_let("bool", ir_fmt("(eq int %s (const int 0))", ir_let("int", "(call int &\"omp_get_thread_num\")")));
    ir_line(d, ir_fmt("(if %s", c));
    ir_line(d + 1, "(then");
    ir_depth = o->d = d + 2;
    ir_omp_data(o, "|private|firstprivate|", mark);
    if (!o->bad) ir_omp_plain(s, p + 1, n - 1, d + 2);
    ir_omp_drop(mark);
    ir_close(2);
    ir_depth = d;
    if (IS("single") && ir_omp_find(o, "nowait") == NULL) ir_omp_call("GOMP_barrier", "");
  } else if (IS("critical")) {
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
    ir_omp_plain(s, p + 1, n - 1, d);
    ir_omp_call(lock[0] != '\0' ? "GOMP_critical_name_end" : "GOMP_critical_end", lock);
  } else if (IS("atomic")) {
    ir_omp_only(o, "|read|write|update|capture|seq_cst|acq_rel|acquire|release|relaxed|hint|");
    if (!o->bad) ir_omp_atomic(o, s);
  } else if (IS("task")) {
    ir_omp_only(o, "|if|final|untied|mergeable|default|private|firstprivate|shared|depend|priority|affinity|");
    if (!o->bad) ir_omp_task(o, s, p + 1, n - 1);
  } else if (IS("taskgroup")) {
    ir_omp_only(o, "|");
    if (o->bad) return;
    ir_omp_call("GOMP_taskgroup_start", "");
    ir_omp_plain(s, p + 1, n - 1, d);
    ir_omp_call("GOMP_taskgroup_end", "");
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
static void ir_omp_module(void)
{
  nfcxx_omp_text *t;
  a_pragma_ptr p;
  const char *e = getenv("NFCXX_IR_OPENMP");
  ir_omp = e != NULL && strcmp(e, "1") == 0;
  if (!ir_omp) return;
  ir_buf_begin(&ir_out_funcs);
  for (t = *nfcxx_omp_list(); t != NULL; t = t->next) {
    ir_omp_dir *o = ir_omp_parse(t->text, 0);
    ir_omp_clause *c = ir_omp_find(o, "()");
    int a;
    if (t->passed && !t->bound) ir_omp_refuse(o, "it is not before a statement or a declaration");
    if (strcmp(o->name, "declare") == 0 && (ir_omp_find(o, "reduction") != NULL || ir_omp_find(o, "mapper") != NULL)) ir_omp_refuse(o, "a reduction or mapper of the program's own");
    if (strcmp(o->name, "threadprivate") != 0 || c == NULL) continue;
    for (a = c->a; a < c->b; a += 2) {
      a_variable_ptr v = ir_omp_in_list(il_header.primary_scope->variables, o->tok[a]);
      if (v == NULL || (a + 1 < c->b && strcmp(o->tok[a + 1], ",") != 0)) { ir_omp_refuse(o, ir_fmt("`%s` is not a variable of the file", o->tok[a])); break; }
      if (!C_mode() && (v->init_kind == initk_dynamic || (ir_is_class_type(ir_omp_elem(v->type)) && !is_trivially_copyable_type(ir_omp_elem(v->type))))) {
        ir_omp_refuse(o, ir_fmt("`%s` is initialized or destroyed by code", o->tok[a]));
        break;
      }
      v->decl_modifiers |= DM_THREAD;
    }
  }
  for (p = il_header.primary_scope->pragmas; p != NULL; p = p->next) {
    if (p->pragma_text != NULL && strncmp(p->pragma_text, "omp", 3) == 0 && p->entity.kind != (an_il_entry_kind)iek_statement) {
      ir_omp_dir *o = ir_omp_parse(p->pragma_text, 0);
      if (!o->bad && strstr("|threadprivate|declare|declare simd|declare target|begin declare target|end declare target|requires|assumes|begin assumes|end assumes|nothing|",
                            ir_fmt("|%s|", o->name)) == NULL)
        ir_omp_refuse(o, "no statement of a function follows");
    }
  }
  ir_buf_end(&ir_out_funcs);
}
