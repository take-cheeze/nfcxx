/* audit1: checks of the abseil..google groups, redone over the IL.  Included
   into edg_tidy_bridge.cc after bugprone.inc, whose helpers it uses. */

namespace a1 {

using bp::args_of;
using bp::callee_of;
using bp::is_op;
using bp::name_of;
using bp::object_of;
using bp::operands;
using bp::skip;
using bp::strip;
using bp::type_str;

static bool here(const a_source_position *pos) {
  a_line_number l = 0;
  return tidy_in_primary(const_cast<a_source_position *>(pos), &l);
}

/* ---- text of the primary file ---- */

static size_t offset_of(const a_source_position *pos) {
  a_line_number line = 0;
  a_source_position p = *pos;
  if (!tidy_in_primary(&p, &line) || line == 0 || line > g_line_starts.size()) return std::string::npos;
  const size_t at = g_line_starts[line - 1] + g_columns.byte_col((uint32_t)line, (uint32_t)p.column) - 1;
  return at < g_text.size() ? at : std::string::npos;
}

static bool word_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

static std::string word_at(const a_source_position *pos) {
  size_t i = offset_of(pos);
  if (i == std::string::npos) return "";
  size_t j = i;
  while (j < g_text.size() && word_char(g_text[j])) ++j;
  return g_text.substr(i, j - i);
}

/* Where clang says the expression begins: at its own parentheses, if any. */
static a_source_position begin_of(an_expr_node_ptr e) {
  a_source_position pos = e->expr_range.start;
  if (!e->is_parenthesized) return pos;
  const size_t at = offset_of(&pos);
  if (at == std::string::npos) return pos;
  size_t i = at;
  while (i > 0 && (g_text[i - 1] == ' ' || g_text[i - 1] == '\t')) --i;
  if (i > 0 && g_text[i - 1] == '(') pos.column -= (a_column_number)(at - (i - 1));
  return pos;
}

static void report(const a_source_position *pos, const char *check, const std::string &msg) {
  a_source_position p = *pos;
  tidy_report(&p, check, msg.c_str());
}

/* ---- expressions ---- */

static an_expr_node_ptr unwrap(an_expr_node_ptr e) {
  while (e != NULL && e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
  return e;
}

/* The value behind temporaries, their converting constructors and the
   reference plumbing around them. */
static an_expr_node_ptr underlying(an_expr_node_ptr e) {
  for (int guard = 0; e != NULL && guard < 40; ++guard) {
    e = strip(e);
    if (e == NULL) break;
    if (e->kind == enk_operation) {
      const an_expr_operator_kind k = e->variant.operation.kind;
      if (k == eok_address_of || k == eok_reference_to || k == eok_ref_indirect || k == eok_lvalue_adjust ||
          k == eok_class_rvalue_adjust || k == eok_cast || k == eok_lvalue_cast || k == eok_ref_cast ||
          k == eok_base_class_cast) {
        e = operands(e);
        continue;
      }
    }
    if (e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL) {
      a_dynamic_init_ptr d = e->variant.init.dynamic_init;
      if (d->kind == dik_constructor && d->variant.constructor.args != NULL &&
          d->variant.constructor.args->next == NULL) {
        e = d->variant.constructor.args;
        continue;
      }
      if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) {
        e = d->variant.expression;
        continue;
      }
    }
    break;
  }
  return e;
}

/* A conversion the source does not spell. */
static bool implicit_conversion(an_expr_node_ptr e) {
  return (is_op(e, eok_cast) || is_op(e, eok_bool_cast) || is_op(e, eok_base_class_cast)) &&
         operands(e) != NULL && tidy_as_written(e) != e;
}

static bool explicit_cast(an_expr_node_ptr e) {
  if (e == NULL || e->kind != enk_operation || operands(e) == NULL) return false;
  switch (e->variant.operation.kind) {
    case eok_cast:
    case eok_bool_cast:
    case eok_lvalue_cast:
    case eok_ref_cast:
    case eok_base_class_cast:
    case eok_derived_class_cast:
    case eok_dynamic_cast:
      return tidy_as_written(e) != operands(e) || e->is_static_cast || e->is_functional_notation_cast;
    default: return false;
  }
}

static bool is_call(an_expr_node_ptr e) {
  if (e == NULL || e->kind != enk_operation) return false;
  const an_expr_operator_kind k = e->variant.operation.kind;
  return k == eok_call || k == eok_dot_member_call || k == eok_points_to_member_call;
}

static std::vector<an_expr_node_ptr> call_args(an_expr_node_ptr e) {
  std::vector<an_expr_node_ptr> out;
  for (an_expr_node_ptr a = args_of(e); a != NULL; a = a->next) out.push_back(a);
  return out;
}

static bool int_value(an_expr_node_ptr e, long long *v) {
  an_expr_node_ptr in = strip(e);
  if (is_op(in, eok_negate)) {
    if (!int_value(operands(in), v)) return false;
    *v = -*v;
    return true;
  }
  return bp::const_int(e, v);
}


static a_type_ptr pointee_of(a_type_ptr t) { return bp::pointee(t); }

static bool is_void_ptr(a_type_ptr t) {
  a_type_ptr p = pointee_of(t);
  return p != NULL && skip(p)->kind == tk_void;
}

static std::string plain_name(a_routine_ptr r) { return r != NULL ? name_of(&r->source_corresp) : ""; }

/* A function at namespace scope of the global or std namespace. */
static bool global_or_std(a_routine_ptr r) {
  return r != NULL && !r->source_corresp.is_class_member &&
         (r->source_corresp.parent_scope == NULL || r->source_corresp.parent_scope->kind == sck_file ||
          bp::in_std(&r->source_corresp));
}

/* ---- casting through void ---- */

static void through_void(an_expr_node_ptr e) {
  if (!explicit_cast(e)) return;
  a_type_ptr to = pointee_of(e->type);
  if (to == NULL || skip(to)->kind == tk_void) return;
  an_expr_node_ptr in = operands(e);
  while (in != NULL && implicit_conversion(in)) in = operands(in);
  if (!explicit_cast(in) || !is_void_ptr(in->type)) return;
  an_expr_node_ptr src = operands(in);
  while (src != NULL && implicit_conversion(src)) src = operands(src);
  if (src == NULL || pointee_of(src->type) == NULL || is_void_ptr(src->type)) return;
  const a_source_position p = begin_of(in);
  report(&p, "bugprone-casting-through-void",
         "do not cast " + tidy_quoted_type(src->type) + " to " + tidy_quoted_type(e->type) + " through " +
             tidy_quoted_type(in->type) + "; use reinterpret_cast instead");
}

/* ---- incorrect roundings ---- */

static bool is_half(an_expr_node_ptr e) {
  e = strip(e);
  if (e == NULL || e->kind != enk_constant) return false;
  a_constant_ptr c = e->variant.constant.ptr;
  if (c == NULL || c->kind != ck_float || c->type == NULL) return false;
  a_boolean pos = FALSE, neg = FALSE, nan = FALSE;
  const a_number_buffer text =
      fp_to_string(skip(c->type)->variant.float_kind, &c->variant.float_value, &pos, &neg, &nan);
  return !pos && !neg && !nan && strtold(text.as_temp_characters(), NULL) == 0.5L;
}

static void rounding(an_expr_node_ptr e) {
  if (!is_op(e, eok_cast)) return;
  a_type_ptr to = skip(e->type);
  if (to->kind != tk_integer || to->variant.integer.bool_type) return;
  an_expr_node_ptr in = operands(e);
  if (in == NULL || skip(in->type)->kind != tk_float) return;
  an_expr_node_ptr add = in;
  while (is_op(add, eok_parens)) add = operands(add);
  if (!is_op(add, eok_add)) return;
  an_expr_node_ptr l = operands(add), r = l->next;
  if (!is_half(l) && !is_half(r)) return;
  const a_source_position p = begin_of(in);
  report(&p, "bugprone-incorrect-roundings",
         "casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) "
         "instead");
}

/* ---- POSIX return values ---- */

static void posix_return(an_expr_node_ptr e) {
  if (e->kind != enk_operation) return;
  const an_expr_operator_kind k = e->variant.operation.kind;
  if (k != eok_lt && k != eok_gt && k != eok_le && k != eok_ge && k != eok_eq && k != eok_ne) return;
  an_expr_node_ptr l = operands(e), r = l->next;
  an_expr_node_ptr call = strip(l), other = r;
  bool call_left = true;
  if (!is_call(call)) {
    call = strip(r);
    other = l;
    call_left = false;
  }
  if (!is_call(call)) return;
  a_routine_ptr f = callee_of(call);
  const std::string n = plain_name(f);
  if ((n.compare(0, 6, "posix_") != 0 || n == "posix_openpt") && n.compare(0, 8, "pthread_") != 0) return;
  long long v = 0;
  if (!int_value(other, &v)) return;
  an_expr_operator_kind op = k;
  if (!call_left) {
    op = k == eok_lt ? eok_gt : k == eok_gt ? eok_lt : k == eok_le ? eok_ge : k == eok_ge ? eok_le : k;
  }
  std::string msg;
  if (v == 0 && op == eok_lt) {
    msg = "the comparison always evaluates to false because " + n + " always returns non-negative values";
  } else if (v == 0 && op == eok_ge) {
    msg = "the comparison always evaluates to true because " + n + " always returns non-negative values";
  } else if ((v < 0 && (op == eok_eq || op == eok_ne || op == eok_le)) || (v <= 0 && op == eok_le && v < 0)) {
    msg = n + " only returns non-negative values";
  } else {
    return;
  }
  report(&e->position, "bugprone-posix-return", msg);
}

/* ---- exception objects ---- */

static bool exception_like(a_type_ptr t, int depth = 0) {
  t = skip(t);
  if (!bp::is_class(t) || depth > 8) return false;
  std::string n = name_of(&t->source_corresp);
  for (char &c : n) c = (char)tolower((unsigned char)c);
  if (n.find("exception") != std::string::npos) return true;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  for (a_base_class_ptr b = supp ? supp->base_classes : NULL; b != NULL; b = b->next) {
    if (exception_like(b->type, depth + 1)) return true;
  }
  return false;
}

/* A temporary built and dropped by an expression statement. */
static void discarded_exception(an_expr_node_ptr e) {
  e = unwrap(e);
  if (e == NULL) return;
  a_type_ptr t = e->type;
  a_dynamic_init_ptr d = NULL;
  if (e->kind == enk_temp_init) d = e->variant.init.dynamic_init;
  if (is_op(e, eok_cast) && (e->is_functional_notation_cast || e->is_brace_notation_cast)) return;
  if (d == NULL || !bp::is_class(skip(t))) return;
  if (!exception_like(t)) return;
  report(&e->expr_range.start, "bugprone-throw-keyword-missing",
         "suspicious exception object created but not thrown; did you mean 'throw " +
             std::string(name_of(&skip(t)->source_corresp)) + "'?");
}

/* ---- standalone empty ---- */

static void discarded_empty(an_expr_node_ptr e) {
  e = unwrap(e);
  /* A constexpr call, folded: `std::array<T, N>::empty()`. */
  if (e != NULL && e->kind == enk_constant && e->variant.constant.ptr != NULL &&
      e->variant.constant.ptr->expr != NULL) {
    e = unwrap(e->variant.constant.ptr->expr);
  }
  if (!is_call(e)) return;
  a_routine_ptr f = callee_of(e);
  if (plain_name(f) != "empty" || f == NULL) return;
  a_type_ptr ret = bp::function_return(f);
  if (ret == NULL || skip(ret)->kind == tk_void) return;
  std::string what, hint;
  if (f->source_corresp.is_class_member) {
    what = "empty()";
  } else if (args_of(e) != NULL && bp::in_std(&f->source_corresp)) {
    what = "std::empty";
  } else if (args_of(e) != NULL && f->source_corresp.parent_scope != NULL &&
             f->source_corresp.parent_scope->kind == sck_namespace) {
    what = tidymod::qualified_name(&f->source_corresp);
    a_type_ptr t = args_of(e)->type;
    a_class_type_supplement_ptr supp = t != NULL && bp::is_class(skip(t)) ? class_type_supp(skip(t)) : NULL;
    for (an_il_entity_list_entry_ptr m = supp ? supp->member_declarations : NULL; m != NULL; m = m->next) {
      if (m->entity.kind == iek_routine && plain_name((a_routine_ptr)m->entity.ptr) == "clear") {
        hint = "; did you mean 'clear()'?";
      }
    }
    if (hint.empty()) return;
  } else {
    return;
  }
  a_source_position p = e->expr_range.start;
  report(&p, "bugprone-standalone-empty", "ignoring the result of '" + what + "'" + hint);
}

/* ---- inaccurate erase ---- */

static void inaccurate_erase(an_expr_node_ptr e) {
  if (!is_call(e)) return;
  a_routine_ptr f = callee_of(e);
  if (plain_name(f) != "erase" || !f->source_corresp.is_class_member) return;
  std::vector<an_expr_node_ptr> a = call_args(e);
  if (a.size() != 1) return;
  an_expr_node_ptr in = underlying(a[0]);
  if (!is_call(in)) return;
  a_routine_ptr g = callee_of(in);
  const std::string n = plain_name(g);
  if ((n != "remove" && n != "remove_if" && n != "unique") || !bp::in_std(&g->source_corresp)) return;
  /* In a macro's argument the object is where clang puts the call; EDG's
     position for the call itself stays at the invocation. */
  an_expr_node_ptr object = bp::object_of(e);
  a_source_position p = e->expr_range.start;
  if (object != NULL && object->position.seq == p.seq && object->position.column == p.column) p = object->position;
  report(&p, "bugprone-inaccurate-erase",
         "this call will remove at most one item even when multiple items should be removed");
}

/* ---- float arguments widened by a C math function ---- */

static void math_promotion(an_expr_node_ptr e) {
  if (!is_call(e) || e->compiler_generated) return;
  a_routine_ptr f = callee_of(e);
  if (f == NULL || f->source_corresp.is_class_member) return;
  a_scope_ptr scope = f->source_corresp.parent_scope;
  if (scope != NULL && scope->kind != sck_file) return;
  static const std::unordered_set<std::string> names = {
      "acos",  "acosh", "asin",      "asinh",     "atan",      "atanh",    "cbrt",    "ceil",    "cos",
      "cosh",  "erf",   "erfc",      "exp",       "expm1",     "exp2",     "fabs",    "floor",   "lgamma",
      "log",   "log10", "log1p",     "log2",      "logb",      "nearbyint", "rint",   "round",   "sin",
      "sinh",  "sqrt",  "tan",       "tanh",      "tgamma",    "trunc",    "atan2",   "copysign", "fdim",
      "fmax",  "fmin",  "fmod",      "hypot",     "nextafter", "pow",      "remainder", "fma",   "llround",
      "lround", "llrint", "lrint"};
  if (names.count(plain_name(f)) == 0) return;
  for (a_param_type_ptr p = bp::param_types(f); p != NULL; p = p->next) {
    a_type_ptr t = skip(p->type);
    if (t->kind != tk_float || t->variant.float_kind != fk_double) return;
  }
  const std::vector<an_expr_node_ptr> args = call_args(e);
  if (args.empty()) return;
  for (an_expr_node_ptr a : args) {
    a = bp::unfold(unwrap(a));
    while (a != NULL && implicit_conversion(a)) a = bp::unfold(operands(a));
    if (a == NULL) return;
    a_type_ptr t = skip(a->type);
    if (t->kind != tk_float || t->variant.float_kind != fk_float) return;
  }
  report(&e->expr_range.start, "performance-type-promotion-in-math-fn",
         "call to '" + plain_name(f) + "' promotes float to double");
}

/* ---- a moved value bound to a const reference ---- */

static void const_ref_move(an_expr_node_ptr e) {
  if (!is_call(e)) return;
  a_routine_ptr f = callee_of(e);
  if (f == NULL || bp::in_std(&f->source_corresp)) return;
  a_param_type_ptr p = bp::param_types(f);
  for (an_expr_node_ptr a : call_args(e)) {
    if (p == NULL) return;
    a_type_ptr t = skip(p->type);
    p = p->next;
    if (t->kind != tk_pointer || !t->variant.pointer.is_reference || t->variant.pointer.is_rvalue_reference ||
        (f_get_type_qualifiers(t->variant.pointer.type, TRUE) & TQ_CONST) == 0) {
      continue;
    }
    /* The call behind the reference bindings and conversions. */
    an_expr_node_ptr m = bp::strip(a);
    for (int guard = 0; m != NULL && !is_call(m) && m->kind == enk_operation && operands(m) != NULL &&
                        operands(m)->next == NULL && guard < 8; ++guard) {
      m = bp::strip(operands(m));
    }
    if (m == NULL || !is_call(m) || !here(&m->expr_range.start)) continue;
    a_routine_ptr g = callee_of(m);
    if (g == NULL || plain_name(g) != "move" || !bp::in_std(&g->source_corresp)) continue;
    const std::vector<an_expr_node_ptr> moved = call_args(m);
    if (moved.size() != 1) continue;
    an_expr_node_ptr v = bp::strip(moved[0]);
    for (int guard = 0; v != NULL && v->kind == enk_operation && operands(v) != NULL && guard < 8; ++guard) {
      v = bp::strip(operands(v));
    }
    if (!edg_tidy_option_bool("performance-move-const-arg", "CheckMoveToConstRef", TRUE)) continue;
    /* A const object has its own message. */
    if (v == NULL || v->kind != enk_variable) continue;
    a_type_ptr vt = v->variant.variable.ptr->type;
    if (pointee_of(vt) != NULL && skip(vt)->variant.pointer.is_reference) vt = pointee_of(vt);
    if ((f_get_type_qualifiers(vt, TRUE) & TQ_CONST) != 0) continue;
    report(&m->expr_range.start, "performance-move-const-arg",
           "passing result of std::move() as a const reference argument; no move will actually happen");
  }
}

/* ---- memcmp over bytes that are not all value ---- */

/* The bytes the members of `t` account for, or 0 when some have no unique
   representation. */
static unsigned long long unique_bytes(a_type_ptr t, int depth = 0) {
  t = skip(t);
  if (t == NULL || depth > 8) return 0;
  if (t->kind == tk_integer || (t->kind == tk_pointer && !t->variant.pointer.is_reference)) return t->size;
  if (t->kind == tk_array) {
    const unsigned long long one = unique_bytes(t->variant.array.element_type, depth + 1);
    return one * t->variant.array.variant.number_of_elements;
  }
  if (!bp::is_class(t) || t->kind == tk_union) return t->kind == tk_union ? t->size : 0;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  if (supp == NULL || supp->base_classes != NULL) return t->size;
  unsigned long long sum = 0;
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    if (f->is_bit_field) return t->size;
    const unsigned long long n = unique_bytes(f->type, depth + 1);
    if (n == 0) return 0;
    sum += n;
  }
  return sum;
}

