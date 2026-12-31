/* modern: semantic checks, included into edg_tidy_bridge.cc.

   One walk over the IL of the primary file collects its functions, variables
   and types; each check then looks at what it needs.  Rules follow the
   clang-tidy 23 sources. */

#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>

#include "../il_walk.h"

extern "C" int edgtidy_modern_typename_candidate(const char *path, int index, unsigned *line, unsigned *col,
                                                 int *needs_cxx20);

namespace tidymod {

struct Fn {
  a_routine_ptr r;
  a_type_ptr owner; /* class it is a member of, or NULL */
  a_scope_ptr body; /* NULL if not defined here */
};
struct Var {
  a_variable_ptr v;
  a_type_ptr owner;
};
struct Unit {
  std::vector<Fn> fns;          /* routines declared at namespace or class scope */
  std::vector<Var> vars;        /* namespace-scope variables and static members */
  std::vector<a_type_ptr> types; /* classes and enums at namespace scope */
  std::vector<a_type_ptr> aliases;
  std::unordered_set<const void *> seen;
};

/* ---- names and types ---------------------------------------------------- */

static std::string name_of(a_source_correspondence *sc) {
  const char *n = tidy_name(sc);
  return n != NULL ? n : "";
}

static a_namespace_ptr namespace_of(a_source_correspondence *sc) {
  a_scope_ptr p = sc->parent_scope;
  return p != NULL && p->kind == sck_namespace ? p->variant.assoc_namespace : NULL;
}

/* Directly or through inline namespaces in `std`. */
static bool in_std(a_source_correspondence *sc) {
  for (a_namespace_ptr ns = namespace_of(sc); ns != NULL;
       ns = namespace_of(&ns->source_corresp)) {
    if (namespace_of(&ns->source_corresp) == NULL) return name_of(&ns->source_corresp) == "std";
  }
  return false;
}

static bool is_class(a_type_ptr t) {
  return t != NULL && (t->kind == tk_class || t->kind == tk_struct || t->kind == tk_union);
}
static a_type_ptr bare(a_type_ptr t) { return t != NULL ? skip_typerefs(t) : NULL; }
static bool is_pointer(a_type_ptr t) {
  t = bare(t);
  return t != NULL && t->kind == tk_pointer && !t->variant.pointer.is_reference;
}
static bool is_reference(a_type_ptr t) {
  t = bare(t);
  return t != NULL && t->kind == tk_pointer && t->variant.pointer.is_reference;
}
static a_type_ptr pointee(a_type_ptr t) { return bare(t)->variant.pointer.type; }
static bool is_const(a_type_ptr t) {
  return t != NULL && (f_get_type_qualifiers(t, TRUE) & TQ_CONST) != 0;
}
/* Pointer or reference to a non-const object. */
static bool writable_indirection(a_type_ptr t) {
  return (is_pointer(t) || is_reference(t)) && !is_const(pointee(t));
}
static bool std_record(a_type_ptr t, const char *name) {
  t = bare(t);
  return is_class(t) && name_of(&t->source_corresp) == name && in_std(&t->source_corresp);
}
static bool is_std_string(a_type_ptr t) { return std_record(t, "basic_string"); }
static bool is_std_string_view(a_type_ptr t) { return std_record(t, "basic_string_view"); }

static a_type_ptr template_type_arg(a_type_ptr t, int index) {
  t = bare(t);
  if (!is_class(t)) return NULL;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  if (supp == NULL) return NULL;
  a_template_arg_ptr a = supp->template_arg_list;
  while (a != NULL && index > 0) {
    a = a->next;
    --index;
  }
  return a != NULL && a->kind == tak_type ? a->variant.type : NULL;
}

/* "char", "wchar_t", ... of a basic_string or basic_string_view. */
static std::string char_name(a_type_ptr str) {
  a_type_ptr c = bare(template_type_arg(str, 0));
  if (c == NULL || c->kind != tk_integer) return "";
  if (c->variant.integer.wchar_t_type) return "wchar_t";
  if (c->variant.integer.char8_t_type) return "char8_t";
  if (c->variant.integer.char16_t_type) return "char16_t";
  if (c->variant.integer.char32_t_type) return "char32_t";
  return "char";
}

static std::string type_text(a_type_ptr t);

static std::string qualified_name(a_source_correspondence *sc) {
  std::string n = name_of(sc);
  a_scope_ptr p = sc->parent_scope;
  while (p != NULL) {
    if (p->kind == sck_namespace && p->variant.assoc_namespace != NULL) {
      std::string o = name_of(&p->variant.assoc_namespace->source_corresp);
      if (!o.empty() && o.compare(0, 2, "__") != 0) n = o + "::" + n;
      p = p->variant.assoc_namespace->source_corresp.parent_scope;
    } else if (p->kind == sck_class_struct_union && p->variant.assoc_type != NULL) {
      n = type_text(p->variant.assoc_type) + "::" + n;
      break;
    } else {
      break;
    }
  }
  return n;
}

static std::string builtin_text(a_type_ptr t) {
  if (t->kind == tk_void) return "void";
  if (t->kind == tk_float) {
    return t->variant.float_kind == fk_float    ? "float"
           : t->variant.float_kind == fk_double ? "double"
                                                           : "long double";
  }
  if (t->kind != tk_integer) return "";
  if (t->variant.integer.bool_type) return "bool";
  if (t->variant.integer.wchar_t_type) return "wchar_t";
  if (t->variant.integer.char8_t_type) return "char8_t";
  if (t->variant.integer.char16_t_type) return "char16_t";
  if (t->variant.integer.char32_t_type) return "char32_t";
  switch (t->variant.integer.int_kind) {
    case ik_char: return "char";
    case ik_signed_char: return "signed char";
    case ik_unsigned_char: return "unsigned char";
    case ik_short: return "short";
    case ik_unsigned_short: return "unsigned short";
    case ik_int: return "int";
    case ik_unsigned_int: return "unsigned int";
    case ik_long: return "long";
    case ik_unsigned_long: return "unsigned long";
    case ik_long_long: return "long long";
    case ik_unsigned_long_long: return "unsigned long long";
    default: return "int";
  }
}

/* The type spelled as clang spells it in diagnostics (common forms). */
static std::string type_text(a_type_ptr t) {
  if (t == NULL) return "";
  std::string cv = is_const(t) ? "const " : "";
  a_type_ptr b = skip_typerefs(t);
  if (b->kind == tk_pointer) {
    std::string in = type_text(b->variant.pointer.type);
    std::string mark = b->variant.pointer.is_reference ? "&" : "*";
    if (b->variant.pointer.is_rvalue_reference) mark = "&&";
    if (in.empty() || (in.back() != '*' && in.back() != '&')) in += " ";
    in += mark;
    if (!cv.empty()) in += "const";
    return in;
  }
  if (b->kind == tk_integer && b->variant.integer.enum_type) {
    return cv + qualified_name(&b->source_corresp);
  }
  if (!is_class(b)) return cv + builtin_text(b);
  std::string n = qualified_name(&b->source_corresp);
  a_class_type_supplement_ptr supp = class_type_supp(b);
  if (supp == NULL || supp->template_arg_list == NULL || n.find('<') != std::string::npos) {
    return cv + n;
  }
  std::string args;
  int index = 0;
  for (a_template_arg_ptr a = supp->template_arg_list; a != NULL; a = a->next, ++index) {
    std::string one;
    if (a->kind == tak_type && a->variant.type != NULL) {
      a_type_ptr at = bare(a->variant.type);
      /* A standard container's defaulted arguments are not spelled. */
      if (index > 0 && is_class(at) && in_std(&at->source_corresp) && in_std(&b->source_corresp)) {
        const std::string an = name_of(&at->source_corresp);
        if (an == "allocator" || an == "char_traits" || an == "less" || an == "hash" ||
            an == "equal_to") {
          continue;
        }
      }
      one = type_text(a->variant.type);
    } else {
      continue;
    }
    if (!args.empty()) args += ", ";
    args += one;
  }
  return cv + n + "<" + args + ">";
}

/* ---- positions ---------------------------------------------------------- */

static bool here(a_source_position *pos) {
  a_line_number l = 0;
  return tidy_in_primary(pos, &l);
}

/* The primary file, for the few rules that are about how code is spelled. */
static const std::string &source_text() {
  static std::string text;
  static std::vector<size_t> lines;
  static bool loaded = false;
  if (!loaded) {
    loaded = true;
    const char *path = tidy_target_path();
    FILE *f = path != NULL ? fopen(path, "rb") : NULL;
    if (f != NULL) {
      char buf[65536];
      size_t n;
      while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
      fclose(f);
    }
  }
  return text;
}

static size_t offset_of(a_source_position *pos) {
  static std::vector<size_t> starts;
  a_line_number line = 0;
  if (!tidy_in_primary(pos, &line) || line == 0) return std::string::npos;
  const std::string &t = source_text();
  if (starts.empty()) {
    starts.push_back(0);
    for (size_t i = 0; i < t.size(); ++i) {
      if (t[i] == '\n') starts.push_back(i + 1);
    }
  }
  if (line > starts.size()) return std::string::npos;
  const size_t at = starts[line - 1] + g_columns.byte_col((uint32_t)line, (uint32_t)pos->column) - 1;
  return at < t.size() ? at : std::string::npos;
}

static bool word_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

static bool spelled_at(size_t at, const char *word) {
  const std::string &t = source_text();
  const size_t n = strlen(word);
  return at != std::string::npos && t.compare(at, n, word) == 0 &&
         (at + n >= t.size() || !word_char(t[at + n]));
}

/* ---- walking code ------------------------------------------------------- */

using ExprFn = std::function<void(an_expr_node_ptr)>;
using StmtFn = std::function<void(a_statement_ptr)>;
using InitFn = std::function<void(a_dynamic_init_ptr)>;

struct Visit {
  ExprFn expr;
  StmtFn stmt;
  InitFn init;
  std::function<void(a_variable_ptr)> local; /* each local variable declared */
  std::function<void(a_type_ptr)> type;       /* each type declared in a body */
  std::function<void(a_lambda_ptr)> lambda;
  bool into_lambdas = true;
  std::unordered_set<const void *> seen;
};

static std::unordered_map<const a_field *, a_variable_ptr> g_captures;

static void walk_stmt(a_statement_ptr s, Visit &v);

static void walk_cb_expr(an_expr_node_ptr e, an_expr_or_stmt_traversal_block_ptr tb);
static void walk_cb_stmt(a_statement_ptr s, an_expr_or_stmt_traversal_block_ptr tb);
static void walk_cb_init(a_dynamic_init_ptr d, an_expr_or_stmt_traversal_block_ptr tb);

static Visit *g_visit = NULL;

static void init_block(an_expr_or_stmt_traversal_block &tb) {
  clear_expr_or_stmt_traversal_block(&tb);
  tb.process_expr = walk_cb_expr;
  tb.process_statement = walk_cb_stmt;
  tb.process_dynamic_init = walk_cb_init;
}

static void walk_local(a_variable_ptr lv) {
  Visit &v = *g_visit;
  if (lv == NULL || lv->is_parameter || !v.seen.insert(lv).second) return;
  if (v.local) v.local(lv);
  if (lv->init_kind == initk_dynamic && lv->initializer.dynamic != NULL) {
    an_expr_or_stmt_traversal_block tb;
    init_block(tb);
    traverse_dynamic_init(lv->initializer.dynamic, &tb);
  }
}

static void walk_body(a_routine_ptr r, Visit &v);
static void walk_lambda(a_lambda_ptr lm, Visit &v);

static void walk_cb_expr(an_expr_node_ptr e, an_expr_or_stmt_traversal_block_ptr tb) {
  Visit &v = *g_visit;
  if (v.expr) v.expr(e);
  if (e->kind == enk_condition && e->variant.condition != NULL &&
      e->variant.condition->initialization != NULL) {
    walk_stmt(e->variant.condition->initialization, v);
  }
  if (e->kind == enk_lambda && e->variant.init.source.lambda != NULL) {
    walk_lambda(e->variant.init.source.lambda, v);
  }
}

static void walk_cb_stmt(a_statement_ptr s, an_expr_or_stmt_traversal_block_ptr tb) {
  Visit &v = *g_visit;
  if (v.stmt) v.stmt(s);
  if (s->kind == stmk_decl) {
    for (an_il_entity_list_entry_ptr e = s->variant.decl.entities; e != NULL; e = e->next) {
      if (e->entity.kind == iek_type && v.type) v.type((a_type_ptr)e->entity.ptr);
      if (e->entity.kind == iek_variable) walk_local((a_variable_ptr)e->entity.ptr);
    }
  }
}

static void walk_lambda(a_lambda_ptr lm, Visit &v) {
  if (v.lambda) v.lambda(lm);
  if (v.into_lambdas && lm->lambda_routine != NULL && v.seen.insert(lm).second) {
    walk_body(lm->lambda_routine, v);
  }
}

static void walk_cb_init(a_dynamic_init_ptr d, an_expr_or_stmt_traversal_block_ptr tb) {
  Visit &v = *g_visit;
  if (v.init) v.init(d);
  if (d->kind == dik_lambda && d->variant.constant.lambda != NULL) {
    walk_lambda(d->variant.constant.lambda, v);
  }
}

static void walk_stmt(a_statement_ptr s, Visit &v) {
  if (s == NULL) return;
  Visit *const outer = g_visit;
  g_visit = &v;
  an_expr_or_stmt_traversal_block tb;
  init_block(tb);
  traverse_statement(s, &tb);
  g_visit = outer;
}

/* The body of `r`, its constructor initializers, and lambdas inside. */
static void walk_body(a_routine_ptr r, Visit &v) {
  if (r->function_def_number == NULL_function_def_number) return;
  a_scope_ptr scope = scope_for_routine_or_null(r);
  if (scope == NULL) return;
  Visit *const outer = g_visit;
  g_visit = &v;
  for (a_constructor_init_ptr ci = scope->variant.routine.constructor_inits; ci != NULL;
       ci = ci->next) {
    if (ci->initializer != NULL) {
      an_expr_or_stmt_traversal_block tb;
      init_block(tb);
      traverse_dynamic_init(ci->initializer, &tb);
    }
  }
  walk_stmt(scope->assoc_block, v);
  g_visit = outer;
}

/* ---- expressions -------------------------------------------------------- */

static bool is_operation(an_expr_node_ptr e, an_expr_operator_kind k) {
  return e != NULL && e->kind == enk_operation && e->variant.operation.kind == k;
}
static an_expr_node_ptr operand(an_expr_node_ptr e, int i) {
  an_expr_node_ptr o = e->variant.operation.operands;
  while (o != NULL && i-- > 0) o = o->next;
  return o;
}

/* Behind parentheses, conversions and the reference plumbing: clang's
   IgnoreParenCasts. */
static an_expr_node_ptr strip(an_expr_node_ptr e) {
  while (e != NULL) {
    if (e->kind == enk_object_lifetime) {
      e = e->variant.object_lifetime.expr;
      continue;
    }
    if (e->kind != enk_operation) break;
    const an_expr_operator_kind k = e->variant.operation.kind;
    if (k == eok_parens || k == eok_cast || k == eok_lvalue_cast || k == eok_ref_cast ||
        k == eok_reference_to || k == eok_ref_indirect || k == eok_array_to_pointer ||
        k == eok_bool_cast || k == eok_base_class_cast || k == eok_lvalue_adjust ||
        k == eok_class_rvalue_adjust || k == eok_lvalue) {
      e = e->variant.operation.operands;
      continue;
    }
    break;
  }
  return e;
}

/* The variable an operand names, seeing through lambda captures. */
static a_variable_ptr variable_of(an_expr_node_ptr e) {
  e = strip(e);
  if (e == NULL) return NULL;
  if (e->kind == enk_variable) return e->variant.variable.ptr;
  if (is_operation(e, eok_points_to_field) || is_operation(e, eok_dot_field)) {
    an_expr_node_ptr f = operand(e, 1);
    if (f != NULL && f->kind == enk_field) {
      auto it = g_captures.find(f->variant.field.ptr);
      if (it != g_captures.end()) return it->second;
    }
  }
  return NULL;
}

static bool integer_literal(an_expr_node_ptr e, long long want) {
  e = strip(e);
  if (e == NULL || e->kind != enk_constant) return false;
  a_constant_ptr c = e->variant.constant.ptr;
  if (c == NULL || c->kind != ck_integer || c->type == NULL) return false;
  a_type_ptr t = bare(c->type);
  if (t->kind != tk_integer) return false;
  a_boolean err = FALSE;
  a_host_large_integer v = 0;
  conv_integer_value_to_host_large_integer(&c->variant.integer_value,
                                           int_kind_is_signed[(int)t->variant.integer.int_kind], &v,
                                           &err);
  return !err && v == want;
}
static bool integer_value(an_expr_node_ptr e, long long *out) {
  e = strip(e);
  if (e == NULL || e->kind != enk_constant) return false;
  a_constant_ptr c = e->variant.constant.ptr;
  if (c == NULL || c->kind != ck_integer || c->type == NULL) return false;
  a_type_ptr t = bare(c->type);
  if (t->kind != tk_integer) return false;
  a_boolean err = FALSE;
  a_host_large_integer v = 0;
  conv_integer_value_to_host_large_integer(&c->variant.integer_value,
                                           int_kind_is_signed[(int)t->variant.integer.int_kind], &v,
                                           &err);
  *out = v;
  return !err;
}

struct Call {
  a_routine_ptr callee = NULL;
  a_type_ptr fn_type = NULL;
  an_expr_node_ptr function = NULL; /* the operand naming what is called */
  an_expr_node_ptr object = NULL;   /* of a member function call */
  std::vector<an_expr_node_ptr> args;
};

static bool as_call(an_expr_node_ptr e, Call &c) {
  if (e == NULL || e->kind != enk_operation) return false;
  const an_expr_operator_kind k = e->variant.operation.kind;
  if (k != eok_call && k != eok_dot_member_call && k != eok_points_to_member_call &&
      k != eok_dot_pm_call && k != eok_points_to_pm_call) {
    return false;
  }
  an_expr_node_ptr o = e->variant.operation.operands;
  if (o == NULL) return false;
  c.function = o;
  o = o->next;
  if (k != eok_call && o != NULL) {
    c.object = o;
    o = o->next;
  }
  for (; o != NULL; o = o->next) c.args.push_back(o);
  an_expr_node_ptr f = strip(c.function);
  if (is_operation(f, eok_address_of)) f = strip(operand(f, 0));
  if (f != NULL && f->kind == enk_routine) c.callee = f->variant.routine.ptr;
  a_type_ptr t = c.callee != NULL ? bare(c.callee->type) : bare(c.function->type);
  while (t != NULL && t->kind == tk_pointer) t = bare(t->variant.pointer.type);
  if (t != NULL && t->kind == tk_routine) c.fn_type = t;
  return true;
}

static std::vector<a_type_ptr> param_types(a_type_ptr fn_type) {
  std::vector<a_type_ptr> out;
  if (fn_type == NULL || fn_type->variant.routine.extra_info == NULL) return out;
  for (a_param_type_ptr p = fn_type->variant.routine.extra_info->param_type_list; p != NULL;
       p = p->next) {
    out.push_back(p->type);
  }
  return out;
}

static bool is_assignment(an_expr_operator_kind k) {
  return k == eok_assign || k == eok_add_assign || k == eok_subtract_assign ||
         k == eok_multiply_assign || k == eok_divide_assign || k == eok_remainder_assign ||
         k == eok_shiftl_assign || k == eok_shiftr_assign || k == eok_and_assign ||
         k == eok_or_assign || k == eok_xor_assign || k == eok_padd_assign ||
         k == eok_psubtract_assign || k == eok_bassign;
}
static bool is_incdec(an_expr_operator_kind k) {
  return k == eok_post_incr || k == eok_post_decr || k == eok_pre_incr || k == eok_pre_decr;
}

/* ---- collecting --------------------------------------------------------- */

static void collect_scope(a_scope_ptr scope, a_type_ptr owner, Unit &u);

static void collect_type(a_type_ptr t, Unit &u) {
  if (t != NULL && t->kind == tk_typeref && u.seen.insert(t).second) u.aliases.push_back(t);
  if (t == NULL || t->kind == tk_typeref || !u.seen.insert(t).second) return;
  const bool is_enum = t->kind == tk_integer && t->variant.integer.enum_type;
  if (!is_enum && !is_class(t)) return;
  if (is_class(t) && t->variant.class_struct_union.is_template_class &&
      !t->variant.class_struct_union.is_prototype_instantiation &&
      !t->variant.class_struct_union.is_specialized) {
    return;
  }
  u.types.push_back(t);
  if (is_enum) return;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  if (supp != NULL && supp->assoc_scope != NULL) collect_scope(supp->assoc_scope, t, u);
}

static void collect_scope(a_scope_ptr scope, a_type_ptr owner, Unit &u) {
  for (a_variable_ptr v = scope->variables; v != NULL; v = v->next) {
    if (!v->is_template_variable || v->is_prototype_instantiation || v->is_specialized) {
      if (u.seen.insert(v).second && here(&v->source_corresp.decl_position)) {
        u.vars.push_back({v, owner});
      }
    }
  }
  for (a_routine_ptr r = scope->routines; r != NULL; r = r->next) {
    if (r->compiler_generated || !u.seen.insert(r).second) continue;
    if (r->is_template_function && !r->is_specialized && !r->is_prototype_instantiation) continue;
    if (!here(&r->source_corresp.decl_position)) continue;
    a_scope_ptr body = r->function_def_number != NULL_function_def_number && r->defined &&
                               !r->is_defaulted && !r->is_deleted
                           ? scope_for_routine_or_null(r)
                           : NULL;
    u.fns.push_back({r, owner, body});
  }
  for (a_type_ptr t = scope->types; t != NULL; t = t->next) collect_type(t, u);
  for (a_namespace_ptr ns = scope->namespaces; ns != NULL; ns = ns->next) {
    if (ns->is_namespace_alias || ns->variant.assoc_scope == NULL) continue;
    const std::string n = name_of(&ns->source_corresp);
    if (scope->kind == sck_file && (n == "std" || n == "__gnu_cxx")) continue;
    collect_scope(ns->variant.assoc_scope, NULL, u);
  }
}

/* ---- misc-use-internal-linkage ------------------------------------------ */

struct Decls {
  a_source_position first = {};
  bool outside = false;        /* declared in a header too */
  bool written_extern = false; /* or spelled `extern` somewhere */
};

/* Whether the declaration that names `pos` is written with `word`. */
static bool declaration_says(a_source_position *pos, const char *word) {
  size_t at = offset_of(pos);
  if (at == std::string::npos) return false;
  const std::string &t = source_text();
  size_t s = at;
  while (s > 0 && t[s - 1] != ';' && t[s - 1] != '{' && t[s - 1] != '}') --s;
  const size_t n = strlen(word);
  for (size_t p = s; p + n <= at; ++p) {
    if (t.compare(p, n, word) == 0 && (p == 0 || !word_char(t[p - 1])) && !word_char(t[p + n])) return true;
  }
  return false;
}

static void note_decls(a_source_sequence_entry_ptr e,
                       std::unordered_map<const void *, Decls> &out) {
  for (; e != NULL; e = e->next) {
    a_tagged_pointer ent = e->entity;
    a_source_position pos;
    const void *what = NULL;
    if (ent.kind == iek_src_seq_secondary_decl) {
      a_src_seq_secondary_decl_ptr sec = (a_src_seq_secondary_decl_ptr)ent.ptr;
      what = sec->entity.ptr;
      pos = sec->decl_position;
    } else if (ent.kind == iek_routine) {
      what = ent.ptr;
      pos = ((a_routine_ptr)ent.ptr)->source_corresp.decl_position;
    } else if (ent.kind == iek_variable) {
      what = ent.ptr;
      pos = ((a_variable_ptr)ent.ptr)->source_corresp.decl_position;
    } else if (ent.kind == iek_type) {
      what = ent.ptr;
      pos = ((a_type_ptr)ent.ptr)->source_corresp.decl_position;
    } else {
      continue;
    }
    if (what == NULL || pos.seq == 0) continue;
    Decls &d = out[what];
    if (d.first.seq == 0) d.first = pos;
    if (!here(&pos)) d.outside = true;
    else if (declaration_says(&pos, "extern")) d.written_extern = true;
  }
}

static bool linkage_candidate(a_source_correspondence *sc) {
  if (sc->is_class_member || sc->is_local_to_function) return false;
  if (sc->name_linkage == nlk_external && sc->parent_scope != NULL) {
    /* extern "C" is external linkage with a C name. */
  }
  for (a_namespace_ptr ns = namespace_of(sc); ns != NULL;
       ns = namespace_of(&ns->source_corresp)) {
    if (name_of(&ns->source_corresp).empty()) return false; /* already internal */
  }
  return true;
}

static bool declared_extern_c(a_source_position *pos) {
  /* the bodies of the `extern "C" { ... }` blocks, found once */
  static std::vector<std::pair<size_t, size_t>> blocks;
  static bool scanned = false;
  const std::string &t = source_text();
  if (!scanned) {
    scanned = true;
    /* The same words in a comment or a literal open no block. */
    for (size_t p = 0; p < t.size(); ++p) {
      if (t.compare(p, 2, "//") == 0) {
        p = std::min(t.find('\n', p), t.size());
        continue;
      }
      if (t.compare(p, 2, "/*") == 0) {
        p = std::min(t.find("*/", p + 2), t.size()) + 1;
        continue;
      }
      if (t[p] == 'R' && p + 1 < t.size() && t[p + 1] == '"') {
        const size_t open = t.find('(', p + 2);
        if (open == std::string::npos) break;
        p = std::min(t.find(")" + t.substr(p + 2, open - p - 2) + "\"", open), t.size());
        continue;
      }
      if (t[p] == '"' || (t[p] == '\'' && (p == 0 || !word_char(t[p - 1])))) {
        const char quote = t[p];
        for (++p; p < t.size() && t[p] != quote && t[p] != '\n'; ++p) {
          if (t[p] == '\\') ++p;
        }
        continue;
      }
      if (t.compare(p, 10, "extern \"C\"") != 0) continue;
      size_t q = p + 10;
      while (q < t.size() && isspace((unsigned char)t[q])) ++q;
      if (q >= t.size() || t[q] != '{') continue;
      int depth = 0;
      size_t i = q;
      for (; i < t.size(); ++i) {
        if (t[i] == '{') ++depth;
        else if (t[i] == '}' && --depth == 0) break;
      }
      blocks.push_back({q, i});
    }
  }
  const size_t at = offset_of(pos);
  if (at == std::string::npos) return false;
  for (const auto &b : blocks) {
    if (at > b.first && at < b.second) return true;
  }
  return false;
}

static void use_internal_linkage(Unit &u) {
  std::unordered_map<const void *, Decls> decls;
  note_decls(il_header.primary_scope->source_sequence_list, decls);
  const std::string tail = C_mode() ? " can be made static to enforce internal linkage"
                                    : " can be made static or moved into an anonymous namespace to enforce "
                                      "internal linkage";
  auto analyze = [](const char *what) {
    return edg_tidy_option_bool("misc-use-internal-linkage", what, TRUE);
  };
  for (const Fn &f : u.fns) {
    if (!analyze("AnalyzeFunctions")) break;
    a_routine_ptr r = f.r;
    a_source_correspondence *sc = &r->source_corresp;
    if (f.owner != NULL || f.body == NULL || !linkage_candidate(sc)) continue;
    const std::string n = name_of(sc);
    if (n == "main" || r->storage_class == sc_static || r->is_consteval) continue;
    if (r->is_specialized || r->declared_only_as_friend || r->defined_in_friend_decl) continue;
    if (r->special_kind == sfk_operator &&
        (r->variant.opname_kind == onk_new || r->variant.opname_kind == onk_array_new ||
         r->variant.opname_kind == onk_delete || r->variant.opname_kind == onk_array_delete)) {
      continue;
    }
    const Decls &d = decls[r];
    if (d.outside || d.written_extern || declaration_says(&sc->decl_position, "extern") ||
        declared_extern_c(&sc->decl_position)) {
      continue;
    }
    std::string shown = n;
    if (r->special_kind == sfk_operator) shown = "operator" + n;
    a_source_position at = d.first.seq != 0 ? d.first : sc->decl_position;
    tidy_report(&at, "misc-use-internal-linkage", ("function '" + shown + "'" + tail).c_str());
  }
  for (const Var &vv : u.vars) {
    if (!analyze("AnalyzeVariables")) break;
    a_variable_ptr v = vv.v;
    a_source_correspondence *sc = &v->source_corresp;
    if (vv.owner != NULL || !linkage_candidate(sc) || v->compiler_generated) continue;
    if (v->storage_class == sc_static || v->storage_class == sc_extern || v->is_specialized) continue;
    if (v->is_struct_binding || declaration_says(&sc->decl_position, "thread_local") ||
        declaration_says(&sc->decl_position, "__thread") || declaration_says(&sc->decl_position, "_Thread_local")) {
      continue;
    }
    if (is_const(v->type) || v->is_constexpr) continue;
    const std::string n = name_of(sc);
    if (n.empty()) continue;
    const Decls &d = decls[v];
    if (d.outside || d.written_extern || declaration_says(&sc->decl_position, "extern") ||
        declared_extern_c(&sc->decl_position)) {
      continue;
    }
    tidy_report(&sc->decl_position, "misc-use-internal-linkage", ("variable '" + n + "'" + tail).c_str());
  }
  if (C_mode() || !analyze("AnalyzeTypes")) return;
  for (a_type_ptr t : u.types) {
    a_source_correspondence *sc = &t->source_corresp;
    if (!linkage_candidate(sc) || !here(&sc->decl_position)) continue;
    const std::string n = name_of(sc);
    if (n.empty() || sc->name == NULL || n[0] == '<') continue;
    const char *kind = "enum";
    if (is_class(t)) {
      if (t->variant.class_struct_union.is_specialized ||
          (t->variant.class_struct_union.is_nonreal_class && !t->variant.class_struct_union.is_prototype_instantiation)) {
        continue; /* template parameters are classes too */
      }
      a_class_type_supplement_ptr supp = class_type_supp(t);
      if (supp == NULL || supp->assoc_scope == NULL) continue; /* never defined */
      kind = t->kind == tk_class ? "class" : t->kind == tk_union ? "union" : "struct";
    }
    if (decls[t].outside) continue;
    /* only a tag whose definition is its first declaration */
    if (decls[t].first.seq != 0 &&
        (decls[t].first.seq != sc->decl_position.seq || decls[t].first.column != sc->decl_position.column)) {
      continue;
    }
    a_source_position at = decls[t].first.seq != 0 ? decls[t].first : sc->decl_position;
    size_t off = offset_of(&at);
    /* a tag named by its typedef is reported at its keyword */
    if (off != std::string::npos && !spelled_at(off, n.c_str())) {
      const std::string &text = source_text();
      size_t k = text.rfind(kind, off);
      if (k != std::string::npos && at.column > (int)(off - k)) at.column = (a_column_number)(at.column - (off - k));
    }
    tidy_report(&at, "misc-use-internal-linkage",
                (std::string(kind) + " '" + n +
                 "' can be moved into an anonymous namespace to enforce internal linkage")
                    .c_str());
  }
}

/* ---- readability-non-const-parameter ------------------------------------ */

struct ParamUse {
  bool referenced = false;
  bool can_be_const = true;
};
using Params = std::unordered_map<a_variable_ptr, ParamUse>;

static void cannot_be_const(an_expr_node_ptr e, bool cannot, Params &ps) {
  while (e != NULL && e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
  if (e == NULL) return;
  e = strip(e);
  if (e == NULL) return;
  if (cannot) {
    auto captured = ps.find(variable_of(e));
    if (captured != ps.end()) {
      captured->second.can_be_const = false;
      return;
    }
  }
  if (e->kind == enk_temp_init) {
    a_dynamic_init_ptr d = e->variant.init.dynamic_init;
    if (d != NULL && d->kind == dik_constructor) {
      for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) {
        cannot_be_const(a, cannot, ps);
      }
    } else if (d != NULL && d->kind == dik_expression) {
      cannot_be_const(d->variant.expression, cannot, ps);
    }
    return;
  }
  if (e->kind == enk_operation) {
    const an_expr_operator_kind k = e->variant.operation.kind;
    if (k == eok_add || k == eok_subtract || k == eok_padd || k == eok_psubtract || k == eok_pdiff) {
      cannot_be_const(operand(e, 0), cannot, ps);
      cannot_be_const(operand(e, 1), cannot, ps);
    } else if (is_assignment(k)) {
      cannot_be_const(operand(e, 0), false, ps);
      a_type_ptr lt = operand(e, 0)->type;
      if (is_pointer(lt) && !is_const(pointee(lt))) cannot_be_const(operand(e, 1), true, ps);
    } else if (k == eok_question) {
      cannot_be_const(operand(e, 1), cannot, ps);
      cannot_be_const(operand(e, 2), cannot, ps);
    } else if (is_incdec(k)) {
      an_expr_node_ptr sub = strip(operand(e, 0));
      if (is_operation(sub, eok_indirect)) cannot_be_const(operand(sub, 0), true, ps);
      cannot_be_const(operand(e, 0), cannot, ps);
    } else if (k == eok_indirect) {
      if (!cannot) cannot_be_const(operand(e, 0), true, ps);
    } else if (k == eok_subscript) {
      an_expr_node_ptr a = operand(e, 0), b = operand(e, 1);
      cannot_be_const(is_pointer(b->type) ? b : a, true, ps);
    } else if (k == eok_address_of || k == eok_negate || k == eok_not || k == eok_complement ||
               k == eok_unary_plus) {
      cannot_be_const(operand(e, 0), cannot, ps);
    }
    return;
  }
  if (cannot) {
    auto it = ps.find(variable_of(e));
    if (it != ps.end()) it->second.can_be_const = false;
  }
}

/* An argument or a returned value: a conversion the source does not spell to
   pointer-to-const settles it. */
static void mark_value(an_expr_node_ptr e, Params &ps) {
  if (e == NULL) return;
  if (is_operation(e, eok_cast) && tidy_as_written(e) != e && is_pointer(e->type) &&
      is_const(pointee(e->type))) {
    return;
  }
  cannot_be_const(e, true, ps);
}

static void mark_call_args(const std::vector<an_expr_node_ptr> &args, a_type_ptr fn_type, Params &ps) {
  const std::vector<a_type_ptr> types = param_types(fn_type);
  for (size_t i = 0; i < args.size(); ++i) {
    cannot_be_const(args[i], true, ps);
    if (i < types.size() && is_reference(types[i]) && !is_const(types[i]) &&
        !is_const(pointee(types[i]))) {
      cannot_be_const(args[i], false, ps);
      /* a reference bound to the parameter itself */
      auto it = ps.find(variable_of(args[i]));
      if (it != ps.end()) it->second.can_be_const = false;
    }
  }
}

static void mark_initializer(a_type_ptr t, a_dynamic_init_ptr d, Params &ps) {
  if (d == NULL || t == NULL) return;
  an_expr_node_ptr e = d->kind == dik_expression || d->kind == dik_class_result_via_ctor
                           ? d->variant.expression
                           : NULL;
  if (e == NULL) return;
  a_type_ptr b = bare(t);
  if (is_reference(t)) {
    if (!is_const(pointee(t))) cannot_be_const(e, false, ps);
  } else if (is_pointer(t)) {
    if (!is_const(pointee(t))) mark_value(e, ps);
  } else if (b->kind == tk_array || is_class(b)) {
    cannot_be_const(e, true, ps);
  } else if (b->kind == tk_template_param) {
    an_expr_node_ptr in = strip(e);
    cannot_be_const(is_operation(in, eok_indirect) ? operand(in, 0) : in, true, ps);
  }
}

using Overloads = std::map<std::pair<const void *, std::string>, std::vector<const Fn *>>;

static bool conflicts_with_overload(Overloads &by_name, const Fn &f, size_t index) {
  const std::vector<a_type_ptr> mine = param_types(bare(f.r->type));
  for (const Fn *entry : by_name[{f.r->source_corresp.parent_scope, name_of(&f.r->source_corresp)}]) {
    const Fn &o = *entry;
    if (o.r == f.r || o.owner != f.owner) continue;
    const std::vector<a_type_ptr> other = param_types(bare(o.r->type));
    if (other.size() != mine.size() || index >= other.size()) continue;
    bool same = true;
    for (size_t i = 0; i < mine.size() && same; ++i) {
      if (i == index) {
        same = is_pointer(other[i]) && is_const(pointee(other[i])) &&
               bare(pointee(other[i])) == bare(pointee(mine[i]));
      } else {
        same = identical_types(mine[i], other[i]);
      }
    }
    if (same) return true;
  }
  return false;
}

static void eligible_params(a_scope_ptr body, std::vector<a_variable_ptr> &out) {
  for (a_variable_ptr p = body->variant.routine.parameters; p != NULL; p = p->next) {
    if (p->is_this_parameter || p->compiler_generated || !is_pointer(p->type)) continue;
    a_type_ptr to = bare(pointee(p->type));
    if (is_const(pointee(p->type)) || (to->kind != tk_integer && to->kind != tk_float)) continue;
    if (to->kind == tk_integer && to->variant.integer.enum_type) continue;
    out.push_back(p);
  }
}

static void non_const_parameter(Unit &u) {
  Overloads by_name;
  for (const Fn &f : u.fns) by_name[{f.r->source_corresp.parent_scope, name_of(&f.r->source_corresp)}].push_back(&f);
  for (const Fn &f : u.fns) {
    if (f.body == NULL) continue;
    std::vector<std::pair<a_variable_ptr, size_t>> order;
    Params ps;
    Visit v;
    auto add_params = [&](a_routine_ptr r, a_scope_ptr body) {
      if (r->is_virtual || r->overrides_base_member) return;
      std::vector<a_variable_ptr> found;
      eligible_params(body, found);
      for (a_variable_ptr p : found) {
        size_t index = 0;
        for (a_variable_ptr q = body->variant.routine.parameters; q != NULL && q != p; q = q->next) {
          if (!q->is_this_parameter) ++index;
        }
        ps[p];
        order.push_back({p, index});
      }
    };
    add_params(f.r, f.body);
    v.lambda = [&](a_lambda_ptr lm) {
      a_routine_ptr r = lm->lambda_routine;
      if (r == NULL || r->function_def_number == NULL_function_def_number) return;
      a_scope_ptr s = scope_for_routine_or_null(r);
      if (s != NULL) add_params(r, s);
      /* a captured pointer is referenced; a by-reference one may be written */
      for (a_lambda_capture_ptr c = lm->capture_list; c != NULL; c = c->next) {
        if (c->is_init_capture) {
          a_dynamic_init_ptr d = c->captured.initializer;
          if (d != NULL && c->closure_field != NULL) mark_initializer(c->closure_field->type, d, ps);
          continue;
        }
        auto it = ps.find(c->captured.variable);
        if (it != ps.end()) it->second.referenced = true;
      }
    };
    v.expr = [&](an_expr_node_ptr e) {
      if (e->kind == enk_variable || e->kind == enk_operation) {
        auto it = ps.find(e->kind == enk_variable ? e->variant.variable.ptr : NULL);
        if (it != ps.end()) it->second.referenced = true;
      }
      Call c;
      if (as_call(e, c)) {
        mark_call_args(c.args, c.fn_type, ps);
      } else if (e->kind == enk_operation) {
        const an_expr_operator_kind k = e->variant.operation.kind;
        if (is_assignment(k) || is_incdec(k)) cannot_be_const(e, is_incdec(k), ps);
      }
    };
    v.stmt = [&](a_statement_ptr s) {
      if (s->kind == stmk_return) {
        if (s->expr != NULL) mark_value(s->expr, ps);
        a_dynamic_init_ptr d = s->variant.return_dynamic_init;
        if (d != NULL && d->kind == dik_expression) mark_value(d->variant.expression, ps);
      }
    };
    v.init = [&](a_dynamic_init_ptr d) {
      if (d->kind == dik_constructor && d->variant.constructor.ptr != NULL) {
        std::vector<an_expr_node_ptr> args;
        for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) args.push_back(a);
        mark_call_args(args, bare(d->variant.constructor.ptr->type), ps);
      }
    };
    v.local = [&](a_variable_ptr lv) {
      if (lv->init_kind == initk_dynamic) mark_initializer(lv->type, lv->initializer.dynamic, ps);
    };
    walk_body(f.r, v);
    for (a_constructor_init_ptr ci = f.body->variant.routine.constructor_inits; ci != NULL;
         ci = ci->next) {
      a_dynamic_init_ptr d = ci->initializer;
      if (d != NULL && d->kind == dik_expression) mark_value(d->variant.expression, ps);
    }
    for (const auto &entry : order) {
      a_variable_ptr p = entry.first;
      const size_t index = entry.second;
      const ParamUse &use = ps[p];
      if (!use.referenced || !use.can_be_const) continue;
      if (conflicts_with_overload(by_name, f, index)) continue;
      const std::string msg =
          "pointer parameter '" + name_of(&p->source_corresp) + "' can be pointer to const";
      tidy_report(&p->source_corresp.decl_position, "readability-non-const-parameter", msg.c_str());
    }
  }
}

