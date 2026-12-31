/* expr: chained comparisons, string concatenation in loops and unqualified
   `auto`. Included into edg_tidy_bridge.cc after audit1.inc, whose helpers it
   uses. */

namespace xp {

/* ---- bugprone-chained-comparison ---- */

static const char *comparison_spelling(an_expr_node_ptr e) {
  if (e == NULL || e->kind != enk_operation) return NULL;
  switch (e->variant.operation.kind) {
    case eok_eq: return "==";
    case eok_ne: return "!=";
    case eok_lt: return "<";
    case eok_gt: return ">";
    case eok_le: return "<=";
    case eok_ge: return ">=";
    default: break;
  }
  if (!a1::is_call(e)) return NULL;
  a_routine_ptr f = bp::callee_of(e);
  if (f == NULL || f->special_kind != sfk_operator) return NULL;
  switch (f->variant.opname_kind) {
    case onk_eq: return "==";
    case onk_ne: return "!=";
    case onk_lt: return "<";
    case onk_gt: return ">";
    case onk_le: return "<=";
    case onk_ge: return ">=";
    default: return NULL;
  }
}

static std::vector<an_expr_node_ptr> comparison_operands(an_expr_node_ptr e) {
  std::vector<an_expr_node_ptr> out;
  if (a1::is_call(e)) {
    an_expr_node_ptr o = bp::object_of(e);
    if (o != NULL) out.push_back(o);
    for (an_expr_node_ptr a : a1::call_args(e)) out.push_back(a);
  } else {
    for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) out.push_back(o);
  }
  return out;
}

/* The comparison `e` is without parentheses, behind implicit conversions. */
static an_expr_node_ptr bare_comparison(an_expr_node_ptr e) {
  for (int guard = 0; e != NULL && guard < 16; ++guard) {
    if (e->is_parenthesized) return NULL;
    if (e->kind == enk_object_lifetime) {
      e = e->variant.object_lifetime.expr;
    } else if (e->kind == enk_operation && e->compiler_generated && comparison_spelling(e) == NULL) {
      e = e->variant.operation.operands;
    } else {
      return comparison_spelling(e) != NULL ? e : NULL;
    }
  }
  return NULL;
}

/* Inner links of a chain already reported as part of it. */
static std::unordered_set<an_expr_node_ptr> chain_links;

static void flatten_chain(an_expr_node_ptr e, std::string &out, int &operand, bool &chained) {
  const std::vector<an_expr_node_ptr> sides = comparison_operands(e);
  for (size_t i = 0; i < sides.size(); ++i) {
    if (i != 0) out += std::string(" ") + comparison_spelling(e) + " ";
    an_expr_node_ptr inner = bare_comparison(sides[i]);
    if (inner != NULL) {
      chained = true;
      chain_links.insert(inner);
      flatten_chain(inner, out, operand, chained);
    } else {
      out += "v" + std::to_string(operand++);
    }
  }
}

static void chained_comparison(an_expr_node_ptr e) {
  if (comparison_spelling(e) == NULL || e->compiler_generated || chain_links.count(e)) return;
  std::string shape;
  int operand = 0;
  bool chained = false;
  flatten_chain(e, shape, operand, chained);
  if (!chained) return;
  const a_source_position pos = a1::begin_of(e);
  a1::report(&pos, "bugprone-chained-comparison",
             "chained comparison '" + shape +
                 "' may generate unintended results, use parentheses to specify order of evaluation or a "
                 "logical operator to separate comparison expressions");
}

/* ---- performance-inefficient-string-concatenation ---- */

static bool string_type(a_type_ptr t) {
  t = bp::skip(t);
  if (t != NULL && t->kind == tk_pointer && t->variant.pointer.is_reference) t = bp::skip(t->variant.pointer.type);
  return bp::std_class(t, "basic_string");
}

/* The variable an argument names, behind implicit reference plumbing: the
   entity itself, or a lambda's field for a capture. */
