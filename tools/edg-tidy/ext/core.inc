/* core: semantic checks, included into edg_tidy_bridge.cc. */

/* The namespace an entity is declared in, or NULL at file or class scope. */
static a_namespace_ptr core_namespace(a_source_correspondence *sc) {
  if (sc->is_class_member || sc->parent_scope == NULL ||
      sc->parent_scope->kind != sck_namespace) {
    return NULL;
  }
  return sc->parent_scope->variant.assoc_namespace;
}

/* Whether the entity is `ns::name`, `ns` being a namespace at file scope. */
static bool core_is_named(a_source_correspondence *sc, const char *ns, const char *name) {
  const char *n = tidy_name(sc);
  a_namespace_ptr p = core_namespace(sc);
  if (n == NULL || p == NULL || strcmp(n, name) != 0) return false;
  const char *pn = tidy_name(&p->source_corresp);
  return pn != NULL && strcmp(pn, ns) == 0 && p->source_corresp.parent_scope != NULL &&
         p->source_corresp.parent_scope->kind == sck_file;
}

static bool core_is_class(a_type_ptr t, const char *ns, const char *name) {
  if (t == NULL) return false;
  t = skip_typerefs(t);
  return (t->kind == tk_class || t->kind == tk_struct) &&
         core_is_named(&t->source_corresp, ns, name);
}

/* Call `fn` on `e` and everything written below it. */
template <class Fn>
static void core_walk(an_expr_node_ptr e, const Fn &fn, int depth = 0) {
  if (e == NULL || depth > 200) return;
  fn(e);
  switch (e->kind) {
    case enk_operation:
      for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) {
        core_walk(o, fn, depth + 1);
      }
      break;
    case enk_object_lifetime:
      core_walk(e->variant.object_lifetime.expr, fn, depth + 1);
      break;
    case enk_temp_init: {
      a_dynamic_init_ptr d = e->variant.init.dynamic_init;
      if (d == NULL) break;
      if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) {
        core_walk(d->variant.expression, fn, depth + 1);
      } else if (d->kind == dik_constructor) {
        for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) {
          core_walk(a, fn, depth + 1);
        }
      }
      break;
    }
    default:
      break;
  }
}

/* The routine a call expression names, or NULL. */
static a_routine_ptr core_callee(an_expr_node_ptr e) {
  if (e == NULL || e->kind != enk_operation) return NULL;
  const an_expr_operator_kind k = e->variant.operation.kind;
  if (k != eok_call && k != eok_dot_member_call && k != eok_points_to_member_call) return NULL;
  an_expr_node_ptr f = e->variant.operation.operands;
  return f != NULL && f->kind == enk_routine ? f->variant.routine.ptr : NULL;
}

/* ---- modernize-min-max-use-initializer-list: what its fix casts ---- */

static bool core_std_min_max(a_routine_ptr r) {
  const char *n = r != NULL ? tidy_name(&r->source_corresp) : NULL;
  return n != NULL && (strcmp(n, "min") == 0 || strcmp(n, "max") == 0) && tidy_in_std(&r->source_corresp);
}

/* An argument as written, behind the reference it binds to. */
static an_expr_node_ptr core_bound_value(an_expr_node_ptr e) {
  for (int depth = 0; e != NULL && depth < 16; ++depth) {
    e = tidy_as_written(e);
    if (e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL &&
        e->variant.init.dynamic_init->kind == dik_expression) {
      e = e->variant.init.dynamic_init->variant.expression;
    } else if (e->kind == enk_operation &&
               (e->variant.operation.kind == eok_address_of || e->variant.operation.kind == eok_reference_to ||
                e->variant.operation.kind == eok_ref_indirect)) {
      e = e->variant.operation.operands;
    } else {
      break;
    }
  }
  return e;
}

/* One flag for each value of the flattened call: '1' where it is not a `to`. */
static void core_min_max_leaves(an_expr_node_ptr call, a_routine_ptr callee, a_type_ptr to, std::string &flags, int depth) {
  for (an_expr_node_ptr a = call->variant.operation.operands->next; a != NULL; a = a->next) {
    an_expr_node_ptr v = core_bound_value(a);
    a_routine_ptr inner = core_callee(v);
    if (depth < 8 && core_std_min_max(inner) && strcmp(tidy_name(&inner->source_corresp), tidy_name(&callee->source_corresp)) == 0) {
      core_min_max_leaves(v, inner, to, flags, depth + 1);
    } else {
      flags += v != NULL && v->type != NULL && skip_typerefs(v->type) != to ? '1' : '0';
    }
  }
}

static void core_min_max_expr(an_expr_node_ptr e) {
  a_routine_ptr callee = core_callee(e);
  if (!core_std_min_max(callee)) return;
  a_type_ptr type = skip_typerefs(callee->type)->variant.routine.return_type;
  if (type == NULL) return;
  type = skip_typerefs(type);
  if (type->kind == tk_pointer) type = skip_typerefs(type->variant.pointer.type);
  std::string flags;
  core_min_max_leaves(e, callee, type, flags, 0);
  if (flags.size() < 3 || (type->kind != tk_integer && type->kind != tk_float)) return;
  const std::string hint = tidy_type_str(type, TRUE, NULL) + "|" + flags;
  tidy_report(&e->expr_range.start, "modernize-min-max-use-initializer-list", "<hint>", hint.c_str());
}
static RegisterSem core_min_max_reg([] {
  SemExtension e;
  e.expr = core_min_max_expr;
  return e;
}());

/* ---- variables: llvm-twine-local, llvm-prefer-register-over-unsigned ---- */

static void core_check_lambda(a_lambda_ptr l);
static void core_block_variables(a_scope_ptr s, int depth);

static void core_lambda_body(a_lambda_ptr l) {
  static std::unordered_set<const void *> seen;
  a_routine_ptr r = l->lambda_routine;
  if (r == NULL || r->function_def_number == NULL_function_def_number ||
      !seen.insert(l).second) {
    return;
  }
  a_scope_ptr fscope = scope_for_routine_or_null(r);
  if (fscope == NULL || fscope->assoc_block == NULL) return;
  core_block_variables(fscope, 0);
}

static void core_check_register(a_variable_ptr v) {
  if (v->init_kind != initk_dynamic || v->initializer.dynamic == NULL) return;
  a_type_ptr t = skip_typerefs(v->type);
  if (t->kind != tk_integer || t->variant.integer.enum_type ||
      t->variant.integer.int_kind != ik_unsigned_int) {
    return;
  }
  a_dynamic_init_ptr d = v->initializer.dynamic;
  if (d->kind != dik_expression) return;
  /* An llvm::Register temporary, returned by a call, converted to unsigned. */
  bool found = false;
  core_walk(d->variant.expression, [&](an_expr_node_ptr e) {
    a_routine_ptr r = core_callee(e);
    if (r == NULL || r->special_kind != sfk_conversion) return;
    an_expr_node_ptr obj = e->variant.operation.operands->next;
    if (obj == NULL || !core_is_class(parent_class_of(r), "llvm", "Register")) return;
    core_walk(obj, [&](an_expr_node_ptr o) {
      a_routine_ptr g = core_callee(o);
      if (g == NULL || g->special_kind == sfk_conversion) return;
      a_type_ptr ft = skip_typerefs(g->type);
      a_type_ptr ret = ft->kind == tk_routine ? skip_typerefs(ft->variant.routine.return_type) : NULL;
      if (ret != NULL && (ret->kind == tk_class || ret->kind == tk_struct)) found = true;
    });
  });
  if (!found) return;
  const char *name = tidy_name(&v->source_corresp);
  bool in_llvm = false;
  for (a_scope_ptr s = v->source_corresp.parent_scope; s != NULL; s = s->parent) {
    if (s->kind != sck_namespace) continue;
    const char *n = tidy_name(&s->variant.assoc_namespace->source_corresp);
    in_llvm = n != NULL && strcmp(n, "llvm") == 0;
  }
  const bool is_const = (f_get_type_qualifiers(v->type, TRUE) & TQ_CONST) != 0;
  char msg[300];
  snprintf(msg, sizeof(msg), "variable '%s' declared as '%sunsigned int'; use '%s' instead",
           name ? name : "", is_const ? "const " : "", in_llvm ? "Register" : "llvm::Register");
  tidy_report(&v->source_corresp.decl_position, "llvm-prefer-register-over-unsigned", msg);
}

/* ---- cppcoreguidelines-pro-type-vararg ---- */

static const char *const core_vararg_name = "cppcoreguidelines-pro-type-vararg";

/* __builtin_va_list itself: an array of one tag on x86-64, not an array of those. */
static a_boolean core_is_va_list(a_type_ptr t) {
  t = skip_typerefs(t);
  if (t->kind == tk_array && t->variant.array.variant.number_of_elements == 1) {
    t = skip_typerefs(t->variant.array.element_type);
  }
  return (t->kind == tk_class || t->kind == tk_struct) && class_type_supp(t) != NULL && class_type_supp(t)->is_va_list_tag;
}

/* A call of a function declared with `...`, or a va_arg. */
static void core_vararg(an_expr_node_ptr e) {
  if (e->kind != enk_operation || e->compiler_generated) return;
  const an_expr_operator_kind op = e->variant.operation.kind;
  if (op == eok_va_arg) {
    tidy_report(&e->expr_range.start, core_vararg_name,
                "do not use va_arg to define c-style vararg functions; use variadic templates instead");
    return;
  }
  if (op != eok_call && op != eok_dot_member_call && op != eok_points_to_member_call) return;
  an_expr_node_ptr f = e->variant.operation.operands;
  while (f != NULL && f->kind == enk_operation && f->variant.operation.operands != NULL) {
    f = f->variant.operation.operands;
  }
  if (f == NULL || f->kind != enk_routine || f->variant.routine.ptr == NULL) return;
  a_routine_ptr r = f->variant.routine.ptr;
  if (r->special_kind == sfk_constructor) return;
  a_type_ptr ft = skip_typerefs(r->type);
  if (ft->kind != tk_routine || ft->variant.routine.extra_info == NULL ||
      !ft->variant.routine.extra_info->has_ellipsis) return;
  /* The type-generic builtins take anything, but are not C varargs. */
  static const char *const allowed[] = {
      "isgreater", "isgreaterequal", "isless", "islessequal", "islessgreater", "isunordered",
      "fpclassify", "isfinite", "isinf", "isinf_sign", "isnan", "isnormal", "signbit", "constant_p",
      "classify_type", "va_start", "va_end", "va_copy", "add_overflow", "sub_overflow", "mul_overflow"};
  const char *n = tidy_name(&r->source_corresp);
  if (n != NULL && strncmp(n, "__builtin_", 10) == 0) {
    for (const char *a : allowed) {
      if (strcmp(n + 10, a) == 0) return;
    }
  }
  /* `obj.f(...)` is reported at the member's name. */
  const a_boolean member = op != eok_call && r->special_kind != sfk_operator && f->expr_range.start.seq != 0;
  tidy_report(member ? &f->expr_range.start : &e->expr_range.start, core_vararg_name,
              "do not call c-style vararg functions");
}