/* ---- readability-use-anyofallof ----------------------------------------- */

/* The variable at the bottom of an access path that does not go through a
   pointer. */
static a_variable_ptr root_variable(an_expr_node_ptr e) {
  for (;;) {
    e = strip(e);
    if (e == NULL) return NULL;
    if (a_variable_ptr v = variable_of(e)) return v;
    if (is_operation(e, eok_dot_field) || is_operation(e, eok_subscript)) {
      e = operand(e, 0);
      continue;
    }
    return NULL;
  }
}

/* The variables the code may change. */
static void mutated_in(a_statement_ptr body, std::unordered_set<a_variable_ptr> &out) {
  Visit v;
  auto note = [&](an_expr_node_ptr e) {
    if (a_variable_ptr lv = root_variable(e)) out.insert(lv);
  };
  auto note_args = [&](const std::vector<an_expr_node_ptr> &args, a_type_ptr fn_type) {
    const std::vector<a_type_ptr> types = param_types(fn_type);
    for (size_t i = 0; i < args.size() && i < types.size(); ++i) {
      if (writable_indirection(types[i])) note(args[i]);
    }
  };
  v.expr = [&](an_expr_node_ptr e) {
    Call c;
    if (as_call(e, c)) {
      note_args(c.args, c.fn_type);
      if (c.object != NULL && c.callee != NULL) {
        a_type_ptr ft = bare(c.callee->type);
        a_routine_type_supplement_ptr x = ft->variant.routine.extra_info;
        if (x != NULL && x->this_class != NULL && (x->qualifiers & TQ_CONST) == 0) note(c.object);
      }
    } else if (e->kind == enk_operation) {
      const an_expr_operator_kind k = e->variant.operation.kind;
      if (is_assignment(k) || is_incdec(k)) note(operand(e, 0));
      if (k == eok_address_of) note(operand(e, 0));
    }
  };
  v.local = [&](a_variable_ptr lv) {
    if (writable_indirection(lv->type) && lv->init_kind == initk_dynamic &&
        lv->initializer.dynamic != NULL && lv->initializer.dynamic->kind == dik_expression) {
      note(lv->initializer.dynamic->variant.expression);
    }
  };
  v.init = [&](a_dynamic_init_ptr d) {
    if (d->kind == dik_constructor && d->variant.constructor.ptr != NULL) {
      std::vector<an_expr_node_ptr> args;
      for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) args.push_back(a);
      note_args(args, bare(d->variant.constructor.ptr->type));
    }
  };
  walk_stmt(body, v);
}