static const void *named_string(an_expr_node_ptr e) {
  for (int guard = 0; e != NULL && guard < 16; ++guard) {
    if (e->kind == enk_variable) {
      a_variable_ptr v = e->variant.variable.ptr;
      return !v->is_this_parameter && string_type(e->type) ? v : NULL;
    }
    if (e->kind == enk_object_lifetime) {
      e = e->variant.object_lifetime.expr;
      continue;
    }
    if (e->kind != enk_operation) return NULL;
    const an_expr_operator_kind k = e->variant.operation.kind;
    if (k == eok_points_to_field) {
      an_expr_node_ptr field = e->variant.operation.operands->next;
      if (field == NULL || field->kind != enk_field || !string_type(e->type)) return NULL;
      a_type_ptr owner = (a_type_ptr)parent_class_of(field->variant.field.ptr);
      return tidy_is_lambda_class(owner) ? field->variant.field.ptr : NULL;
    }
    if (k != eok_reference_to && k != eok_ref_indirect && k != eok_address_of && k != eok_lvalue_adjust &&
        !(k == eok_cast && e->compiler_generated)) {
      return NULL;
    }
    e = e->variant.operation.operands;
  }
  return NULL;
}

static bool operator_call(an_expr_node_ptr e, an_opname_kind kind) {
  if (!a1::is_call(e)) return false;
  a_routine_ptr f = bp::callee_of(e);
  return f != NULL && f->special_kind == sfk_operator && f->variant.opname_kind == kind;
}

static bool plus_of_a_string(an_expr_node_ptr e) {
  if (!operator_call(e, onk_plus)) return false;
  for (an_expr_node_ptr a : comparison_operands(e)) {
    if (named_string(a) != NULL) return true;
  }
  return false;
}

struct Below : bp::Visitor {
  an_expr_node_ptr root = NULL;
  const void *wanted = NULL;
  bool plus = false, uses = false;

  void expr(an_expr_node_ptr e) override {
    if (e != root && plus_of_a_string(e)) plus = true;
    if (wanted != NULL && named_string(e) == wanted) uses = true;
  }
};

static void concatenation(an_expr_node_ptr e) {
  const bool assign = operator_call(e, onk_assign);
  if (!assign && !plus_of_a_string(e)) return;
  Below below;
  below.root = e;
  if (assign) {
    const std::vector<an_expr_node_ptr> sides = comparison_operands(e);
    if (sides.size() != 2 || (below.wanted = named_string(sides[0])) == NULL) return;
    bp::Walker rhs(below);
    rhs.expr(sides[1]);
    if (!below.uses) return;
  } else {
    bp::Walker all(below);
    all.expr(e);
  }
  if (!below.plus) return;
  const a_source_position pos = a1::begin_of(e);
  a1::report(assign ? &pos : &e->position, "performance-inefficient-string-concatenation",
             "string concatenation results in allocation of unnecessary temporary strings; consider using "
             "'operator+=' or 'string::append()' instead");
}

struct Concatenations : bp::Visitor {
  void expr(an_expr_node_ptr e) override { concatenation(e); }
};

/* StrictMode: concatenations outside loops count too. */
static bool strict_concatenation() {
  return edg_tidy_option_bool("performance-inefficient-string-concatenation", "StrictMode", FALSE);
}

static void loop_statement(a_statement_ptr s) {
  if (strict_concatenation()) return; /* routine() sees every statement */
  if (s->kind != stmk_while && s->kind != stmk_end_test_while && s->kind != stmk_for && s->kind != stmk_range_based_for) return;
  Concatenations found;
  bp::Walker walk(found);
  walk.statement(s);
}

/* ---- readability-qualified-auto ---- */

static size_t before_blanks(size_t i) {
  while (i > 0 && isspace((unsigned char)g_text[i - 1])) --i;
  return i;
}

static bool word_before(size_t &i, const char *word) {
  const size_t end = before_blanks(i), len = strlen(word);
  if (end < len || g_text.compare(end - len, len, word) != 0 ||
      (end > len && a1::word_char(g_text[end - len - 1]))) {
    return false;
  }
  i = end - len;
  return true;
}

/* Whether `, name` follows the declarator at `at` in the same statement.
   clang-tidy looks at declarations of one name only. */