static void memory_comparison(an_expr_node_ptr e) {
  if (!is_call(e)) return;
  a_routine_ptr f = callee_of(e);
  if (plain_name(f) != "memcmp") return;
  const std::vector<an_expr_node_ptr> a = call_args(e);
  long long size = 0;
  if (a.size() != 3 || !bp::const_int(a[2], &size)) return;
  for (int k = 0; k < 2; ++k) {
    an_expr_node_ptr p = bp::unfold(unwrap(a[k]));
    while (p != NULL && implicit_conversion(p)) p = bp::unfold(operands(p));
    a_type_ptr t = p != NULL ? bp::pointee(p->type) : NULL;
    t = t != NULL ? skip(t) : NULL;
    if (t == NULL || (t->kind != tk_struct && t->kind != tk_class) || (unsigned long long)size < t->size) continue;
    if (unique_bytes(t) == t->size) continue;
    for (const char *check : {"bugprone-suspicious-memory-comparison", "cert-exp42-c", "cert-flp37-c"}) {
      report(&e->expr_range.start, check,
             "comparing object representation of type '" + std::string(name_of(&t->source_corresp)) +
                 "' which does not have a unique object representation; consider comparing the members of the "
                 "object manually");
    }
    return;
  }
}

/* ---- chained comparisons ---- */

static const char *comparison_spelling(an_expr_node_ptr e) {
  if (e == NULL || e->kind != enk_operation) return NULL;
  switch (e->variant.operation.kind) {
    case eok_eq: return "==";
    case eok_ne: return "!=";
    case eok_lt: return "<";
    case eok_gt: return ">";
    case eok_le: return "<=";
    case eok_ge: return ">=";
    default: return NULL;
  }
}

/* The operators of `e`, left to right, through unparenthesized comparisons. */
static void comparison_chain(an_expr_node_ptr e, std::vector<const char *> &ops,
                             std::unordered_set<const void *> &inner, int depth = 0) {
  e = unwrap(e);
  while (e != NULL && implicit_conversion(e)) e = unwrap(operands(e));
  const char *op = comparison_spelling(e);
  if (op == NULL || depth > 16) return;
  if (depth > 0) inner.insert(e);
  comparison_chain(operands(e), ops, inner, depth + 1);
  ops.push_back(op);
  comparison_chain(operands(e)->next, ops, inner, depth + 1);
}

static void chained_comparison(an_expr_node_ptr e) {
  static std::unordered_set<const void *> inner;
  if (comparison_spelling(e) == NULL || e->compiler_generated || inner.count(e) != 0 ||
      !here(&e->expr_range.start)) {
    return;
  }
  std::vector<const char *> ops;
  comparison_chain(e, ops, inner);
  if (ops.size() < 2) return;
  std::string shape = "v0";
  for (size_t i = 0; i < ops.size(); ++i) shape += " " + std::string(ops[i]) + " v" + std::to_string(i + 1);
  report(&e->expr_range.start, "bugprone-chained-comparison",
         "chained comparison '" + shape +
             "' may generate unintended results, use parentheses to specify order of evaluation or a logical "
             "operator to separate comparison expressions");
}

/* ---- increments inside conditions ---- */

static std::string shape(an_expr_node_ptr e, int depth = 0) {
  e = strip(e);
  if (e == NULL || depth > 12) return "?";
  char b[64];
  switch (e->kind) {
    case enk_variable:
      snprintf(b, sizeof b, "v%p", (void *)e->variant.variable.ptr);
      return b;
    case enk_field:
      snprintf(b, sizeof b, "f%p", (void *)e->variant.field.ptr);
      return b;
    case enk_constant: {
      long long v = 0;
      if (!int_value(e, &v)) return "?";
      snprintf(b, sizeof b, "%lld", v);
      return b;
    }
    case enk_operation: {
      std::string s = "(" + std::to_string((int)e->variant.operation.kind);
      for (an_expr_node_ptr o = operands(e); o != NULL; o = o->next) s += "," + shape(o, depth + 1);
      return s + ")";
    }
    default: snprintf(b, sizeof b, "n%p", (void *)e); return b;
  }
}

static void subexpressions(an_expr_node_ptr e, std::vector<an_expr_node_ptr> &out, int depth = 0) {
  if (e == NULL || depth > 40) return;
  out.push_back(e);
  if (e->kind == enk_operation) {
    for (an_expr_node_ptr o = operands(e); o != NULL; o = o->next) subexpressions(o, out, depth + 1);
  } else if (e->kind == enk_object_lifetime) {
    subexpressions(e->variant.object_lifetime.expr, out, depth + 1);
  }
}