/* 1 for `return true`, 0 for `return false`, -1 otherwise. */
static int literal_return(a_statement_ptr s) {
  if (s == NULL || s->kind != stmk_return || s->expr == NULL) return -1;
  /* clang-tidy sees only an unconverted `true` or `false` */
  a_type_ptr rt = s->expr->type != NULL ? bare(s->expr->type) : NULL;
  if (rt == NULL || rt->kind != tk_integer || !rt->variant.integer.bool_type) return -1;
  size_t at = offset_of(&s->position);
  if (at == std::string::npos) return -1;
  const std::string &t = source_text();
  at += 6;
  while (at < t.size() && (isspace((unsigned char)t[at]) || t[at] == '(')) ++at;
  if (spelled_at(at, "true")) return 1;
  if (spelled_at(at, "false")) return 0;
  return -1;
}

static void check_block_for_loops(a_statement_ptr s) {
  if (s->kind != stmk_block) return;
  for (a_statement_ptr l = s->variant.block.statements; l != NULL; l = l->next) {
    if (l->kind != stmk_range_based_for || !here(&l->position)) continue;
    a_statement_ptr n = l->next;
    while (n != NULL && n->compiler_generated) n = n->next;
    const int final_value = literal_return(n);
    if (final_value < 0) continue;
    a_statement_ptr body = l->variant.range_based_for_loop.statement;
    bool found = false, spoiled = false;
    Visit v;
    v.stmt = [&](a_statement_ptr in) {
      if (in->compiler_generated) return;
      if (in->kind == stmk_goto) {
        /* `break` and `goto` are both gotos here */
        const size_t at = offset_of(&in->position);
        if (spelled_at(at, "break") || spelled_at(at, "goto")) spoiled = true;
      }
      if (in->kind == stmk_return) {
        const int r = literal_return(in);
        if (r == 1 - final_value) found = true;
        else spoiled = true;
      }
    };
    v.into_lambdas = false;
    walk_stmt(body, v);
    if (!found || spoiled) continue;
    std::unordered_set<a_variable_ptr> mutated;
    mutated_in(body, mutated);
    bool used_mutated = false;
    Visit uses;
    uses.expr = [&](an_expr_node_ptr e) {
      if (e->kind == enk_variable && mutated.count(e->variant.variable.ptr)) used_mutated = true;
      /* clang-tidy takes `->` through a unique_ptr for a possible change */
      Call c;
      if (as_call(e, c) && c.callee != NULL && c.callee->special_kind == sfk_operator &&
          c.callee->variant.opname_kind == onk_arrow && c.callee->source_corresp.parent_scope != NULL &&
          c.callee->source_corresp.parent_scope->kind == sck_class_struct_union &&
          std_record(c.callee->source_corresp.parent_scope->variant.assoc_type, "unique_ptr")) {
        used_mutated = true;
      }
    };
    walk_stmt(body, uses);
    a_range_based_for_loop_ptr info = l->variant.range_based_for_loop.extra_info;
    if (used_mutated || (info != NULL && info->iterator != NULL && mutated.count(info->iterator))) {
      continue;
    }
    const std::string msg = std::string("replace loop by 'std::") + (std_version >= 202002 ? "ranges::" : "") +
                            (final_value == 0 ? "any_of" : "all_of") + "()'";
    tidy_report(&l->position, "readability-use-anyofallof", msg.c_str());
  }
}

/* ---- modernize-use-std-bit ---------------------------------------------- */