static void tidy_check_expr(an_expr_node_ptr e, a_boolean is_discarded_top);

static void core_check_variable(a_variable_ptr v) {
  if (v->init_kind == initk_dynamic && v->initializer.dynamic != NULL &&
      v->initializer.dynamic->kind == dik_lambda) {
    core_check_lambda(v->initializer.dynamic->variant.constant.lambda);
  }
  if (v->compiler_generated || v->is_parameter || v->is_this_parameter || v->type == NULL) return;
  if (core_is_class(v->type, "llvm", "Twine")) {
    tidy_report(&v->source_corresp.decl_position, "llvm-twine-local",
                "twine variables are prone to use-after-free bugs");
  }
  core_check_register(v);
  if (v->init_kind == initk_static && v->initializer.constant != NULL && v->initializer.constant->expr != NULL) {
    tidy_check_expr(v->initializer.constant->expr, FALSE);
  }
  if (core_is_va_list(v->type)) {
    tidy_report(&v->source_corresp.decl_position, core_vararg_name,
                "do not declare variables of type va_list; use variadic templates instead");
  }
}

static void core_block_variables(a_scope_ptr s, int depth) {
  if (s == NULL || depth > 100) return;
  for (a_variable_ptr v = s->variables; v != NULL; v = v->next) core_check_variable(v);
  for (a_variable_ptr v = s->nonstatic_variables; v != NULL; v = v->next) core_check_variable(v);
  for (a_scope_ptr c = s->scopes; c != NULL; c = c->next) core_block_variables(c, depth + 1);
}

/* ---- cppcoreguidelines-prefer-member-initializer ---- */

static bool core_member_of_this(an_expr_node_ptr e, a_field_ptr *field) {
  if (e != NULL && e->kind == enk_operation && e->variant.operation.kind == eok_address_of) {
    e = e->variant.operation.operands;
  }
  if (e == NULL || e->kind != enk_operation ||
      e->variant.operation.kind != eok_points_to_field) {
    return false;
  }
  an_expr_node_ptr obj = e->variant.operation.operands;
  if (obj == NULL || obj->next == NULL || obj->next->kind != enk_field) return false;
  if (obj->kind != enk_variable || !obj->variant.variable.ptr->is_this_parameter) return false;
  *field = obj->next->variant.field.ptr;
  return *field != NULL;
}

static void core_check_member_init(a_routine_ptr rout) {
  if (rout->special_kind != sfk_constructor || rout->compiler_generated || !rout->defined ||
      rout->function_def_number == NULL_function_def_number || rout->is_defaulted ||
      rout->is_deleted) {
    return;
  }
  if (rout->is_template_function && !rout->is_specialized && !rout->is_prototype_instantiation) {
    return;
  }
  a_scope_ptr fscope = scope_for_routine_or_null(rout);
  if (fscope == NULL || fscope->assoc_block == NULL) return;
  a_type_ptr cls = parent_class_of(rout);
  if (cls == NULL || cls->kind == tk_union) return;

  /* The fields, in declaration order. */
  std::vector<a_field_ptr> fields;
  for (a_field_ptr f = skip_typerefs(cls)->variant.class_struct_union.field_list; f != NULL;
       f = f->next) {
    fields.push_back(f);
  }
  auto index_of = [&](a_field_ptr f) {
    for (size_t i = 0; i < fields.size(); ++i) {
      if (fields[i] == f) return (int)i;
    }
    return -1;
  };

  a_statement_ptr s = fscope->assoc_block->kind == stmk_block
                          ? fscope->assoc_block->variant.block.statements
                          : fscope->assoc_block;
  for (; s != NULL; s = s->next) {
    switch (s->kind) {
      case stmk_if:
      case stmk_switch:
      case stmk_for:
      case stmk_while:
      case stmk_end_test_while:
      case stmk_goto:
      case stmk_try_block:
      case stmk_return:
        return;
      default:
        break;
    }
    if (s->kind != stmk_expr || s->expr == NULL) continue;
    an_expr_node_ptr e = s->expr;
    /* clang-tidy leaves alone a statement that makes a temporary (its
       ExprWithCleanups), which a lambda does too. */
    /* EDG also gives `new T[n]` a lifetime, to free it on a throw. */
    bool lambda = false, allocates = false;
    core_walk(e, [&](an_expr_node_ptr x) {
      lambda = lambda || x->kind == enk_lambda;
      allocates = allocates || x->kind == enk_new_delete;
    });
    if (lambda) continue;
    if (e->kind == enk_object_lifetime) {
      if (!allocates) continue;
      e = e->variant.object_lifetime.expr;
    }
    /* `s = "x";` with a class operator= returns a reference that is then dropped. */
    if (e != NULL && e->kind == enk_operation && core_callee(e) == NULL &&
        e->variant.operation.kind != eok_assign && e->variant.operation.operands != NULL &&
        e->variant.operation.operands->next == NULL) {
      e = e->variant.operation.operands;
    }
    if (e == NULL || e->kind != enk_operation) continue;
    an_expr_node_ptr lhs = NULL, rhs = NULL;
    a_routine_ptr callee = core_callee(e);
    if (e->variant.operation.kind == eok_assign) {
      lhs = e->variant.operation.operands;
      rhs = lhs != NULL ? lhs->next : NULL;
    } else if (callee != NULL && callee->special_kind == sfk_operator &&
               callee->variant.opname_kind == onk_assign) {
      lhs = e->variant.operation.operands->next;
      rhs = lhs != NULL ? lhs->next : NULL;
    }
    a_field_ptr field = NULL;
    if (!core_member_of_this(lhs, &field)) continue;
    const int at = index_of(field);
    a_type_ptr ft = skip_typerefs(field->type);
    /* Members of anonymous unions, and assignment through a reference member. */
    if (at < 0 || (ft->kind == tk_pointer && ft->variant.pointer.is_reference)) continue;
    bool safe = true;
    core_walk(rhs, [&](an_expr_node_ptr x) {
      if (x->kind == enk_variable) {
        a_variable_ptr v = x->variant.variable.ptr;
        if (!v->is_parameter && !v->is_this_parameter && v->source_corresp.parent_scope != NULL &&
            v->source_corresp.parent_scope->kind != sck_file &&
            v->source_corresp.parent_scope->kind != sck_namespace &&
            !v->source_corresp.is_class_member) {
          safe = false;
        }
      }
      a_field_ptr other = NULL;
      if (core_member_of_this(x, &other) && index_of(other) > at) safe = false;
    });
    if (!safe) continue;
    const char *name = tidy_name(&field->source_corresp);
    char msg[300];
    snprintf(msg, sizeof(msg), "'%s' should be initialized in a member initializer of the constructor",
             name ? name : "");
    /* The fix keeps the initializer list in the order of the fields. */
    std::string order;
    for (a_field_ptr f : fields) {
      const char *one = tidy_name(&f->source_corresp);
      order += std::string(one != NULL ? one : "") + ",";
    }
    tidy_report(&s->position, "cppcoreguidelines-prefer-member-initializer", msg, order.c_str());
  }
}

/* ---- llvm-prefer-static-over-anonymous-namespace ---- */

static void core_check_anonymous_function(a_routine_ptr rout) {
  if (rout->compiler_generated || !rout->defined || rout->is_defaulted || rout->is_deleted) return;
  if (rout->is_template_function && !rout->is_specialized && !rout->is_prototype_instantiation) {
    return;
  }
  a_namespace_ptr ns = core_namespace(&rout->source_corresp);
  if (ns == NULL || !ns->has_internal_linkage) return;
  const char *name = tidy_name(&rout->source_corresp);
  if (name == NULL) return;
  /* tier2_checks.cc rewords it where `static` is written. */
  char msg[400];
  if (rout->special_kind == sfk_operator) {
    snprintf(msg, sizeof(msg),
             "function 'operator' is declared in an anonymous namespace; prefer using 'static' "
             "for restricting visibility");
  } else {
    snprintf(msg, sizeof(msg),
             "function '%s' is declared in an anonymous namespace; prefer using 'static' for "
             "restricting visibility", name);
  }
  tidy_report(&rout->source_corresp.decl_position,
              "llvm-prefer-static-over-anonymous-namespace", msg, name);
}

/* A member defined outside its class but still inside an anonymous namespace.
   The file's source sequence has every namespace's opening and end. */