static void inc_dec_condition(an_expr_node_ptr cond) {
  if (cond == NULL) return;
  std::vector<an_expr_node_ptr> all;
  subexpressions(cond, all);
  for (an_expr_node_ptr e : all) {
    if (e->kind != enk_operation) continue;
    const an_expr_operator_kind k = e->variant.operation.kind;
    const bool inc = k == eok_post_incr || k == eok_pre_incr;
    if (!inc && k != eok_post_decr && k != eok_pre_decr) continue;
    const std::string target = shape(operands(e));
    std::vector<an_expr_node_ptr> own;
    subexpressions(e, own);
    const std::unordered_set<const void *> mine(own.begin(), own.end());
    bool referenced = false;
    for (an_expr_node_ptr o : all) {
      /* the same entity, not merely a conversion of the one modified */
      if (mine.count(o) != 0 || mine.count(strip(o)) != 0) continue;
      if ((o->kind == enk_variable || o->kind == enk_operation) && strip(o) == o && shape(o) == target) {
        referenced = true;
        break;
      }
    }
    if (!referenced) continue;
    report(&e->position, "bugprone-inc-dec-in-conditions",
           std::string(inc ? "incrementing" : "decrementing") +
               " and referencing a variable in a complex condition can cause unintended side-effects due to C++'s "
               "order of evaluation, consider moving the modification outside of the condition to avoid "
               "misunderstandings");
  }
}

/* ---- dangling handles ---- */

/* Whether `t` is one of the classes the option names in full. */
static bool is_listed_class(const char *check, const char *option, a_type_ptr t) {
  if (t == NULL) return false;
  t = skip_typerefs(t);
  if (t->source_corresp.name == NULL) return false;
  std::string name = tidy_qualified_name(&t->source_corresp);
  /* The inline namespace of libstdc++ is not written. */
  const size_t abi = name.find("__cxx11::");
  if (abi != std::string::npos) name.erase(abi, 9);
  for (std::string item : tidy_option_items(check, option, "")) {
    if (item.compare(0, 2, "::") != 0) item = "::" + item;
    if (item == name) return true;
  }
  return false;
}

/* The variables declared in the body being walked. */
static std::unordered_set<const void *> g_locals;

/* A class that only refers to what it was made from: std::basic_string_view,
   or what `HandleClasses` lists. */
static bool is_handle(a_type_ptr t) {
  if (t == NULL) return false;
  if (edg_tidy_option("bugprone-dangling-handle", "HandleClasses") != NULL) {
    return is_listed_class("bugprone-dangling-handle", "HandleClasses", t);
  }
  return bp::std_class(t, "basic_string_view");
}

static std::string dangling_msg(a_type_ptr t) {
  std::string name = bp::std_class(t, "basic_string_view") ? "std::basic_string_view"
                                                           : tidy_qualified_name(&skip_typerefs(t)->source_corresp).substr(2);
  return name + " outlives its value";
}

/* `e` as the source of a view: a std::string that will not live on. */
static bool dying_string(an_expr_node_ptr o, bool local_too, a_source_position *source);

static bool from_dying_string(an_expr_node_ptr e, bool local_too, a_source_position *source = NULL) {
  /* A listed class made from the string itself. */
  for (an_expr_node_ptr x = strip(e); x != NULL; x = strip(operands(x))) {
    if (x->kind == enk_temp_init && x->variant.init.dynamic_init != NULL &&
        x->variant.init.dynamic_init->kind == dik_constructor && is_handle(x->type) &&
        !bp::std_class(x->type, "basic_string_view")) {
      return dying_string(x->variant.init.dynamic_init->variant.constructor.args, local_too, source);
    }
    if (x->kind != enk_operation) break;
  }
  e = underlying(e);
  if (!is_call(e)) return false;
  a_routine_ptr f = callee_of(e);
  if (f == NULL || f->special_kind != sfk_conversion || !is_handle(e->type)) return false;
  return dying_string(object_of(e), local_too, source);
}

/* `o`, a std::string, will not live on. */
static bool dying_string(an_expr_node_ptr o, bool local_too, a_source_position *source) {
  while (o != NULL && (o->kind == enk_object_lifetime || is_op(o, eok_address_of) || is_op(o, eok_reference_to) ||
                       is_op(o, eok_lvalue_adjust) || is_op(o, eok_class_rvalue_adjust) || is_op(o, eok_ref_cast) ||
                       is_op(o, eok_lvalue_cast))) {
    o = o->kind == enk_object_lifetime ? o->variant.object_lifetime.expr : operands(o);
  }
  if (o == NULL || !bp::std_class(o->type, "basic_string")) return false;
  if (o->kind == enk_temp_init || is_call(o)) {
    an_expr_node_ptr u = underlying(o);
    if (source != NULL && u != NULL) *source = u->expr_range.start.seq != 0 ? u->expr_range.start : o->expr_range.start;
    return true;
  }
  if (!local_too || o->kind != enk_variable) return false;
  a_variable_ptr v = o->variant.variable.ptr;
  return g_locals.count(v) != 0 && v->storage_class != sc_static && v->storage_class != sc_extern;
}

static bool dying_init(a_dynamic_init_ptr d, bool local_too, a_source_position *source = NULL) {
  if (d == NULL) return false;
  if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) {
    return from_dying_string(d->variant.expression, local_too, source);
  }
  if (d->kind == dik_constructor && d->variant.constructor.args != NULL) {
    /* A template's code may not have chosen the constructor yet. */
    a_routine_ptr ctor = d->variant.constructor.ptr;
    a_type_ptr owner = ctor != NULL ? bp::owner_of(ctor) : NULL;
    if (!is_handle(owner) || bp::std_class(owner, "basic_string_view")) {
      return from_dying_string(d->variant.constructor.args, local_too, source);
    }
    return dying_string(d->variant.constructor.args, local_too, source);
  }
  return false;
}

static void dangling_call(an_expr_node_ptr e) {
  if (!is_call(e)) return;
  a_routine_ptr f = callee_of(e);
  if (f == NULL || !f->source_corresp.is_class_member) return;
  a_type_ptr owner = bp::owner_of(f);
  std::vector<an_expr_node_ptr> a = call_args(e);
  if (f->special_kind == sfk_operator && owner != NULL && is_handle(owner)) {
    if (a.size() == 1 && from_dying_string(a[0], false)) {
      report(&e->expr_range.start, "bugprone-dangling-handle", dangling_msg(owner));
    }
    return;
  }
  const std::string n = plain_name(f);
  if ((n == "push_back" || n == "insert" || n == "emplace_back" || n == "emplace") && owner != NULL &&
      bp::std_class(owner, "vector") && is_handle(bp::first_type_arg(owner))) {
    for (an_expr_node_ptr x : a) {
      if (from_dying_string(x, false)) {
        report(&e->expr_range.start, "bugprone-dangling-handle", dangling_msg(bp::first_type_arg(owner)));
      }
    }
  }
}

/* ---- string construction ---- */

static bool string_constant(an_expr_node_ptr e, size_t *len) {
  e = strip(e);
  if (e != NULL && is_op(e, eok_array_to_pointer)) e = strip(operands(e));
  if (e == NULL || e->kind != enk_constant) return false;
  a_constant_ptr c = e->variant.constant.ptr;
  if (c != NULL && c->kind == ck_address && c->variant.address.kind == abk_constant) c = c->variant.address.variant.constant;
  if (c == NULL || c->kind != ck_string) return false;
  *len = (size_t)c->variant.string.length;
  return true;
}

static bool is_null(an_expr_node_ptr e) {
  e = strip(e);
  if (e == NULL || e->kind != enk_constant) return false;
  a_constant_ptr c = e->variant.constant.ptr;
  if (c == NULL || c->type == NULL) return false;
  if (skip(c->type)->kind == tk_nullptr) return true;
  long long v = 0;
  return int_value(e, &v) && v == 0;
}

static void string_ctor(a_dynamic_init_ptr d, const a_source_position *pos) {
  a_routine_ptr f = d->variant.constructor.ptr;
  a_type_ptr owner = f != NULL ? bp::owner_of(f) : NULL;
  if (owner == NULL) return;
  /* As clang-tidy matches them: the count-and-character forms in any class
     called `basic_string`, those taking characters and a length in the
     classes `StringNames` lists. */
  const char *const own = tidy_name(&owner->source_corresp);
  const bool filled = own != NULL && strcmp(own, "basic_string") == 0;
  bool is_view = bp::std_class(owner, "basic_string_view");
  bool is_string = bp::std_class(owner, "basic_string");
  if (edg_tidy_option("bugprone-string-constructor", "StringNames") != NULL) {
    const bool named = is_listed_class("bugprone-string-constructor", "StringNames", owner);
    is_view = is_view && named;
    is_string = named && !is_view;
  }
  if (!is_string && !is_view && !filled) return;
  std::vector<an_expr_node_ptr> a;
  for (an_expr_node_ptr x = d->variant.constructor.args; x != NULL; x = x->next) {
    if (!x->generated_default_arg) a.push_back(x);
  }
  if (a.empty()) return;
  const char *msg = NULL;
  const char *const limit = edg_tidy_option("bugprone-string-constructor", "LargeLengthThreshold");
  const long long large =
      !edg_tidy_option_bool("bugprone-string-constructor", "WarnOnLargeLength", TRUE) ? LLONG_MAX
      : limit != NULL ? atoll(limit) : 0x800000;
  a_type_ptr first = skip(a[0]->type);
  long long v = 0;
  size_t len = 0;
  const auto character = [](an_expr_node_ptr e) {
    a_type_ptr t = skip(strip(e)->type);
    return t->kind == tk_integer && !t->variant.integer.bool_type && t->variant.integer.int_kind == ik_char;
  };
  if (a.size() == 2 && filled && pointee_of(first) == NULL && bp::is_plain_int(first) && bp::is_plain_int(a[1]->type)) {
    if (character(a[0]) && !character(a[1])) {
      msg = "string constructor parameters are probably swapped; expecting string(count, character)";
    } else if (int_value(a[0], &v) && v == 0) {
      msg = "constructor creating an empty string";
    } else if (int_value(a[0], &v) && v < 0) {
      msg = "negative value used as length parameter";
    } else if (int_value(a[0], &v) && v > large) {
      msg = "suspicious large length parameter";
    }
  } else if (!is_string && !is_view) {
  } else if (a.size() >= 1 && is_null(a[0]) && f->type != NULL && a.size() == 1) {
    a_param_type_ptr p = bp::param_types(f);
    if (p != NULL && pointee_of(p->type) != NULL) msg = "constructing string from nullptr is undefined behaviour";
  } else if (a.size() == 2 && pointee_of(first) != NULL && bp::is_plain_int(a[1]->type)) {
    if (int_value(a[1], &v)) {
      if (v == 0) {
        msg = "constructor creating an empty string";
      } else if (v < 0) {
        msg = "negative value used as length parameter";
      } else if (v > large) {
        msg = "suspicious large length parameter";
      } else if (string_constant(a[0], &len) && (size_t)v >= len) {
        msg = "length is bigger than string literal size";
      }
    }
  }
  if (msg != NULL) report(pos, "bugprone-string-constructor", msg);
}

/* ---- close(2)-on-exec flags ---- */

struct Cloexec {
  const char *fn;
  const char *check;
  const char *flag;
  int index, params; /* params < 0: at least */
};