static a_variable_ptr unsigned_variable(an_expr_node_ptr e) {
  e = strip(e);
  if (e == NULL || e->kind != enk_variable) return NULL;
  a_variable_ptr v = e->variant.variable.ptr;
  a_type_ptr t = bare(v->type);
  if (is_reference(t)) t = bare(pointee(t));
  if (t->kind != tk_integer || t->variant.integer.enum_type ||
      int_kind_is_signed[(int)t->variant.integer.int_kind]) {
    return NULL;
  }
  return v;
}

static a_variable_ptr is_non_null_test(an_expr_node_ptr e) {
  e = strip(e);
  if (e == NULL) return NULL;
  if (a_variable_ptr v = unsigned_variable(e)) return v;
  if (e->kind != enk_operation) return NULL;
  const an_expr_operator_kind k = e->variant.operation.kind;
  an_expr_node_ptr a = operand(e, 0), b = a != NULL ? a->next : NULL;
  if (b == NULL) return NULL;
  if (k == eok_ne && integer_literal(b, 0)) return unsigned_variable(a);
  if (k == eok_ne && integer_literal(a, 0)) return unsigned_variable(b);
  if (k == eok_gt && integer_literal(b, 0)) return unsigned_variable(a);
  if (k == eok_ge && integer_literal(b, 1)) return unsigned_variable(a);
  if (k == eok_lt && integer_literal(a, 0)) return unsigned_variable(b);
  if (k == eok_le && integer_literal(a, 1)) return unsigned_variable(b);
  return NULL;
}

static bool single_bit_test(an_expr_node_ptr e, a_variable_ptr v) {
  e = strip(e);
  if (!is_operation(e, eok_not)) return false;
  e = strip(operand(e, 0));
  if (!is_operation(e, eok_and)) return false;
  for (int i = 0; i < 2; ++i) {
    an_expr_node_ptr x = operand(e, i), m = strip(operand(e, 1 - i));
    if (unsigned_variable(x) == v && is_operation(m, eok_subtract) &&
        unsigned_variable(operand(m, 0)) == v && integer_literal(operand(m, 1), 1)) {
      return true;
    }
  }
  return false;
}

static void std_bit_expr(an_expr_node_ptr e) {
  if (std_version < 202002 || e->kind != enk_operation) return;
  const an_expr_operator_kind k = e->variant.operation.kind;
  if (k == eok_land) {
    for (int i = 0; i < 2; ++i) {
      a_variable_ptr v = is_non_null_test(operand(e, i));
      if (v != NULL && single_bit_test(operand(e, 1 - i), v)) {
        tidy_report(&e->expr_range.start, "modernize-use-std-bit",
                    "use 'std::has_single_bit' instead");
        return;
      }
    }
  }
  if (k == eok_or) {
    for (int i = 0; i < 2; ++i) {
      an_expr_node_ptr l = strip(operand(e, i)), r = strip(operand(e, 1 - i));
      if (!is_operation(l, eok_shiftl) || !is_operation(r, eok_shiftr)) continue;
      a_variable_ptr v = unsigned_variable(operand(l, 0));
      long long left = 0, right = 0;
      if (v == NULL || v != unsigned_variable(operand(r, 0)) ||
          !integer_value(operand(l, 1), &left) || !integer_value(operand(r, 1), &right)) {
        continue;
      }
      const long long bits = (long long)bare(v->type)->size * 8;
      if (left >= bits || right >= bits || left + right != bits) continue;
      tidy_report(&e->expr_range.start, "modernize-use-std-bit",
                  right >= left ? "use 'std::rotl' instead" : "use 'std::rotr' instead");
      return;
    }
  }
  Call c;
  if (as_call(e, c) && c.callee != NULL && c.object != NULL && c.args.empty() &&
      name_of(&c.callee->source_corresp) == "count") {
    an_expr_node_ptr obj = c.object;
    while (obj != NULL && obj->kind == enk_operation) obj = obj->variant.operation.operands;
    if (obj == NULL || obj->kind != enk_temp_init) return;
    a_type_ptr bt = bare(obj->type);
    if (!std_record(bt, "bitset")) return;
    a_dynamic_init_ptr d = obj->variant.init.dynamic_init;
    if (d == NULL || d->kind != dik_constructor || d->variant.constructor.args == NULL) return;
    an_expr_node_ptr arg = d->variant.constructor.args;
    an_expr_node_ptr in = tidy_as_written(arg);
    a_type_ptr at = in != NULL && in->type != NULL ? bare(in->type) : NULL;
    if (at == NULL || at->kind != tk_integer || int_kind_is_signed[(int)at->variant.integer.int_kind]) {
      return;
    }
    a_class_type_supplement_ptr supp = class_type_supp(bt);
    a_template_arg_ptr ta = supp != NULL ? supp->template_arg_list : NULL;
    if (ta == NULL || ta->kind != tak_nontype || ta->variant.constant == NULL ||
        ta->variant.constant->kind != ck_integer) {
      return;
    }
    a_boolean err = FALSE;
    a_host_large_integer n = 0;
    conv_integer_value_to_host_large_integer(&ta->variant.constant->variant.integer_value, FALSE, &n,
                                             &err);
    if (err || n < (long long)at->size * 8) return;
    tidy_report(&e->expr_range.start, "modernize-use-std-bit", "use 'std::popcount' instead");
  }
}

/* ---- modernize-use-std-format ------------------------------------------- */

static void std_format_expr(an_expr_node_ptr e) {
  Call c;
  if (!as_call(e, c) || c.callee == NULL || c.args.empty()) return;
  const std::string name = name_of(&c.callee->source_corresp);
  const std::string qualified = tidy_qualified_name(&c.callee->source_corresp);
  bool listed = false;
  for (const std::string &p :
       tidy_option_items("modernize-use-std-format", "StrFormatLikeFunctions", "absl::StrFormat")) {
    listed = listed || qualified == (p.compare(0, 2, "::") == 0 ? p : "::" + p);
  }
  if (!listed) return;
  const char *replacement = edg_tidy_option("modernize-use-std-format", "ReplacementFormatFunction");
  const std::string with = replacement != NULL ? replacement : "std::format";
  /* the format must be a literal */
  size_t at = offset_of(&e->expr_range.start);
  if (at == std::string::npos) return;
  const std::string &t = source_text();
  size_t p = t.find('(', at);
  if (p == std::string::npos) return;
  ++p;
  while (p < t.size() && isspace((unsigned char)t[p])) ++p;
  if (p >= t.size() || t[p] != '"') return;
  for (size_t q = p + 1; q < t.size() && t[q] != '"'; ++q) {
    if (t[q] == '\\') { ++q; continue; }
    if (t[q] != '%') continue;
    size_t r = q + 1;
    while (r < t.size() && strchr("-+ #0123456789.'", t[r]) != NULL) ++r;
    /* positional and written-count conversions cannot be rewritten */
    if (r < t.size() && t[r] == 'n') {
      tidy_report(&e->expr_range.start, "modernize-use-std-format",
                  ("unable to use '" + with + "' instead of '" + name +
                   "' because '%n' is not supported in format string").c_str());
      return;
    }
    if (r < t.size() && (t[r] == 'm' || t[r] == '$')) return;
    q = r;
  }
  tidy_report(&e->expr_range.start, "modernize-use-std-format",
              ("use '" + with + "' instead of '" + name + "'").c_str());
}

/* ---- performance-string-view-conversions -------------------------------- */

struct MadeString {
  an_expr_node_ptr at; /* the temporary */
  a_type_ptr type;
};