static bool declares_more(size_t at) {
  int depth = 0;
  for (size_t p = at; p < g_text.size(); ++p) {
    const char c = g_text[p];
    if (c == '(' || c == '[' || c == '{') ++depth;
    else if (c == ')' || c == ']' || c == '}') {
      if (--depth < 0) return false;
    } else if (c == '"' || c == '\'') {
      for (++p; p < g_text.size() && g_text[p] != c; ++p) {
        if (g_text[p] == '\\') ++p;
      }
    } else if (c == ';' && depth == 0) {
      return false;
    } else if (c == ',' && depth == 0) {
      size_t q = p + 1;
      while (q < g_text.size() && (isspace((unsigned char)g_text[q]) || g_text[q] == '*' || g_text[q] == '&')) ++q;
      const size_t word = q;
      while (q < g_text.size() && a1::word_char(g_text[q])) ++q;
      while (q < g_text.size() && isspace((unsigned char)g_text[q])) ++q;
      /* `, g>(1)` closes a template argument list instead. */
      if (q > word && q < g_text.size() && strchr("=({;,", g_text[q]) != NULL) return true;
    }
  }
  return false;
}

static void qualified_auto(a_variable_ptr v) {
  if (v == NULL || !v->declared_with_auto_type_specifier || v->is_parameter || v->compiler_generated) return;
  const size_t name = a1::offset_of(&v->source_corresp.decl_position);
  if (name == std::string::npos || v->type == NULL) return;
  size_t i = before_blanks(name);
  bool reference = false;
  if (i > 0 && g_text[i - 1] == '&') {
    if (i > 1 && g_text[i - 2] == '&') return;
    reference = true;
    --i;
  }
  const bool east = word_before(i, "const");
  bool starred = false; /* `auto *x`: only its pointee's const may be missing */
  if (!word_before(i, "auto")) {
    if (reference || i == 0 || g_text[i - 1] != '*') return;
    --i;
    if (!word_before(i, "auto")) return;
    starred = true;
  }
  const bool west = word_before(i, "const");
  const bool constant = west || east;
  const bool loose = !constant && !starred && word_before(i, "volatile");

  a_type_ptr t = skip_typerefs(v->type);
  a_boolean pointee_const = FALSE;
  if (t->kind != tk_pointer || t->variant.pointer.is_reference != (reference ? 1 : 0)) return;
  a_type_ptr to = t->variant.pointer.type;
  pointee_const = (f_get_type_qualifiers(to, FALSE) & TQ_CONST) != 0;
  if (tidy_type_allowed("readability-qualified-auto", to)) return;
  a_type_ptr as_said = v->type; /* past the `const` of `const auto` */
  while (as_said->kind == tk_typeref && as_said->source_corresp.name == NULL) as_said = as_said->variant.typeref.type;
  if (as_said->kind == tk_typeref &&
      !edg_tidy_option_bool("readability-qualified-auto", "IgnoreAliasing", TRUE)) {
    return;
  }
  const char *check = "readability-qualified-auto";
  std::string was, now;
  const std::string written = a1::word_at(&v->source_corresp.decl_position);
  if (starred) {
    if (west || !pointee_const || skip_typerefs(to)->kind == tk_routine) return;
    const a_boolean mine = edg_tidy_option_exact(check, "AddConstToQualified", TRUE);
    const a_boolean theirs = edg_tidy_option_exact("llvm-qualified-auto", "AddConstToQualified", FALSE);
    if (!mine && !theirs) return;
    check = tidy_split_name(check, mine, "llvm-qualified-auto", theirs);
    was = std::string("auto *") + (east ? "const " : "") + written;
    now = "const " + was;
  } else if (reference) {
    if (constant || !pointee_const) return;
    /* Only `const` to add, which llvm-qualified-auto leaves by default. */
    const a_boolean mine = edg_tidy_option_exact(check, "AddConstToQualified", TRUE);
    const a_boolean theirs = edg_tidy_option_exact("llvm-qualified-auto", "AddConstToQualified", FALSE);
    if (!mine && !theirs) return;
    check = tidy_split_name(check, mine, "llvm-qualified-auto", theirs);
    was = "auto &" + written;
    now = "const auto &" + written;
  } else {
    if (skip_typerefs(to)->kind == tk_routine) return;
    was = std::string(constant ? "const " : loose ? "volatile " : "") + "auto " + written;
    now = std::string(pointee_const ? "const " : "") + "auto *" + (constant ? "const " : loose ? "volatile " : "") +
          written;
  }
  if (declares_more(name)) return;
  a_source_position at = v->source_corresp.decl_position;
  a_line_number line = 0;
  if (!tidy_in_primary(&at, &line) || i < g_line_starts[line - 1]) return;
  at.column -= (a_column_number)(name - i);
  tidy_report(&at, check, ("'" + was + "' can be declared as '" + now + "'").c_str());
}