static bool has_flag(an_expr_node_ptr e, const char *flag, const a_source_position &arg, int depth = 0) {
  for (int guard = 0; e != NULL && guard < 16; ++guard) {
    if (e->kind == enk_object_lifetime) {
      e = e->variant.object_lifetime.expr;
    } else if (implicit_conversion(e) || explicit_cast(e) || is_op(e, eok_parens)) {
      e = operands(e);
    } else if (bp::unfold(e) != e) {
      e = bp::unfold(e);
    } else {
      break;
    }
  }
  if (e == NULL || depth > 12) return true;
  if (is_op(e, eok_or)) {
    return has_flag(operands(e), flag, operands(e)->expr_range.start, depth + 1) ||
           has_flag(operands(e)->next, flag, operands(e)->next->expr_range.start, depth + 1);
  }
  if (e->kind != enk_constant) return true;
  a_constant_ptr c = e->variant.constant.ptr;
  if (c == NULL || c->kind != ck_integer) return true;
  if (c->source_corresp.name != NULL) return true; /* an enumerator: assume it */
  const std::string w = word_at(e->expr_range.start.seq != 0 ? &e->expr_range.start : &arg);
  if (w.empty()) return true;
  return w == flag;
}

/* Where argument `index` of the call written at `start` is spelled. */
static bool argument_span(const a_source_position &start, int index, a_source_position *from, a_source_position *to,
                          std::string *text) {
  a_source_position pos = start;
  const size_t at = offset_of(&pos);
  if (at == std::string::npos) return false;
  int depth = 0, arg = 0;
  size_t first = std::string::npos;
  for (size_t i = at; i < g_text.size() && g_text[i] != '\n' && g_text[i] != ';'; ++i) {
    const char ch = g_text[i];
    if (ch == '"' || ch == '\'') {
      for (++i; i < g_text.size() && g_text[i] != ch; ++i) {
        if (g_text[i] == '\\') ++i;
      }
      continue;
    }
    const bool end = depth == 1 && (ch == ',' || ch == ')');
    if (end && arg == index && first != std::string::npos) {
      size_t a = first, b = i;
      while (a < b && g_text[a] == ' ') ++a;
      *text = g_text.substr(a, b - a);
      *from = *to = pos;
      from->column += (a_column_number)(a - at);
      to->column += (a_column_number)(b - at);
      return true;
    }
    if (ch == '(' && depth++ == 0) first = i + 1;
    if (ch == ')') --depth;
    if (ch == ',' && depth == 1) {
      ++arg;
      first = i + 1;
    }
  }
  return false;
}

static void cloexec(an_expr_node_ptr e) {
  static const Cloexec kList[] = {{"accept4", "android-cloexec-accept4", "SOCK_CLOEXEC", 3, 4},
                                  {"epoll_create1", "android-cloexec-epoll-create1", "EPOLL_CLOEXEC", 0, 1},
                                  {"inotify_init1", "android-cloexec-inotify-init1", "IN_CLOEXEC", 0, 1},
                                  {"socket", "android-cloexec-socket", "SOCK_CLOEXEC", 1, 3},
                                  {"open", "android-cloexec-open", "O_CLOEXEC", 1, -2},
                                  {"open64", "android-cloexec-open", "O_CLOEXEC", 1, -2},
                                  {"openat", "android-cloexec-open", "O_CLOEXEC", 2, -3},
                                  {"memfd_create", "android-cloexec-memfd-create", "MFD_CLOEXEC", 1, 2},
                                  {"pipe2", "android-cloexec-pipe2", "O_CLOEXEC", 1, 2}};
  if (!is_call(e)) return;
  a_routine_ptr f = callee_of(e);
  if (f == NULL) return;
  if (f->source_corresp.is_class_member || f->source_corresp.name_linkage != nlk_external) return;
  const std::string n = plain_name(f);
  for (const Cloexec &c : kList) {
    if (n != c.fn) continue;
    const std::vector<an_expr_node_ptr> a = call_args(e);
    if (c.params >= 0 ? (int)a.size() != c.params : (int)a.size() < -c.params) return;
    a_source_position from, p;
    std::string text;
    if (!argument_span(e->expr_range.start, c.index, &from, &p, &text)) return;
    if (has_flag(a[c.index], c.flag, from)) return;
    report(&p, c.check,
           "'" + n + "' should use " + c.flag + " where possible");
  }
}

/* ---- dynamic initialization in headers ---- */

static void header_static(a_variable_ptr v) {
  if (edg_tidy_threadsafe_statics || v->is_constexpr ||
      (v->init_kind != initk_function_local &&
       (v->init_kind != initk_dynamic || v->initializer.dynamic == NULL))) {
    return;
  }
  const char *path = tidy_target_path();
  const char *dot = path != NULL ? strrchr(path, '.') : NULL;
  if (dot == NULL || (strcmp(dot, ".h") != 0 && strcmp(dot, ".hh") != 0 && strcmp(dot, ".hpp") != 0 &&
                      strcmp(dot, ".hxx") != 0)) {
    return;
  }
  if (v->init_kind == initk_dynamic) {
    const a_dynamic_init_ptr d = v->initializer.dynamic;
    if (d->kind == dik_constant || d->kind == dik_zero || d->kind == dik_none) return;
  }
  report(&v->source_corresp.decl_position, "bugprone-dynamic-static-initializers",
         std::string("static variable '") + name_of(&v->source_corresp) +
             "' may be dynamically initialized in this header file");
}

/* ---- returning a const reference parameter ---- */

static bool const_ref(a_type_ptr t) {
  t = skip(t);
  return t != NULL && t->kind == tk_pointer && t->variant.pointer.is_reference &&
         (f_get_type_qualifiers(t->variant.pointer.type, TRUE) & TQ_CONST) != 0;
}

static void returned_parameter(an_expr_node_ptr e, int depth = 0) {
  e = unwrap(e);
  while (e != NULL && (is_op(e, eok_reference_to) || is_op(e, eok_ref_indirect) || is_op(e, eok_address_of) ||
                       is_op(e, eok_parens) || implicit_conversion(e))) {
    e = operands(e);
  }
  if (e == NULL || depth > 8) return;
  if (is_op(e, eok_question)) {
    returned_parameter(operands(e)->next, depth + 1);
    returned_parameter(operands(e)->next->next, depth + 1);
    return;
  }
  if (e->kind != enk_variable) return;
  a_variable_ptr v = e->variant.variable.ptr;
  if (!v->is_parameter || !const_ref(v->type)) return;
  const a_source_position p = begin_of(e);
  report(&p, "bugprone-return-const-ref-from-parameter",
         "returning a constant reference parameter may cause use-after-free when the parameter is constructed "
         "from a temporary");
}

/* ---- an integer assigned to a string ---- */

static bool char_typed(a_type_ptr t) {
  t = skip(t);
  return t->kind == tk_integer && !t->variant.integer.bool_type &&
         (t->variant.integer.int_kind == ik_char || t->variant.integer.int_kind == ik_signed_char ||
          t->variant.integer.int_kind == ik_unsigned_char);
}

/* An expression of type int that still computes a character: a `tolower` call,
   a byte mask, or `x % n + 'a'`. */
static bool computes_character(an_expr_node_ptr e, int depth = 0) {
  e = bp::unfold(unwrap(e));
  while (e != NULL && (implicit_conversion(e) || is_op(e, eok_parens))) e = bp::unfold(operands(e));
  if (e == NULL || depth > 8) return false;
  if (char_typed(e->type)) return true;
  if (is_call(e)) {
    const std::string n = plain_name(callee_of(e));
    return n == "tolower" || n == "toupper";
  }
  const auto strip_to = [](an_expr_node_ptr x) {
    x = bp::unfold(unwrap(x));
    while (x != NULL && (implicit_conversion(x) || is_op(x, eok_parens))) x = bp::unfold(operands(x));
    return x;
  };
  if (is_op(e, eok_and)) {
    for (an_expr_node_ptr x = operands(e); x != NULL; x = x->next) {
      long long v = 0;
      if (bp::const_int(x, &v) && v >= 0 && v <= 0xff) return true;
    }
  }
  if (is_op(e, eok_add)) {
    an_expr_node_ptr l = strip_to(operands(e)), r = strip_to(operands(e)->next);
    if (l == NULL || r == NULL) return false;
    return (is_op(l, eok_remainder) && char_typed(r->type)) || (is_op(r, eok_remainder) && char_typed(l->type));
  }
  if (is_op(e, eok_question)) {
    return computes_character(operands(e)->next, depth + 1) &&
           computes_character(operands(e)->next->next, depth + 1);
  }
  return false;
}

static void string_integer(an_expr_node_ptr e) {
  if (!is_call(e)) return;
  a_routine_ptr f = callee_of(e);
  if (f == NULL || f->special_kind != sfk_operator || !f->source_corresp.is_class_member) return;
  if (f->variant.opname_kind != onk_assign && f->variant.opname_kind != onk_plus_assign) return;
  a_type_ptr owner = bp::owner_of(f);
  if (owner == NULL || !bp::std_class(owner, "basic_string")) return;
  a_param_type_ptr p = bp::param_types(f);
  /* only the overloads taking one character */
  if (p == NULL || p->next != NULL || !bp::is_plain_int(p->type) ||
      type_str(p->type) != type_str(bp::first_type_arg(owner))) {
    return;
  }
  const std::vector<an_expr_node_ptr> a = call_args(e);
  if (a.size() != 1) return;
  an_expr_node_ptr arg = bp::unfold(unwrap(a[0]));
  while (arg != NULL && implicit_conversion(arg)) arg = bp::unfold(operands(arg));
  if (arg == NULL || !bp::is_plain_int(arg->type)) return;
  if (!char_typed(arg->type) && computes_character(arg)) {
    return;
  }
  a_type_ptr t = skip(arg->type);
  const an_integer_kind k = t->variant.integer.int_kind;
  a_source_position pos = begin_of(arg);
  if (k == ik_char || k == ik_signed_char || k == ik_unsigned_char) {
    /* a number folded to the character type keeps only its spelling */
    a_source_position from, to;
    std::string text;
    if (arg->kind != enk_constant || !argument_span(e->expr_range.start, 0, &from, &to, &text)) {
      a_source_position rhs = a[0]->expr_range.start;
      const size_t at = offset_of(&rhs);
      if (arg->kind != enk_constant || at == std::string::npos || !isdigit((unsigned char)g_text[at])) return;
      from = rhs;
    } else if (text.empty() || !isdigit((unsigned char)text[0])) {
      return;
    }
    pos = from;
  } else if (t->variant.integer.wchar_t_type) {
    return;
  }
  /* The hint says which string the fix converts to. */
  a_type_ptr element = skip(p->type);
  const an_integer_kind ek = element->variant.integer.int_kind;
  const char *wide = element->variant.integer.wchar_t_type ? "w"
                     : ek == ik_char || ek == ik_signed_char || ek == ik_unsigned_char ? "c"
                                                                                      : "";
  tidy_report(&pos, "bugprone-string-integer-assignment",
              "an integer is interpreted as a character code when assigning it to a string; if this is intended, "
              "cast the integer to the appropriate character type; if you want a string representation, use the "
              "appropriate conversion facility", wide);
}

/* ---- modernize-use-std-print: what each argument is, for the fix ---- */

/* The signed and unsigned spellings StrictMode casts between: by the typedef's
   name where the pair has one, else by the kind of integer. */
static std::string printed_integer(a_type_ptr written, an_integer_kind k) {
  for (a_type_ptr t = written; t != NULL && t->kind == tk_typeref; t = t->variant.typeref.type) {
    const char *n = tidy_name(&t->source_corresp);
    if (n == NULL) continue;
    const std::string name = n;
    if (name == "size_t" || name == "ssize_t") return "ssize_t/size_t";
    if (name == "ptrdiff_t") return "ptrdiff_t/size_t";
    if (name.compare(0, 3, "int") == 0 && name.compare(name.size() - 2, 2, "_t") == 0) return name + "/u" + name;
    if (name.compare(0, 4, "uint") == 0 && name.compare(name.size() - 2, 2, "_t") == 0) return name.substr(1) + "/" + name;
  }
  switch (k) {
    case ik_char: case ik_signed_char: case ik_unsigned_char: return "signed char/unsigned char";
    case ik_short: case ik_unsigned_short: return "short/unsigned short";
    case ik_long: case ik_unsigned_long: return "long/unsigned long";
    case ik_long_long: case ik_unsigned_long_long: return "long long/unsigned long long";
    default: return "int/unsigned int";
  }
}