/* `std::string(x)` written out, with x a string, view or character pointer. */
static bool made_string(an_expr_node_ptr e, MadeString &out) {
  while (e != NULL && e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
  while (e != NULL && e->kind == enk_operation &&
         (e->variant.operation.kind == eok_reference_to || e->variant.operation.kind == eok_ref_indirect ||
          e->variant.operation.kind == eok_class_rvalue_adjust || e->variant.operation.kind == eok_cast ||
          e->variant.operation.kind == eok_lvalue_adjust)) {
    e = e->variant.operation.operands;
  }
  if (e == NULL || e->kind != enk_temp_init || !is_std_string(e->type)) return false;
  if (e->is_static_cast) return false;
  a_dynamic_init_ptr d = e->variant.init.dynamic_init;
  if (d == NULL || d->kind != dik_constructor || d->variant.constructor.args == NULL) return false;
  an_expr_node_ptr arg = d->variant.constructor.args;
  for (an_expr_node_ptr rest = arg->next; rest != NULL; rest = rest->next) {
    if (!rest->generated_default_arg && !rest->compiler_generated) return false;
  }
  /* spelled `std::string(` or `string{` here */
  const size_t at = offset_of(&e->expr_range.start);
  if (at == std::string::npos) return false;
  const std::string &t = source_text();
  size_t p = at;
  int angle = 0;
  while (p < t.size() && (word_char(t[p]) || t[p] == ':' || isspace((unsigned char)t[p]) || t[p] == '<' ||
                          (angle > 0 && t[p] != '>') || t[p] == '>')) {
    if (t[p] == '<') ++angle;
    if (t[p] == '>') --angle;
    ++p;
  }
  if (p >= t.size() || (t[p] != '(' && t[p] != '{') || t[at] == '(') return false;
  if (t.compare(at, 6, "static") == 0) return false;
  a_type_ptr sb = bare(strip(arg)->type);
  if (is_reference(sb)) sb = bare(pointee(sb));
  if (!is_std_string(sb) && !is_std_string_view(sb)) {
    a_type_ptr elem = sb->kind == tk_pointer && !sb->variant.pointer.is_reference
                          ? bare(sb->variant.pointer.type)
                      : sb->kind == tk_array ? bare(sb->variant.array.element_type)
                                             : NULL;
    if (elem == NULL || elem->kind != tk_integer) return false;
  }
  out.at = e;
  out.type = bare(e->type);
  return true;
}

static std::string string_spelling(const std::string &ch, bool view) {
  const std::string prefix = ch == "wchar_t"    ? "w"
                             : ch == "char8_t"  ? "u8"
                             : ch == "char16_t" ? "u16"
                             : ch == "char32_t" ? "u32"
                                                : "";
  return "std::" + prefix + (view ? "string_view" : "string");
}

static void string_view_report(a_source_position *pos, const std::string &from, const std::string &call,
                               const std::string &to) {
  std::string msg = "redundant conversion to " + from;
  msg += call.empty() ? " and then back to " + to : " and calling ." + call + "() and then back to " + to;
  tidy_report(pos, "performance-string-view-conversions", msg.c_str());
}

static void string_view_expr(an_expr_node_ptr e) {
  Call c;
  MadeString made;
  if (!as_call(e, c) || c.callee == NULL || c.object == NULL ||
      c.callee->special_kind != sfk_conversion) {
    return;
  }
  a_type_ptr ft = bare(c.callee->type);
  a_type_ptr ret = ft->variant.routine.return_type;
  if (!is_std_string_view(ret) || !made_string(c.object, made)) return;
  const std::string ch = char_name(made.type);
  const std::string from = "'" + string_spelling(ch, false) + "' (aka 'basic_string<" + ch + ">')";
  const std::string to =
      "'__sv_type' (aka 'basic_string_view<" + ch + ", std::char_traits<" + ch + ">>')";
  string_view_report(&made.at->expr_range.start, from, "", to);
}

/* `std::string_view(std::string(x).c_str())` */
static void string_view_init(a_dynamic_init_ptr d) {
  if (d->kind != dik_constructor || d->variant.constructor.ptr == NULL) return;
  an_expr_node_ptr a = d->variant.constructor.args;
  if (a == NULL) return;
  for (an_expr_node_ptr r = a->next; r != NULL; r = r->next) {
    if (!r->generated_default_arg && !r->compiler_generated) return;
  }
  a_type_ptr owner = d->variant.constructor.ptr->source_corresp.parent_scope != NULL &&
                             d->variant.constructor.ptr->source_corresp.parent_scope->kind ==
                                 sck_class_struct_union
                         ? d->variant.constructor.ptr->source_corresp.parent_scope->variant.assoc_type
                         : NULL;
  if (owner == NULL || !is_std_string_view(owner)) return;
  Call c;
  an_expr_node_ptr call = a;
  while (call != NULL && call->kind == enk_operation && call->variant.operation.kind == eok_cast) {
    call = call->variant.operation.operands;
  }
  if (!as_call(call, c) || c.callee == NULL || c.object == NULL) return;
  const std::string n = name_of(&c.callee->source_corresp);
  if (n != "c_str" && n != "data") return;
  MadeString made;
  if (!made_string(c.object, made)) return;
  const std::string ch = char_name(made.type);
  a_routine_type_supplement_ptr x = bare(c.callee->type)->variant.routine.extra_info;
  const bool const_method = x != NULL && (x->qualifiers & TQ_CONST) != 0;
  const std::string from =
      const_method ? "'const " + std::string("std::basic_string<") + ch + ">'"
                   : "'" + string_spelling(ch, false) + "' (aka 'basic_string<" + ch + ">')";
  const std::string to =
      "'" + string_spelling(ch, true) + "' (aka 'basic_string_view<" + ch + ">')";
  string_view_report(&call->expr_range.start, from, n, to);
}

/* ---- modernize-use-string-view ------------------------------------------ */

static bool literal_start(a_statement_ptr ret) {
  /* the returned expression is literals, a ternary of them, `{}` or `T()` */
  size_t at = offset_of(&ret->position);
  if (at == std::string::npos) return false;
  const std::string &t = source_text();
  at += 6; /* return */
  int depth = 0, question = 0;
  auto space = [&](size_t &p) {
    for (;;) {
      while (p < t.size() && isspace((unsigned char)t[p])) ++p;
      if (t.compare(p, 2, "//") == 0) {
        while (p < t.size() && t[p] != '\n') ++p;
      } else if (t.compare(p, 2, "/*") == 0) {
        const size_t q = t.find("*/", p + 2);
        p = q == std::string::npos ? t.size() : q + 2;
      } else {
        return;
      }
    }
  };
  std::string shape; /* L literal, plus the punctuation between them */
  std::string condition_end;
  size_t p = at;
  size_t start_of_branches = std::string::npos;
  /* skip a ternary's condition */
  int d = 0;
  for (size_t q = at; q < t.size(); ++q) {
    if (t[q] == '"') {
      for (++q; q < t.size() && t[q] != '"'; ++q) {
        if (t[q] == '\\') ++q;
      }
      continue;
    }
    if (t[q] == '\'') {
      for (++q; q < t.size() && t[q] != '\''; ++q) {
        if (t[q] == '\\') ++q;
      }
      continue;
    }
    if (t[q] == '(' || t[q] == '{' || t[q] == '[') ++d;
    if (t[q] == ')' || t[q] == '}' || t[q] == ']') --d;
    if (t[q] == '?' && d <= 0) {
      start_of_branches = q + 1;
      break;
    }
    if (t[q] == ';') break;
  }
  if (start_of_branches != std::string::npos) p = start_of_branches;
  space(p);
  if (start_of_branches == std::string::npos) {
    if (t.compare(p, 1, ";") == 0) return false;
    if (t.compare(p, 1, "{") == 0) {
      size_t q = p + 1;
      space(q);
      if (t[q] == '}') return true; /* return {}; */
    }
  }
  while (p < t.size() && t[p] != ';') {
    space(p);
    if (p >= t.size() || t[p] == ';') break;
    if (t[p] == '(' || t[p] == '{') { ++depth; ++p; continue; }
    if (t[p] == ')' || t[p] == '}') { --depth; ++p; continue; }
    if (t[p] == ':' && t.compare(p, 2, "::") != 0) { ++p; continue; }
    if (t[p] == '?') {
      /* a nested ternary: its condition ran into the text before */
      return false;
    }
    size_t q = p;
    while (q < t.size() && (word_char(t[q]))) ++q;
    if (q < t.size() && t[q] == '"' &&
        (q == p || t.compare(p, q - p, "L") == 0 || t.compare(p, q - p, "u8") == 0 ||
         t.compare(p, q - p, "u") == 0 || t.compare(p, q - p, "U") == 0 ||
         t.compare(p, q - p, "R") == 0)) {
      for (++q; q < t.size() && t[q] != '"'; ++q) {
        if (t[q] == '\\') ++q;
      }
      ++q;
      if (q < t.size() && word_char(t[q])) return false; /* "a"s */
      p = q;
      shape += 'L';
      continue;
    }
    return false;
  }
  return !shape.empty();
}

static size_t type_start(a_routine_ptr r, a_source_position *out) {
  a_decl_position_supplement_ptr d = r->source_corresp.decl_pos_info;
  if (d == NULL || d->specifiers_range.start.seq == 0) return std::string::npos;
  *out = d->specifiers_range.start;
  return offset_of(out);
}

static void use_string_view(Unit &u) {
  if (!cpp17_mode) return;
  std::map<std::pair<const void *, std::string>, int> overloads;
  for (const Fn &f : u.fns) {
    overloads[{f.r->source_corresp.parent_scope, name_of(&f.r->source_corresp)}]++;
  }
  for (const Fn &f : u.fns) {
    a_routine_ptr r = f.r;
    if (f.body == NULL || r->is_virtual || r->special_kind == sfk_conversion || r->is_specialized ||
        r->is_coroutine) {
      continue;
    }
    a_type_ptr ft = bare(r->type);
    a_type_ptr ret = ft->variant.routine.return_type;
    if (ret == NULL || !is_std_string(ret)) continue;
    const std::string n = name_of(&r->source_corresp);
    auto ends = [&](const char *s) {
      return n.size() >= strlen(s) && n.compare(n.size() - strlen(s), strlen(s), s) == 0;
    };
    if (ends("toString") || ends("ToString") || ends("to_string")) continue;
    if (overloads[{r->source_corresp.parent_scope, n}] > 1) continue;
    bool any = false, all = true;
    Visit v;
    v.into_lambdas = false;
    v.stmt = [&](a_statement_ptr s) {
      if (s->kind != stmk_return || s->compiler_generated || !here(&s->position)) return;
      if (!spelled_at(offset_of(&s->position), "return")) return;
      any = true;
      if (literal_start(s)) return;
      /* or anything that already is a string_view */
      an_expr_node_ptr e = s->expr;
      a_dynamic_init_ptr d = s->variant.return_dynamic_init;
      if (e == NULL && d != NULL && d->kind == dik_expression) e = d->variant.expression;
      if (d != NULL && d->kind == dik_constructor && d->variant.constructor.args == NULL) return;
      if (d != NULL && d->kind == dik_constructor && d->variant.constructor.args != NULL) {
        an_expr_node_ptr a = strip(d->variant.constructor.args);
        if (a != NULL && is_std_string_view(a->type)) {
          all = false;
          return;
        }
      }
      if (e != NULL && is_std_string_view(strip(e)->type)) return;
      /* `return std::string();` */
      size_t at = offset_of(&s->position) + 6;
      const std::string &t = source_text();
      const size_t end = t.find(';', at);
      std::string rest;
      for (size_t i = at; i < end && i < t.size(); ++i) {
        if (!isspace((unsigned char)t[i])) rest += t[i];
      }
      if (rest == "std::string()" || rest == "std::string{}" || rest == "string()" ||
          rest == "std::wstring()" || rest == "{}") {
        return;
      }
      all = false;
    };
    walk_stmt(f.body->assoc_block, v);
    if (!any || !all) continue;
    a_source_position pos;
    size_t at = type_start(r, &pos);
    if (at == std::string::npos) continue;
    const std::string &t = source_text();
    /* the type itself, after `static`, `inline`, `const` and friends */
    static const char *const kSkip[] = {"static",   "inline", "constexpr", "friend",
                                        "explicit", "const",  "extern",    "consteval"};
    size_t p = at;
    for (bool more = true; more;) {
      more = false;
      while (p < t.size() && isspace((unsigned char)t[p])) ++p;
      if (t.compare(p, 2, "[[") == 0) {
        p = t.find("]]", p);
        if (p == std::string::npos) break;
        p += 2;
        more = true;
        continue;
      }
      for (const char *w : kSkip) {
        if (spelled_at(p, w)) {
          p += strlen(w);
          more = true;
          break;
        }
      }
    }
    if (p == std::string::npos || p >= t.size()) continue;
    const std::string ch = char_name(ret);
    const std::string msg = "consider using '" + string_spelling(ch, true) +
                            "' to avoid unnecessary copying and allocations";
    const uint32_t line = pos.seq != 0 ? 0 : 0;
    (void)line;
    a_line_number l = 0;
    if (!tidy_in_primary(&pos, &l)) continue;
    /* move the column past the skipped words */
    size_t line_start = at - (g_columns.byte_col((uint32_t)l, (uint32_t)pos.column) - 1);
    size_t nl = t.rfind('\n', p == 0 ? 0 : p - 1);
    uint32_t out_line = (uint32_t)l;
    for (size_t i = at; i < p; ++i) {
      if (t[i] == '\n') ++out_line;
    }
    if (out_line != (uint32_t)l) line_start = nl + 1;
    push_sem_diag(EDG_SEM_PLAIN, "modernize-use-string-view", out_line, pos.column, msg.c_str(), NULL);
    g_diags[g_diag_count - 1].col = (uint32_t)(p - line_start + 1);
  }
}

/* ---- performance-implicit-conversion-in-loop ---------------------------- */

static void implicit_conversion_in_loop(a_statement_ptr s) {
  if (s->kind != stmk_range_based_for || !here(&s->position)) return;
  a_range_based_for_loop_ptr info = s->variant.range_based_for_loop.extra_info;
  if (info == NULL || info->iterator == NULL || info->begin == NULL) return;
  a_variable_ptr v = info->iterator;
  if (!is_reference(v->type) || !is_const(pointee(v->type))) return;
  /* what `*__begin` yields */
  a_type_ptr it = bare(info->begin->type);
  a_type_ptr elem = NULL;
  if (it->kind == tk_pointer) {
    elem = it->variant.pointer.type;
  } else if (is_class(it)) {
    a_class_type_supplement_ptr supp = class_type_supp(it);
    for (a_routine_ptr r = supp != NULL && supp->assoc_scope != NULL ? supp->assoc_scope->routines : NULL;
         r != NULL; r = r->next) {
      if (r->special_kind == sfk_operator && r->variant.opname_kind == onk_star) {
        a_type_ptr rt = bare(r->type)->variant.routine.return_type;
        elem = is_reference(rt) ? pointee(rt) : rt;
        break;
      }
    }
  }
  if (elem == NULL) return;
  a_type_ptr want = bare(pointee(v->type)), got = bare(elem);
  if (want == got || identical_types(want, got)) return;
  if (is_class(got) && is_class(want) && is_derived_from(got, want)) return;
  const bool scalar = !is_class(want);
  if (!scalar && !is_class(got)) return;
  if (want->kind == tk_template_param || got->kind == tk_template_param) return;
  std::string shown = "'const " + type_text(got) + " &'";
  if (is_class(got) && name_of(&got->source_corresp) == "_Bit_reference") {
    shown = "'const reference &' (aka 'const _Bit_reference &')";
  }
  const std::string msg =
      "the type of the loop variable '" + name_of(&v->source_corresp) +
      "' is different from the one returned by the iterator and generates an implicit conversion; you "
      "can either change the type to the matching one (" +
      shown +
      " but 'const auto&' is always a valid option) or remove the reference to make it explicit that "
      "you are creating a new value";
  /* at the start of the loop variable's declaration */
  size_t at = offset_of(&s->position);
  if (at == std::string::npos) return;
  const std::string &t = source_text();
  size_t p = t.find('(', at);
  if (p == std::string::npos) return;
  ++p;
  while (p < t.size() && isspace((unsigned char)t[p])) ++p;
  a_line_number l = 0;
  if (!tidy_in_primary(&s->position, &l)) return;
  uint32_t line = (uint32_t)l;
  for (size_t i = at; i < p; ++i) {
    if (t[i] == '\n') ++line;
  }
  size_t ls = t.rfind('\n', p);
  push_sem_diag(EDG_SEM_PLAIN, "performance-implicit-conversion-in-loop", line, 1, msg.c_str(), NULL);
  g_diags[g_diag_count - 1].col = (uint32_t)(p - (ls == std::string::npos ? 0 : ls + 1) + 1);
}

/* ---- readability-reference-to-constructed-temporary --------------------- */

static void reference_to_temporary(a_variable_ptr v) {
  if (v->compiler_generated || v->is_parameter || !is_reference(v->type) || v->is_struct_binding) return;
  a_type_ptr target = pointee(v->type);
  a_type_ptr b = bare(target);
  if (!is_class(b) || !here(&v->source_corresp.decl_position)) return;
  a_class_type_supplement_ptr supp = class_type_supp(b);
  if (supp == NULL) return;
  for (a_routine_ptr r = supp->assoc_scope != NULL ? supp->assoc_scope->routines : NULL; r != NULL;
       r = r->next) {
    if (r->special_kind == sfk_destructor && !r->compiler_generated && !r->is_defaulted) return;
  }
  if (in_std(&b->source_corresp)) return;
  size_t at = offset_of(&v->source_corresp.decl_position);
  if (at == std::string::npos) return;
  const std::string &t = source_text();
  size_t p = at;
  while (p < t.size() && word_char(t[p])) ++p;
  while (p < t.size() && isspace((unsigned char)t[p])) ++p;
  if (p < t.size() && t[p] == '=') {
    ++p;
    while (p < t.size() && isspace((unsigned char)t[p])) ++p;
  }
  if (p >= t.size()) return;
  bool hit = false;
  bool converted = false;
  an_expr_node_ptr bound = NULL;
  if (v->init_kind == initk_dynamic && v->initializer.dynamic != NULL &&
      v->initializer.dynamic->kind == dik_expression) {
    bound = v->initializer.dynamic->variant.expression;
    while (bound != NULL && bound->kind == enk_operation) bound = bound->variant.operation.operands;
  }
  if (bound != NULL && bound->kind == enk_temp_init && bound->variant.init.dynamic_init != NULL &&
      bound->variant.init.dynamic_init->kind == dik_constructor) {
    an_expr_node_ptr a = bound->variant.init.dynamic_init->variant.constructor.args;
    an_expr_node_ptr in = a != NULL ? strip(a) : NULL;
    a_type_ptr it = in != NULL && in->type != NULL ? bare(in->type) : NULL;
    converted = it != NULL && !is_class(it) && a->next == NULL && offset_of(&a->expr_range.start) == p;
  }
  if (t[p] == '{' || converted) {
    hit = true;
  } else if (!is_const(target)) {
    /* `T &&x = T(...)` or `T{...}` of the very type referred to */
    size_t q = p;
    while (q < t.size() && (word_char(t[q]) || t[q] == ':')) ++q;
    const std::string written = t.substr(p, q - p);
    const std::string n = name_of(&b->source_corresp);
    const bool same = written == n || (written.size() >= n.size() + 2 &&
                                       written.compare(written.size() - n.size() - 2, std::string::npos,
                                                       "::" + n) == 0);
    while (q < t.size() && isspace((unsigned char)t[q])) ++q;
    size_t s = t.find_last_of(";{}(", at);
    const std::string head = t.substr(s == std::string::npos ? 0 : s + 1, at - (s == std::string::npos ? 0 : s + 1));
    hit = same && q < t.size() && (t[q] == '(' || t[q] == '{') && head.find("auto") == std::string::npos;
  }
  if (!hit) return;
  const std::string msg = "reference variable '" + name_of(&v->source_corresp) +
                          "' extends the lifetime of a just-constructed temporary object '" +
                          type_text(target) + "', consider changing reference to value";
  tidy_report(&v->source_corresp.decl_position, "readability-reference-to-constructed-temporary",
              msg.c_str());
}

/* ---- misc-coroutine-hostile-raii ---------------------------------------- */

static void coroutine_block(a_statement_ptr body) {
  /* `open` holds the declarations seen in the enclosing blocks */
  struct Hostile {
    a_variable_ptr v;
    bool lockable;
  };
  std::vector<Hostile> open;
  /* RAIITypesList: the types that persist across a suspension. */
  const std::vector<std::string> raii =
      tidy_option_items("misc-coroutine-hostile-raii", "RAIITypesList", "std::lock_guard;std::scoped_lock");
  auto names = [](const std::vector<std::string> &list, const std::string &qualified) {
    for (const std::string &p : list) {
      const std::string tail = p.compare(0, 2, "::") == 0 ? p : "::" + p;
      if (qualified.size() >= tail.size() &&
          qualified.compare(qualified.size() - tail.size(), tail.size(), tail) == 0) {
        return true;
      }
    }
    return false;
  };
  auto listed = [&](a_type_ptr t) {
    t = bare(t);
    return is_class(t) && names(raii, tidy_qualified_name(&t->source_corresp));
  };
  /* AllowedAwaitablesList and AllowedCallees: awaiting these is safe. */
  const std::vector<std::string> awaitables =
      tidy_option_items("misc-coroutine-hostile-raii", "AllowedAwaitablesList", "");
  const std::vector<std::string> callees = tidy_option_items("misc-coroutine-hostile-raii", "AllowedCallees", "");
  auto allowed = [&](an_expr_node_ptr e) {
    an_expr_node_ptr o = e->variant.await_info.operand;
    if (o == NULL) return false;
    a_type_ptr t = o->type != NULL ? bare(o->type) : NULL;
    if (t != NULL && is_class(t) && names(awaitables, tidy_qualified_name(&t->source_corresp))) return true;
    /* The call, behind the temporaries and conversions around it. */
    for (int depth = 0; depth < 8 && o != NULL; ++depth) {
      if (o->kind == enk_temp_init && o->variant.init.dynamic_init != NULL &&
          o->variant.init.dynamic_init->kind == dik_expression) {
        o = o->variant.init.dynamic_init->variant.expression;
        continue;
      }
      if (o->kind != enk_operation) return false;
      const an_expr_operator_kind k = o->variant.operation.kind;
      an_expr_node_ptr f = o->variant.operation.operands;
      if ((k == eok_call || k == eok_dot_member_call || k == eok_points_to_member_call) && f != NULL &&
          f->kind == enk_routine) {
        return names(callees, tidy_qualified_name(&f->variant.routine.ptr->source_corresp));
      }
      o = f;
    }
    return false;
  };
  std::function<void(a_statement_ptr)> visit = [&](a_statement_ptr s) {
    if (s == NULL) return;
    auto suspends = [&](a_statement_ptr in) {
      bool found = false;
      if (in->expr != NULL) {
        Visit v;
        v.into_lambdas = false;
        v.expr = [&](an_expr_node_ptr e) {
          if ((e->kind == enk_await || e->kind == enk_yield) && !e->compiler_generated &&
              !(e->kind == enk_await && allowed(e))) {
            found = true;
          }
        };
        walk_stmt(in, v);
      }
      return found;
    };
    switch (s->kind) {
      case stmk_block: {
        const size_t mark = open.size();
        for (a_statement_ptr c = s->variant.block.statements; c != NULL; c = c->next) visit(c);
        open.resize(mark);
        return;
      }
      case stmk_decl:
        for (an_il_entity_list_entry_ptr e = s->variant.decl.entities; e != NULL; e = e->next) {
          if (e->entity.kind != iek_variable) continue;
          a_variable_ptr lv = (a_variable_ptr)e->entity.ptr;
          if (lv->compiler_generated) continue;
          a_type_ptr t = bare(lv->type);
          bool lockable = false;
          if (is_class(t)) {
            for (an_attribute_ptr a = t->source_corresp.attributes; a != NULL; a = a->next) {
              if (a->name != NULL && strcmp(a->name, "scoped_lockable") == 0) lockable = true;
            }
          }
          if (lockable || listed(t)) {
            open.push_back({lv, lockable});
          }
        }
        break;
      case stmk_if:
        visit(s->variant.if_stmt.then_statement);
        visit(s->variant.if_stmt.else_statement);
        break;
      case stmk_while:
      case stmk_end_test_while:
        visit(s->variant.loop_statement);
        break;
      case stmk_for:
        visit(s->variant.for_loop.statement);
        break;
      case stmk_range_based_for:
        visit(s->variant.range_based_for_loop.statement);
        break;
      case stmk_switch:
        visit(s->variant.switch_stmt.body_statement);
        break;
      case stmk_try_block:
        if (s->variant.try_block != NULL) {
          visit(s->variant.try_block->statement);
          for (a_handler_ptr h = s->variant.try_block->handlers; h != NULL; h = h->next) {
            visit(h->statement);
          }
        }
        break;
      default:
        break;
    }
    if (s->expr != NULL && !s->compiler_generated && !open.empty() && suspends(s)) {
      for (const Hostile &h : open) {
        const std::string n = "'" + name_of(&h.v->source_corresp) + "'";
        const std::string msg =
            h.lockable ? n + " holds a lock across a suspension point of coroutine and could be unlocked "
                             "by a different thread"
                       : n + " persists across a suspension point of coroutine";
        tidy_report(&h.v->source_corresp.decl_position, "misc-coroutine-hostile-raii", msg.c_str());
      }
    }
  };
  visit(body);
}

/* ---- performance-use-std-move ------------------------------------------- */

static bool movable_assign(a_type_ptr t) {
  t = bare(t);
  if (!is_class(t) || is_std_string(t)) return false; /* clang-tidy passes strings over */
  a_class_type_supplement_ptr supp = class_type_supp(t);
  if (supp == NULL || supp->assoc_scope == NULL) return false;
  for (a_routine_ptr r = supp->assoc_scope->routines; r != NULL; r = r->next) {
    if (r->special_kind != sfk_operator || r->variant.opname_kind != onk_assign) continue;
    const std::vector<a_type_ptr> p = param_types(bare(r->type));
    if (p.size() != 1 || !is_reference(p[0]) || !bare(p[0])->variant.pointer.is_rvalue_reference ||
        bare(pointee(p[0])) != t) {
      continue;
    }
    return !r->is_deleted && r->source_corresp.access == as_public && !r->is_trivial_copy_function;
  }
  return false;
}

/* Whether the type is spelled through a typedef or alias, which keeps
   clang-tidy's `hasType(cxxRecordDecl(...))` from seeing the class. */
static bool named_by_alias(a_type_ptr t) {
  if (t != NULL && is_reference(t)) t = bare(t)->kind == tk_pointer ? bare(t)->variant.pointer.type : t;
  for (; t != NULL && t->kind == tk_typeref; t = t->variant.typeref.type) {
    if (t->source_corresp.name != NULL) return true;
  }
  return false;
}

static void use_std_move(const Fn &f) {
  /* each statement, with the statements around it */
  struct Spot {
    a_statement_ptr s;
    std::vector<a_statement_ptr> path;
    int order;
  };
  std::vector<Spot> spots;
  std::vector<a_statement_ptr> path;
  int order = 0;
  std::function<void(a_statement_ptr)> visit = [&](a_statement_ptr s) {
    if (s == NULL) return;
    spots.push_back({s, path, order++});
    path.push_back(s);
    switch (s->kind) {
      case stmk_block:
        for (a_statement_ptr c = s->variant.block.statements; c != NULL; c = c->next) visit(c);
        break;
      case stmk_if:
        visit(s->variant.if_stmt.then_statement);
        visit(s->variant.if_stmt.else_statement);
        break;
      case stmk_while:
      case stmk_end_test_while:
        visit(s->variant.loop_statement);
        break;
      case stmk_for:
        visit(s->variant.for_loop.statement);
        break;
      case stmk_range_based_for:
        visit(s->variant.range_based_for_loop.statement);
        break;
      case stmk_switch:
        visit(s->variant.switch_stmt.body_statement);
        break;
      case stmk_try_block:
        if (s->variant.try_block != NULL) {
          visit(s->variant.try_block->statement);
          for (a_handler_ptr h = s->variant.try_block->handlers; h != NULL; h = h->next) {
            visit(h->statement);
          }
        }
        break;
      default:
        break;
    }
    path.pop_back();
  };
  visit(f.body->assoc_block);
  auto loop = [](a_statement_ptr s) {
    return s->kind == stmk_while || s->kind == stmk_end_test_while || s->kind == stmk_for ||
           s->kind == stmk_range_based_for;
  };
  auto references = [](a_statement_ptr s, a_variable_ptr var) {
    bool found = false;
    Visit v;
    v.expr = [&](an_expr_node_ptr e) {
      if (variable_of(e) == var) found = true;
    };
    v.lambda = [&](a_lambda_ptr lm) {
      for (a_lambda_capture_ptr c = lm->capture_list; c != NULL; c = c->next) {
        if (!c->is_init_capture && c->captured.variable == var) found = true;
      }
    };
    walk_stmt(s, v);
    return found;
  };
  for (const Spot &spot : spots) {
    a_statement_ptr s = spot.s;
    if (s->kind != stmk_expr || s->expr == NULL || !here(&s->position)) continue;
    an_expr_node_ptr e = strip(s->expr);
    Call c;
    if (!as_call(e, c) || c.callee == NULL || c.args.size() != 1 || c.object == NULL ||
        c.callee->special_kind != sfk_operator || c.callee->variant.opname_kind != onk_assign) {
      continue;
    }
    an_expr_node_ptr target = c.object;
    if (is_operation(target, eok_address_of)) target = operand(target, 0);
    if (named_by_alias(target->type)) continue;
    const std::vector<a_type_ptr> p = param_types(bare(c.callee->type));
    if (p.size() != 1 || !is_reference(p[0]) || bare(p[0])->variant.pointer.is_rvalue_reference ||
        !is_const(pointee(p[0]))) {
      continue;
    }
    an_expr_node_ptr arg = strip(c.args[0]);
    if (arg == NULL || arg->kind != enk_variable) continue;
    a_variable_ptr var = arg->variant.variable.ptr;
    if (var->storage_class == sc_static || var->storage_class == sc_extern || var->is_this_parameter ||
        is_reference(var->type) || is_const(var->type) || var->source_corresp.parent_scope == NULL ||
        var->source_corresp.parent_scope->kind == sck_file ||
        var->source_corresp.parent_scope->kind == sck_namespace) {
      continue;
    }
    if (bare(var->type) != bare(pointee(p[0])) || !movable_assign(pointee(p[0]))) continue;
    /* no loop around it or after it, and no later use */
    bool used = false;
    for (a_statement_ptr a : spot.path) {
      if (loop(a)) used = true;
    }
    a_statement_ptr child = s;
    for (size_t i = spot.path.size(); i-- > 0 && !used;) {
      a_statement_ptr parent = spot.path[i];
      if (parent->kind == stmk_block) {
        for (a_statement_ptr n = child->next; n != NULL && !used; n = n->next) {
          if (references(n, var)) used = true;
          Visit v;
          v.stmt = [&](a_statement_ptr in) {
            if (loop(in)) used = true;
          };
          walk_stmt(n, v);
        }
      }
      child = parent;
    }
    if (used) continue;
    const std::string msg = "'" + name_of(&var->source_corresp) + "' could be moved here";
    tidy_report(&arg->expr_range.start, "performance-use-std-move", msg.c_str());
  }
}

/* ---- readability-suspicious-call-argument ------------------------------- */

static std::string lower(const std::string &s) {
  std::string o = s;
  for (char &c : o) c = (char)tolower((unsigned char)c);
  return o;
}

enum Heuristic { hEquality, hAbbreviation, hPrefix, hSuffix, hSubstring, hLevenshtein, hJaroWinkler, hDice };

/* The check's options: which heuristics run and their bounds. */
struct Likeness {
  bool on[8];
  int bounds[8][2] = {{-1, -1}, {-1, -1}, {25, 30}, {25, 30}, {40, 50}, {50, 66}, {75, 85}, {60, 70}};
  size_t shortest;
  std::vector<std::string> abbreviations; /* `short=long` */
  Likeness() {
    static const char *const kName[8] = {"Equality", "Abbreviation", "Prefix", "Suffix",
                                         "Substring", "Levenshtein", "JaroWinkler", "Dice"};
    const char *check = "readability-suspicious-call-argument";
    for (int h = 0; h < 8; ++h) {
      on[h] = edg_tidy_option_bool(check, kName[h], TRUE) != 0;
      if (h < hPrefix) continue;
      const std::string name = kName[h];
      bounds[h][0] = (int)edg_tidy_option_int(check, (name + "DissimilarBelow").c_str(), bounds[h][0]);
      bounds[h][1] = (int)edg_tidy_option_int(check, (name + "SimilarAbove").c_str(), bounds[h][1]);
    }
    shortest = (size_t)edg_tidy_option_int(check, "MinimumIdentifierNameLength", 3);
    abbreviations = tidy_option_items(check, "Abbreviations",
        "addr=address;arr=array;attr=attribute;buf=buffer;cl=client;cnt=count;col=column;cpy=copy;"
        "dest=destination;dist=distancedst=distance;elem=element;hght=height;i=index;idx=index;len=length;"
        "ln=line;lst=list;nr=number;num=number;pos=position;ptr=pointer;ref=reference;src=source;srv=server;"
        "stmt=statement;str=string;val=value;var=variable;vec=vector;wdth=width");
  }
};

static const Likeness &likeness() {
  static const Likeness l;
  return l;
}

static bool abbreviated(const std::string &a, const std::string &b) {
  for (const std::string &row : likeness().abbreviations) {
    const size_t eq = row.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = row.substr(0, eq), value = row.substr(eq + 1);
    if ((a == key && b == value) || (b == key && a == value)) return true;
  }
  return false;
}

static bool similar(const std::string &arg, const std::string &param, int h, bool above) {
  const int threshold = likeness().bounds[h][above ? 1 : 0];
  auto percentage = [](double x, double y) { return x / y * 100.0; };
  const std::string la = lower(arg), lp = lower(param);
  switch (h) {
    case hEquality:
      return la == lp;
    case hAbbreviation:
      return abbreviated(arg, param);
    case hPrefix:
    case hSuffix: {
      const std::string &shorter = la.size() < lp.size() ? la : lp;
      const std::string &longer = la.size() >= lp.size() ? la : lp;
      const bool is = h == hPrefix
                          ? longer.compare(0, shorter.size(), shorter) == 0
                          : longer.compare(longer.size() - shorter.size(), shorter.size(), shorter) == 0;
      return is && percentage(shorter.size(), longer.size()) > threshold;
    }
    case hSubstring: {
      size_t best = 0;
      std::vector<size_t> cur(lp.size()), prev(lp.size());
      for (size_t i = 0; i < la.size(); ++i) {
        for (size_t j = 0; j < lp.size(); ++j) {
          if (la[i] == lp[j]) {
            cur[j] = i == 0 || j == 0 ? 1 : 1 + prev[j - 1];
            best = std::max(best, cur[j]);
          } else {
            cur[j] = 0;
          }
        }
        cur.swap(prev);
      }
      return percentage(best, std::max(la.size(), lp.size())) > threshold;
    }
    case hLevenshtein: {
      std::vector<size_t> row(param.size() + 1);
      for (size_t j = 0; j <= param.size(); ++j) row[j] = j;
      for (size_t i = 1; i <= arg.size(); ++i) {
        size_t diag = row[0];
        row[0] = i;
        for (size_t j = 1; j <= param.size(); ++j) {
          const size_t up = row[j];
          row[j] = std::min({row[j] + 1, row[j - 1] + 1, diag + (arg[i - 1] != param[j - 1] ? 1 : 0)});
          diag = up;
        }
      }
      const double longer = std::max(arg.size(), param.size());
      return (1.0 - row[param.size()] / longer) * 100.0 > threshold;
    }
    case hJaroWinkler: {
      long match = 0, transpos = 0;
      const long al = arg.size(), pl = param.size();
      std::vector<int> af(al), pf(pl);
      const long range = std::max(0L, std::max(al, pl) / 2 - 1);
      for (long i = 0; i < pl; ++i) {
        for (long j = std::max(i - range, 0L), l = std::min(i + range + 1, al); j < l; ++j) {
          if (lp[i] == la[j] && !af[j]) {
            af[j] = 1;
            pf[i] = 1;
            ++match;
            break;
          }
        }
      }
      if (!match) return false;
      long l = 0;
      for (long i = 0; i < pl; ++i) {
        if (pf[i] != 1) continue;
        long j = 0;
        for (j = l; j < al; ++j) {
          if (af[j] == 1) {
            l = j + 1;
            break;
          }
        }
        if (j < al && lp[i] != la[j]) ++transpos;
      }
      transpos /= 2;
      const double m = match;
      double dist = ((m / al) + (m / pl) + ((m - transpos) / match)) / 3.0;
      l = 0;
      for (long i = 0; i < std::min({al, pl, 4L}); ++i) {
        if (la[i] == lp[i]) ++l;
      }
      dist = (dist + (l * 0.1 * (1.0 - dist))) * 100.0;
      return dist > threshold;
    }
    default: {
      std::unordered_set<std::string> a, p;
      for (size_t i = 0; i + 1 < la.size(); ++i) a.insert(la.substr(i, 2));
      for (size_t i = 0; i + 1 < lp.size(); ++i) p.insert(lp.substr(i, 2));
      size_t both = 0;
      for (const std::string &k : p) both += a.count(k);
      return percentage(both * 2.0, a.size() + p.size()) > threshold;
    }
  }
}

static bool at_least_as_qualified(a_type_ptr a, a_type_ptr b) {
  const a_type_qualifier_set qa = f_get_type_qualifiers(a, TRUE), qb = f_get_type_qualifiers(b, TRUE);
  return (qb & ~qa & (TQ_CONST | TQ_VOLATILE)) == 0;
}

static bool arithmetic(a_type_ptr t) {
  t = bare(t);
  return t->kind == tk_integer || t->kind == tk_float;
}
static bool scoped_enum(a_type_ptr t) {
  t = bare(t);
  return t->kind == tk_integer && t->variant.integer.enum_type && t->variant.integer.is_scoped_enum;
}
static a_type_ptr element_of(a_type_ptr t) {
  a_type_ptr b = bare(t);
  return b->kind == tk_array ? b->variant.array.element_type : b->variant.pointer.type;
}
static bool pointer_or_array(a_type_ptr t) { return is_pointer(t) || bare(t)->kind == tk_array; }

static bool types_compatible(a_type_ptr arg, a_type_ptr param) {
  if (arg == NULL || param == NULL) return false;
  if (identical_types(arg, param)) return true;
  const bool ref = is_reference(param);
  if (ref) {
    if (!at_least_as_qualified(pointee(param), is_reference(arg) ? pointee(arg) : arg)) return false;
    param = pointee(param);
  }
  if (is_reference(arg)) arg = pointee(arg);
  a_type_ptr a = bare(arg), p = bare(param);
  if (a == p || identical_types(a, p)) return true;
  if (arithmetic(p) && arithmetic(a)) return !scoped_enum(p) && !scoped_enum(a);
  if (a->kind == tk_routine && is_pointer(p)) return identical_types(a, bare(pointee(p)));
  if (!pointer_or_array(a) || !pointer_or_array(p)) return false;
  if (ref && p->kind == tk_array) return identical_types(a, p);
  const bool continuously = !ref || is_const(param);
  a_type_ptr ae = element_of(arg), pe = element_of(param);
  if (!at_least_as_qualified(pe, ae)) return false;
  if (identical_types(bare(ae), bare(pe))) return true;
  if (C_mode()) return false;
  if (is_class(bare(pe)) && is_class(bare(ae))) return is_derived_from(bare(ae), bare(pe));
  if (!is_pointer(pe) || !is_pointer(ae)) return false;
  bool cont = continuously && is_const(pe);
  while (is_pointer(ae) && is_pointer(pe)) {
    a_type_ptr an = element_of(ae), pn = element_of(pe);
    if (!at_least_as_qualified(pn, an) || (f_get_type_qualifiers(pn, TRUE) != TQ_NONE && !cont)) return false;
    cont = cont && is_const(pn);
    if (identical_types(bare(pn), bare(an))) return true;
    ae = an;
    pe = pn;
  }
  return false;
}

static void suspicious_call(const Fn &f, an_expr_node_ptr e) {
  Call c;
  if (!as_call(e, c) || c.callee == NULL || c.callee == f.r) return;
  a_routine_ptr callee = c.callee;
  const size_t skip = 0;
  if (callee->special_kind == sfk_operator && callee->variant.opname_kind != onk_function_call &&
      callee->variant.opname_kind != onk_subscript && callee->variant.opname_kind != onk_new &&
      callee->variant.opname_kind != onk_delete && param_types(bare(callee->type)).size() <= 2) {
    return;
  }
  if (c.args.size() < 2) return;
  std::vector<std::string> pnames;
  std::vector<a_type_ptr> ptypes;
  a_scope_ptr body = callee->function_def_number != NULL_function_def_number && callee->defined
                         ? scope_for_routine_or_null(callee)
                         : NULL;
  if (body != NULL) {
    for (a_variable_ptr p = body->variant.routine.parameters; p != NULL; p = p->next) {
      if (p->is_this_parameter) continue;
      pnames.push_back(name_of(&p->source_corresp));
    }
  }
  a_type_ptr ft = bare(callee->type);
  size_t index = 0;
  for (a_param_type_ptr p = ft->variant.routine.extra_info->param_type_list; p != NULL; p = p->next, ++index) {
    ptypes.push_back(p->type);
    if (index >= pnames.size()) pnames.push_back(p->name != NULL ? p->name : "");
    else if (pnames[index].empty() && p->name != NULL) pnames[index] = p->name;
  }
  std::vector<std::string> anames;
  std::vector<a_type_ptr> atypes;
  for (size_t i = skip; i < c.args.size(); ++i) {
    an_expr_node_ptr a = strip(c.args[i]);
    if (a != NULL && a->kind == enk_variable && !c.args[i]->generated_default_arg) {
      anames.push_back(name_of(&a->variant.variable.ptr->source_corresp));
      atypes.push_back(a->variant.variable.ptr->type);
    } else if (a != NULL && a->kind == enk_routine) {
      anames.push_back(name_of(&a->variant.routine.ptr->source_corresp));
      atypes.push_back(a->variant.routine.ptr->type);
    } else {
      anames.push_back("");
      atypes.push_back(NULL);
    }
  }
  for (size_t i = 0; i < ptypes.size(); ++i) {
    for (size_t j = i + 1; j < ptypes.size(); ++j) {
      if (j >= anames.size()) continue;
      const size_t shortest = likeness().shortest;
      if (anames[i].size() < shortest || anames[j].size() < shortest || pnames[i].size() < shortest ||
          pnames[j].size() < shortest) {
        continue;
      }
      if (anames[i].empty() || anames[j].empty() || pnames[i].empty() || pnames[j].empty()) continue;
      if (!types_compatible(atypes[i], ptypes[j]) || !types_compatible(atypes[j], ptypes[i])) continue;
      bool swapped = false;
      for (int h = 0; h < 8 && !swapped; ++h) {
        if (!likeness().on[h]) continue;
        const bool a1p2 = similar(anames[j], pnames[i], h, true);
        const bool a2p1 = similar(anames[i], pnames[j], h, true);
        swapped = (a1p2 || a2p1) && !similar(anames[i], pnames[i], h, false) &&
                  !similar(anames[j], pnames[j], h, false);
      }
      if (!swapped) continue;
      auto ordinal = [](size_t n) {
        const char *s = n % 100 >= 11 && n % 100 <= 13 ? "th"
                        : n % 10 == 1 ? "st" : n % 10 == 2 ? "nd" : n % 10 == 3 ? "rd" : "th";
        return std::to_string(n) + s;
      };
      const std::string msg = ordinal(i + 1) + " argument '" + anames[i] + "' (passed to '" + pnames[i] +
                              "') looks like it might be swapped with the " + ordinal(j + 1) + ", '" +
                              anames[j] + "' (passed to '" + pnames[j] + "')";
      /* clang points at the name of what is called */
      a_source_position pos = c.function->expr_range.start;
      if (c.object != NULL || pos.seq == 0) pos = e->position;
      a_line_number line = 0;
      if (!tidy_in_primary(&pos, &line)) continue;
      size_t at = offset_of(&e->expr_range.start);
      const std::string &t = source_text();
      const std::string name = name_of(&callee->source_corresp);
      if (at != std::string::npos && !name.empty() && callee->special_kind == sfk_none) {
        const size_t paren = t.find('(', at);
        if (paren != std::string::npos) {
          size_t n = t.rfind(name, paren);
          if (n != std::string::npos && n >= at) {
            uint32_t l = 0;
            a_line_number l0 = 0;
            tidy_in_primary(&e->expr_range.start, &l0);
            l = (uint32_t)l0;
            for (size_t k = at; k < n; ++k) {
              if (t[k] == '\n') ++l;
            }
            const size_t ls = t.rfind('\n', n);
            push_sem_diag(EDG_SEM_PLAIN, "readability-suspicious-call-argument", l, 1, msg.c_str(), NULL);
            g_diags[g_diag_count - 1].col = (uint32_t)(n - (ls == std::string::npos ? 0 : ls + 1) + 1);
            continue;
          }
        }
      }
      tidy_report(&e->expr_range.start, "readability-suspicious-call-argument", msg.c_str());
    }
  }
}

/* ---- modernize-use-structured-binding ----------------------------------- */

static bool pair_like(a_type_ptr t) {
  t = bare(t);
  if (!is_class(t)) return false;
  a_field_ptr f = t->variant.class_struct_union.field_list;
  if (f == NULL) return std_record(t, "pair");
  for (; f != NULL; f = f->next) {
    const std::string n = name_of(&f->source_corresp);
    if (f->source_corresp.access != as_public || (n != "first" && n != "second")) return false;
  }
  return true;
}

/* by value / const value / reference / const reference */
static int transfer(a_type_ptr result, a_type_ptr origin) {
  if (result == NULL || origin == NULL) return -1;
  if (is_reference(result)) {
    if (bare(result)->variant.pointer.is_rvalue_reference) return -1;
    a_type_ptr to = pointee(result);
    if (bare(to) != bare(origin) && !identical_types(bare(to), bare(origin))) return -1;
    if (is_const(to)) return 3;
    return is_const(origin) ? -1 : 2;
  }
  if (bare(result) != bare(origin) && !identical_types(bare(result), bare(origin))) return -1;
  if (is_const(result)) return 1;
  return is_const(origin) ? -1 : 0;
}

/* `T x = p.first;` for variable `pair`; the field's declared type in `type`. */
static bool member_init(a_variable_ptr v, a_variable_ptr pair, const char *member, a_type_ptr *type) {
  if (v->storage_class == sc_static || v->is_constexpr || v->source_corresp.attributes != NULL ||
      v->init_kind != initk_dynamic || v->initializer.dynamic == NULL) {
    return false;
  }
  a_dynamic_init_ptr d = v->initializer.dynamic;
  an_expr_node_ptr e = NULL;
  if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) e = d->variant.expression;
  else if (d->kind == dik_constructor && d->variant.constructor.args != NULL &&
           d->variant.constructor.args->next == NULL) {
    e = d->variant.constructor.args;
  }
  e = strip(e);
  if (!is_operation(e, eok_dot_field)) return false;
  an_expr_node_ptr base = strip(operand(e, 0)), field = operand(e, 1);
  if (base == NULL || base->kind != enk_variable || base->variant.variable.ptr != pair) return false;
  if (field == NULL || field->kind != enk_field ||
      name_of(&field->variant.field.ptr->source_corresp) != member) {
    return false;
  }
  *type = field->variant.field.ptr->type;
  return true;
}