struct Locals : bp::Visitor {
  void init(a_variable_ptr v, a_dynamic_init_ptr) override { qualified_auto(v); }
  void stmt(a_statement_ptr s) override {
    if (s->kind == stmk_range_based_for && s->variant.range_based_for_loop.extra_info != NULL) {
      qualified_auto(s->variant.range_based_for_loop.extra_info->iterator);
    }
  }
};

static void routine(a_routine_ptr r, a_type_ptr) {
  Locals locals;
  bp::Walker walk(locals);
  walk.body(r);
  if (strict_concatenation()) {
    Concatenations found;
    bp::Walker all(found);
    all.body(r);
  }
}

static void scope_variables(a_scope_ptr s) {
  for (a_variable_ptr v = s->variables; v != NULL; v = v->next) qualified_auto(v);
}

/* ---- hicpp-signed-bitwise ---- */

/* An operand before the usual conversions, or NULL. */
static an_expr_node_ptr unconverted(an_expr_node_ptr e) {
  for (int guard = 0; e != NULL && guard < 32; ++guard) {
    an_expr_node_ptr w = bp::unfold(e);
    if (w->kind == enk_operation &&
        ((w->variant.operation.kind == eok_cast && w->compiler_generated) ||
         w->variant.operation.kind == eok_parens)) {
      w = w->variant.operation.operands;
    }
    if (w == e) break;
    e = w;
  }
  return e;
}

/* Whether a system header's macro begins at `pos`, past any `(`: clang-tidy
   says nothing about what one expands to. Taken to be an ALL_CAPS name, with
   an underscore or arguments, that the file does not define. */
/* The macros the file's own headers define: theirs are not the system's. */
static void user_defines(a_source_file_ptr f, std::unordered_set<std::string> &out) {
  for (; f != NULL; f = f->next) {
    if (f->from_system_include_dir || f->included_by_system_include || f->full_name == NULL) continue;
    std::ifstream in(f->full_name);
    std::string line;
    while (std::getline(in, line)) {
      size_t i = line.find_first_not_of(" \t");
      if (i == std::string::npos || line[i] != '#') continue;
      i = line.find_first_not_of(" \t", i + 1);
      if (i == std::string::npos || line.compare(i, 6, "define") != 0) continue;
      i = line.find_first_not_of(" \t", i + 6);
      size_t e = i;
      while (e < line.size() && a1::word_char(line[e])) ++e;
      if (i != std::string::npos) out.insert(line.substr(i, e - i));
    }
    user_defines(f->first_child_file, out);
  }
}

static bool system_macro(const a_source_position &pos, an_expr_node_ptr operand) {
  size_t at = a1::offset_of(&pos);
  if (at == std::string::npos) return false;
  while (at < g_text.size() && (g_text[at] == '(' || g_text[at] == ' ' || g_text[at] == '!')) ++at;
  size_t end = at;
  while (end < g_text.size() && a1::word_char(g_text[end])) ++end;
  const std::string name = g_text.substr(at, end - at);
  if (name.size() < 4 || (name.find('_') == std::string::npos && (end >= g_text.size() || g_text[end] != '('))) {
    return false;
  }
  for (char c : name) {
    if (!(isupper((unsigned char)c) || isdigit((unsigned char)c) || c == '_')) return false;
  }
  /* An enumerator or variable written so is no macro, wherever declared. */
  an_expr_node_ptr e = operand;
  while (e != NULL && e->kind == enk_operation) e = unconverted(e->variant.operation.operands);
  const char *written = NULL;
  if (e != NULL && e->kind == enk_constant && e->variant.constant.ptr != NULL) {
    written = e->variant.constant.ptr->source_corresp.name;
  } else if (e != NULL && e->kind == enk_variable && e->variant.variable.ptr != NULL) {
    written = e->variant.variable.ptr->source_corresp.name;
  }
  if (written != NULL && name == written) return false;
  if (g_text.find("define " + name) != std::string::npos || g_text.find(name + " =") != std::string::npos) return false;
  static std::unordered_set<std::string> ours;
  static bool read = false;
  if (!read) user_defines(il_header.primary_source_file, ours), read = true;
  return ours.count(name) == 0;
}