static std::string printed_argument(an_expr_node_ptr arg) {
  arg = bp::unfold(unwrap(arg));
  while (arg != NULL && implicit_conversion(arg)) arg = bp::unfold(operands(arg));
  if (arg == NULL || arg->type == NULL) return "x";
  if (is_call(arg)) {
    a_routine_ptr f = callee_of(arg);
    if (f != NULL && f->source_corresp.is_class_member && (plain_name(f) == "c_str" || plain_name(f) == "data")) {
      a_type_ptr owner = bp::owner_of(f), p = pointee_of(arg->type);
      if (owner != NULL && bp::std_class(owner, "basic_string") && p != NULL && skip(p)->kind == tk_integer &&
          skip(p)->variant.integer.int_kind == ik_char) {
        return "S";
      }
    }
  }
  a_type_ptr t = skip(arg->type);
  if (t->kind == tk_integer) {
    const an_integer_kind k = t->variant.integer.int_kind;
    if (t->variant.integer.bool_type) return "b";
    if (t->variant.integer.enum_type) {
      const char *names[] = {"signed char", "unsigned char", "short", "unsigned short", "int", "unsigned int",
                             "long", "unsigned long", "long long", "unsigned long long"};
      const an_integer_kind kinds[] = {ik_signed_char, ik_unsigned_char, ik_short, ik_unsigned_short, ik_int,
                                       ik_unsigned_int, ik_long, ik_unsigned_long, ik_long_long,
                                       ik_unsigned_long_long};
      for (int n = 0; n < 10; ++n) {
        if (kinds[n] == k) return std::string("e") + names[n & ~1] + "/" + names[n | 1];
      }
      return "x";
    }
    const std::string what = k == ik_char && !t->variant.integer.wchar_t_type ? "c" : "i";
    /* `char` is neither signed nor unsigned: StrictMode casts it either way. */
    const char *sign = k == ik_char ? "c" : int_kind_is_signed[(int)k] ? "s" : "u";
    return what + ":" + printed_integer(arg->type, k) + ":" + sign;
  }
  if (t->kind == tk_float) return "n";
  if (t->kind == tk_nullptr) return "v";
  a_type_ptr to = t->kind == tk_pointer ? pointee_of(arg->type)
                  : t->kind == tk_array ? t->variant.array.element_type
                                        : NULL;
  if (to == NULL) return t->kind == tk_pointer ? "p" : "x";
  to = skip(to);
  if (to->kind == tk_void) return "v";
  if (to->kind == tk_integer && !to->variant.integer.bool_type &&
      (to->variant.integer.int_kind == ik_signed_char || to->variant.integer.int_kind == ik_unsigned_char)) {
    return "u";
  }
  return "p";
}

/* cppcoreguidelines-pro-bounds-constant-array-index on std::array, whose
   subscript is a call. */
static void array_index(an_expr_node_ptr e) {
  if (!is_call(e)) return;
  a_routine_ptr f = callee_of(e);
  if (f == NULL || f->special_kind != sfk_operator || f->variant.opname_kind != onk_subscript) return;
  a_type_ptr owner = f->source_corresp.is_class_member ? bp::owner_of(f) : NULL;
  if (owner == NULL || !bp::std_class(owner, "array")) return;
  const std::vector<an_expr_node_ptr> args = call_args(e);
  long long v = 0;
  if (args.empty() || bp::const_int(args.back(), &v)) return;
  a_source_position pos = e->expr_range.start;
  tidy_report(&pos, "cppcoreguidelines-pro-bounds-constant-array-index",
              "do not use array subscript when the index is not an integer constant expression");
}

static void print_arguments(an_expr_node_ptr e) {
  if (!is_call(e)) return;
  a_routine_ptr f = callee_of(e);
  if (f == NULL) return;
  const char *check = NULL;
  if (plain_name(f) == "printf" || plain_name(f) == "fprintf") {
    check = "modernize-use-std-print";
  } else {
    const std::string qualified = tidy_qualified_name(&f->source_corresp);
    for (const std::string &p :
         tidy_option_items("modernize-use-std-format", "StrFormatLikeFunctions", "absl::StrFormat")) {
      if (qualified == (p.compare(0, 2, "::") == 0 ? p : "::" + p)) check = "modernize-use-std-format";
    }
  }
  if (check == NULL) return;
  std::string hint;
  for (an_expr_node_ptr a : call_args(e)) hint += printed_argument(a) + ";";
  a_source_position pos = e->expr_range.start;
  tidy_report(&pos, check, "<hint>", hint.c_str());
}

/* ---- modernize-avoid-bind: what the call binds, for the fix ---- */

static an_expr_node_ptr bound_value(an_expr_node_ptr e) {
  for (int n = 0; e != NULL && n < 16; ++n) {
    e = bp::unfold(unwrap(e));
    if (e == NULL) break;
    if (implicit_conversion(e) || is_op(e, eok_reference_to) || is_op(e, eok_ref_indirect) ||
        is_op(e, eok_address_of) || is_op(e, eok_lvalue_adjust) || is_op(e, eok_parens)) {
      e = operands(e);
    } else if (e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL &&
               (e->variant.init.dynamic_init->kind == dik_expression ||
                e->variant.init.dynamic_init->kind == dik_class_result_via_ctor)) {
      e = e->variant.init.dynamic_init->variant.expression;
    } else {
      break;
    }
  }
  return e;
}

static bool local_variable(an_expr_node_ptr e) {
  if (e == NULL || e->kind != enk_variable) return false;
  a_variable_ptr v = e->variant.variable.ptr;
  if (v->source_corresp.is_class_member) return false;
  return v->is_parameter || (v->source_corresp.parent_scope != NULL &&
                             v->source_corresp.parent_scope->kind != sck_file &&
                             v->source_corresp.parent_scope->kind != sck_namespace);
}

static bool member_of_this(an_expr_node_ptr e) {
  if (!is_op(e, eok_points_to_field)) return false;
  an_expr_node_ptr o = bound_value(operands(e));
  return o != NULL && o->kind == enk_variable && o->variant.variable.ptr->is_this_parameter;
}

static char bound_argument(an_expr_node_ptr arg) {
  /* A copy of a class object is made by its constructor. */
  an_expr_node_ptr e = bound_value(arg);
  if (e != NULL && e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL &&
      e->variant.init.dynamic_init->kind == dik_constructor) {
    a_dynamic_init_ptr d = e->variant.init.dynamic_init;
    an_expr_node_ptr a = d->variant.constructor.args;
    if (a == NULL || a->next != NULL) return 'X';
    e = bound_value(a);
  }
  if (e == NULL) return 'X';
  if (e->kind == enk_variable && e->variant.variable.ptr->is_this_parameter) return 'T';
  if (local_variable(e)) return 'L';
  if (member_of_this(e)) return 'M';
  if (is_call(e)) {
    a_routine_ptr f = callee_of(e);
    const std::string n = plain_name(f);
    if (f != NULL && (n == "ref" || n == "cref") && bp::in_std(&f->source_corresp)) {
      const std::vector<an_expr_node_ptr> a = call_args(e);
      return a.size() == 1 && local_variable(bound_value(a[0])) ? 'R' : '?';
    }
    return 'C';
  }
  bool local = false;
  core_walk(e, [&](an_expr_node_ptr x) {
    local = local || local_variable(x) || (x->kind == enk_variable && x->variant.variable.ptr->is_this_parameter);
  });
  return local ? 'X' : 'O';
}

static void bind_arguments(an_expr_node_ptr e) {
  if (!is_call(e)) return;
  a_routine_ptr f = callee_of(e);
  if (f == NULL || plain_name(f) != "bind" || !bp::in_std(&f->source_corresp)) return;
  const std::vector<an_expr_node_ptr> args = call_args(e);
  if (args.empty()) return;
  an_expr_node_ptr callable = bound_value(args[0]);
  if (callable == NULL) return;
  a_routine_ptr target = NULL;
  char kind = 0;
  if (callable->kind == enk_routine) {
    kind = 'f';
    target = callable->variant.routine.ptr;
  } else if (callable->kind == enk_constant && callable->variant.constant.ptr != NULL &&
             callable->variant.constant.ptr->kind == ck_ptr_to_member &&
             callable->variant.constant.ptr->variant.ptr_to_member.is_function_ptr) {
    kind = 'm';
    target = callable->variant.constant.ptr->variant.ptr_to_member.variant.routine;
  } else {
    a_type_ptr t = callable->type != NULL ? skip(callable->type) : NULL;
    if (t == NULL || !bp::is_class(t)) return;
    int calls = 0;
    a_scope_ptr scope = class_type_supp(t) != NULL ? class_type_supp(t)->assoc_scope : NULL;
    for (a_routine_ptr r = scope != NULL ? scope->routines : NULL; r != NULL; r = r->next) {
      if (r->special_kind == sfk_operator && r->variant.opname_kind == onk_function_call) {
        ++calls;
        target = r;
      }
    }
    if (calls != 1) return;
    kind = local_variable(callable) ? 'v' : callable->kind == enk_temp_init ? 't' : 0;
  }
  if (kind == 0 || target == NULL) return;
  int params = 0;
  for (a_param_type_ptr p = bp::param_types(target); p != NULL; p = p->next) ++params;
  a_type_ptr result = bp::function_return(target);
  std::string hint = std::string(1, kind) + (result != NULL && skip(result)->kind == tk_void ? "0" : "1") +
                     std::to_string(params) + ";";
  for (size_t i = 1; i < args.size(); ++i) {
    char how = bound_argument(args[i]);
    /* The object of a member pointer is called through `->`. */
    if (kind == 'm' && i == 1 && how != 'T') {
      an_expr_node_ptr o = bound_value(args[i]);
      if (o == NULL || o->type == NULL || skip(o->type)->kind != tk_pointer) return;
    }
    hint += how;
  }
  a_source_position pos = e->expr_range.start;
  tidy_report(&pos, "modernize-avoid-bind", "<hint>", hint.c_str());
}

/* ---- near misses of virtual functions ---- */

static bool one_edit_apart(const std::string &a, const std::string &b) {
  if (a == b) return false;
  const std::string &s = a.size() <= b.size() ? a : b;
  const std::string &l = a.size() <= b.size() ? b : a;
  if (l.size() - s.size() > 1) return false;
  size_t i = 0;
  while (i < s.size() && s[i] == l[i]) ++i;
  return s.compare(s.size() == l.size() ? i + 1 : i, std::string::npos, l, i + 1, std::string::npos) == 0;
}

static bool covariant(a_type_ptr d, a_type_ptr b) {
  a_type_ptr pd = skip(d), pb = skip(b);
  if (pd->kind != tk_pointer || pb->kind != tk_pointer) return type_str(d) == type_str(b);
  a_type_ptr cd = skip(pd->variant.pointer.type), cb = skip(pb->variant.pointer.type);
  return type_str(d) == type_str(b) || (bp::is_class(cd) && bp::is_class(cb) && is_derived_from(cd, cb));
}

static bool same_shape(a_routine_ptr d, a_routine_ptr b) {
  a_type_ptr td = skip(d->type), tb = skip(b->type);
  a_param_type_ptr p = bp::param_types(d), q = bp::param_types(b);
  for (; p != NULL && q != NULL; p = p->next, q = q->next) {
    if (type_str(p->type) != type_str(q->type)) return false;
  }
  if (p != NULL || q != NULL) return false;
  if (td->variant.routine.extra_info->this_qualifiers != tb->variant.routine.extra_info->this_qualifiers) return false;
  return covariant(td->variant.routine.return_type, tb->variant.routine.return_type);
}