static void declared_in(a_statement_ptr s, std::vector<a_variable_ptr> &out) {
  if (s == NULL || s->kind != stmk_decl) return;
  for (an_il_entity_list_entry_ptr e = s->variant.decl.entities; e != NULL; e = e->next) {
    if (e->entity.kind == iek_variable) out.push_back((a_variable_ptr)e->entity.ptr);
  }
}

/* The next two variables declared, starting at statement `s`. */
static bool two_decls(a_statement_ptr s, a_variable_ptr out[2]) {
  std::vector<a_variable_ptr> vs;
  for (; s != NULL && vs.size() < 2; s = s->next) {
    if (s->kind != stmk_decl) {
      if (s->compiler_generated || s->kind == stmk_init) continue;
      break;
    }
    declared_in(s, vs);
  }
  if (vs.size() != 2) return false;
  out[0] = vs[0];
  out[1] = vs[1];
  return true;
}

static int count_uses(a_statement_ptr s, a_variable_ptr var) {
  int n = 0;
  Visit v;
  std::unordered_set<an_expr_node_ptr> seen;
  v.expr = [&](an_expr_node_ptr e) {
    if (e->kind == enk_variable && e->variant.variable.ptr == var && seen.insert(e).second) ++n;
  };
  walk_stmt(s, v);
  return n;
}