static void core_anonymous_members(a_scope_ptr scope) {
  if (scope->kind != sck_file) return;
  std::vector<a_boolean> open; /* per namespace entered: internal from here */
  for (a_source_sequence_entry_ptr e = scope->source_sequence_list; e != NULL; e = e->next) {
    a_tagged_pointer ent = e->entity;
    if (ent.kind == iek_src_seq_secondary_decl) ent = ((a_src_seq_secondary_decl_ptr)ent.ptr)->entity;
    if (e->entity.kind == iek_src_seq_end_of_construct) {
      a_src_seq_end_of_construct_ptr end = (a_src_seq_end_of_construct_ptr)e->entity.ptr;
      if (end->entity.kind == iek_namespace && !open.empty()) open.pop_back();
      continue;
    }
    if (ent.kind == iek_namespace) {
      a_namespace_ptr ns = (a_namespace_ptr)ent.ptr;
      if (ns->is_namespace_alias) continue;
      open.push_back(ns->has_internal_linkage || (!open.empty() && open.back()));
      continue;
    }
    if (open.empty() || !open.back()) continue;
    if (ent.kind == iek_variable &&
        !edg_tidy_option_bool("llvm-prefer-static-over-anonymous-namespace", "AllowVariableDeclarations", TRUE)) {
      a_variable_ptr v = (a_variable_ptr)ent.ptr;
      const char *named = tidy_name(&v->source_corresp);
      /* A static member counts where it is defined, anything else where it
         is declared and not just named `extern`. */
      const a_boolean member = v->source_corresp.is_class_member;
      if (named != NULL && v->declared_storage_class != sc_extern && e->entity.kind == iek_variable) {
        const std::string msg =
            !member && v->declared_storage_class == sc_static
                ? "place static variable '" + std::string(named) + "' outside of an anonymous namespace"
                : "variable '" + std::string(named) + "' is declared in an anonymous namespace; prefer using "
                  "'static' for restricting visibility";
        tidy_report(&v->source_corresp.decl_position, "llvm-prefer-static-over-anonymous-namespace", msg.c_str());
      }
      continue;
    }
    a_routine_ptr r = NULL;
    if (e->entity.kind == iek_routine) {
      r = (a_routine_ptr)ent.ptr;
    } else if (e->entity.kind == iek_template) {
      a_template_ptr tp = (a_template_ptr)ent.ptr;
      if (tp->kind == templk_function || tp->kind == templk_member_function) {
        r = tp->prototype_instantiation.routine;
      }
    }
    if (r == NULL || r->compiler_generated || !r->source_corresp.is_class_member || !r->defined ||
        r->is_defaulted || r->is_deleted ||
        (r->inline_in_class_definition && edg_tidy_option_bool("llvm-prefer-static-over-anonymous-namespace",
                                                               "AllowMemberFunctionsInClass", TRUE))) {
      continue;
    }
    const char *name = tidy_name(&r->source_corresp);
    std::string shown = name != NULL ? name : "";
    if (r->special_kind == sfk_destructor && !shown.empty() && shown[0] != '~') shown = "~" + shown;
    char msg[400];
    snprintf(msg, sizeof(msg), "place definition of method '%s' outside of an anonymous namespace", shown.c_str());
    tidy_report(&r->source_corresp.decl_position, "llvm-prefer-static-over-anonymous-namespace", msg);
  }
}

static RegisterSem core_anonymous_reg([] {
  SemExtension e;
  e.scope = core_anonymous_members;
  return e;
}());

/* ---- calls: llvm-redundant-casting, llvm-use-new-mlir-op-builder,
        cppcoreguidelines-pro-bounds-avoid-unchecked-container-access ---- */

static void core_check_cast(an_expr_node_ptr expr, a_routine_ptr callee) {
  const char *name = tidy_name(&callee->source_corresp);
  if (name == NULL || !callee->is_template_function) return;
  if (strcmp(name, "cast") != 0 && strcmp(name, "dyn_cast") != 0 &&
      strcmp(name, "cast_or_null") != 0 && strcmp(name, "cast_if_present") != 0 &&
      strcmp(name, "dyn_cast_or_null") != 0 && strcmp(name, "dyn_cast_if_present") != 0) {
    return;
  }
  if (!core_is_named(&callee->source_corresp, "llvm", name)) return;
  a_template_arg_ptr ta = callee->template_arg_list;
  if (ta == NULL || ta->kind != tak_type) return;
  an_expr_node_ptr arg = expr->variant.operation.operands->next;
  if (arg == NULL || arg->next != NULL) return;
  a_type_ptr from = arg->type;
  /* A reference parameter is passed the address or an lvalue of the object. */
  an_expr_node_ptr written = tidy_as_written(arg);
  if (written != NULL && written->type != NULL) from = written->type;
  from = skip_typerefs(from);
  if (from->kind == tk_pointer) from = skip_typerefs(from->variant.pointer.type);
  a_type_ptr to = skip_typerefs(ta->variant.type);
  if ((from->kind != tk_class && from->kind != tk_struct) ||
      (to->kind != tk_class && to->kind != tk_struct)) {
    return;
  }
  if (from != to && !is_derived_from(from, to)) return;
  char msg[200];
  snprintf(msg, sizeof(msg), "redundant use of '%s'", name);
  tidy_report(&expr->expr_range.start, "llvm-redundant-casting", msg);
}

static bool core_no_parameters(a_routine_ptr r) {
  a_type_ptr t = skip_typerefs(r->type);
  return t->kind == tk_routine && t->variant.routine.extra_info != NULL &&
         t->variant.routine.extra_info->param_type_list == NULL;
}

static void core_check_call(an_expr_node_ptr expr) {
  a_routine_ptr callee = core_callee(expr);
  if (callee == NULL) return;
  core_check_cast(expr, callee);
  const char *name = tidy_name(&callee->source_corresp);
  if (name == NULL || !callee->source_corresp.is_class_member) return;
  a_type_ptr cls = parent_class_of(callee);
  if (cls == NULL) return;

  if (callee->is_template_function && strcmp(name, "create") == 0 &&
      expr->variant.operation.kind != eok_call) {
    /* The class of the object: OpBuilder or derived from it. */
    bool builder = core_is_class(cls, "mlir", "OpBuilder");
    a_class_type_supplement_ptr supp = class_type_supp(skip_typerefs(cls));
    for (a_base_class_ptr b = supp != NULL ? supp->base_classes : NULL; b != NULL; b = b->next) {
      builder = builder || core_is_class(b->type, "mlir", "OpBuilder");
    }
    if (builder) {
      tidy_report(&expr->expr_range.start, "llvm-use-new-mlir-op-builder",
                  "use 'OpType::create(builder, ...)' instead of 'builder.create<OpType>(...)'");
    }
  }

  if (callee->special_kind == sfk_operator && callee->variant.opname_kind == onk_subscript) {
    const char *check = "cppcoreguidelines-pro-bounds-avoid-unchecked-container-access";
    /* ExcludeClasses: whole qualified names, the template arguments aside. */
    std::string qualified = tidy_qualified_name(&cls->source_corresp);
    qualified = qualified.substr(0, qualified.find('<'));
    for (const std::string &e :
         tidy_option_items(check, "ExcludeClasses", "::std::map;::std::unordered_map;::std::flat_map")) {
      if (qualified == (e.compare(0, 2, "::") == 0 ? e : "::" + e)) return;
    }
    /* `m[a, b]` is left alone. */
    an_expr_node_ptr object = expr->variant.operation.operands->next;
    if (object != NULL && object->next != NULL && object->next->next != NULL) return;
    std::string message = "possibly unsafe 'operator[]', consider bounds-safe alternatives";
    const char *mode = edg_tidy_option(check, "FixMode");
    if (mode != NULL && strcmp(mode, "at") == 0) {
      a_class_type_supplement_ptr supp = class_type_supp(skip_typerefs(cls));
      for (an_il_entity_list_entry_ptr m = supp != NULL ? supp->member_declarations : NULL; m != NULL; m = m->next) {
        const char *n = NULL;
        if (m->entity.kind == iek_routine) n = tidy_name(&((a_routine_ptr)m->entity.ptr)->source_corresp);
        if (m->entity.kind == iek_template) n = tidy_name(&((a_template_ptr)m->entity.ptr)->source_corresp);
        /* One that gives what the subscript does. */
        if (n != NULL && strcmp(n, "at") == 0 &&
            (m->entity.kind != iek_routine ||
             identical_types(skip_typerefs(((a_routine_ptr)m->entity.ptr)->type)->variant.routine.return_type,
                             skip_typerefs(callee->type)->variant.routine.return_type))) {
          message = "possibly unsafe 'operator[]', consider bounds-safe alternative 'at()'";
          break;
        }
      }
    } else if (mode != NULL && strcmp(mode, "function") == 0) {
      const bool empty = core_no_parameters(callee);
      const char *named = edg_tidy_option(check, empty ? "FixFunctionEmptyArgs" : "FixFunction");
      /* clang-tidy's own message for no argument lacks the closing quote. */
      message = std::string("possibly unsafe 'operator[]', use safe function '") + (named ? named : "gsl::at") +
                (empty ? "() instead" : "()' instead");
    }
    /* tier2_checks.cc needs the start of `p->operator[](i)`. */
    a_line_number line = 0;
    char start[48];
    tidy_in_primary(&expr->expr_range.start, &line);
    snprintf(start, sizeof(start), "%u:%u", (unsigned)line, (unsigned)expr->expr_range.start.column);
    tidy_report(&expr->position, check, message.c_str(), start);
  }
}

/* ---- cppcoreguidelines-misleading-capture-default-by-value ---- */

static void core_check_lambda(a_lambda_ptr l) {
  if (l == NULL) return;
  core_lambda_body(l);
  if (!l->has_capture_default || l->default_is_by_reference) return;
  for (a_lambda_capture_ptr c = l->capture_list; c != NULL; c = c->next) {
    if (c->is_init_capture || c->is_indirect_init_capture) continue;
    if (c->captured.variable != NULL && c->captured.variable->is_this_parameter) {
      /* tier2_checks.cc moves it to the '=' and words it. */
      tidy_report(&l->start_position, "cppcoreguidelines-misleading-capture-default-by-value",
                  "lambdas that implicitly capture 'this' should not specify a by-value capture "
                  "default");
      return;
    }
  }
}

/* ---- cppcoreguidelines-interfaces-global-init ---- */

/* The namespace- and class-scope variables declared but never defined here. */
static void core_undefined_variables(a_scope_ptr s, std::string &out, int depth) {
  if (s == NULL || depth > 40) return;
  for (a_variable_ptr v = s->variables; v != NULL; v = v->next) {
    const char *n = tidy_name(&v->source_corresp);
    if (n != NULL && v->storage_class == sc_extern) {
      out += ',';
      out += n;
    }
  }
  for (a_namespace_ptr ns = s->namespaces; ns != NULL; ns = ns->next) {
    if (ns->is_namespace_alias) continue;
    const char *n = tidy_name(&ns->source_corresp);
    if (n != NULL && (strcmp(n, "std") == 0 || strcmp(n, "__gnu_cxx") == 0)) continue;
    core_undefined_variables(ns->variant.assoc_scope, out, depth + 1);
  }
  for (a_type_ptr t = s->types; t != NULL; t = t->next) {
    if ((t->kind == tk_class || t->kind == tk_struct) && t->variant.class_struct_union.extra_info &&
        t->variant.class_struct_union.extra_info->assoc_scope != NULL) {
      core_undefined_variables(t->variant.class_struct_union.extra_info->assoc_scope, out,
                               depth + 1);
    }
  }
}