static bool plain_method(a_routine_ptr r) {
  return !r->compiler_generated && r->special_kind == sfk_none && !r->is_template_function &&
         skip(r->type)->kind == tk_routine && skip(r->type)->variant.routine.extra_info->this_class != NULL;
}

static a_routine_ptr near_base(a_routine_ptr m, a_type_ptr owner, a_type_ptr cls, int depth) {
  a_class_type_supplement_ptr supp = class_type_supp(skip(cls));
  for (a_base_class_ptr bc = supp ? supp->base_classes : NULL; bc != NULL; bc = bc->next) {
    if (!bc->direct) continue;
    a_type_ptr base = skip(bc->type);
    a_class_type_supplement_ptr bs = class_type_supp(base);
    a_scope_ptr sc = bs ? bs->assoc_scope : NULL;
    for (a_routine_ptr b = sc ? sc->routines : NULL; b != NULL; b = b->next) {
      if (!b->is_virtual || !plain_method(b) || !one_edit_apart(plain_name(m), plain_name(b)) || !same_shape(m, b)) {
        continue;
      }
      /* not one the class overrides already */
      bool overridden = false;
      a_class_type_supplement_ptr own = class_type_supp(skip(owner));
      for (a_routine_ptr o = own->assoc_scope->routines; o != NULL; o = o->next) {
        overridden |= o != m && plain_name(o) == plain_name(b) && same_shape(o, b);
      }
      if (!overridden) return b;
    }
    if (depth < 8) {
      a_routine_ptr found = near_base(m, owner, base, depth + 1);
      if (found != NULL) return found;
    }
  }
  return NULL;
}

static std::string qualified(a_routine_ptr r) {
  a_type_ptr owner = bp::owner_of(r);
  return (owner != NULL ? std::string(name_of(&owner->source_corresp)) + "::" : std::string()) + plain_name(r);
}

/* The column a declaration begins at, from the position of its name. */
static a_source_position declaration_start(const a_source_position &name) {
  a_source_position pos = name;
  const size_t at = offset_of(&pos);
  if (at == std::string::npos) return pos;
  size_t i = at;
  while (i > 0 && g_text[i - 1] != '\n' && g_text[i - 1] != ';' && g_text[i - 1] != '{' && g_text[i - 1] != '}' &&
         !(g_text[i - 1] == ':' && i > 1 && g_text[i - 2] != ':' && g_text[i] != ':')) {
    --i;
  }
  while (i < at && (g_text[i] == ' ' || g_text[i] == '\t')) ++i;
  pos.column -= (a_column_number)(at - i);
  return pos;
}

/* Whether a base has a virtual method that `m` overrides. */
static bool overrides(a_routine_ptr m, a_type_ptr cls, int depth) {
  a_class_type_supplement_ptr supp = class_type_supp(skip(cls));
  for (a_base_class_ptr bc = supp ? supp->base_classes : NULL; bc != NULL && depth < 8; bc = bc->next) {
    if (!bc->direct) continue;
    a_class_type_supplement_ptr bs = class_type_supp(skip(bc->type));
    a_scope_ptr sc = bs ? bs->assoc_scope : NULL;
    for (a_routine_ptr b = sc ? sc->routines : NULL; b != NULL; b = b->next) {
      if (b->is_virtual && plain_name(b) == plain_name(m) && same_shape(m, b)) return true;
    }
    if (overrides(m, bc->type, depth + 1)) return true;
  }
  return false;
}

static void near_misses(a_type_ptr t) {
  a_class_type_supplement_ptr supp = class_type_supp(skip(t));
  if (supp == NULL || supp->assoc_scope == NULL || supp->base_classes == NULL) return;
  static std::unordered_set<const void *> done;
  if (!done.insert(skip(t)).second) return;
  for (a_routine_ptr m = supp->assoc_scope->routines; m != NULL; m = m->next) {
    if (!plain_method(m) || !here(&m->source_corresp.decl_position) || overrides(m, t, 0)) continue;
    a_routine_ptr b = near_base(m, t, t, 0);
    if (b == NULL) continue;
    const a_source_position start = declaration_start(m->source_corresp.decl_position);
    report(&start, "bugprone-virtual-near-miss",
           "method '" + qualified(m) + "' has a similar name and the same signature as virtual method '" +
               qualified(b) + "'; did you mean to override it?");
  }
}

/* ---- overloaded unary operator& ---- */

static void unary_ampersand(a_routine_ptr r) {
  if (r->compiler_generated || r->special_kind != sfk_operator || !here(&r->source_corresp.decl_position)) return;
  const size_t at = offset_of(&r->source_corresp.decl_position);
  if (at == std::string::npos || g_text.compare(at, 8, "operator") != 0) return;
  size_t i = at + 8;
  while (i < g_text.size() && g_text[i] == ' ') ++i;
  if (g_text[i] != '&' || g_text[i + 1] == '&' || g_text[i + 1] == '=') return;
  int n = 0;
  for (a_param_type_ptr p = bp::param_types(r); p != NULL; p = p->next) ++n;
  if (n != (r->source_corresp.is_class_member ? 0 : 1)) return;
  static std::unordered_set<const void *> done;
  if (!done.insert(r).second) return;
  const a_source_position p = declaration_start(r->source_corresp.decl_position);
  report(&p, "google-runtime-operator", "do not overload unary operator&, it is dangerous.");
}

/* ---- C-style casts ---- */

static bool is_const_type(a_type_ptr t) { return (f_get_type_qualifiers(t, TRUE) & TQ_CONST) != 0; }


/* ---- C++ signal handlers before C++17 ---- */

/* AsyncSafeFunctionSet: C's four functions, or (the default) POSIX's list. */
static bool safe_in_handler(const std::string &n) {
  static const std::unordered_set<std::string> minimal = {"signal", "abort", "_Exit", "quick_exit"};
  static const std::unordered_set<std::string> posix = {
      "abort", "accept", "access", "aio_error", "aio_return", "aio_suspend", "alarm", "bind", "cfgetispeed",
      "cfgetospeed", "cfsetispeed", "cfsetospeed", "chdir", "chmod", "chown", "clock_gettime", "close",
      "connect", "creat", "dup", "dup2", "execl", "execle", "execv", "execve", "faccessat", "fchdir",
      "fchmod", "fchmodat", "fchown", "fchownat", "fcntl", "fdatasync", "fexecve", "ffs", "fork", "fstat",
      "fstatat", "fsync", "ftruncate", "futimens", "getegid", "geteuid", "getgid", "getgroups", "getpeername",
      "getpgrp", "getpid", "getppid", "getsockname", "getsockopt", "getuid", "htonl", "htons", "kill", "link",
      "linkat", "listen", "longjmp", "lseek", "lstat", "memccpy", "memchr", "memcmp", "memcpy", "memmove",
      "memset", "mkdir", "mkdirat", "mkfifo", "mkfifoat", "mknod", "mknodat", "ntohl", "ntohs", "open",
      "openat", "pause", "pipe", "poll", "posix_trace_event", "pselect", "pthread_kill", "pthread_self",
      "pthread_sigmask", "quick_exit", "raise", "read", "readlink", "readlinkat", "recv", "recvfrom",
      "recvmsg", "rename", "renameat", "rmdir", "select", "sem_post", "send", "sendmsg", "sendto", "setgid",
      "setpgid", "setsid", "setsockopt", "setuid", "shutdown", "sigaction", "sigaddset", "sigdelset",
      "sigemptyset", "sigfillset", "sigismember", "siglongjmp", "signal", "sigpause", "sigpending",
      "sigprocmask", "sigqueue", "sigset", "sigsuspend", "sleep", "sockatmark", "socket", "socketpair",
      "stat", "stpcpy", "stpncpy", "strcat", "strchr", "strcmp", "strcpy", "strcspn", "strlen", "strncat",
      "strncmp", "strncpy", "strnlen", "strpbrk", "strrchr", "strspn", "strstr", "strtok_r", "symlink",
      "symlinkat", "tcdrain", "tcflow", "tcflush", "tcgetattr", "tcgetpgrp", "tcsendbreak", "tcsetattr",
      "tcsetpgrp", "time", "timer_getoverrun", "timer_gettime", "timer_settime", "times", "umask", "uname",
      "unlink", "unlinkat", "utime", "utimensat", "utimes", "wait", "waitpid", "wcpcpy", "wcpncpy", "wcscat",
      "wcschr", "wcscmp", "wcscpy", "wcscspn", "wcslen", "wcsncat", "wcsncmp", "wcsncpy", "wcsnlen",
      "wcspbrk", "wcsrchr", "wcsspn", "wcsstr", "wcstok", "wmemchr", "wmemcmp", "wmemcpy", "wmemmove",
      "wmemset", "write", "_Exit", "_exit",
  };
  const char *set = edg_tidy_option("bugprone-signal-handler", "AsyncSafeFunctionSet");
  return (set != NULL && std::string(set) == "minimal" ? minimal : posix).count(n) != 0;
}

/* The system's own functions are named; another body that is not seen cannot be told. */
static bool declared_by_system(a_routine_ptr f) {
  a_const_char *file_name = NULL, *full_name = NULL;
  a_line_number line = 0;
  a_boolean at_end = FALSE;
  const a_source_position &p = f->source_corresp.decl_position;
  if (p.seq == 0) return false;
  a_source_file_ptr file = conv_seq_to_file_and_line(p.seq, &file_name, &full_name, &line, &at_end);
  return file != NULL && (file->from_system_include_dir || file->included_by_system_include);
}

static void handler_body(a_routine_ptr r, std::unordered_set<const void *> &seen) {
  if (r == NULL || !r->defined || !seen.insert(r).second) return;
  struct Find : bp::Visitor {
    std::unordered_set<const void *> *seen;
    void cxx(const a_source_position &p) {
      report(&p, "bugprone-signal-handler", "C++-only construct is not allowed in signal handler (until C++17)");
    }
    void stmt(a_statement_ptr s) override {
      if (s->kind == stmk_try_block) cxx(s->position);
    }
    void expr(an_expr_node_ptr e) override {
      if (e->kind == enk_throw || e->kind == enk_new_delete || e->kind == enk_lambda) cxx(e->expr_range.start);
      if (!is_call(e)) return;
      a_routine_ptr f = callee_of(e);
      if (f == NULL) return;
      if (f->defined) {
        handler_body(f, *seen);
      } else if (!declared_by_system(f)) {
        report(&e->expr_range.start, "bugprone-signal-handler",
               "cannot verify that external function '" + plain_name(f) +
                   "' is asynchronous-safe; calling it from a signal handler may be dangerous");
      } else if (!global_or_std(f) || !safe_in_handler(plain_name(f))) {
        report(&e->expr_range.start, "bugprone-signal-handler",
               "standard function '" + plain_name(f) +
                   "' may not be asynchronous-safe; calling it from a signal handler may be dangerous");
      }
    }
  } find;
  find.seen = &seen;
  bp::Walker w(find);
  w.body(r);
}

static void signal_call(an_expr_node_ptr e) {
  if (C_mode() || std_version >= 201703 || !is_call(e)) return;
  a_routine_ptr f = callee_of(e);
  if (plain_name(f) != "signal" || !global_or_std(f)) return;
  const std::vector<an_expr_node_ptr> a = call_args(e);
  if (a.size() != 2) return;
  an_expr_node_ptr h = strip(a[1]);
  while (is_op(h, eok_address_of)) h = strip(operands(h));
  if (h == NULL || h->kind != enk_routine) return;
  a_routine_ptr r = h->variant.routine.ptr;
  if (!here(&r->source_corresp.decl_position)) return;
  if (r->source_corresp.name_linkage != nlk_external) {
    report(&a[1]->expr_range.start, "bugprone-signal-handler",
           "functions without C linkage are not allowed as signal handler (until C++17)");
    return;
  }
  std::unordered_set<const void *> seen;
  handler_body(r, seen);
}