static bool signed_type(a_type_ptr t) {
  if (t == NULL) return false;
  t = skip_typerefs(t);
  if (t->kind != tk_integer || t->variant.integer.bool_type || t->variant.integer.enum_type) return false;
  const an_integer_kind k = t->variant.integer.int_kind;
  return k == ik_char ? targ_has_signed_chars : int_kind_is_signed[(int)k];
}

/* The operand itself, past the implicit dereference of a returned reference. */
static an_expr_node_ptr written_operand(an_expr_node_ptr e) {
  while (e != NULL && e->expr_range.start.seq == 0 && e->kind == enk_operation) {
    an_expr_node_ptr in = e->variant.operation.operands;
    /* A member named without `this->` starts at its name. */
    if (e->variant.operation.kind == eok_points_to_field && e->position.seq != 0 && in != NULL &&
        in->expr_range.start.seq == 0) {
      break;
    }
    e = a1::is_call(e) && in != NULL ? in->next : in;
  }
  return e;
}

static void signed_bitwise(an_expr_node_ptr e) {
  if (e->kind != enk_operation) return;
  bool unary = false;
  switch (e->variant.operation.kind) {
    case eok_complement: unary = true; break;
    case eok_and: case eok_or: case eok_xor: case eok_shiftl: case eok_shiftr: case eok_and_assign:
    case eok_or_assign: case eok_xor_assign: case eok_shiftl_assign: case eok_shiftr_assign: break;
    default: return;
  }
  /* A `<<` still waiting on a template argument may be a stream's. */
  if (e->type == NULL || skip_typerefs(e->type)->kind != tk_integer) return;
  for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) {
    an_expr_node_ptr w = unconverted(o);
    if (w == NULL || !signed_type(w->type)) continue;
    {
      long long v;
      an_expr_node_ptr lit = bp::unfold(w);
      if (lit->kind == enk_constant && lit->variant.constant.ptr->source_corresp.name == NULL &&
          bp::const_int(lit, &v) && v >= 0 &&
          edg_tidy_option_bool("bugprone-signed-bitwise", "IgnorePositiveIntegerLiterals", FALSE)) {
        continue;
      }
    }
    an_expr_node_ptr spelled = written_operand(w);
    if (spelled == NULL) return;
    const a_source_position at = spelled->expr_range.start.seq == 0 ? spelled->position : a1::begin_of(spelled);
    if (system_macro(at, w)) return;
    a1::report(&at, "hicpp-signed-bitwise",
               unary ? "use of a signed integer operand with a unary bitwise operator"
                     : "use of a signed integer operand with a binary bitwise operator");
    return;
  }
}

/* ---- readability-math-missing-parentheses ---- */

/* clang-tidy ranks the arithmetic and bitwise operators; shifts, comparisons
   and the logical ones are left out. */
static int precedence(an_expr_node_ptr e, const char **spelling) {
  if (e == NULL || e->kind != enk_operation) return 0;
  switch (e->variant.operation.kind) {
    case eok_multiply: *spelling = "*"; return 6;
    case eok_divide: *spelling = "/"; return 6;
    case eok_remainder: *spelling = "%"; return 6;
    case eok_add: case eok_padd: *spelling = "+"; return 5;
    case eok_subtract: case eok_psubtract: case eok_pdiff: *spelling = "-"; return 5;
    case eok_and: *spelling = "&"; return 3;
    case eok_xor: *spelling = "^"; return 2;
    case eok_or: *spelling = "|"; return 1;
    default: return 0;
  }
}