static void core_global_initializers(a_scope_ptr s) {
  static std::string undefined; /* ",a,b," of the translation unit */
  if (s->kind == sck_file) {
    undefined.clear();
    core_undefined_variables(s, undefined, 0);
    undefined += ',';
  }
  if (undefined.size() < 2) return;
  auto candidate = [&](a_variable_ptr v) {
    if (v->compiler_generated || v->storage_class == sc_extern) return;
    if (v->init_kind == initk_none) return;
    /* clang-tidy wants the variable directly in the translation unit, a
       namespace or a class: not in a linkage specification. */
    if (s->kind == sck_file && v->source_corresp.name_linkage == (a_name_linkage_kind)nlk_external) return;
    for (a_source_sequence_entry_ptr e = s->source_sequence_list; e != NULL; e = e->next) {
      if (e->entity.kind != iek_linkage_spec_block) continue;
      const a_linkage_spec_block *b = (const a_linkage_spec_block *)e->entity.ptr;
      if (v->source_corresp.decl_position.seq >= b->position.seq &&
          v->source_corresp.decl_position.seq <= b->end_position.seq) {
        return;
      }
    }
    /* tier2_checks.cc keeps it if the initializer names one of these. */
    tidy_report(&v->source_corresp.decl_position, "cppcoreguidelines-interfaces-global-init",
                "initializing non-local variable", undefined.c_str());
  };
  for (a_variable_ptr v = s->variables; v != NULL; v = v->next) candidate(v);
  for (a_type_ptr t = s->types; t != NULL; t = t->next) {
    if ((t->kind == tk_class || t->kind == tk_struct) && t->variant.class_struct_union.extra_info &&
        t->variant.class_struct_union.extra_info->assoc_scope != NULL) {
      for (a_variable_ptr v = t->variant.class_struct_union.extra_info->assoc_scope->variables;
           v != NULL; v = v->next) {
        candidate(v);
      }
    }
  }
}

/* ---- hooks ---- */

/* ---- readability-implicit-bool-conversion ---- */

static std::unordered_set<an_expr_node_ptr> core_bool_skip; /* casts clang-tidy lets pass */
/* Conditions of statements and of `?:`, and what `!`, `&&` and `||` among them take:
   AllowIntegerConditions and AllowPointerConditions are about these. */
static std::unordered_set<an_expr_node_ptr> core_conditions;