/* ---- assignments in conditions ---- */

static bool is_assignment(an_expr_node_ptr e) {
  if (e == NULL || e->kind != enk_operation) return false;
  switch (e->variant.operation.kind) {
    case eok_assign:
    case eok_add_assign:
    case eok_subtract_assign:
    case eok_multiply_assign:
    case eok_divide_assign:
    case eok_remainder_assign:
    case eok_shiftl_assign:
    case eok_shiftr_assign:
    case eok_and_assign:
    case eok_or_assign:
    case eok_xor_assign:
    case eok_padd_assign:
    case eok_psubtract_assign:
    case eok_bassign: return true;
    default: return false;
  }
}

/* The expression itself, under the conversions a condition adds. */
static an_expr_node_ptr condition_of(an_expr_node_ptr e) {
  while (e != NULL) {
    if (e->kind == enk_object_lifetime) {
      e = e->variant.object_lifetime.expr;
    } else if (implicit_conversion(e) || (e->kind == enk_operation && e->compiler_generated &&
                                          !is_assignment(e) && operands(e)->next == NULL)) {
      e = operands(e);
    } else {
      break;
    }
  }
  return e;
}

/* An assignment as the condition itself; where one pair of parentheses is not
   enough to say it was meant, `parens` looks through it. */
static void selection(an_expr_node_ptr e, const char *where, bool parens = false) {
  e = condition_of(e);
  if (parens && e != NULL && is_op(e, eok_parens)) e = condition_of(operands(e));
  /* `+=` and the like do not look like a mistyped `==`. */
  if (!is_assignment(e) || !here(&e->position) ||
      (e->kind == enk_operation && e->variant.operation.kind != eok_call && !is_op(e, eok_assign) &&
       !is_op(e, eok_dot_member_call) && !is_op(e, eok_points_to_member_call))) {
    return;
  }
  report(&e->position, "bugprone-assignment-in-selection-statement",
         std::string("assignment within ") + where + " may indicate programmer error");
}

static void in_if_condition(an_expr_node_ptr e, int depth) {
  if (e == NULL || depth > 30) return;
  if (e->kind == enk_object_lifetime) {
    in_if_condition(e->variant.object_lifetime.expr, depth + 1);
    return;
  }
  if (e->kind != enk_operation) return;
  if (is_assignment(e) && !e->compiler_generated && here(&e->position)) {
    report(&e->position, "bugprone-assignment-in-if-condition", "an assignment within an 'if' condition is bug-prone");
  }
  for (an_expr_node_ptr o = operands(e); o != NULL; o = o->next) in_if_condition(o, depth + 1);
}

/* ---- redundant branch conditions ---- */

/* The variables `e` requires to be true: itself, or the sides of `&&`. */
static void required(an_expr_node_ptr e, std::vector<a_variable_ptr> &out, bool either, int depth = 0) {
  e = condition_of(e);
  while (e != NULL && is_op(e, eok_parens)) e = condition_of(operands(e));
  if (e == NULL || depth > 8) return;
  if (is_op(e, eok_land) || (either && is_op(e, eok_lor))) {
    required(operands(e), out, either, depth + 1);
    required(operands(e)->next, out, either, depth + 1);
  } else if (e->kind == enk_variable) {
    a_variable_ptr v = e->variant.variable.ptr;
    if ((f_get_type_qualifiers(v->type, TRUE) & TQ_VOLATILE) == 0 &&
        (v->is_parameter || (v->source_corresp.is_local_to_function && v->storage_class != sc_static))) {
      out.push_back(v);
    }
  }
}

/* Whether `name` may be written between two places of the source. */
static bool touched(const std::string &name, size_t from, size_t to) {
  for (size_t i = from; (i = g_text.find(name, i)) != std::string::npos && i < to; i += name.size()) {
    const auto word = [](char c) { return isalnum((unsigned char)c) || c == '_'; };
    size_t b = i, a = i + name.size();
    if ((b > 0 && word(g_text[b - 1])) || (a < g_text.size() && word(g_text[a]))) continue;
    while (a < g_text.size() && g_text[a] == ' ') ++a;
    while (b > 0 && g_text[b - 1] == ' ') --b;
    const std::string after = g_text.substr(a, 3);
    const char before = b > 0 ? g_text[b - 1] : ' ';
    if (after[0] == '=' && after[1] != '=') return true;
    if (after.compare(0, 2, "++") == 0 || after.compare(0, 2, "--") == 0) return true;
    if (after.size() > 1 && after[1] == '=' && strchr("+-*/%&|^", after[0]) != NULL) return true;
    if (b > 1 && (g_text.compare(b - 2, 2, "++") == 0 || g_text.compare(b - 2, 2, "--") == 0)) return true;
    if (before == '&' && (b < 2 || g_text[b - 2] != '&')) return true;
    /* passed alone to a function, which may take a reference */
    if ((before == '(' || before == ',') && (after[0] == ')' || after[0] == ',')) {
      size_t p = b - 1;
      while (p > 0 && g_text[p] != '(') --p;
      size_t w = p;
      while (w > 0 && g_text[w - 1] == ' ') --w;
      size_t start = w;
      while (start > 0 && word(g_text[start - 1])) --start;
      const std::string callee = g_text.substr(start, w - start);
      if (callee != "if" && callee != "while" && !callee.empty()) return true;
    }
  }
  return false;
}

static void nested_conditions(a_statement_ptr s, const std::vector<a_variable_ptr> &held, size_t from, int depth) {
  for (; s != NULL && depth < 40; s = s->next) {
    switch (s->kind) {
      case stmk_if: {
        std::vector<a_variable_ptr> inner;
        required(s->expr, inner, true);
        const size_t at = offset_of(&s->position);
        for (a_variable_ptr v : inner) {
          if (std::find(held.begin(), held.end(), v) == held.end()) continue;
          const std::string name = name_of(&v->source_corresp);
          if (at == std::string::npos || touched(name, from, at)) continue;
          /* `if (a) if (a)`, with no braces between, is not reported. */
          size_t before = at;
          while (before > 0 && isspace((unsigned char)g_text[before - 1])) --before;
          if (before > 0 && g_text[before - 1] == ')') continue;
          report(&s->position, "bugprone-redundant-branch-condition", "redundant condition '" + name + "'");
          break;
        }
        nested_conditions(s->variant.if_stmt.then_statement, held, from, depth + 1);
        nested_conditions(s->variant.if_stmt.else_statement, held, from, depth + 1);
        break;
      }
      case stmk_block: nested_conditions(s->variant.block.statements, held, from, depth + 1); break;
      case stmk_while:
      case stmk_end_test_while: nested_conditions(s->variant.loop_statement, held, from, depth + 1); break;
      case stmk_for: nested_conditions(s->variant.for_loop.statement, held, from, depth + 1); break;
      default: break;
    }
  }
}

static void redundant_branch(a_statement_ptr s) {
  std::vector<a_variable_ptr> held;
  required(s->expr, held, false);
  const size_t from = offset_of(&s->position);
  if (held.empty() || from == std::string::npos) return;
  a_statement_ptr then = s->variant.if_stmt.then_statement;
  if (then != NULL && then->kind == stmk_if) return;
  nested_conditions(then, held, from, 0);
}

/* ---- predictable random seeds ---- */

static bool is_engine(a_type_ptr t) {
  if (t == NULL || !bp::is_class(skip(t))) return false;
  for (const char *n : {"mersenne_twister_engine", "linear_congruential_engine", "subtract_with_carry_engine",
                        "discard_block_engine", "independent_bits_engine", "shuffle_order_engine"}) {
    if (bp::std_class(t, n)) return true;
  }
  return false;
}

/* Whether `t` is written as one of the DisallowedSeedTypes. */
static bool disallowed_seed_type(a_type_ptr t) {
  if (t == NULL) return false;
  const std::string written = tidy_qualified_name(&t->source_corresp);
  if (written.size() <= 2) return false;
  const std::string name = written.substr(2);
  const char *given = edg_tidy_option("cert-msc51-cpp", "DisallowedSeedTypes");
  std::string list = given != NULL ? given : "time_t,std::time_t";
  list = "," + list + ",";
  return list.find("," + name + ",") != std::string::npos;
}

static void seed(const a_source_position &pos, an_expr_node_ptr arg) {
  const char *what = NULL;
  if (arg == NULL || arg->generated_default_arg) {
    what = "a default argument";
  } else {
    an_expr_node_ptr e = bp::unfold(unwrap(arg));
    while (e != NULL && (implicit_conversion(e) || explicit_cast(e))) e = bp::unfold(operands(e));
    long long v;
    if (e == NULL) return;
    if (e->kind == enk_constant || bp::const_int(e, &v)) {
      what = "a constant value";
    } else if (disallowed_seed_type(e->type)) {
      what = "a disallowed source of seed value";
    } else {
      return;
    }
  }
  report(&pos, "cert-msc51-cpp", std::string("random number generator seeded with ") + what +
                                    " will generate a predictable sequence of values");
}

static void seed_call(an_expr_node_ptr e) {
  if (!is_call(e)) return;
  a_routine_ptr f = callee_of(e);
  if (f == NULL) return;
  const std::string n = plain_name(f);
  const std::vector<an_expr_node_ptr> a = call_args(e);
  if (n == "srand" && !f->source_corresp.is_class_member && a.size() == 1) {
    seed(e->expr_range.start, a[0]);
  } else if (n == "seed" && f->source_corresp.is_class_member && is_engine(bp::owner_of(f))) {
    a_source_position pos = e->expr_range.start;
    const size_t at = offset_of(&pos);
    const size_t name = at == std::string::npos ? at : g_text.find("seed", at);
    if (name != std::string::npos) pos.column += (a_column_number)(name - at);
    seed(pos, a.empty() ? NULL : a[0]);
  }
}

/* ---- discarded results ---- */

static void unused_result(an_expr_node_ptr e) {
  e = unwrap(e);
  const bool cast_away = e != NULL && explicit_cast(e) && skip(e->type)->kind == tk_void;
  if (cast_away) e = unwrap(operands(e));
  for (int guard = 0; e != NULL && guard < 16; ++guard) {
    if (e->kind == enk_object_lifetime) {
      e = e->variant.object_lifetime.expr;
    } else if (e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL &&
               (e->variant.init.dynamic_init->kind == dik_expression ||
                e->variant.init.dynamic_init->kind == dik_class_result_via_ctor)) {
      e = e->variant.init.dynamic_init->variant.expression;
    } else if (implicit_conversion(e) || is_op(e, eok_ref_indirect)) {
      e = operands(e);
    } else {
      break;
    }
  }
  if (!is_call(e)) return;
  a_routine_ptr f = callee_of(e);
  if (f == NULL) return;
  const std::string n = plain_name(f);
  a_type_ptr ret = bp::function_return(f);
  if (ret == NULL || skip(ret)->kind == tk_void) return;
  const a_source_position p = begin_of(e);
  const char *msg = "the value returned by this function should not be disregarded; neglecting it may lead to errors";
  bool listed = false;
  if (f->source_corresp.is_class_member) {
    a_type_ptr o = bp::owner_of(f);
    listed = (n == "empty" && (bp::std_class(o, "basic_string") || bp::std_class(o, "vector"))) ||
             (n == "release" && bp::std_class(o, "unique_ptr")) ||
             (n == "at" && bp::std_class(o, "vector")) ||
             ((n == "find" || n == "count" || n == "lower_bound" || n == "upper_bound") &&
              (bp::std_class(o, "map") || bp::std_class(o, "set")));
  } else if (global_or_std(f) && (!f->defined || bp::in_std(&f->source_corresp))) {
    static const std::unordered_set<std::string> kStd = {
        "async",    "launder", "remove",   "remove_if",   "unique",      "back_inserter", "distance",
        "find",     "find_if", "inserter", "lower_bound", "upper_bound", "make_pair",     "bsearch",
        "ferror",   "feof"};
    listed = kStd.count(n) != 0 && !(n == "remove" && call_args(e).size() == 1);
  }
  /* A configured list replaces these: ext/core.inc reports it. */
  if (listed && edg_tidy_option("bugprone-unused-return-value", "CheckedFunctions") == NULL &&
      !edg_tidy_option_bool("bugprone-unused-return-value", "AllowCastToVoid", FALSE)) {
    report(&p, "bugprone-unused-return-value", msg);
  }
}

