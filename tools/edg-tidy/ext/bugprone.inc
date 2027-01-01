/* bugprone: semantic checks, included into edg_tidy_bridge.cc. */

#include <algorithm>
#include <set>

namespace tidymod {
static std::string type_text(a_type_ptr t);
static bool declaration_says(a_source_position *pos, const char *word);
}

namespace bp {

/* ---- types ---- */

static a_type_ptr skip(a_type_ptr t) { return t == NULL ? NULL : skip_typerefs(t); }

static bool is_class(a_type_ptr t) {
  return t != NULL && (t->kind == tk_class || t->kind == tk_struct || t->kind == tk_union);
}

static bool is_ref(a_type_ptr t) {
  t = skip(t);
  return t != NULL && t->kind == tk_pointer &&
         (t->variant.pointer.is_reference || t->variant.pointer.is_rvalue_reference);
}

static a_type_ptr deref(a_type_ptr t) {
  return is_ref(t) ? skip(t)->variant.pointer.type : t;
}

static a_type_ptr pointee(a_type_ptr t) {
  t = skip(t);
  return (t != NULL && t->kind == tk_pointer && !is_ref(t)) ? t->variant.pointer.type : NULL;
}

static bool is_enum(a_type_ptr t) {
  t = skip(t);
  return t != NULL && t->kind == tk_integer && t->variant.integer.enum_type;
}

/* A scoped enumeration keeps its enumerators in a scope of its own. */
static a_constant_ptr enumerators(a_type_ptr t) {
  t = skip(t);
  if (!t->variant.integer.is_scoped_enum) return t->variant.integer.enum_info.constant_list;
  a_scope_ptr s = t->variant.integer.enum_info.assoc_scope;
  return s != NULL ? s->constants : NULL;
}

static bool is_bool(a_type_ptr t) {
  t = skip(t);
  return t != NULL && t->kind == tk_integer && t->variant.integer.bool_type;
}

/* An integer that is neither bool nor an enumeration. */
static bool is_plain_int(a_type_ptr t) {
  t = skip(t);
  return t != NULL && t->kind == tk_integer && !t->variant.integer.bool_type &&
         !t->variant.integer.enum_type;
}

static const char *name_of(a_source_correspondence *sc) {
  const char *n = tidy_name(sc);
  return n != NULL ? n : "";
}

/* Declared directly in namespace std, inline namespaces included. */
static bool in_std(a_source_correspondence *sc) {
  if (sc->is_class_member) return false;
  for (a_scope_ptr s = sc->parent_scope; s != NULL && s->kind == sck_namespace;) {
    a_namespace_ptr ns = s->variant.assoc_namespace;
    if (strcmp(name_of(&ns->source_corresp), "std") == 0) return true;
    s = ns->source_corresp.parent_scope;
  }
  return false;
}

static bool std_class(a_type_ptr t, const char *name) {
  t = skip(t);
  return is_class(t) && strcmp(name_of(&t->source_corresp), name) == 0 && in_std(&t->source_corresp);
}

/* hasAnyName: `::a::b` is the whole name, `b` or `a::b` its end. `qualified`
   starts with `::`. */
static bool tidy_has_name(const std::vector<std::string> &names, const std::string &qualified) {
  for (const std::string &n : names) {
    if (n.rfind("::", 0) == 0) {
      if (qualified == n) return true;
      continue;
    }
    const std::string end = "::" + n;
    if (qualified.size() >= end.size() && qualified.compare(qualified.size() - end.size(), end.size(), end) == 0) {
      return true;
    }
  }
  return false;
}

static a_template_arg_ptr targs(a_type_ptr t) {
  t = skip(t);
  if (!is_class(t)) return NULL;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  return supp != NULL ? supp->template_arg_list : NULL;
}

static a_type_ptr first_type_arg(a_type_ptr t) {
  a_template_arg_ptr a = targs(t);
  return (a != NULL && a->kind == tak_type) ? a->variant.type : NULL;
}

static std::string type_str(a_type_ptr t);

static const char *int_name(an_integer_kind k) {
  switch (k) {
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

/* The type as clang would spell it, for the common cases. */
static std::string type_str(a_type_ptr t) {
  if (t == NULL) return "?";
  if (t->kind == tk_typeref && t->source_corresp.name != NULL) {
    std::string n = name_of(&t->source_corresp);
    return in_std(&t->source_corresp) && n.find("::") == std::string::npos ? "std::" + n : n;
  }
  t = skip(t);
  switch (t->kind) {
    case tk_void: return "void";
    case tk_integer:
      if (t->variant.integer.bool_type) return "bool";
      if (t->variant.integer.enum_type) return name_of(&t->source_corresp);
      if (t->variant.integer.int_kind == ik_char) return "char";
      if (t->variant.integer.wchar_t_type) return "wchar_t";
      return int_name(t->variant.integer.int_kind);
    case tk_float:
      return t->variant.float_kind == fk_float ? "float"
             : t->variant.float_kind == fk_double ? "double" : "long double";
    case tk_pointer: {
      std::string in = type_str(t->variant.pointer.type);
      const bool k = (f_get_type_qualifiers(t->variant.pointer.type, TRUE) & TQ_CONST) != 0;
      if (k && in.compare(0, 6, "const ") != 0) in = "const " + in;
      const char *suffix = t->variant.pointer.is_reference ? "&"
                           : t->variant.pointer.is_rvalue_reference ? "&&" : "*";
      if (!in.empty() && in.back() == '*') return in + suffix;
      return in + " " + suffix;
    }
    case tk_class:
    case tk_struct:
    case tk_union: {
      std::string n = name_of(&t->source_corresp);
      if (in_std(&t->source_corresp)) n = "std::" + n;
      a_template_arg_ptr a = targs(t);
      if (a != NULL) {
        n += "<";
        for (bool first = true; a != NULL; a = a->next, first = false) {
          if (a->kind != tak_type) break;
          if (!first) n += ", ";
          n += type_str(a->variant.type);
        }
        n += ">";
      }
      return n;
    }
    default: return "?";
  }
}

/* The quoted type, with `(aka ...)` when a typedef hides it. */
static std::string quoted(a_type_ptr t) {
  std::string s = "'" + type_str(t) + "'";
  if (t != NULL && t->kind == tk_typeref) {
    const std::string c = type_str(skip(t));
    if ("'" + c + "'" != s) s += " (aka '" + c + "')";
  }
  return s;
}

/* ---- expressions ---- */

static bool is_op(an_expr_node_ptr e, an_expr_operator_kind k) {
  return e != NULL && e->kind == enk_operation && e->variant.operation.kind == k;
}

static an_expr_node_ptr operands(an_expr_node_ptr e) {
  return (e != NULL && e->kind == enk_operation) ? e->variant.operation.operands : NULL;
}

/* A folded constant keeps the expression it came from. */
static an_expr_node_ptr unfold(an_expr_node_ptr e) {
  if (e != NULL && e->kind == enk_constant && e->variant.constant.ptr != NULL) {
    an_expr_node_ptr from = e->variant.constant.ptr->expr;
    if (from != NULL && from != e && from->kind == enk_operation) return from;
  }
  return e;
}

/* Behind lifetimes, parentheses and implicit conversions. */
static an_expr_node_ptr strip(an_expr_node_ptr e) {
  for (int guard = 0; e != NULL && guard < 32; ++guard) {
    if (e->kind == enk_object_lifetime) {
      e = e->variant.object_lifetime.expr;
      continue;
    }
    an_expr_node_ptr w = tidy_as_written(unfold(e));
    if (w == e) break;
    e = w;
  }
  return e;
}

/* The routine a call names, or NULL. */
static a_routine_ptr callee_of(an_expr_node_ptr call) {
  if (call == NULL || call->kind != enk_operation) return NULL;
  const an_expr_operator_kind k = call->variant.operation.kind;
  if (k != eok_call && k != eok_dot_member_call && k != eok_points_to_member_call) return NULL;
  an_expr_node_ptr f = call->variant.operation.operands;
  while (f != NULL && f->kind == enk_operation &&
         (f->variant.operation.kind == eok_parens || f->variant.operation.kind == eok_cast ||
          f->variant.operation.kind == eok_address_of)) {
    f = f->variant.operation.operands;
  }
  return (f != NULL && f->kind == enk_routine) ? f->variant.routine.ptr : NULL;
}

/* The first explicit argument of a call. */
static an_expr_node_ptr args_of(an_expr_node_ptr call) {
  an_expr_node_ptr a = operands(call);
  if (a == NULL) return NULL;
  a = a->next;
  if (call->variant.operation.kind != eok_call && a != NULL) a = a->next; /* object */
  return a;
}

static an_expr_node_ptr object_of(an_expr_node_ptr call) {
  an_expr_node_ptr a = operands(call);
  if (a == NULL || call->variant.operation.kind == eok_call) return NULL;
  return a->next;
}

static bool const_int(an_expr_node_ptr e, long long *out) {
  e = strip(e);
  if (e == NULL || e->kind != enk_constant) return false;
  a_constant_ptr c = e->variant.constant.ptr;
  if (c == NULL || c->kind != ck_integer || skip(c->type)->kind != tk_integer) return false;
  a_host_large_integer v = 0;
  a_boolean err = FALSE;
  conv_integer_value_to_host_large_integer(
      &c->variant.integer_value, int_kind_is_signed[(int)skip(c->type)->variant.integer.int_kind],
      &v, &err);
  *out = v;
  return !err;
}

static a_type_ptr function_return(a_routine_ptr r) {
  a_type_ptr t = skip(r->type);
  return (t != NULL && t->kind == tk_routine) ? t->variant.routine.return_type : NULL;
}

static a_param_type_ptr param_types(a_routine_ptr r) {
  a_type_ptr t = skip(r->type);
  if (t == NULL || t->kind != tk_routine || t->variant.routine.extra_info == NULL) return NULL;
  return t->variant.routine.extra_info->param_type_list;
}

static a_type_ptr owner_of(a_routine_ptr r) {
  return r->source_corresp.is_class_member ? parent_class_of(r) : NULL;
}

/* A template instantiation repeats what its pattern already said. */
static bool is_instance(a_routine_ptr r) {
  return r->is_template_function && !r->is_specialized && !r->is_prototype_instantiation;
}

/* ---- walking ---- */

struct Visitor {
  virtual void expr(an_expr_node_ptr) {}
  virtual void stmt(a_statement_ptr) {}
  virtual void init(a_variable_ptr, a_dynamic_init_ptr) {}
  virtual void construct(a_dynamic_init_ptr) {}
  /* An element of a braced aggregate, before it is walked. */
  virtual void element(a_dynamic_init_ptr) {}
  virtual void enter_try(a_try_supplement_ptr) {}
  virtual void leave_try() {}
  virtual ~Visitor() {}
};

struct Walker {
  Visitor &v;
  std::unordered_set<const void *> seen;
  int depth = 0;

  explicit Walker(Visitor &vis) : v(vis) {}

  void constant(a_constant_ptr c) {
    if (c == NULL) return;
    if (c->expr != NULL && (c->expr->kind == enk_operation || c->expr->kind == enk_temp_init)) expr(c->expr);
    /* A folded cast keeps what was written one constant down. */
    if (c->expr != NULL && c->expr->kind == enk_constant && c->expr->variant.constant.ptr != c) {
      constant(c->expr->variant.constant.ptr);
    }
    if (c->kind == ck_aggregate) {
      for (a_constant_ptr m = c->variant.aggregate.first_constant; m != NULL; m = m->next) {
        if (m->kind == ck_dynamic_init) v.element(m->variant.dynamic_init.ptr);
        constant(m);
      }
    } else if (c->kind == ck_dynamic_init) {
      dynamic(c->variant.dynamic_init.ptr);
    }
  }

  void lambda(a_lambda_ptr l) {
    if (l == NULL || l->lambda_routine == NULL) return;
    body(l->lambda_routine);
  }

  void dynamic(a_dynamic_init_ptr d) {
    if (d == NULL) return;
    switch (d->kind) {
      case dik_expression:
      case dik_class_result_via_ctor: expr(d->variant.expression); break;
      case dik_constructor:
        v.construct(d);
        for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) expr(a);
        break;
      case dik_constant:
      case dik_nonconstant_aggregate: constant(d->variant.constant.ptr); break;
      case dik_lambda:
        lambda(d->variant.constant.lambda);
        constant(d->variant.constant.ptr);
        break;
      case dik_bitwise_copy: expr(d->variant.bitwise_copy.source); break;
      default: break;
    }
  }

  void expr(an_expr_node_ptr e) {
    if (e == NULL || depth > 400) return;
    ++depth;
    v.expr(e);
    switch (e->kind) {
      case enk_operation:
        for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) expr(o);
        break;
      case enk_constant: {
        an_expr_node_ptr from = unfold(e);
        if (from != e) expr(from);
        break;
      }
      case enk_object_lifetime: expr(e->variant.object_lifetime.expr); break;
      case enk_temp_init: dynamic(e->variant.init.dynamic_init); break;
      case enk_lambda: lambda(e->variant.init.source.lambda); break;
      case enk_new_delete: {
        a_new_delete_supplement_ptr nd = e->variant.new_delete;
        if (nd != NULL) {
          for (an_expr_node_ptr a = nd->arg; a != NULL; a = a->next) expr(a);
          if (nd->dynamic_init != NULL) dynamic(nd->dynamic_init);
        }
        break;
      }
      case enk_throw:
        if (e->variant.throw_info != NULL) {
          dynamic(e->variant.throw_info->dynamic_init);
        }
        break;
      case enk_condition:
        if (e->variant.condition != NULL) {
          statement(e->variant.condition->initialization);
          tidy_condition_decls(e->variant.condition->initialization, [&](a_dynamic_init_ptr d) { dynamic(d); });
          dynamic(e->variant.condition->dynamic_init);
          expr(e->variant.condition->expr);
        }
        break;
      default: break;
    }
    --depth;
  }

  void statement(a_statement_ptr s) {
    if (s == NULL) return;
    v.stmt(s);
    switch (s->kind) {
      case stmk_block:
        if (s->variant.block.extra_info != NULL) {
          declared(s->variant.block.extra_info->assoc_scope);
        }
        list(s->variant.block.statements);
        break;
      case stmk_expr: expr(s->expr); break;
      case stmk_if:
        expr(s->expr);
        statement(s->variant.if_stmt.then_statement);
        statement(s->variant.if_stmt.else_statement);
        break;
      case stmk_constexpr_if:
        expr(s->expr);
        if (s->variant.constexpr_if != NULL) {
          statement(s->variant.constexpr_if->then_statement);
          statement(s->variant.constexpr_if->else_statement);
        }
        break;
      case stmk_while:
      case stmk_end_test_while:
        expr(s->expr);
        statement(s->variant.loop_statement);
        break;
      case stmk_for:
        if (s->variant.for_loop.extra_info != NULL) {
          statement(s->variant.for_loop.extra_info->initialization);
          expr(s->variant.for_loop.extra_info->increment);
        }
        expr(s->expr);
        statement(s->variant.for_loop.statement);
        break;
      case stmk_range_based_for: {
        a_range_based_for_loop_ptr r = s->variant.range_based_for_loop.extra_info;
        if (r != NULL && r->range != NULL) variable(r->range);
        statement(s->variant.range_based_for_loop.statement);
        break;
      }
      case stmk_switch:
        expr(s->expr);
        statement(s->variant.switch_stmt.body_statement);
        break;
      case stmk_return:
        expr(s->expr);
        dynamic(s->variant.return_dynamic_init);
        break;
      case stmk_decl:
        for (an_il_entity_list_entry_ptr en = s->variant.decl.entities; en != NULL; en = en->next) {
          if (en->entity.kind == iek_variable && en->entity.ptr != NULL) {
            variable((a_variable_ptr)en->entity.ptr);
          }
        }
        break;
      case stmk_init: {
        a_dynamic_init_ptr d = s->variant.dynamic_init;
        if (d != NULL && d->variable != NULL) {
          variable(d->variable);
        } else {
          dynamic(d);
        }
        break;
      }
      case stmk_try_block:
        if (s->variant.try_block != NULL) {
          v.enter_try(s->variant.try_block);
          statement(s->variant.try_block->statement);
          v.leave_try();
          for (a_handler_ptr h = s->variant.try_block->handlers; h != NULL; h = h->next) {
            statement(h->statement);
          }
        }
        break;
      default: break;
    }
  }

  void list(a_statement_ptr s) {
    for (; s != NULL; s = s->next) statement(s);
  }

  void variable(a_variable_ptr var) {
    if (!seen.insert(var).second) return;
    if (var->init_kind == initk_dynamic) {
      v.init(var, var->initializer.dynamic);
      dynamic(var->initializer.dynamic);
    } else if (var->init_kind == initk_static) {
      v.init(var, NULL);
      constant(var->initializer.constant);
    } else {
      v.init(var, NULL);
    }
  }

  /* A variable with no run-time initializer may have no statement of its own. */
  void declared(a_scope_ptr scope) {
    if (scope == NULL) return;
    for (a_variable_ptr var = scope->variables; var != NULL; var = var->next) {
      if (var->init_kind != initk_dynamic) variable(var);
    }
  }

  void body(a_routine_ptr r) {
    if (!seen.insert(r).second) return;
    if (!r->defined || r->function_def_number == NULL_function_def_number || r->is_defaulted ||
        r->is_deleted) {
      return;
    }
    a_scope_ptr f = scope_for_routine_or_null(r);
    if (f == NULL) return;
    for (a_constructor_init_ptr ci = f->variant.routine.constructor_inits; ci != NULL;
         ci = ci->next) {
      dynamic(ci->initializer);
    }
    declared(f);
    statement(f->assoc_block);
  }
};

/* ---- exceptions ---- */

/* Does a handler of `t` catch an exception of type `thrown`? NULL is `...`. */
static bool catches(a_try_supplement_ptr t, a_type_ptr thrown) {
  for (a_handler_ptr h = t->handlers; h != NULL; h = h->next) {
    if (h->parameter == NULL) return true;
    if (thrown == NULL) continue;
    a_type_ptr ht = skip(deref(h->parameter->type));
    a_type_ptr th = skip(deref(thrown));
    if (ht == th || (th != NULL && is_class(th) && is_class(ht) && is_derived_from(th, ht))) {
      return true;
    }
  }
  return false;
}

/* Would a handler here catch std::bad_alloc? */
static bool catches_bad_alloc(a_try_supplement_ptr t) {
  for (a_handler_ptr h = t->handlers; h != NULL; h = h->next) {
    if (h->parameter == NULL) return true;
    a_type_ptr ht = skip(deref(h->parameter->type));
    if (is_class(ht) && (std_class(ht, "bad_alloc") || std_class(ht, "exception"))) return true;
  }
  return false;
}

/* 1 when declared noexcept/throw(), -1 when declared potentially throwing,
   0 when nothing is declared. */
static int declared_noexcept(a_routine_ptr r) {
  a_type_ptr t = skip(r->type);
  if (t == NULL || t->kind != tk_routine || t->variant.routine.extra_info == NULL) return 0;
  an_exception_specification_ptr es = t->variant.routine.extra_info->exception_specification;
  if (es == NULL || es->compiler_generated || es->indeterminate) return 0;
  if (es->is_noexcept) {
    a_constant_ptr c = es->variant.noexcept_arg;
    if (c == NULL) return 1;
    if (c->kind != ck_integer) return 0;
    a_host_large_integer val = 0;
    a_boolean err = FALSE;
    conv_integer_value_to_host_large_integer(&c->variant.integer_value, FALSE, &val, &err);
    return val != 0 ? 1 : -1;
  }
  return es->variant.exception_specification_type_list == NULL ? 1 : -1;
}

static bool is_move_member(a_routine_ptr r) {
  a_type_ptr o = owner_of(r);
  a_param_type_ptr p = param_types(r);
  if (o == NULL || p == NULL) return false;
  if (!(r->special_kind == sfk_constructor ||
        (r->special_kind == sfk_operator && r->variant.opname_kind == onk_assign))) {
    return false;
  }
  a_type_ptr pt = skip(p->type);
  return pt != NULL && pt->kind == tk_pointer && pt->variant.pointer.is_rvalue_reference &&
         skip(pt->variant.pointer.type) == skip(o);
}

/* The names of a `,`- or `;`-separated option. */
static std::set<std::string> name_set(const char *check, const char *option, const char *def) {
  std::set<std::string> out;
  for (const std::string &item : tidy_option_items(check, option, def)) {
    for (size_t at = 0; at <= item.size();) {
      size_t end = item.find(',', at);
      if (end == std::string::npos) end = item.size();
      size_t a = at, b = end;
      while (a < b && item[a] == ' ') ++a;
      while (b > a && item[b - 1] == ' ') --b;
      if (b > a) out.insert(item.substr(a, b - a));
      at = end + 1;
    }
  }
  return out;
}

/* A thrown type as IgnoredExceptions names it: without its scope. */
static bool ignored_exception(const std::set<std::string> &ignored, a_type_ptr t) {
  if (ignored.empty() || t == NULL) return false;
  a_type_ptr u = skip(deref(t));
  return (is_class(u) || is_enum(u)) && ignored.count(name_of(&u->source_corresp)) != 0;
}

static bool is_main(a_routine_ptr r) {
  return strcmp(name_of(&r->source_corresp), "main") == 0 && !r->source_corresp.is_class_member;
}

/* Functions that must not throw by what they are, for unsafe-to-allow-exceptions. */
static bool must_not_throw(a_routine_ptr r) {
  if (r->special_kind == sfk_destructor || is_move_member(r)) return true;
  static const std::set<std::string> swaps =
      name_set("bugprone-unsafe-to-allow-exceptions", "CheckedSwapFunctions", "swap;iter_swap;iter_move");
  return (swaps.count(name_of(&r->source_corresp)) != 0 && param_types(r) != NULL) || is_main(r);
}

/* Whether exception-escape looks at `r`, given what it declares. */
static bool checked_for_escape(a_routine_ptr r, int spec) {
  const char *check = "bugprone-exception-escape";
  static const bool destructors = edg_tidy_option_bool(check, "CheckDestructors", TRUE);
  static const bool moves = edg_tidy_option_bool(check, "CheckMoveMemberFunctions", TRUE);
  static const bool mains = edg_tidy_option_bool(check, "CheckMain", TRUE);
  static const bool nothrows = edg_tidy_option_bool(check, "CheckNothrowFunctions", TRUE);
  static const std::set<std::string> swaps = name_set(check, "CheckedSwapFunctions", "swap,iter_swap,iter_move");
  static const std::set<std::string> others = name_set(check, "FunctionsThatShouldNotThrow", "");
  const std::string n = name_of(&r->source_corresp);
  return (destructors && r->special_kind == sfk_destructor) || (moves && is_move_member(r)) ||
         (mains && is_main(r)) || (nothrows && (spec == 1 || r->special_kind == sfk_destructor)) ||
         swaps.count(n) != 0 || others.count(n) != 0;
}

/* TreatFunctionsWithoutSpecificationAsThrowing: a call of `r` may throw
   anything, as far as the option says. */
static bool assumed_throwing(a_routine_ptr r, int spec) {
  static const int mode = [] {
    const char *v = edg_tidy_option("bugprone-exception-escape", "TreatFunctionsWithoutSpecificationAsThrowing");
    return v == NULL ? 0 : strcmp(v, "All") == 0 ? 2 : strcmp(v, "OnlyUndefined") == 0 ? 1 : 0;
  }();
  return mode != 0 && spec == 0 && !r->compiler_generated && r->special_kind != sfk_destructor &&
         (mode == 2 || !r->defined);
}

/* Can an exception leave the body of `r`? */
struct Throws : Visitor {
  std::vector<a_try_supplement_ptr> tries;
  std::unordered_set<const void *> &active;
  bool found = false;
  explicit Throws(std::unordered_set<const void *> &a) : active(a) {}