static void core_condition(an_expr_node_ptr e) {
  while (e != NULL && e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
  if (e != NULL && e->kind == enk_condition && e->variant.condition != NULL) e = e->variant.condition->expr;
  while (e != NULL) {
    if (e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
    else if (e->kind == enk_operation && e->variant.operation.kind == eok_parens) e = e->variant.operation.operands;
    else break;
  }
  if (e != NULL) core_conditions.insert(e);
}

static a_boolean core_is_bool(a_type_ptr t) {
  t = t != NULL ? skip_typerefs(t) : NULL;
  return t != NULL && t->kind == tk_integer && t->variant.integer.bool_type;
}

/* A conversion the front end added that takes a bool to something else. */
static a_boolean core_from_bool(an_expr_node_ptr e) {
  return e != NULL && e->kind == enk_operation && e->variant.operation.kind == eok_cast &&
         e->compiler_generated && e->variant.operation.operands != NULL &&
         core_is_bool(e->variant.operation.operands->type) && !core_is_bool(e->type);
}

/* `true` or `false`, already converted by the front end. */
static a_boolean core_bool_literal(an_expr_node_ptr e) {
  a_line_number line = 0;
  a_source_position pos = e->expr_range.start;
  if (pos.seq == 0 || !tidy_in_primary(&pos, &line) || line <= 0 || (size_t)line > g_line_starts.size()) return FALSE;
  const size_t at = g_line_starts[line - 1] + g_columns.byte_col((uint32_t)line, (uint32_t)pos.column) - 1;
  return g_text.compare(at, 4, "true") == 0 || g_text.compare(at, 5, "false") == 0;
}

static a_boolean core_one_bit(an_expr_node_ptr e) {
  while (e != NULL && e->kind == enk_operation && e->variant.operation.operands != NULL) {
    const an_expr_operator_kind op = e->variant.operation.kind;
    an_expr_node_ptr a = e->variant.operation.operands;
    if (op == eok_dot_field || op == eok_points_to_field) {
      a_field_ptr f = a->next != NULL && a->next->kind == enk_field ? a->next->variant.field.ptr : NULL;
      return f != NULL && f->is_bit_field && f->bit_size == 1;
    }
    e = a;
  }
  return FALSE;
}

/* The arithmetic of `size + flag` is in `size`'s type as written, which the
   conversion of `flag` does not carry. */
static std::unordered_map<an_expr_node_ptr, a_type_ptr> &core_operand_sugar() {
  static std::unordered_map<an_expr_node_ptr, a_type_ptr> types;
  return types;
}

static void core_implicit_bool(an_expr_node_ptr e) {
  if (e->kind == enk_condition && e->variant.condition != NULL) {
    /* `if (T v = x)` */
    an_expr_node_ptr c = e->variant.condition->expr;
    if (c != NULL && c->kind == enk_object_lifetime) c = c->variant.object_lifetime.expr;
    if (c != NULL) core_bool_skip.insert(c);
    return;
  }
  if (e->kind != enk_operation) return;
  const an_expr_operator_kind op = e->variant.operation.kind;
  an_expr_node_ptr a = e->variant.operation.operands;
  if (a == NULL) return;
  /* Comparing two bools, and `b |= c`, convert nothing the source shows. */
  if ((op == eok_eq || op == eok_ne) && a->next != NULL &&
      ((core_from_bool(a) && (core_from_bool(a->next) || core_bool_literal(a->next))) ||
       (core_from_bool(a->next) && core_bool_literal(a)))) {
    for (an_expr_node_ptr side : {a, a->next}) {
      core_bool_skip.insert(side);
      /* A converted literal is folded, and keeps what it was folded from. */
      if (side->kind == enk_constant && side->variant.constant.ptr->expr != NULL) {
        core_bool_skip.insert(side->variant.constant.ptr->expr);
      }
    }
  }
  if (a->next != NULL && a->next->next == NULL) {
    for (an_expr_node_ptr side : {a, a->next}) {
      if (side->type == NULL || side->kind != enk_operation || !side->compiler_generated) continue;
      if (a_type_ptr sugar = tidy_operand_sugar(side == a ? a->next : a, side->type, 0)) {
        core_operand_sugar()[side] = sugar;
      }
    }
  }
  if (op == eok_question) core_condition(a);
  if ((op == eok_not || op == eok_land || op == eok_lor) && core_conditions.count(e)) {
    for (an_expr_node_ptr side = a; side != NULL; side = side->next) core_condition(side);
  }
  if ((op == eok_or_assign || op == eok_and_assign || op == eok_xor_assign) && core_is_bool(a->type) &&
      a->next != NULL) {
    core_bool_skip.insert(a->next);
  }
  if ((op != eok_bool_cast && op != eok_cast) || !e->compiler_generated || core_bool_skip.count(e)) return;
  const a_boolean to_bool = core_is_bool(e->type);
  if (to_bool ? core_is_bool(a->type) || core_one_bit(a) : !core_from_bool(e)) return;
  a_type_ptr from = a->type != NULL ? skip_typerefs(a->type) : NULL;
  if (from == NULL || from->kind == tk_template_param || from->kind == tk_ptr_to_member) return;
  /* Each instantiation of a template is left alone. */
  if (g_curr_routine != NULL && g_curr_routine->is_template_function &&
      !g_curr_routine->is_specialized && !g_curr_routine->is_prototype_instantiation) return;
  /* Nor in a function template itself, where a class template's members are
     looked at. */
  if (g_curr_routine != NULL && g_curr_routine->is_prototype_instantiation &&
      g_curr_routine->template_arg_list != NULL) return;
  /* Nor does clang-tidy look inside a lambda. */
  if (g_curr_routine != NULL && g_curr_routine->source_corresp.is_class_member) {
    a_class_type_supplement_ptr owner = class_type_supp(parent_class_of(g_curr_routine));
    if (owner != NULL && owner->is_lambda_closure_class) return;
  }
  if (to_bool && core_conditions.count(e) &&
      ((from->kind == tk_integer &&
        edg_tidy_option_bool("readability-implicit-bool-conversion", "AllowIntegerConditions", FALSE)) ||
       (from->kind == tk_pointer &&
        edg_tidy_option_bool("readability-implicit-bool-conversion", "AllowPointerConditions", FALSE)))) {
    return;
  }
  a_source_position pos = e->expr_range.start;
  /* A returned reference is dereferenced by a node with no position. */
  for (an_expr_node_ptr in = a; pos.seq == 0 && in != NULL;) {
    pos = in->expr_range.start;
    if (in->kind != enk_operation) break;
    const an_expr_operator_kind k = in->variant.operation.kind;
    an_expr_node_ptr first = in->variant.operation.operands;
    /* A call is spelled from its object, an implicit `this->m` from the member. */
    in = first != NULL && (k == eok_call || k == eok_dot_member_call || k == eok_points_to_member_call ||
                           (k == eok_points_to_field && first->expr_range.start.seq == 0))
             ? first->next
             : first;
  }
  if (pos.seq == 0) return;
#if RECORD_MACRO_INVOCATIONS
  if (pos.macro_context != 0) return; /* clang-tidy leaves what a macro wrote or was given */
#endif
  /* A parenthesized conversion begins at its `(`, as clang has it; tier2
     does the same for a parenthesized operand. */
  a_line_number line = 0;
  if (!a->is_parenthesized && e->is_parenthesized && tidy_in_primary(&pos, &line) &&
      (size_t)line <= g_line_starts.size() && line > 0) {
    const size_t start = g_line_starts[line - 1];
    size_t i = start + g_columns.byte_col((uint32_t)line, (uint32_t)pos.column) - 1;
    size_t back = 1;
    while (i >= start + back && (g_text[i - back] == ' ' || g_text[i - back] == '\t')) ++back;
    if (i >= start + back && g_text[i - back] == '(') pos.column -= (a_column_number)back;
  }
  std::string msg = "implicit conversion ";
  const auto named = core_operand_sugar().find(e);
  msg += to_bool ? tidy_quoted_type(a->type) + " -> 'bool'"
                 : "'bool' -> " + tidy_quoted_type(named != core_operand_sugar().end() ? named->second : e->type);
  /* The fix has to know a conditional that is converted as a whole. */
  const a_boolean whole = !a->is_parenthesized && a->kind == enk_operation && a->variant.operation.kind == eok_question;
  tidy_report(&pos, "readability-implicit-bool-conversion", msg.c_str(),
              a->is_parenthesized ? "(" : whole ? "?" : NULL);
}

/* `const int *` and `int *` differ in qualifiers only. */
static a_boolean core_similar_types(a_type_ptr a, a_type_ptr b) {
  a = skip_typerefs(a), b = skip_typerefs(b);
  while (a->kind == tk_pointer && b->kind == tk_pointer) {
    a = skip_typerefs(a->variant.pointer.type);
    b = skip_typerefs(b->variant.pointer.type);
  }
  if (a->kind == tk_routine && b->kind == tk_routine) {
    /* `noexcept` is not a difference a cast has to bridge. */
    std::string x = tidy_type_str(a, TRUE, NULL), y = tidy_type_str(b, TRUE, NULL);
    for (std::string *s : {&x, &y}) {
      const size_t at = s->find(" noexcept");
      if (at != std::string::npos) s->erase(at, 9);
    }
    return x == y;
  }
  return identical_types(a, b);
}

/* A `const` of `from` that `to` lacks, at any pointer level. */
static a_boolean core_drops_const(a_type_ptr to, a_type_ptr from) {
  while (to != NULL && from != NULL) {
    if ((f_get_type_qualifiers(from, TRUE) & TQ_CONST) != 0 && (f_get_type_qualifiers(to, TRUE) & TQ_CONST) == 0) {
      return TRUE;
    }
    to = skip_typerefs(to), from = skip_typerefs(from);
    if (to->kind != tk_pointer || from->kind != tk_pointer) break;
    to = to->variant.pointer.type, from = from->variant.pointer.type;
  }
  return FALSE;
}

/* cppcoreguidelines-pro-type-cstyle-cast: a written cast that does what a
   static_cast cannot do safely.  core.cc keeps only those spelled `(T)x`. */
static void core_cstyle_cast(an_expr_node_ptr e) {
  if (e->kind != enk_operation || e->compiler_generated) return;
  const an_expr_operator_kind op = e->variant.operation.kind;
  if (op != eok_cast && op != eok_lvalue_cast && op != eok_ref_cast && op != eok_base_class_cast &&
      op != eok_derived_class_cast) {
    return;
  }
  an_expr_node_ptr o = e->variant.operation.operands;
  if (o == NULL || e->type == NULL || o->type == NULL) return;
  a_type_ptr to = skip_typerefs(e->type), from = skip_typerefs(o->type);
  a_type_ptr tp = e->type, fp = o->type; /* what is pointed at, or referred to */
  const char *msg = NULL;
  std::string text;
  if (!(e->is_lvalue || e->is_xvalue)) {
    if (to->kind == tk_pointer && from->kind == tk_pointer) {
      tp = to->variant.pointer.type;
      fp = from->variant.pointer.type;
    } else if ((to->kind == tk_pointer && from->kind == tk_integer && o->kind != enk_constant) ||
               (to->kind == tk_integer && from->kind == tk_pointer && to->variant.integer.bool_type == 0)) {
      msg = "do not use C-style cast to convert between unrelated types";
    } else {
      return;
    }
  }
  if (msg == NULL) {
    a_type_ptr t = skip_typerefs(tp), f = skip_typerefs(fp);
    if (t->kind == tk_template_param || f->kind == tk_template_param) return;
    const a_boolean classes = (t->kind == tk_class || t->kind == tk_struct) &&
                              (f->kind == tk_class || f->kind == tk_struct);
    if (classes && t != f && is_derived_from(t, f)) {
      text = "do not use C-style cast to downcast from a base to a derived class";
      if (f->variant.class_struct_union.any_virtual_functions_including_in_base_classes) {
        text += "; use dynamic_cast instead";
      }
      msg = text.c_str();
    } else if (classes && is_derived_from(f, t)) {
      return;
    } else if (t->kind == tk_void) {
      return;
    } else if (!core_similar_types(t, f)) {
      msg = "do not use C-style cast to convert between unrelated types";
    } else if (core_drops_const(tp, fp)) {
      msg = "do not use C-style cast to cast away constness";
    } else {
      return;
    }
  }
  tidy_report(&e->position, "cppcoreguidelines-pro-type-cstyle-cast", msg);
}

static void core_expr(an_expr_node_ptr e) {
  core_cstyle_cast(e);
  core_vararg(e);
  core_implicit_bool(e);
  if (e->kind == enk_operation) core_check_call(e);
  if ((e->kind == enk_lambda || e->kind == enk_temp_init) && e->variant.init.dynamic_init != NULL &&
      e->variant.init.dynamic_init->kind == dik_lambda) {
    core_check_lambda(e->variant.init.dynamic_init->variant.constant.lambda);
  }
}

static void core_routine(a_routine_ptr rout, a_type_ptr owner) {
  core_check_anonymous_function(rout);
  core_check_member_init(rout);
  if (rout->is_template_function && !rout->is_specialized && !rout->is_prototype_instantiation) {
    return;
  }
  if (rout->defined && rout->function_def_number != NULL_function_def_number &&
      !rout->is_defaulted && !rout->is_deleted) {
    core_block_variables(scope_for_routine_or_null(rout), 0);
  }
}

/* ---- misc-use-anonymous-namespace ---- */

static a_boolean core_in_anonymous_namespace(a_scope_ptr s) {
  while (s != NULL && s->kind == sck_namespace) {
    a_namespace_ptr n = s->variant.assoc_namespace;
    if (n == NULL || n->source_corresp.name == NULL) return TRUE;
    s = n->source_corresp.parent_scope;
  }
  return FALSE;
}

static void core_report_static(a_source_correspondence *sc, const char *what, const std::string &name) {
  a_line_number line = 0;
  if (sc->is_class_member || !tidy_in_primary(&sc->decl_position, &line)) return;
  a_const_char *file = NULL, *full = NULL;
  a_boolean at_end = FALSE;
  conv_seq_to_file_and_line(sc->decl_position.seq, &file, &full, &line, &at_end);
  if (file != NULL) {
    const char *dot = strrchr(file, '.');
    if (dot != NULL && dot[1] == 'h') return;
  }
  const std::string msg = what + std::string(" '") + name + "' declared 'static', move to anonymous namespace instead";
  tidy_report(&sc->decl_position, "misc-use-anonymous-namespace", msg.c_str());
}

/* The token pass sees function definitions; this sees variables too. */
static void core_statics(a_scope_ptr s) {
  if (core_in_anonymous_namespace(s)) return;
  for (a_variable_ptr v = s->variables; v != NULL; v = v->next) {
    if (v->compiler_generated || v->storage_class != sc_static || v->type == NULL) continue;
    const char *n = tidy_name(&v->source_corresp);
    if (n == NULL) continue;
    a_type_ptr t = v->type;
    while (skip_typerefs(t)->kind == tk_array) t = skip_typerefs(t)->variant.array.element_type;
    if ((f_get_type_qualifiers(t, C_dialect != C_dialect_cplusplus) & TQ_CONST) != 0) continue;
    core_report_static(&v->source_corresp, "variable", n);
  }
  for (a_routine_ptr r = s->routines; r != NULL; r = r->next) {
    if (r->compiler_generated || r->storage_class != sc_static) continue;
    const char *n = tidy_name(&r->source_corresp);
    if (r->special_kind == sfk_operator) {
      core_report_static(&r->source_corresp, "function",
                         std::string("operator") + opname_names[(int)r->variant.opname_kind]);
    } else if (r->special_kind == sfk_none && n != NULL) {
      core_report_static(&r->source_corresp, "function", n);
    }
  }
}

/* clang-tidy reports each declaration of a static function, not only its
   definition. */
static void core_static_redeclarations(a_scope_ptr s) {
  if (core_in_anonymous_namespace(s)) return;
  for (a_source_sequence_entry_ptr e = s->source_sequence_list; e != NULL; e = e->next) {
    if (e->entity.kind != iek_src_seq_secondary_decl) continue;
    a_src_seq_secondary_decl_ptr d = (a_src_seq_secondary_decl_ptr)e->entity.ptr;
    if (d->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)d->entity.ptr;
    if (r->compiler_generated || d->declared_storage_class != sc_static || r->special_kind != sfk_none) continue;
    const char *n = tidy_name(&r->source_corresp);
    a_line_number line = 0;
    if (n == NULL || r->source_corresp.is_class_member || !tidy_in_primary(&d->decl_position, &line)) continue;
    const std::string msg = std::string("function '") + n + "' declared 'static', move to anonymous namespace instead";
    tidy_report(&d->decl_position, "misc-use-anonymous-namespace", msg.c_str());
  }
}

/* bugprone-reserved-identifier: what a system header declares first may be
   declared again.  The token pass takes a name for reserved; this takes back
   the ones whose routine or namespace a header already has. */
static void core_system_redeclarations(a_scope_ptr file) {
  std::unordered_set<const void *> from_header;
  std::unordered_set<std::string> c_from_header; /* `extern "C"` is one function in any namespace */
  std::vector<std::pair<std::pair<const void *, std::string>, a_source_position>> here;
  std::vector<a_scope_ptr> scopes(1, file);
  while (!scopes.empty()) {
    a_scope_ptr s = scopes.back();
    scopes.pop_back();
    for (a_source_sequence_entry_ptr e = s->source_sequence_list; e != NULL; e = e->next) {
      a_source_correspondence *sc = NULL;
      const void *entity = e->entity.ptr;
      a_source_position pos = {0, 0};
      a_scope_ptr inner = NULL;
      an_il_entry_kind kind = e->entity.kind;
      if (kind == iek_src_seq_secondary_decl) {
        a_src_seq_secondary_decl_ptr d = (a_src_seq_secondary_decl_ptr)e->entity.ptr;
        kind = d->entity.kind;
        entity = d->entity.ptr;
        pos = d->decl_position;
      }
      if (kind == iek_routine) {
        sc = &((a_routine_ptr)entity)->source_corresp;
      } else if (kind == iek_namespace) {
        a_namespace_ptr n = (a_namespace_ptr)entity;
        sc = &n->source_corresp;
        if (!n->is_namespace_alias) inner = n->variant.assoc_scope;
      }
      if (inner != NULL) scopes.push_back(inner);
      if (sc == NULL) continue;
      if (pos.seq == 0) pos = sc->decl_position;
      const char *n = tidy_name(sc);
      a_line_number line = 0;
      if (n == NULL || n[0] != '_' || pos.seq == 0) continue;
      if (tidy_in_primary(&pos, &line)) {
        const a_boolean c = kind == iek_routine && sc->name_linkage != nlk_cplusplus_external;
        here.emplace_back(std::make_pair(entity, c ? std::string(n) : std::string()), pos);
      } else {
        from_header.insert(entity);
        if (kind == iek_routine && sc->name_linkage != nlk_cplusplus_external) c_from_header.insert(n);
      }
    }
  }
  for (const auto &h : here) {
    a_line_number line = 0;
    a_source_position pos = h.second;
    if ((from_header.count(h.first.first) || c_from_header.count(h.first.second)) && tidy_in_primary(&pos, &line)) {
      push_sem_diag(EDG_SEM_PLAIN, "bugprone-reserved-identifier", (uint32_t)line, (uint32_t)pos.column,
                    "<withdraw>", NULL);
    }
  }
}

static void core_scope(a_scope_ptr s) {
  if (s->kind == sck_file) core_system_redeclarations(s);
  if (s->kind != sck_file && s->kind != sck_namespace) return;
  core_statics(s);
  core_static_redeclarations(s);
  for (a_variable_ptr v = s->variables; v != NULL; v = v->next) core_check_variable(v);
  core_global_initializers(s);
}

/* cppcoreguidelines-pro-type-member-init on the constructor nobody wrote:
   where it is used, or where clang surely declares it (`= default`, virtual). */
static void core_implicit_ctor(a_type_ptr t) {
  if ((t->kind != tk_class && t->kind != tk_struct) || t->incomplete ||
      t->variant.class_struct_union.is_template_class ||
      t->variant.class_struct_union.is_prototype_instantiation ||
      t->variant.class_struct_union.is_nonreal_class || tidy_is_lambda_class(t)) return;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  a_line_number line = 0;
  const char *cn = tidy_name(&t->source_corresp);
  if (supp == NULL || cn == NULL || !tidy_in_primary(&t->source_corresp.decl_position, &line)) return;
  a_boolean used = FALSE, always = FALSE;
  for (an_il_entity_list_entry_ptr e = supp->member_declarations; e != NULL; e = e->next) {
    if (e->entity.kind != iek_routine || e->entity.ptr == NULL) continue;
    a_routine_ptr r = (a_routine_ptr)e->entity.ptr;
    if (r->is_virtual) always = TRUE;
    if (r->special_kind != sfk_constructor) continue;
    a_param_type_ptr params = skip_typerefs(r->type)->variant.routine.extra_info->param_type_list;
    if (!r->compiler_generated) {
      if (!r->is_defaulted || params != NULL) return;
      /* `T() = default;` is a definition, unless it is trivial: then each
         object is judged where it is declared. */
      if (tidy_trivially_constructed(t)) return;
      always = TRUE;
    }
    if (r->defined && skip_typerefs(r->type)->variant.routine.extra_info->param_type_list == NULL) used = TRUE;
  }
  /* A generated constructor is in the class's scope alone. */
  for (a_routine_ptr r = supp->assoc_scope == NULL ? NULL : supp->assoc_scope->routines; r != NULL; r = r->next) {
    if (r->special_kind == sfk_constructor && r->compiler_generated && r->defined &&
        skip_typerefs(r->type)->variant.routine.extra_info->param_type_list == NULL) used = TRUE;
  }
  if (!used && !always) return;
  /* Inherited constructors stand in for a declared one. */
  for (a_routine_ptr r = supp->assoc_scope == NULL ? NULL : supp->assoc_scope->routines; r != NULL; r = r->next) {
    if (r->is_inheriting_ctor) return;
  }
  for (an_il_entity_list_entry_ptr e = supp->member_declarations; e != NULL; e = e->next) {
    if (e->entity.kind == iek_routine && e->entity.ptr != NULL && ((a_routine_ptr)e->entity.ptr)->is_inheriting_ctor) return;
  }
  /* A deleted default constructor is not one, unless the virtual table makes the class count anyway. */
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL && !always; f = f->next) {
    if (f->has_initializer) continue;
    a_type_ptr ft = f->type;
    const a_boolean reference = skip_typerefs(ft)->kind == tk_pointer && skip_typerefs(ft)->variant.pointer.is_reference;
    const a_boolean constant = skip_typerefs(ft)->kind != tk_class && skip_typerefs(ft)->kind != tk_struct &&
                               (f_get_type_qualifiers(ft, TRUE) & TQ_CONST) != 0;
    if (reference || constant) return;
  }
  std::string missing, zeros;
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    a_type_ptr ft = skip_typerefs(f->type);
    if (!edg_tidy_option_bool("cppcoreguidelines-pro-type-member-init", "IgnoreArrays", FALSE)) {
      while (ft->kind == tk_array) ft = skip_typerefs(ft->variant.array.element_type);
    }
    const char *fname = tidy_name(&f->source_corresp);
    if (!tidy_needs_init(ft) || fname == NULL || f->has_initializer) continue;
    if (!missing.empty()) missing += ", ";
    missing += fname;
    zeros += tidy_zero_literal(f->type) + ";";
  }
  if (missing.empty()) return;
  const std::string msg = "constructor does not initialize these fields: " + missing;
  tidy_report(&t->source_corresp.decl_position, "cppcoreguidelines-pro-type-member-init", msg.c_str(), zeros.c_str());
}