/* ---- sizes scaled twice by pointer arithmetic ---- */

/* `sizeof`, `alignof` or `offsetof` in the operand written after the operator. */
static const char *scaled_by(const a_source_position &op, const char *check = "bugprone-sizeof-expression") {
  size_t i = offset_of(&op);
  if (i == std::string::npos) return NULL;
  while (i < g_text.size() && strchr("+-=/", g_text[i]) != NULL) ++i;
  int depth = 0;
  size_t j = i;
  for (; j < g_text.size() && g_text[j] != ';' && g_text[j] != '{'; ++j) {
    if (g_text[j] == '(' || g_text[j] == '[') ++depth;
    if ((g_text[j] == ')' || g_text[j] == ']') && depth-- == 0) break;
    if (g_text[j] == ',' && depth == 0) break;
  }
  const std::string text = g_text.substr(i, j - i);
  /* A parenthesized offset is its own; a quotient counts only with the option. */
  const size_t first = text.find_first_not_of(" \t\n"), last = text.find_last_not_of(" \t\n");
  if (first != std::string::npos && text[first] == '(' && text[last] == ')' && text.find('/') != std::string::npos) return NULL;
  if (text.find('/') != std::string::npos &&
      !edg_tidy_option_bool(check, "WarnOnOffsetDividedBySizeOf", TRUE)) {
    return NULL;
  }
  if (text.find("offsetof") != std::string::npos) return "offsetof";
  if (text.find("sizeof") != std::string::npos) return "sizeof";
  if (text.find("alignof") != std::string::npos) return "alignof";
  return NULL;
}

static void scaled_twice(an_expr_node_ptr e) {
  if (e == NULL || e->kind != enk_operation || !here(&e->position)) return;
  const char *op = NULL;
  switch (e->variant.operation.kind) {
    case eok_padd: op = "+"; break;
    case eok_psubtract: op = "-"; break;
    case eok_padd_assign: op = "+="; break;
    case eok_psubtract_assign: op = "-="; break;
    case eok_divide: {
      an_expr_node_ptr l = condition_of(operands(e));
      while (l != NULL && is_op(l, eok_parens)) l = condition_of(operands(l));
      a_type_ptr of = l != NULL && is_op(l, eok_pdiff) && operands(l) != NULL ? bp::pointee(operands(l)->type) : NULL;
      an_expr_node_ptr by = operands(e) != NULL ? operands(e)->next : NULL;
      a_type_ptr measured = by != NULL && bp::as_sizeof(by) != NULL ? bp::sizeof_type(bp::as_sizeof(by)) : NULL;
      if (of != NULL && (measured == NULL || measured->size == skip(of)->size) && scaled_by(e->position) != NULL) {
        a_source_position at = e->position;
        const size_t from = offset_of(&at);
        const size_t word = from == std::string::npos ? from : g_text.find(scaled_by(e->position), from);
        if (word != std::string::npos) at.column += (a_column_number)(word - from);
        for (const char *check : {"bugprone-sizeof-expression", "cert-arr39-c"}) {
          report(&at, check,
                 std::string("suspicious usage of '") + scaled_by(e->position) + "(...)' in pointer arithmetic");
        }
      }
      return;
    }
    default: return;
  }
  const char *what = scaled_by(e->position);
  a_type_ptr pt = bp::pointee(e->type);
  if (what == NULL || pt == NULL) return;
  const an_integer_kind k = skip(pt)->kind == tk_integer ? skip(pt)->variant.integer.int_kind : ik_int;
  if (skip(pt)->kind == tk_integer && (k == ik_char || k == ik_signed_char || k == ik_unsigned_char)) return;
  for (const char *check : {"bugprone-sizeof-expression", "cert-arr39-c"}) {
    if (scaled_by(e->position, check) == NULL) continue;
    report(&e->position, check,
           std::string("suspicious usage of '") + what + "(...)' in pointer arithmetic; this scaled value will be " +
               "scaled again by the '" + op + "' operator");
  }
}

/* ---- walking ---- */

static void header_static(a_variable_ptr v);
static void statics(a_scope_ptr s) {
  for (a_variable_ptr v = s->variables; v != NULL; v = v->next) {
    if (!v->compiler_generated && here(&v->source_corresp.decl_position)) header_static(v);
  }
}

struct Checks : bp::Visitor {
  a_routine_ptr routine = NULL;

  void stmt(a_statement_ptr s) override {
    if (s->kind == stmk_block && s->variant.block.extra_info != NULL && s->variant.block.extra_info->assoc_scope != NULL) {
      statics(s->variant.block.extra_info->assoc_scope);
    }
    switch (s->kind) {
      case stmk_expr:
        if (s->expr != NULL) {
          discarded_exception(s->expr);
          discarded_empty(s->expr);
          unused_result(s->expr);
        }
        break;
      case stmk_if:
        in_if_condition(s->expr, 0);
        selection(s->expr, "condition of 'if' statement");
        redundant_branch(s);
        inc_dec_condition(s->expr);
        break;
      case stmk_while:
      case stmk_end_test_while:
        selection(s->expr, "condition of a loop");
        inc_dec_condition(s->expr);
        break;
      case stmk_for:
        selection(s->expr, "condition of a loop");
        if (s->variant.for_loop.extra_info != NULL && s->variant.for_loop.extra_info->increment != NULL) {
          discarded_empty(s->variant.for_loop.extra_info->increment);
        }
        break;
      case stmk_return:
        if (s->variant.return_dynamic_init != NULL && s->variant.return_dynamic_init->kind == dik_constructor &&
            s->expr == NULL) {
          a_dynamic_init_ptr r = s->variant.return_dynamic_init;
          if (r->variant.constructor.args != NULL) {
            string_ctor(r, &r->variant.constructor.args->expr_range.start);
          }
        }
        if (routine != NULL && s->expr != NULL && const_ref(bp::function_return(routine))) returned_parameter(s->expr);
        if (routine != NULL && is_handle(bp::function_return(routine)) &&
            (s->expr != NULL ? from_dying_string(s->expr, true) : dying_init(s->variant.return_dynamic_init, true))) {
          report(&s->position, "bugprone-dangling-handle", dangling_msg(bp::function_return(routine)));
        }
        break;
      default: break;
    }
  }

  void expr(an_expr_node_ptr e) override {
    through_void(e);
    rounding(e);
    chained_comparison(e);
    math_promotion(e);
    const_ref_move(e);
    memory_comparison(e);
    posix_return(e);
    inaccurate_erase(e);
    cloexec(e);
    string_integer(e);
    print_arguments(e);
    array_index(e);
    bind_arguments(e);
    signal_call(e);
    dangling_call(e);
    if (is_op(e, eok_assign) && is_handle(e->type) && from_dying_string(operands(e)->next, false)) {
      report(&e->expr_range.start, "bugprone-dangling-handle", dangling_msg(e->type));
    }
    if (is_op(e, eok_question)) {
      inc_dec_condition(operands(e));
      selection(operands(e), "condition of a ternary operator", true);
    }
    if (is_op(e, eok_land) || is_op(e, eok_lor)) {
      inc_dec_condition(e);
      selection(operands(e), "operand of a logical operator", true);
      selection(operands(e)->next, "operand of a logical operator", true);
    }
    seed_call(e);
    scaled_twice(e);
    if (e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL &&
        e->variant.init.dynamic_init->kind == dik_constructor) {
      string_ctor(e->variant.init.dynamic_init, &e->expr_range.start);
    }
  }

  void init(a_variable_ptr var, a_dynamic_init_ptr d) override {
    if (routine != NULL && !var->is_parameter) g_locals.insert(var);
    if (!here(&var->source_corresp.decl_position)) return;
    header_static(var);
    /* A constructor call folded at compile time, as a constexpr one is. */
    a_constant_ptr c = d != NULL ? (d->kind == dik_constant ? d->variant.constant.ptr : NULL)
                                 : (var->init_kind == initk_static ? var->initializer.constant : NULL);
    if (c != NULL && c->expr != NULL && c->expr->kind == enk_initializer) {
      a_dynamic_init_ptr folded = c->expr->variant.initializer.dyn_init;
      if (folded != NULL && folded->kind == dik_constructor) string_ctor(folded, &var->source_corresp.decl_position);
    }
    if (d == NULL) return;
    if (d->kind == dik_constructor && is_engine(var->type)) {
      a_source_position at = var->source_corresp.decl_position;
      size_t o = offset_of(&at);
      if (o != std::string::npos) {
        size_t i = o;
        while (i < g_text.size() && (isalnum((unsigned char)g_text[i]) || g_text[i] == '_')) ++i;
        while (i < g_text.size() && g_text[i] == ' ') ++i;
        if (i < g_text.size() && g_text[i] == '=') {
          for (++i; i < g_text.size() && g_text[i] == ' '; ++i) {}
          at.column += (a_column_number)(i - o);
        }
      }
      seed(at, d->variant.constructor.args);
    }
    if (d->kind == dik_constructor) string_ctor(d, &var->source_corresp.decl_position);
    a_source_position source = var->source_corresp.decl_position;
    if (is_handle(var->type) && dying_init(d, false, &source)) {
      report(&source, "bugprone-dangling-handle", dangling_msg(var->type));
    }
  }
};

static void on_routine(a_routine_ptr r, a_type_ptr owner) {
  if (r->compiler_generated || bp::is_instance(r) || !here(&r->source_corresp.decl_position)) return;
  static std::unordered_set<const void *> done;
  if (!done.insert(r).second) return;
  unary_ampersand(r);
  if (r->function_def_number != NULL_function_def_number) {
    a_scope_ptr f = scope_for_routine_or_null(r);
    if (f != NULL) statics(f);
  }
  Checks c;
  c.routine = r;
  bp::Walker w(c);
  w.body(r);
}

static void on_scope(a_scope_ptr s) {
  if (s->kind != sck_file && s->kind != sck_namespace) return;
  Checks c;
  bp::Walker w(c);
  for (a_variable_ptr v = s->variables; v != NULL; v = v->next) {
    if (!v->compiler_generated && here(&v->source_corresp.decl_position)) w.variable(v);
  }
  for (a_routine_ptr r = s->routines; r != NULL; r = r->next) unary_ampersand(r);
}

static void on_type(a_type_ptr t) {
  if (!bp::is_class(skip(t))) return;
  near_misses(t);
  a_class_type_supplement_ptr supp = class_type_supp(skip(t));
  if (supp && supp->assoc_scope) statics(supp->assoc_scope);
  for (a_routine_ptr m = supp && supp->assoc_scope ? supp->assoc_scope->routines : NULL; m != NULL; m = m->next) {
    unary_ampersand(m);
  }
}

static RegisterSem reg([] {
  SemExtension e;
  e.type = on_type;
  e.routine = on_routine;
  e.scope = on_scope;
  return e;
}());

}  // namespace a1