static void math_parentheses(an_expr_node_ptr e) {
  const char *mine = "", *theirs = "";
  const int outer = precedence(e, &mine);
  if (outer == 0) return;
  for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) {
    an_expr_node_ptr w = unconverted(o);
    if (w == NULL || o->is_parenthesized || w->is_parenthesized || precedence(w, &theirs) <= outer) continue;
    a1::report(&w->expr_range.start, "readability-math-missing-parentheses",
               std::string("'") + theirs + "' has higher precedence than '" + mine +
                   "'; add parentheses to explicitly specify the order of operations");
  }
}

/* ---- modernize-use-emplace ---- */

/* The temporary or call behind an argument that binds a reference. */
static an_expr_node_ptr bound_value(an_expr_node_ptr e) {
  for (int guard = 0; e != NULL && guard < 16; ++guard) {
    if (e->kind == enk_object_lifetime) {
      e = e->variant.object_lifetime.expr;
      continue;
    }
    if (e->kind != enk_operation) break;
    const an_expr_operator_kind k = e->variant.operation.kind;
    if (k != eok_reference_to && k != eok_address_of && k != eok_ref_indirect && k != eok_lvalue_adjust &&
        k != eok_class_rvalue_adjust && !(k == eok_cast && e->compiler_generated)) {
      break;
    }
    e = e->variant.operation.operands;
  }
  return e;
}

/* Whether the list `option` of modernize-use-emplace names `sc`. */
static bool emplace_lists(const a_source_correspondence *sc, const char *option, const char *def) {
  return bp::tidy_has_name(tidy_option_items("modernize-use-emplace", option, def), tidy_qualified_name(sc));
}

static bool is_tuple_type(a_type_ptr t) {
  return t != NULL && bp::is_class(bp::skip(t)) &&
         emplace_lists(&bp::skip(t)->source_corresp, "TupleTypes", "::std::pair;::std::tuple");
}

static bool made_by_make(an_expr_node_ptr e) {
  if (!a1::is_call(e)) return false;
  a_routine_ptr f = bp::callee_of(e);
  return f != NULL && !f->source_corresp.is_class_member &&
         emplace_lists(&f->source_corresp, "TupleMakeFunctions", "::std::make_pair;::std::make_tuple");
}

/* Whether `arg` is an element built only to be copied or moved into place,
   which `emplace` could build there instead. */
static bool temporary_element(an_expr_node_ptr arg, int depth) {
  an_expr_node_ptr e = bound_value(arg);
  if (e == NULL || depth > 8) return false;
  if (made_by_make(e)) return true;
  if (e->kind != enk_temp_init || e->variant.init.dynamic_init == NULL) return false;
  a_dynamic_init_ptr d = e->variant.init.dynamic_init;
  if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) {
    return temporary_element(d->variant.expression, depth + 1);
  }
  /* A constexpr constructor's result is folded. An aggregate is one too, but
     a pair or a tuple never is. */
  if (d->kind == dik_constant) {
    return is_tuple_type(e->type);
  }
  if (d->kind != dik_constructor || d->variant.constructor.ptr == NULL) return false;
  a_routine_ptr ctor = d->variant.constructor.ptr;
  a_type_ptr made = bp::owner_of(ctor);
  a_param_type_ptr param = bp::param_types(ctor);
  an_expr_node_ptr first = d->variant.constructor.args;
  if (param != NULL && made != NULL) {
    a_type_ptr to = bp::skip(param->type);
    if (bp::std_class(to, "initializer_list")) return false;
    /* A copy or move is worth it only of another temporary. */
    if (to->kind == tk_pointer && to->variant.pointer.is_reference &&
        bp::skip(to->variant.pointer.type) == bp::skip(made)) {
      return temporary_element(first, depth + 1);
    }
  }
  for (an_expr_node_ptr a = first; a != NULL; a = a->next) {
    an_expr_node_ptr v = bound_value(a);
    if (v != NULL && v->kind == enk_new_delete) return false; /* it would leak if emplace threw */
  }
  return true;
}

/* Whether `arg` spells the construction out: `{...}`, `T(...)`, `T{...}`. */
static bool written_construction(an_expr_node_ptr arg, a_type_ptr element) {
  const a_source_position at = a1::begin_of(arg);
  size_t i = a1::offset_of(&at);
  if (i == std::string::npos || g_text[i] == '{') return true;
  size_t end = i;
  while (end < g_text.size() && (a1::word_char(g_text[end]) || g_text[end] == ':')) ++end;
  const std::string word = g_text.substr(i, end - i);
  const std::string last = word.substr(word.rfind(':') + 1);
  if (last == "make_pair" || last == "make_tuple") return true;
  a_type_ptr t = bp::skip(element);
  return bp::is_class(t) && bp::name_of(&t->source_corresp) == last;
}