static void core_type(a_type_ptr t) {
  core_implicit_ctor(t);
  if ((t->kind == tk_class || t->kind == tk_struct) && t->variant.class_struct_union.extra_info &&
      t->variant.class_struct_union.extra_info->assoc_scope != NULL) {
    for (a_variable_ptr v = t->variant.class_struct_union.extra_info->assoc_scope->variables;
         v != NULL; v = v->next) {
      core_check_variable(v);
    }
  }
}

/* `std::vector::empty`, `fclose`: a function's name as clang-tidy's lists
   spell it, or empty outside `std` and the global namespace. */
static std::string core_listed_name(a_routine_ptr r) {
  const char *n = tidy_name(&r->source_corresp);
  if (n == NULL) return std::string();
  std::string name = n;
  a_scope_ptr s = r->source_corresp.parent_scope;
  if (r->source_corresp.is_class_member) {
    a_type_ptr c = parent_class_of(r);
    const char *cn = c != NULL ? tidy_name(&c->source_corresp) : NULL;
    if (cn == NULL) return std::string();
    name = std::string(cn) + "::" + name;
    s = c->source_corresp.parent_scope;
  }
  std::string outer;
  while (s != NULL && s->kind == sck_namespace) {
    a_namespace_ptr ns = s->variant.assoc_namespace;
    const char *nn = ns != NULL ? tidy_name(&ns->source_corresp) : NULL;
    if (nn != NULL && !ns->is_inline) outer = nn; /* the outermost one wins */
    if (nn != NULL && !ns->is_inline && ns->source_corresp.parent_scope != NULL &&
        ns->source_corresp.parent_scope->kind == sck_namespace && strcmp(nn, "__cxx11") != 0) {
      return std::string(); /* a namespace inside another */
    }
    s = ns != NULL ? ns->source_corresp.parent_scope : NULL;
  }
  if (outer.empty()) return name;
  return outer == "std" ? "std::" + name : std::string();
}

/* A statement that drops what a call returns: bugprone-unused-return-value and
   cert-err33-c, which differ in their lists and in what `(void)` means. */