/* The hint is the declaration the fix writes, by transfer(). */
static void binding_report(a_source_position *pos, const char *how) {
  tidy_report(pos, "modernize-use-structured-binding", "use a structured binding to decompose a pair", how);
}

static const char *const binding_hints[] = {"auto", "const auto", "auto&", "const auto&"};

static void structured_binding(a_statement_ptr block) {
  if (!cpp17_mode) return;
  if (block->kind == stmk_range_based_for) {
    a_range_based_for_loop_ptr info = block->variant.range_based_for_loop.extra_info;
    a_statement_ptr body = block->variant.range_based_for_loop.statement;
    if (info == NULL || info->iterator == NULL || body == NULL || body->kind != stmk_block) return;
    a_variable_ptr pair = info->iterator;
    a_type_ptr pt = is_reference(pair->type) ? pointee(pair->type) : pair->type;
    if (!pair_like(pt)) return;
    a_variable_ptr two[2];
    if (!two_decls(body->variant.block.statements, two)) return;
    a_type_ptr t1 = NULL, t2 = NULL;
    if (!member_init(two[0], pair, "first", &t1) || !member_init(two[1], pair, "second", &t2)) return;
    const int c = transfer(pair->type, pt), c1 = transfer(two[0]->type, t1), c2 = transfer(two[1]->type, t2);
    if (c1 < 0 || c1 != c2 || (is_reference(pair->type) && c1 != c)) return;
    if (!is_reference(pair->type) && c1 != (is_const(pair->type) ? 1 : 0)) return;
    if (count_uses(body, pair) != 2) return;
    size_t at = offset_of(&block->position);
    if (at == std::string::npos) return;
    const std::string &t = source_text();
    size_t p = t.find('(', at);
    if (p == std::string::npos) return;
    ++p;
    while (p < t.size() && isspace((unsigned char)t[p])) ++p;
    a_line_number l = 0;
    if (!tidy_in_primary(&block->position, &l)) return;
    uint32_t line = (uint32_t)l;
    for (size_t i = at; i < p; ++i) {
      if (t[i] == '\n') ++line;
    }
    const size_t ls = t.rfind('\n', p);
    push_sem_diag(EDG_SEM_PLAIN, "modernize-use-structured-binding", line, 1,
                  "use a structured binding to decompose a pair", binding_hints[c1]);
    g_diags[g_diag_count - 1].col = (uint32_t)(p - (ls == std::string::npos ? 0 : ls + 1) + 1);
    return;
  }
  if (block->kind != stmk_block) return;
  std::vector<a_statement_ptr> list;
  for (a_statement_ptr s = block->variant.block.statements; s != NULL; s = s->next) list.push_back(s);
  for (size_t i = 0; i < list.size(); ++i) {
    a_statement_ptr s = list[i];
    std::vector<a_variable_ptr> vs;
    declared_in(s, vs);
    if (vs.size() == 1 && here(&vs[0]->source_corresp.decl_position)) {
      size_t next = i + 1;
      while (next < list.size() && list[next]->kind == stmk_init) ++next;
      a_variable_ptr pair = vs[0];
      a_type_ptr pt = is_reference(pair->type) ? pointee(pair->type) : pair->type;
      if (!pair_like(pt) || pair->storage_class == sc_static || pair->is_constexpr ||
          pair->has_parenthesized_initializer || pair->has_direct_braced_initializer ||
          pair->init_kind == initk_none) {
        continue;
      }
      a_variable_ptr two[2];
      a_type_ptr t1 = NULL, t2 = NULL;
      if (next >= list.size() || !two_decls(list[next], two)) continue;
      if (!member_init(two[0], pair, "first", &t1) || !member_init(two[1], pair, "second", &t2)) continue;
      const int c1 = transfer(two[0]->type, t1), c2 = transfer(two[1]->type, t2);
      int c = is_const(pair->type) ? 1 : 0;
      if (is_reference(pair->type)) c = is_const(pointee(pair->type)) ? 3 : 2;
      if (c1 < 0 || c1 != c2 || c != c1 || count_uses(block, pair) != 2) continue;
      a_decl_position_supplement_ptr d = pair->source_corresp.decl_pos_info;
      binding_report(d != NULL && d->specifiers_range.start.seq != 0 ? &d->specifiers_range.start
                                                                     : &pair->source_corresp.decl_position,
                     binding_hints[c1]);
      continue;
    }
    /* X x; Y y; std::tie(x, y) = pair; */
    if (s->kind != stmk_expr || s->expr == NULL || i == 0) continue;
    an_expr_node_ptr e = strip(s->expr);
    Call assign;
    if (!as_call(e, assign) || assign.object == NULL || assign.args.size() != 1 ||
        assign.callee == NULL || assign.callee->special_kind != sfk_operator ||
        assign.callee->variant.opname_kind != onk_assign) {
      continue;
    }
    an_expr_node_ptr lhs = assign.object;
    while (lhs != NULL && lhs->kind == enk_operation && lhs->variant.operation.kind != eok_call) {
      lhs = lhs->variant.operation.operands;
    }
    if (lhs != NULL && lhs->kind == enk_temp_init && lhs->variant.init.dynamic_init != NULL &&
        lhs->variant.init.dynamic_init->kind == dik_class_result_via_ctor) {
      lhs = lhs->variant.init.dynamic_init->variant.expression;
    }
    Call tie;
    if (!as_call(lhs, tie) || tie.callee == NULL || name_of(&tie.callee->source_corresp) != "tie" ||
        !in_std(&tie.callee->source_corresp) || tie.args.size() != 2) {
      continue;
    }
    an_expr_node_ptr rhs = strip(assign.args[0]);
    if (rhs == NULL || !pair_like(rhs->type)) continue;
    std::vector<a_variable_ptr> before;
    for (size_t j = i; j-- > 0 && before.size() < 2;) {
      if (list[j]->kind == stmk_init) continue;
      std::vector<a_variable_ptr> d;
      declared_in(list[j], d);
      if (d.empty()) break;
      before.insert(before.begin(), d.begin(), d.end());
    }
    if (before.size() != 2) continue;
    if (variable_of(tie.args[0]) != before[0] || variable_of(tie.args[1]) != before[1]) continue;
    binding_report(&e->expr_range.start, "tie");
  }
}

/* ---- misc-static-initialization-cycle ----------------------------------- */

