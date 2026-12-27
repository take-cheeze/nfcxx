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

/* ---- variables: llvm-twine-local, llvm-prefer-register-over-unsigned ---- */

static void core_check_lambda(a_lambda_ptr l);
static void tidy_check_expr(an_expr_node_ptr expr, a_boolean is_discarded_top);
static void tidy_check_stmt(a_statement_ptr stmt);
static void core_block_variables(a_scope_ptr s, int depth);

static bool core_is_mine(const char *check) {
  static const char *const kNames[] = {
      "llvm-redundant-casting", "llvm-use-new-mlir-op-builder",
      "cppcoreguidelines-pro-bounds-avoid-unchecked-container-access",
      "cppcoreguidelines-misleading-capture-default-by-value", "llvm-twine-local",
      "llvm-prefer-register-over-unsigned"};
  for (const char *n : kNames) {
    if (strcmp(check, n) == 0) return true;
  }
  return false;
}

/* Walk parts the bridge skips, for the checks of this file only: whatever else
   the walk says is dropped. */
template <class Fn>
static void core_only(const Fn &fn) {
  std::unordered_set<const void *> mutated;
  std::vector<a_variable_ptr> locals;
  std::unordered_set<const void *> *old_mutated = g_mutated_vars;
  std::vector<a_variable_ptr> *old_locals = g_local_vars;
  const a_boolean old_uses_this = g_body_uses_this;
  g_mutated_vars = &mutated;
  g_local_vars = &locals;
  const size_t before = g_diag_count;
  fn();
  size_t kept = before;
  for (size_t i = before; i < g_diag_count; ++i) {
    if (core_is_mine(g_diags[i].check)) g_diags[kept++] = g_diags[i];
    else free(g_diags[i].message), free(g_diags[i].entity_name);
  }
  g_diag_count = kept;
  g_mutated_vars = old_mutated;
  g_local_vars = old_locals;
  g_body_uses_this = old_uses_this;
}

static void core_walk_init(a_dynamic_init_ptr d, int depth);

static void core_walk_constant(a_constant_ptr c, int depth) {
  if (c == NULL || depth > 40) return;
  if (c->kind == ck_dynamic_init) {
    core_walk_init(c->variant.dynamic_init.ptr, depth + 1);
  } else if (c->kind == ck_aggregate && c->variant.aggregate.has_dynamic_init_component) {
    for (a_constant_ptr x = c->variant.aggregate.first_constant; x != NULL; x = x->next) {
      core_walk_constant(x, depth + 1);
    }
  }
}

static void core_walk_init(a_dynamic_init_ptr d, int depth) {
  if (d == NULL || depth > 40) return;
  if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) {
    tidy_check_expr(d->variant.expression, FALSE);
  } else if (d->kind == dik_constructor) {
    for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) {
      tidy_check_expr(a, FALSE);
    }
  } else if (d->kind == dik_nonconstant_aggregate) {
    core_walk_constant(d->variant.constant.ptr, depth);
  }
}

static void core_lambda_body(a_lambda_ptr l) {
  static std::unordered_set<const void *> seen;
  a_routine_ptr r = l->lambda_routine;
  if (r == NULL || r->function_def_number == NULL_function_def_number ||
      !seen.insert(l).second) {
    return;
  }
  a_scope_ptr fscope = scope_for_routine_or_null(r);
  if (fscope == NULL || fscope->assoc_block == NULL) return;
  core_only([&] { tidy_check_stmt(fscope->assoc_block); });
  core_block_variables(fscope, 0);
}

static void core_statement(a_statement_ptr s) {
  if (s->kind != stmk_range_based_for || s->variant.range_based_for_loop.extra_info == NULL) return;
  a_variable_ptr range = s->variant.range_based_for_loop.extra_info->range;
  if (range != NULL && range->init_kind == initk_dynamic) {
    core_only([&] { core_walk_init(range->initializer.dynamic, 0); });
  }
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

static void core_check_variable(a_variable_ptr v) {
  if (v->init_kind == initk_dynamic && v->initializer.dynamic != NULL &&
      v->initializer.dynamic->kind == dik_lambda) {
    core_check_lambda(v->initializer.dynamic->variant.constant.lambda);
  }
  if (v->compiler_generated || v->is_parameter || v->is_this_parameter || v->type == NULL) return;
  if (v->init_kind == initk_dynamic) {
    core_only([&] { core_walk_init(v->initializer.dynamic, 0); });
  }
  if (core_is_class(v->type, "llvm", "Twine")) {
    tidy_report(&v->source_corresp.decl_position, "llvm-twine-local",
                "twine variables are prone to use-after-free bugs");
  }
  core_check_register(v);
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
      case stmk_range_based_for:
      case stmk_goto:
      case stmk_try_block:
      case stmk_return:
        return;
      default:
        break;
    }
    if (s->kind != stmk_expr || s->expr == NULL) continue;
    an_expr_node_ptr e = s->expr;
    if (e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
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
    tidy_report(&s->position, "cppcoreguidelines-prefer-member-initializer", msg);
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
    if (core_is_class(cls, "std", "map") || core_is_class(cls, "std", "unordered_map") ||
        core_is_class(cls, "std", "flat_map")) {
      return;
    }
    /* tier2_checks.cc needs the start of `p->operator[](i)`. */
    a_line_number line = 0;
    char start[48];
    tidy_in_primary(&expr->expr_range.start, &line);
    snprintf(start, sizeof(start), "%u:%u", (unsigned)line, (unsigned)expr->expr_range.start.column);
    tidy_report(&expr->position, "cppcoreguidelines-pro-bounds-avoid-unchecked-container-access",
                "possibly unsafe 'operator[]', consider bounds-safe alternatives", start);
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

static void core_expr(an_expr_node_ptr e) {
  if (e->kind == enk_operation) core_check_call(e);
  if (e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL &&
      e->variant.init.dynamic_init->kind == dik_nonconstant_aggregate) {
    core_only([&] { core_walk_init(e->variant.init.dynamic_init, 0); });
  }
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

static void core_scope(a_scope_ptr s) {
  if (s->kind != sck_file && s->kind != sck_namespace) return;
  for (a_variable_ptr v = s->variables; v != NULL; v = v->next) core_check_variable(v);
  core_global_initializers(s);
}

static void core_type(a_type_ptr t) {
  if ((t->kind == tk_class || t->kind == tk_struct) && t->variant.class_struct_union.extra_info &&
      t->variant.class_struct_union.extra_info->assoc_scope != NULL) {
    for (a_variable_ptr v = t->variant.class_struct_union.extra_info->assoc_scope->variables;
         v != NULL; v = v->next) {
      core_check_variable(v);
    }
  }
}

static RegisterSem core_reg({core_expr, core_statement, core_routine, core_type, core_scope});