static void core_dropped_value(an_expr_node_ptr e) {
  static const std::unordered_set<std::string> kUnused = {
      "std::async", "std::launder", "std::remove", "std::remove_if", "std::unique", "std::unique_ptr::release",
      "std::basic_string::empty", "std::vector::empty", "std::back_inserter", "std::distance", "std::find",
      "std::find_if", "std::inserter", "std::lower_bound", "std::make_pair", "std::map::count", "std::map::find",
      "std::map::lower_bound", "std::multimap::equal_range", "std::multimap::upper_bound", "std::set::count",
      "std::set::find", "std::setfill", "std::setprecision", "std::setw", "std::upper_bound", "std::vector::at",
      "bsearch", "ferror", "feof", "isalnum", "isalpha", "isblank", "iscntrl", "isdigit", "isgraph", "islower",
      "isprint", "ispunct", "isspace", "isupper", "iswalnum", "iswprint", "iswspace", "isxdigit", "memchr", "memcmp",
      "strcmp", "strcoll", "strncmp", "strpbrk", "strrchr", "strspn", "strstr", "wcscmp", "access", "bind",
      "connect", "difftime", "dlsym", "fnmatch", "getaddrinfo", "getopt", "htonl", "htons", "iconv_open",
      "inet_addr", "isascii", "isatty", "mmap", "newlocale", "openat", "pathconf", "pthread_equal",
      "pthread_getspecific", "pthread_mutex_trylock", "readdir", "readlink", "recvmsg", "regexec", "scandir",
      "semget", "setjmp", "shm_open", "shmget", "sigismember", "strcasecmp", "strsignal", "ttyname",
  };
  static const std::unordered_set<std::string> kErr33 = {
      "aligned_alloc", "asctime_s", "at_quick_exit", "atexit", "bsearch", "bsearch_s", "btowc", "c16rtomb",
      "c32rtomb", "calloc", "clock", "cnd_broadcast", "cnd_init", "cnd_signal", "cnd_timedwait", "cnd_wait",
      "ctime_s", "fclose", "fflush", "fgetc", "fgetpos", "fgets", "fgetwc", "fopen", "fopen_s", "fprintf",
      "fprintf_s", "fputc", "fputs", "fputwc", "fputws", "fread", "freopen", "freopen_s", "fscanf", "fscanf_s",
      "fseek", "fsetpos", "ftell", "fwprintf", "fwprintf_s", "fwrite", "fwscanf", "fwscanf_s", "getc", "getchar",
      "getenv", "getenv_s", "gets_s", "getwc", "getwchar", "gmtime", "gmtime_s", "localtime", "localtime_s",
      "malloc", "mbrtoc16", "mbrtoc32", "mbsrtowcs", "mbsrtowcs_s", "mbstowcs", "mbstowcs_s", "memchr", "mktime",
      "mtx_init", "mtx_lock", "mtx_timedlock", "mtx_trylock", "mtx_unlock", "printf_s", "putc", "putwc", "raise",
      "realloc", "remove", "rename", "scanf", "scanf_s", "setlocale", "setvbuf", "signal", "snprintf", "snprintf_s",
      "sprintf", "sprintf_s", "sscanf", "sscanf_s", "strchr", "strerror_s", "strftime", "strpbrk", "strrchr",
      "strstr", "strtod", "strtof", "strtoimax", "strtok", "strtok_s", "strtol", "strtold", "strtoll", "strtoul",
      "strtoull", "strtoumax", "strxfrm", "swprintf", "swprintf_s", "swscanf", "swscanf_s", "thrd_create",
      "thrd_detach", "thrd_join", "thrd_sleep", "time", "timespec_get", "tmpfile", "tmpfile_s", "tmpnam", "tmpnam_s",
      "tss_create", "tss_get", "tss_set", "ungetc", "ungetwc", "vfprintf", "vfprintf_s", "vfscanf", "vfscanf_s",
      "vfwprintf", "vfwprintf_s", "vfwscanf", "vfwscanf_s", "vprintf_s", "vscanf", "vscanf_s", "vsnprintf",
      "vsnprintf_s", "vsprintf", "vsprintf_s", "vsscanf", "vsscanf_s", "vswprintf", "vswprintf_s", "vswscanf",
      "vswscanf_s", "vwprintf_s", "vwscanf", "vwscanf_s", "wcrtomb", "wcschr", "wcsftime", "wcspbrk", "wcsrchr",
      "wcsrtombs", "wcsrtombs_s", "wcsstr", "wcstod", "wcstof", "wcstoimax", "wcstok", "wcstok_s", "wcstol",
      "wcstold", "wcstoll", "wcstombs", "wcstombs_s", "wcstoul", "wcstoull", "wcstoumax", "wcsxfrm", "wctob",
      "wctrans", "wctype", "wmemchr", "wprintf_s", "wscanf", "wscanf_s",
  };
  a_boolean voided = FALSE;
  while (e != NULL) {
    if (e->kind == enk_object_lifetime) {
      e = e->variant.object_lifetime.expr;
    } else if (e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL &&
               (e->variant.init.dynamic_init->kind == dik_expression ||
                e->variant.init.dynamic_init->kind == dik_class_result_via_ctor)) {
      e = e->variant.init.dynamic_init->variant.expression;
    } else if (e->kind == enk_operation && e->variant.operation.kind == eok_cast && !e->compiler_generated &&
               skip_typerefs(e->type)->kind == tk_void) {
      voided = TRUE;
      e = e->variant.operation.operands;
    } else if (e->kind == enk_operation && (e->variant.operation.kind == eok_parens ||
                                            e->variant.operation.kind == eok_ref_indirect ||
                                            (e->compiler_generated && e->variant.operation.kind == eok_cast))) {
      e = e->variant.operation.operands;
    } else {
      break;
    }
  }
  if (e == NULL || e->kind != enk_operation) return;
  const an_expr_operator_kind op = e->variant.operation.kind;
  an_expr_node_ptr f = e->variant.operation.operands;
  if ((op != eok_call && op != eok_dot_member_call && op != eok_points_to_member_call) || f == NULL ||
      f->kind != enk_routine || f->variant.routine.ptr == NULL) {
    return;
  }
  a_routine_ptr r = f->variant.routine.ptr;
  a_type_ptr rt = skip_typerefs(r->type);
  if (rt->kind != tk_routine) return;
  a_type_ptr ret = skip_typerefs(rt->variant.routine.return_type);
  if (ret->kind == tk_void) return;
  const std::string name = core_listed_name(r);
  const char *msg = "the value returned by this function should not be disregarded; neglecting it may lead to errors";
  const char *check = "bugprone-unused-return-value";
  a_boolean unused = kUnused.count(name) != 0;
  if (edg_tidy_option(check, "CheckedFunctions") != NULL) {
    unused = tidy_matches_any(tidy_option_items(check, "CheckedFunctions", ""), tidy_qualified_name(&r->source_corresp));
  }
  if (edg_tidy_option(check, "CheckedReturnTypes") != NULL) {
    if (!unused && (ret->kind == tk_class || ret->kind == tk_struct || ret->kind == tk_integer)) {
      unused = tidy_matches_any(tidy_option_items(check, "CheckedReturnTypes", ""),
                                tidy_qualified_name(&ret->source_corresp));
    }
  } else if (!unused && (ret->kind == tk_class || ret->kind == tk_struct || ret->kind == tk_integer)) {
    const char *tn = tidy_name(&ret->source_corresp);
    unused = tn != NULL && (strcmp(tn, "error_code") == 0 || strcmp(tn, "error_condition") == 0 ||
                            strcmp(tn, "errc") == 0 || strcmp(tn, "expected") == 0);
  }
  a_source_position *pos = e->expr_range.start.seq != 0 ? &e->expr_range.start : &e->position;
  if (unused && voided && edg_tidy_option_bool(check, "AllowCastToVoid", FALSE)) unused = FALSE;
  if (unused) tidy_report(pos, "bugprone-unused-return-value", msg);
  a_boolean err33 = kErr33.count(name) != 0;
  if (edg_tidy_option("cert-err33-c", "CheckedFunctions") != NULL) {
    err33 = tidy_matches_any(tidy_option_items("cert-err33-c", "CheckedFunctions", ""),
                             tidy_qualified_name(&r->source_corresp));
  }
  if (!err33 && edg_tidy_option("cert-err33-c", "CheckedReturnTypes") != NULL &&
      (ret->kind == tk_class || ret->kind == tk_struct || ret->kind == tk_integer)) {
    err33 = tidy_matches_any(tidy_option_items("cert-err33-c", "CheckedReturnTypes", ""),
                             tidy_qualified_name(&ret->source_corresp));
  }
  if (err33 && (!voided || !edg_tidy_option_bool("cert-err33-c", "AllowCastToVoid", TRUE))) {
    tidy_report(pos, "cert-err33-c", msg);
  }
}

static void core_statement(a_statement_ptr s) {
  if (s->kind == stmk_if || s->kind == stmk_while || s->kind == stmk_end_test_while || s->kind == stmk_for) {
    core_condition(s->expr);
  }
  if (s->kind == stmk_expr && !s->compiler_generated) core_dropped_value(s->expr);
  if (s->kind == stmk_for && s->variant.for_loop.extra_info != NULL) {
    core_dropped_value(s->variant.for_loop.extra_info->increment);
  }
}

/* modernize-use-bool-literals: the token pass goes by names; an integer
   constant that the types say is used as a number takes its finding back. */
static void bool_literal_number(an_expr_node_ptr o) {
  if (o == NULL || o->kind != enk_constant || o->type == NULL) return;
  a_type_ptr t = skip_typerefs(o->type);
  a_line_number line = 0;
  if (t->kind != tk_integer || t->variant.integer.bool_type || !tidy_in_primary(&o->expr_range.start, &line)) return;
  push_sem_diag(EDG_SEM_PLAIN, "modernize-use-bool-literals", (uint32_t)line, (uint32_t)o->expr_range.start.column,
                "<withdraw>", NULL);
}
/* A cast, written or not, of an integer literal to `bool` or to a pointer:
   what modernize-use-bool-literals and modernize-use-nullptr replace. */
static void literal_cast_of(an_expr_node_ptr cast, an_expr_node_ptr o, a_boolean to_bool) {
  if (o != NULL && o->kind == enk_operation && o->variant.operation.kind == eok_question) {
    for (an_expr_node_ptr side = o->variant.operation.operands->next; side != NULL; side = side->next) {
      literal_cast_of(cast, side, to_bool);
    }
    return;
  }
  if (o == NULL || o->kind != enk_constant || o->type == NULL || skip_typerefs(o->type)->kind != tk_integer) return;
  a_line_number line = 0;
  a_source_position pos = o->expr_range.start;
  if (pos.seq == 0 || !tidy_in_primary(&pos, &line) || line <= 0 || (size_t)line > g_line_starts.size()) return;
  const size_t at = g_line_starts[line - 1] + g_columns.byte_col((uint32_t)line, (uint32_t)pos.column) - 1;
  if (at >= g_text.size() || !isdigit((unsigned char)g_text[at])) return;
  if (!to_bool && g_text[at] != '0') return;
  /* A written cast is reported where it starts. */
  if (to_bool && !cast->compiler_generated) {
    a_line_number first = 0;
    a_source_position start = cast->expr_range.start;
    if (start.seq != 0 && tidy_in_primary(&start, &first) && first == line) pos = start;
  }
  push_sem_diag(EDG_SEM_PLAIN, to_bool ? "modernize-use-bool-literals" : "modernize-use-nullptr", (uint32_t)line,
                (uint32_t)pos.column,
                to_bool ? "converting integer literal to bool, use bool literal instead" : "use nullptr", NULL);
}
static void literal_cast(an_expr_node_ptr e) {
  if (e->kind != enk_operation || e->type == NULL) return;
  const an_expr_operator_kind op = e->variant.operation.kind;
  if (op != eok_cast && op != eok_bool_cast) return;
  a_type_ptr t = skip_typerefs(e->type);
  const a_boolean to_bool = core_is_bool(e->type);
  if (to_bool || t->kind == tk_pointer || t->kind == tk_ptr_to_member) {
    literal_cast_of(e, e->variant.operation.operands, to_bool);
  }
}
static void bool_literal_expr(an_expr_node_ptr e) {
  literal_cast(e);
  if (e->kind != enk_operation || e->variant.operation.kind == eok_bool_cast || tidy_is_conversion(e->variant.operation.kind)) return;
  for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) bool_literal_number(o);
}
static void bool_literal_statement(a_statement_ptr s) {
  if (s->kind == stmk_return) bool_literal_number(s->expr);
}
/* readability-redundant-nested-if: clang-tidy leaves two `if`s alone when a
   condition of either goes through a conversion function. */