struct Graph {
  struct Node {
    const void *decl;
    a_variable_ptr var; /* NULL for a function */
    std::vector<int> uses;
    int index = -1, low = 0;
    bool stacked = false;
  };
  std::vector<Node> nodes;
  std::unordered_map<const void *, int> ids;
  int add(const void *d, a_variable_ptr v) {
    auto it = ids.find(d);
    if (it != ids.end()) return it->second;
    const int id = (int)nodes.size();
    ids[d] = id;
    nodes.push_back({d, v, {}});
    return id;
  }
};

static bool static_storage(a_variable_ptr v) {
  return v->storage_class == sc_static || v->source_corresp.parent_scope == NULL ||
         v->source_corresp.parent_scope->kind == sck_file ||
         v->source_corresp.parent_scope->kind == sck_namespace ||
         v->source_corresp.parent_scope->kind == sck_class_struct_union ||
         v->storage_class == sc_unspecified;
}

static void static_init_cycle(Unit &u) {
  Graph g;
  std::unordered_map<const void *, Decls> decls;
  note_decls(il_header.primary_scope->source_sequence_list, decls);
  for (a_type_ptr t : u.types) {
    a_class_type_supplement_ptr supp = is_class(t) ? class_type_supp(t) : NULL;
    if (supp != NULL && supp->assoc_scope != NULL) note_decls(supp->assoc_scope->source_sequence_list, decls);
  }
  auto first_position = [&](const void *d, a_source_position otherwise) {
    auto it = decls.find(d);
    return it != decls.end() && it->second.first.seq != 0 && here(&it->second.first) ? it->second.first : otherwise;
  };
  auto collect = [&](int from, Visit &v) {
    v.expr = [&g, from](an_expr_node_ptr e) {
      if (e->kind == enk_variable) {
        a_variable_ptr x = e->variant.variable.ptr;
        if (!x->is_parameter && static_storage(x) && !x->is_this_parameter) {
          const int to = g.add(x, x);
          g.nodes[from].uses.push_back(to);
        }
      }
      Call c;
      if (as_call(e, c) && c.callee != NULL && c.callee->defined && here(&c.callee->source_corresp.decl_position)) {
        const int to = g.add(c.callee, NULL);
        g.nodes[from].uses.push_back(to);
      }
    };
  };
  struct Item {
    uint64_t at;
    a_variable_ptr var;
    a_routine_ptr fn;
  };
  std::vector<Item> items;
  auto key = [](a_source_position *p) { return ((uint64_t)p->seq << 16) | p->column; };
  for (const Var &v : u.vars) {
    a_source_position p = first_position(v.v, v.v->source_corresp.decl_position);
    items.push_back({key(&p), v.v, NULL});
  }
  for (const Fn &f : u.fns) {
    a_source_position p = first_position(f.r, f.r->source_corresp.decl_position);
    if (f.body != NULL) items.push_back({key(&p), NULL, f.r});
  }
  std::sort(items.begin(), items.end(), [](const Item &a, const Item &b) { return a.at < b.at; });
  for (const Item &it : items) {
    Visit v;
    if (it.var != NULL) {
      if (it.var->init_kind != initk_dynamic || it.var->initializer.dynamic == NULL) continue;
      const int id = g.add(it.var, it.var);
      collect(id, v);
      Visit *const outer = g_visit;
      g_visit = &v;
      an_expr_or_stmt_traversal_block tb;
      init_block(tb);
      traverse_dynamic_init(it.var->initializer.dynamic, &tb);
      g_visit = outer;
    } else {
      const int id = g.add(it.fn, NULL);
      collect(id, v);
      /* a local static's initializer is its own node */
      std::unordered_set<const void *> locals;
      v.init = [&](a_dynamic_init_ptr d) {
        a_variable_ptr lv = d->variable;
        if (lv == NULL || lv->storage_class != sc_static || !locals.insert(lv).second) return;
        const int local = g.add(lv, lv);
        Visit in;
        collect(local, in);
        Visit *const outer = g_visit;
        g_visit = &in;
        an_expr_or_stmt_traversal_block tb;
        init_block(tb);
        traverse_dynamic_init(d, &tb);
        g_visit = outer;
      };
      walk_body(it.fn, v);
    }
  }
  int counter = 0;
  std::vector<int> stack;
  std::function<void(int)> connect = [&](int n) {
    g.nodes[n].index = g.nodes[n].low = counter++;
    g.nodes[n].stacked = true;
    stack.push_back(n);
    for (size_t i = 0; i < g.nodes[n].uses.size(); ++i) {
      const int m = g.nodes[n].uses[i];
      if (g.nodes[m].index < 0) {
        connect(m);
        g.nodes[n].low = std::min(g.nodes[n].low, g.nodes[m].low);
      } else if (g.nodes[m].stacked) {
        g.nodes[n].low = std::min(g.nodes[n].low, g.nodes[m].index);
      }
    }
    if (g.nodes[n].low != g.nodes[n].index) return;
    std::vector<int> scc;
    for (;;) {
      const int m = stack.back();
      stack.pop_back();
      g.nodes[m].stacked = false;
      scc.push_back(m);
      if (m == n) break;
    }
    bool cycle = scc.size() > 1;
    for (int m : g.nodes[n].uses) cycle = cycle || m == n;
    if (!cycle) return;
    for (int m : scc) {
      a_variable_ptr x = g.nodes[m].var;
      if (x == NULL) continue;
      const std::string msg = "static variable initialization cycle detected involving '" +
                              name_of(&x->source_corresp) + "'";
      a_source_position at = first_position(x, x->source_corresp.decl_position);
      tidy_report(&at, "misc-static-initialization-cycle", msg.c_str());
      break;
    }
  };
  for (size_t n = 0; n < g.nodes.size(); ++n) {
    if (g.nodes[n].index < 0) connect((int)n);
  }
}

/* ---- readability-redundant-qualified-alias ------------------------------ */

/* `using X = ns::X;`, which `using ns::X;` says as well. */
static void qualified_alias(a_type_ptr alias) {
  a_source_correspondence *sc = &alias->source_corresp;
  if (!here(&sc->decl_position) || sc->attributes != NULL) return;
  const std::string n = name_of(sc);
  a_type_ptr target = alias->variant.typeref.type;
  while (target != NULL && target->kind == tk_typeref && target->source_corresp.name == NULL) {
    target = target->variant.typeref.type;
  }
  if (n.empty() || target == NULL) return;
  a_source_correspondence *tc = &target->source_corresp;
  if (name_of(tc) != n) return;
  size_t at = offset_of(&sc->decl_position);
  if (at == std::string::npos) return;
  const std::string &t = source_text();
  /* written `using X = a::b::X;` */
  size_t before = at;
  while (before > 0 && isspace((unsigned char)t[before - 1])) --before;
  if (before < 5 || t.compare(before - 5, 5, "using") != 0) return;
  size_t p = at + n.size();
  auto space = [&]() {
    while (p < t.size() && isspace((unsigned char)t[p])) ++p;
  };
  space();
  if (p >= t.size() || t[p] != '=') return;
  ++p;
  space();
  const size_t start = p;
  while (p < t.size() && (word_char(t[p]) || t[p] == ':')) ++p;
  const std::string written = t.substr(start, p - start);
  space();
  if (p >= t.size() || t[p] != ';') return;
  if (written.size() < n.size() + 2 ||
      written.compare(written.size() - n.size() - 2, std::string::npos, "::" + n) != 0) {
    return;
  }
  /* an alias template is not a candidate */
  size_t head = t.find_last_of(";{}", before - 5);
  head = head == std::string::npos ? 0 : head + 1;
  if (t.substr(head, before - 5 - head).find("template") != std::string::npos) return;
  /* at class scope a using-declaration only reaches into a base */
  const bool in_class = sc->is_class_member;
  if (in_class != (bool)tc->is_class_member) return;
  if (in_class && (sc->parent_scope == NULL || tc->parent_scope == NULL ||
                   !is_derived_from(sc->parent_scope->variant.assoc_type, tc->parent_scope->variant.assoc_type))) {
    return;
  }
  if (tc->is_local_to_function) return;
  if ((sc->is_class_member || sc->is_local_to_function) &&
      edg_tidy_option_bool("readability-redundant-qualified-alias", "OnlyNamespaceScope", FALSE)) {
    return;
  }
  tidy_report(&sc->decl_position, "readability-redundant-qualified-alias",
              "type alias is redundant; use a using-declaration instead");
}

/* ---- redundant 'typename' (candidates come from the token pass) --------- */

static void redundant_typename() {
  unsigned line = 0, col = 0;
  int needs20 = 0;
  const char *path = tidy_target_path();
  for (int i = 0; path != NULL && edgtidy_modern_typename_candidate(path, i, &line, &col, &needs20); ++i) {
    if (needs20 && std_version < 202002) continue;
    push_sem_diag(EDG_SEM_PLAIN, "readability-redundant-typename", line, 1, "redundant 'typename'", NULL);
    g_diags[g_diag_count - 1].col = col; /* already a byte column */
  }
}

/* ---- driver ------------------------------------------------------------- */

static void run(a_scope_ptr file) {
  static bool done = false;
  if (done || file != il_header.primary_scope) return;
  done = true;
  Unit u;
  collect_scope(file, NULL, u);

  /* lambda captures, so that a capture reads as the variable */
  for (const Fn &f : u.fns) {
    if (f.body == NULL) continue;
    Visit v;
    v.lambda = [](a_lambda_ptr lm) {
      for (a_lambda_capture_ptr c = lm->capture_list; c != NULL; c = c->next) {
        if (!c->is_init_capture && c->closure_field != NULL) g_captures[c->closure_field] = c->captured.variable;
      }
    };
    walk_body(f.r, v);
  }

  use_internal_linkage(u);
  non_const_parameter(u);
  use_string_view(u);
  static_init_cycle(u);
  redundant_typename();
  for (a_type_ptr a : u.aliases) qualified_alias(a);
  for (const Var &v : u.vars) reference_to_temporary(v.v);

  for (const Fn &f : u.fns) {
    if (f.body == NULL) continue;
    Visit v;
    v.expr = [&](an_expr_node_ptr e) {
      std_bit_expr(e);
      std_format_expr(e);
      string_view_expr(e);
      suspicious_call(f, e);
    };
    v.init = [](a_dynamic_init_ptr d) { string_view_init(d); };
    v.stmt = [](a_statement_ptr s) {
      check_block_for_loops(s);
      implicit_conversion_in_loop(s);
      structured_binding(s);
    };
    v.local = [](a_variable_ptr lv) { reference_to_temporary(lv); };
    v.type = [](a_type_ptr t) {
      if (t != NULL && t->kind == tk_typeref) qualified_alias(t);
    };
    walk_body(f.r, v);
    if (f.r->is_coroutine) coroutine_block(f.body->assoc_block);
    use_std_move(f);
  }
}

/* ---- modernize-use-auto: initializers clang's matcher does not see ---- */

static bool leaves_temporaries(an_expr_node_ptr e, int depth) {
  if (e == NULL || depth > 32) return false;
  if (e->kind == enk_temp_init || e->kind == enk_object_lifetime) return true;
  if (e->kind != enk_operation) return false;
  for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) {
    if (leaves_temporaries(o, depth + 1)) return true;
  }
  return false;
}

/* `std::string s = static_cast<std::string>("x")` and casts of what binds a
   temporary to a reference need cleanups, which hides the cast from clang. */
static void use_auto_hidden(a_statement_ptr s) {
  if (s->kind != stmk_init) return;
  a_dynamic_init_ptr d = s->variant.dynamic_init;
  a_variable_ptr v = d != NULL ? d->variable : NULL;
  if (v == NULL || v->compiler_generated || v->type == NULL) return;
  if (d->destructor == NULL && !(d->kind == dik_expression && leaves_temporaries(d->variant.expression, 0))) return;
  tidy_report(&v->source_corresp.decl_position, "modernize-use-auto", "withdrawn");
}

/* ---- modernize-replace-auto-ptr: a copy moves the pointer away ---- */

static bool is_auto_ptr(a_type_ptr t) {
  if (t == NULL) return false;
  t = skip_typerefs(t);
  if (t->kind != tk_class && t->kind != tk_struct) return false;
  const char *n = tidy_name(&t->source_corresp);
  return n != NULL && strcmp(n, "auto_ptr") == 0 && tidy_in_std(&t->source_corresp);
}

/* The variable or member copied from, if `a` is one. */
static void moved_from(an_expr_node_ptr a) {
  an_expr_node_ptr e = a;
  while (e != NULL && e->kind == enk_operation &&
         (e->variant.operation.kind == eok_reference_to || e->variant.operation.kind == eok_lvalue_adjust ||
          e->variant.operation.kind == eok_cast || e->variant.operation.kind == eok_base_class_cast ||
          e->variant.operation.kind == eok_ref_indirect)) {
    e = e->variant.operation.operands;
  }
  if (e == NULL) return;
  const bool named = e->kind == enk_variable ||
                     (e->kind == enk_operation && (e->variant.operation.kind == eok_dot_field ||
                                                   e->variant.operation.kind == eok_points_to_field));
  if (!named || !is_auto_ptr(e->type)) return;
  tidy_report(&e->expr_range.start, "modernize-replace-auto-ptr", "use std::move to transfer ownership");
}

static void auto_ptr_construct(a_dynamic_init_ptr d) {
  if (d == NULL || d->kind != dik_constructor) return;
  a_routine_ptr c = d->variant.constructor.ptr;
  if (c == NULL || !c->source_corresp.is_class_member || !is_auto_ptr((a_type_ptr)parent_class_of(c))) return;
  an_expr_node_ptr a = d->variant.constructor.args;
  if (a != NULL && a->next == NULL) moved_from(a);
}

static void auto_ptr_assign(an_expr_node_ptr e) {
  if (e->kind == enk_temp_init) auto_ptr_construct(e->variant.init.dynamic_init);
  if (e->kind != enk_operation) return;
  an_expr_node_ptr o = e->variant.operation.operands;
  if (o == NULL || o->kind != enk_routine || o->next == NULL || o->next->next == NULL) return;
  a_routine_ptr f = o->variant.routine.ptr;
  if (f == NULL || f->special_kind != sfk_operator || f->variant.opname_kind != onk_assign ||
      !f->source_corresp.is_class_member || !is_auto_ptr((a_type_ptr)parent_class_of(f))) return;
  moved_from(o->next->next);
}

static RegisterSem cleanup_reg([] {
  SemExtension e;
  e.statement = use_auto_hidden;
  e.expr = auto_ptr_assign;
  e.ctor = auto_ptr_construct;
  return e;
}());

static RegisterSem reg([] {
  SemExtension e;
  e.scope = run;
  return e;
}());

}  // namespace tidymod

/* ---- modernize-use-trailing-return-type: redeclarations ----------------- */

/* The routine's own position is one declaration; clang reports each. */
static void trailing_redeclarations(a_source_sequence_entry_ptr e) {
  for (; e != NULL; e = e->next) {
    if (e->entity.kind != iek_src_seq_secondary_decl) continue;
    a_src_seq_secondary_decl_ptr sec = (a_src_seq_secondary_decl_ptr)e->entity.ptr;
    if (sec->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)sec->entity.ptr;
    if (r == NULL || r->compiler_generated || (r->special_kind != sfk_none && r->special_kind != sfk_operator)) continue;
    if (r->is_template_function && !r->is_prototype_instantiation && !r->is_specialized) continue;
    a_type_ptr t = skip_typerefs(r->type);
    if (t == NULL || t->kind != tk_routine || t->variant.routine.return_type == NULL ||
        skip_typerefs(t->variant.routine.return_type)->kind == tk_void) {
      continue;
    }
    a_source_position pos = sec->decl_position;
    tidy_report(&pos, "modernize-use-trailing-return-type", "use a trailing return type for this function");
  }
}

static RegisterSem trailing_reg([] {
  SemExtension e;
  e.scope = [](a_scope_ptr s) { trailing_redeclarations(s->source_sequence_list); };
  return e;
}());