  void enter_try(a_try_supplement_ptr t) override { tries.push_back(t); }
  void leave_try() override { tries.pop_back(); }

  void thrown(a_type_ptr t) {
    for (a_try_supplement_ptr s : tries) {
      if (catches(s, t)) return;
    }
    found = true;
  }

  void expr(an_expr_node_ptr e) override;
  void construct(a_dynamic_init_ptr d) override { called(d->variant.constructor.ptr); }
  void called(a_routine_ptr r);
};

static std::vector<a_type_ptr> escaping(a_routine_ptr r, std::unordered_set<const void *> &active);

void Throws::expr(an_expr_node_ptr e) {
  if (e->kind == enk_throw) {
    a_throw_supplement_ptr ts = e->variant.throw_info;
    if (ts != NULL && ts->type != NULL) thrown(ts->type);
  } else if (a_routine_ptr r = callee_of(e)) {
    if (!r->is_virtual) called(r);
  }
}

void Throws::called(a_routine_ptr r) {
  if (r == NULL || declared_noexcept(r) == 1) return;
  for (a_type_ptr t : escaping(r, active)) thrown(t);
}

/* The types a defined function can let out, as far as its own unit shows. */
struct Escapes : Throws {
  std::vector<a_type_ptr> types;
  using Throws::Throws;
  void note(a_type_ptr t) {
    for (a_try_supplement_ptr s : tries) {
      if (catches(s, t)) return;
    }
    types.push_back(t);
  }
  void expr(an_expr_node_ptr e) override {
    if (e->kind == enk_throw) {
      a_throw_supplement_ptr ts = e->variant.throw_info;
      if (ts != NULL && ts->type != NULL) note(ts->type);
    } else if (a_routine_ptr r = callee_of(e)) {
      if (!r->is_virtual) inner(r);
    }
  }
  void construct(a_dynamic_init_ptr d) override { inner(d->variant.constructor.ptr); }
  void inner(a_routine_ptr r) {
    if (r == NULL || declared_noexcept(r) == 1) return;
    if (assumed_throwing(r, declared_noexcept(r))) note(NULL);
    for (a_type_ptr t : escaping(r, active)) note(t);
  }
};

static std::unordered_set<const void *> throws_nothing, throws_something;
static std::vector<std::pair<const void *, std::vector<a_type_ptr>>> thrown_by;
/* Times recursion was cut short; a result computed across a cut is not kept. */
static unsigned escape_cuts = 0;

static std::vector<a_type_ptr> escaping(a_routine_ptr r, std::unordered_set<const void *> &active) {
  if (throws_nothing.count(r) != 0) return {};
  if (throws_something.count(r) != 0) {
    for (const auto &k : thrown_by) {
      if (k.first == r) return k.second;
    }
  }
  if (active.size() >= 64 || !active.insert(r).second) {
    ++escape_cuts;
    return {};
  }
  const unsigned cuts = escape_cuts;
  Escapes es(active);
  Walker w(es);
  w.body(r);
  active.erase(r);
  std::vector<a_type_ptr> out;
  for (a_type_ptr t : es.types) {
    bool known = false;
    for (a_type_ptr o : out) known = known || o == t;
    if (!known) out.push_back(t);
  }
  if (cuts == escape_cuts) {
    if (out.empty()) {
      throws_nothing.insert(r);
    } else {
      throws_something.insert(r);
      thrown_by.emplace_back(r, out);
    }
  }
  return out;
}

static void check_exception_escape(a_routine_ptr r) {
  const int spec = declared_noexcept(r);
  if (spec == -1) {
    if (must_not_throw(r)) {
      char msg[256];
      snprintf(msg, sizeof(msg),
               "function '%s%s' should not throw exceptions but it is still marked as potentially throwing",
               r->special_kind == sfk_destructor ? "~" : "",
               r->special_kind == sfk_constructor || r->special_kind == sfk_destructor
                   ? name_of(&owner_of(r)->source_corresp)
               : r->special_kind == sfk_operator ? "operator="
                                                 : name_of(&r->source_corresp));
      tidy_report(&r->source_corresp.decl_position, "bugprone-unsafe-to-allow-exceptions", msg);
    }
    return;
  }
  if (!checked_for_escape(r, spec)) return;
  std::unordered_set<const void *> active;
  static const std::set<std::string> ignored = name_set("bugprone-exception-escape", "IgnoredExceptions", "");
  const std::vector<a_type_ptr> out = escaping(r, active);
  if (std::all_of(out.begin(), out.end(), [&](a_type_ptr t) { return ignored_exception(ignored, t); })) return;
  std::string n = r->special_kind == sfk_destructor ? "~" : "";
  if (r->special_kind == sfk_constructor || r->special_kind == sfk_destructor) {
    n += name_of(&owner_of(r)->source_corresp);
  } else if (r->special_kind == sfk_operator) {
    n = "operator=";
  } else {
    n = name_of(&r->source_corresp);
  }
  const std::string msg =
      "an exception may be thrown in function '" + n + "' which should not throw exceptions";
  tidy_report(&r->source_corresp.decl_position, "bugprone-exception-escape", msg.c_str());
}

static void enum_member(a_type_ptr t, const a_source_position &name);
static void check_captured_this(a_type_ptr t);
#include "bugprone_types.inc"
#include "bugprone_body.inc"

/* A comparison that depends on a template argument is seen only here. */
struct InstanceChecks : Visitor {
  void expr(an_expr_node_ptr e) override {
    if (e->kind == enk_operation) check_pmf_compare(e);
  }
};

static void on_routine(a_routine_ptr r, a_type_ptr owner) {
  if (r->compiler_generated) return;
  if (is_instance(r)) {
    a_line_number at_line = 0;
    static std::unordered_set<const void *> walked;
    if (!tidy_in_primary(&r->source_corresp.decl_position, &at_line) || !walked.insert(r).second) return;
    InstanceChecks c;
    Walker w(c);
    ++g_in_instance;
    w.body(r);
    --g_in_instance;
    return;
  }
  a_line_number line = 0;
  if (!tidy_in_primary(&r->source_corresp.decl_position, &line)) return;
  static std::unordered_set<const void *> done;
  if (!done.insert(r).second) return;
  check_exception_escape(r);
  check_enum_inits(r);
  check_setter(r);
  BodyChecks c;
  c.routine = r;
  Walker w(c);
  w.body(r);
}

static void on_scope(a_scope_ptr s) {
  if (s->kind != sck_file && s->kind != sck_namespace) return;
  BodyChecks c;
  Walker w(c);
  for (a_variable_ptr v = s->variables; v != NULL; v = v->next) {
    a_line_number line = 0;
    if (!v->compiler_generated && tidy_in_primary(&v->source_corresp.decl_position, &line)) {
      w.variable(v);
    }
  }
}

/* The floating variables `e` names, or, with `written`, those it assigns. */
static void float_variables(an_expr_node_ptr e, bool written, std::vector<a_variable_ptr> &out) {
  for (; e != NULL; e = e->next) {
    if (e->kind == enk_variable && !written) {
      a_variable_ptr v = e->variant.variable.ptr;
      a_type_ptr t = v != NULL ? skip_typerefs(v->type) : NULL;
      if (t != NULL && t->kind == tk_pointer && t->variant.pointer.is_reference) {
        t = skip_typerefs(t->variant.pointer.type);
      }
      if (t != NULL && t->kind == tk_float) out.push_back(v);
      continue;
    }
    if (e->kind != enk_operation) continue;
    const an_expr_operator_kind op = e->variant.operation.kind;
    an_expr_node_ptr o = e->variant.operation.operands;
    if (written && (op == eok_post_incr || op == eok_post_decr || op == eok_pre_incr || op == eok_pre_decr ||
                    (op >= eok_assign && op <= eok_xor_assign))) {
      an_expr_node_ptr target = o;
      /* Through a reference variable. */
      if (target != NULL && target->kind == enk_operation &&
          target->variant.operation.kind == eok_ref_indirect) {
        target = target->variant.operation.operands;
      }
      if (target != NULL && target->kind == enk_variable) out.push_back(target->variant.variable.ptr);
    }
    float_variables(o, written, out);
  }
}

/* A `for` whose condition names a floating variable that its increment sets. */
static void on_float_loop(a_statement_ptr s) {
  if (s->kind != stmk_for || s->expr == NULL || s->variant.for_loop.extra_info == NULL) return;
  an_expr_node_ptr step = s->variant.for_loop.extra_info->increment;
  if (step == NULL) return;
  std::vector<a_variable_ptr> tested, set;
  float_variables(s->expr, false, tested);
  if (tested.empty()) return;
  float_variables(step, true, set);
  for (a_variable_ptr v : set) {
    if (std::find(tested.begin(), tested.end(), v) == tested.end()) continue;
    tidy_report(&step->expr_range.start, "cert-flp30-c",
                "loop induction expression should not have floating-point type");
    return;
  }
}

static RegisterSem reg([] {
  SemExtension e;
  e.statement = on_float_loop;
  e.routine = on_routine;
  e.scope = on_scope;
  e.type = on_type;
  return e;
}());

}  // namespace bp