/* `v.emplace_back(T(...))` builds the temporary `emplace_back` would save. */
static void emplaced_temporary(a_routine_ptr f, a_type_ptr element, an_expr_node_ptr arg) {
  static const char *const kEmplacy =
      "vector::emplace_back;vector::emplace;deque::emplace;deque::emplace_front;deque::emplace_back;"
      "forward_list::emplace_after;forward_list::emplace_front;list::emplace;list::emplace_back;"
      "list::emplace_front;stack::emplace;queue::emplace;priority_queue::emplace";
  if (element == NULL || !bp::is_class(bp::skip(element))) return;
  if (!emplace_lists(&f->source_corresp, "EmplacyFunctions", kEmplacy)) return;
  an_expr_node_ptr v = bound_value(arg);
  if (v == NULL || v->kind != enk_temp_init || bp::skip(v->type) != bp::skip(element) ||
      !written_construction(v, element) || !temporary_element(arg, 0)) {
    return;
  }
  const a_source_position at = a1::begin_of(v);
  if (a1::offset_of(&at) == std::string::npos || g_text[a1::offset_of(&at)] == '{') return;
  a1::report(&at, "modernize-use-emplace",
             std::string("unnecessary temporary object created while calling ") + bp::name_of(&f->source_corresp));
}

static void use_emplace(an_expr_node_ptr e) {
  if (!a1::is_call(e)) return;
  a_routine_ptr f = bp::callee_of(e);
  if (f == NULL) return;
  a_type_ptr owner = bp::owner_of(f);
  if (owner == NULL) return;
  const std::string name = bp::name_of(&f->source_corresp);
  const a_source_correspondence *cls = &bp::skip(owner)->source_corresp;
  const bool push =
      name == "push_back" ? emplace_lists(cls, "ContainersWithPushBack", "::std::vector;::std::list;::std::deque")
      : name == "push_front"
          ? emplace_lists(cls, "ContainersWithPushFront", "::std::forward_list;::std::list;::std::deque")
          : name == "push" &&
                emplace_lists(cls, "ContainersWithPush", "::std::stack;::std::queue;::std::priority_queue");
  const std::vector<an_expr_node_ptr> args = a1::call_args(e);
  if (args.size() != 1) return;
  a_type_ptr element = bp::first_type_arg(owner);
  if (!push) {
    emplaced_temporary(f, element, args[0]);
    return;
  }
  if (element != NULL && bp::is_class(bp::skip(element)) &&
      emplace_lists(&bp::skip(element)->source_corresp, "SmartPointers",
                    "::std::shared_ptr;::std::unique_ptr;::std::auto_ptr;::std::weak_ptr")) {
    return;
  }
  if (!temporary_element(args[0], 0)) return;
  if (edg_tidy_option_bool("modernize-use-emplace", "IgnoreImplicitConstructors", FALSE) && element != NULL &&
      !written_construction(bound_value(args[0]), element)) {
    return;
  }
  const std::string to = name == "push" ? "emplace" : "emplace" + name.substr(4);
  /* The call's position is its `(`; clang-tidy points at the name. */
  a_source_position at = e->position;
  const size_t paren = a1::offset_of(&at);
  if (paren == std::string::npos) return;
  size_t i = paren;
  while (i > 0 && g_text[i - 1] == ' ') --i;
  while (i > 0 && a1::word_char(g_text[i - 1])) --i;
  at.column -= (a_column_number)(paren - i);
  a1::report(&at, "modernize-use-emplace", "use " + to + " instead of " + name);
}

static void expression(an_expr_node_ptr e) {
  use_emplace(e);
  math_parentheses(e);
  chained_comparison(e);
  signed_bitwise(e);
}

static RegisterSem reg([] {
  SemExtension e;
  e.expr = expression;
  e.statement = loop_statement;
  e.routine = routine;
  e.scope = scope_variables;
  return e;
}());

}  // namespace xp