static a_boolean core_converts(an_expr_node_ptr e, int depth) {
  if (e == NULL || depth > 24) return FALSE;
  if (e->kind == enk_object_lifetime) return core_converts(e->variant.object_lifetime.expr, depth + 1);
  if (e->kind == enk_condition) return e->variant.condition != NULL && core_converts(e->variant.condition->expr, depth + 1);
  if (e->kind != enk_operation) return FALSE;
  an_expr_node_ptr o = e->variant.operation.operands;
  if (e->variant.operation.kind == eok_dot_member_call && o != NULL && o->kind == enk_routine &&
      o->variant.routine.ptr->special_kind == sfk_conversion) {
    return TRUE;
  }
  for (; o != NULL; o = o->next) {
    if (core_converts(o, depth + 1)) return TRUE;
  }
  return FALSE;
}
static void nested_if_statement(a_statement_ptr s) {
  if (s->kind != stmk_if) return;
  a_statement_ptr in = s->variant.if_stmt.then_statement;
  while (in != NULL && in->kind == stmk_block && in->variant.block.statements != NULL &&
         in->variant.block.statements->next == NULL) {
    in = in->variant.block.statements;
  }
  if (in == NULL || in->kind != stmk_if || (!core_converts(s->expr, 0) && !core_converts(in->expr, 0))) return;
  a_line_number line = 0;
  if (!tidy_in_primary(&s->position, &line)) return;
  push_sem_diag(EDG_SEM_PLAIN, "readability-redundant-nested-if", (uint32_t)line, (uint32_t)s->position.column,
                "<withdraw>", NULL);
}
static RegisterSem nested_if_reg([] {
  SemExtension e;
  e.statement = nested_if_statement;
  return e;
}());

static RegisterSem bool_literal_reg([] {
  SemExtension e;
  e.expr = bool_literal_expr;
  e.statement = bool_literal_statement;
  return e;
}());

/* readability-make-member-function-const: reading a private or protected
   member keeps a method non-const unless what is read is a number; its
   pointers, arrays and objects are the object's own state. */
static void const_member_expr(an_expr_node_ptr e) {
  static std::unordered_set<an_expr_node_ptr> inner; /* a longer chain judges it */
  if (g_curr_routine == NULL || e->kind != enk_operation) return;
  const an_expr_operator_kind op = e->variant.operation.kind;
  if (op != eok_dot_field && op != eok_points_to_field) return;
  an_expr_node_ptr o = e->variant.operation.operands;
  if (o == NULL || o->next == NULL || o->next->kind != enk_field) return;
  an_expr_node_ptr base = o;
  an_expr_operator_kind from = op;
  a_boolean hidden = o->next->variant.field.ptr->source_corresp.access != as_public;
  while (base != NULL && base->kind == enk_operation) {
    const an_expr_operator_kind b = base->variant.operation.kind;
    if (b == eok_dot_field || b == eok_points_to_field) {
      /* What `->` goes through is a pointer read, judged on its own. */
      if (from == eok_dot_field) {
        inner.insert(base);
        an_expr_node_ptr bo = base->variant.operation.operands;
        if (bo != NULL && bo->next != NULL && bo->next->kind == enk_field &&
            bo->next->variant.field.ptr->source_corresp.access != as_public) {
          hidden = TRUE;
        }
      }
      from = b;
    } else if (b != eok_indirect && b != eok_ref_indirect && b != eok_cast) {
      return; /* through a call or a subscript: judged where the member is */
    }
    base = base->variant.operation.operands;
  }
  if (inner.count(e) || base == NULL || base->kind != enk_variable ||
      !base->variant.variable.ptr->is_this_parameter) {
    return;
  }
  a_field_ptr f = o->next->variant.field.ptr;
  /* An array decays, which is no read, when anything on the way is hidden. */
  if (f->source_corresp.access == as_public && (!hidden || skip_typerefs(f->type)->kind != tk_array)) return;
  a_type_ptr t = skip_typerefs(f->type);
  if (t->kind == tk_pointer && t->variant.pointer.is_reference) t = skip_typerefs(t->variant.pointer.type);
  const a_boolean number = t->kind == tk_float || (t->kind == tk_integer && !t->variant.integer.enum_type);
  if (!number) g_body_mutates_this = TRUE;
}
static RegisterSem const_member_reg([] {
  SemExtension e;
  e.expr = const_member_expr;
  return e;
}());

static RegisterSem core_reg({core_expr, core_statement, core_routine, core_type, core_scope});

/* ---- modernize-loop-convert: what its fix declares ----

   For each element access of an index loop, whether it may write through the
   element.  Each access reports the loop's state so far; the last one stands. */

struct CoreLoop {
  a_source_position at;
  int accesses = 0;
  bool written = false;
};
static std::unordered_map<a_variable_ptr, CoreLoop> &core_loops() {
  static std::unordered_map<a_variable_ptr, CoreLoop> loops;
  return loops;
}

static a_variable_ptr core_variable(an_expr_node_ptr e) {
  e = tidy_as_written(e);
  while (e != NULL && e->kind == enk_operation && tidy_is_conversion(e->variant.operation.kind)) {
    e = e->variant.operation.operands;
  }
  return e != NULL && e->kind == enk_variable ? e->variant.variable.ptr : NULL;
}

static void core_loop_statement(a_statement_ptr s) {
  if (s->kind != stmk_for || s->expr == NULL || s->expr->kind != enk_operation) return;
  a_variable_ptr index = core_variable(s->expr->variant.operation.operands);
  if (index == NULL) return;
  CoreLoop loop;
  loop.at = s->position;
  core_loops()[index] = loop;
}

/* The index variable `e` takes an element of an array or container by. */
static a_variable_ptr core_element_index(an_expr_node_ptr e) {
  if (e == NULL || e->kind != enk_operation) return NULL;
  if (e->variant.operation.kind == eok_subscript) {
    /* Of an array, not of a pointer, which has no range. */
    an_expr_node_ptr o = e->variant.operation.operands;
    if (o == NULL || o->kind != enk_operation || o->variant.operation.kind != eok_array_to_pointer) return NULL;
    return core_variable(o->next);
  }
  if (e->variant.operation.kind != eok_ref_indirect) return NULL;
  an_expr_node_ptr call = e->variant.operation.operands;
  a_routine_ptr r = core_callee(call);
  if (r == NULL || r->special_kind != sfk_operator || r->variant.opname_kind != onk_subscript) return NULL;
  an_expr_node_ptr o = call->variant.operation.operands->next;
  return o != NULL ? core_variable(o->next) : NULL;
}

/* How the loop declares its element, up to the name. */
static std::string core_element_declaration(a_type_ptr element, bool written) {
  const bool constant = (f_get_type_qualifiers(element, TRUE) & TQ_CONST) != 0;
  a_type_ptr t = skip_typerefs(element);
  if ((t->kind == tk_integer && !t->variant.integer.enum_type) || t->kind == tk_float) {
    const std::string name = tidy_type_str(t, TRUE, NULL);
    return written ? name + " & " : name + " ";
  }
  if (t->kind == tk_pointer) return constant || t->variant.pointer.is_reference ? "" : "auto & ";
  if (written) return "auto & ";
  if ((t->kind == tk_integer) || ((t->kind == tk_class || t->kind == tk_struct) && t->size <= 16 && tidy_trivially_copyable(t))) {
    return "auto ";
  }
  return t->kind == tk_class || t->kind == tk_struct ? "const auto & " : "";
}

/* `element` used by `parent`, or by nothing this walk can see where it is NULL. */
static void core_loop_access(an_expr_node_ptr element, an_expr_node_ptr parent) {
  /* Parents are walked first: what one of them judged is not judged again. */
  static std::unordered_set<an_expr_node_ptr> judged;
  a_variable_ptr index = core_element_index(element);
  if (index == NULL) return;
  auto it = core_loops().find(index);
  if (it == core_loops().end() || !judged.insert(element).second) return;
  CoreLoop &loop = it->second;
  const bool read = !element->is_lvalue ||
                    (parent != NULL && parent->variant.operation.kind == eok_lvalue_adjust && parent->type != NULL &&
                     (f_get_type_qualifiers(parent->type, TRUE) & TQ_CONST) != 0) ||
                    (f_get_type_qualifiers(element->type, TRUE) & TQ_CONST) != 0;
  ++loop.accesses;
  loop.written = loop.written || !read;
  const std::string hint = core_element_declaration(element->type, loop.written) + "|" + std::to_string(loop.accesses);
  /* Not tidy_report, which keeps one finding of a check at a place. */
  a_line_number line = 0;
  if (tidy_in_primary(&loop.at, &line)) {
    push_sem_diag(EDG_SEM_PLAIN, "modernize-loop-convert", (uint32_t)line, (uint32_t)loop.at.column, "<hint>", hint.c_str());
  }
}

static void core_loop_expr(an_expr_node_ptr e) {
  if (core_loops().empty() || e->kind != enk_operation) return;
  for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) core_loop_access(o, e);
  core_loop_access(e, NULL);
}
static RegisterSem core_loop_reg([] {
  SemExtension e;
  e.statement = core_loop_statement;
  e.expr = core_loop_expr;
  return e;
}());
