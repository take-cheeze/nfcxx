/* tokfix: semantic checks, included into edg_tidy_bridge.cc. */

/* A copy constructor that default-constructs a base. */
static void tokfix_copy_constructor_init(a_routine_ptr r, a_type_ptr owner) {
  static std::unordered_set<const void *> seen;
  if (r->special_kind != sfk_constructor || r->compiler_generated || r->is_defaulted || !r->defined ||
      r->is_template_function || r->function_def_number == NULL_function_def_number || !seen.insert(r).second) {
    return;
  }
  if (owner == NULL) owner = parent_class_of(r);
  if (owner == NULL) return;
  a_type_qualifier_set qualifiers;
  if (!is_copy_constructor(r, skip_typerefs(owner), &qualifiers, FALSE, FALSE)) return;
  a_scope_ptr body = scope_for_routine_or_null(r);
  if (body == NULL) return;
  a_class_type_supplement_ptr supp = class_type_supp(skip_typerefs(owner));
  for (a_base_class_ptr bc = supp ? supp->base_classes : NULL; bc != NULL; bc = bc->next) {
    if (!bc->direct && !bc->is_virtual) continue;
    a_type_ptr base = skip_typerefs(bc->type);
    if (base->variant.class_struct_union.field_list == NULL) continue;
    a_constructor_init_ptr ci = body->variant.routine.constructor_inits;
    while (ci != NULL && !((ci->kind == cik_direct_base_class || ci->kind == cik_virtual_base_class) &&
                           skip_typerefs(ci->variant.base_class->type) == base)) {
      ci = ci->next;
    }
    /* A base without an entry, or one default- or zero-initialized. */
    a_dynamic_init_ptr di = ci != NULL ? ci->initializer : NULL;
    if (di != NULL && di->kind != dik_none && di->kind != dik_zero &&
        (di->kind != dik_constructor || di->variant.constructor.ptr == NULL ||
         !is_default_constructor(di->variant.constructor.ptr, FALSE))) {
      continue;
    }
    tidy_report(&r->source_corresp.decl_position, "bugprone-copy-constructor-init",
                "calling a base constructor other than the copy constructor");
    return;
  }
}

/* `throw x;` copying with a copy constructor that may throw. */
static void tokfix_throw_copy(an_expr_node_ptr e) {
  if (e->kind != enk_throw || e->variant.throw_info == NULL) return;
  a_dynamic_init_ptr di = e->variant.throw_info->dynamic_init;
  if (di == NULL || di->kind != dik_constructor) return;
  a_routine_ptr ctor = di->variant.constructor.ptr;
  if (ctor == NULL || ctor->compiler_generated || ctor->is_defaulted) return;
  a_type_ptr owner = parent_class_of(ctor);
  a_type_qualifier_set qualifiers;
  if (owner == NULL || !is_copy_constructor(ctor, skip_typerefs(owner), &qualifiers, FALSE, FALSE)) return;
  if (bp::declared_noexcept(ctor) == 1) return;
  a_source_position pos = e->expr_range.start;
  pos.column += 6; /* past `throw ` */
  an_expr_node_ptr arg = di->variant.constructor.args;
  if (arg != NULL && arg->expr_range.start.column > pos.column) pos = arg->expr_range.start;
  tidy_report(&pos, "bugprone-exception-copy-constructor-throws",
              "thrown exception type is not nothrow copy constructible");
}

/* google-readability-casting: which cast clang-tidy asks for needs the types.
   The token check finds the casts; main.cc takes the message from here. */
static bool tokfix_needs_const_cast(a_type_ptr s, a_type_ptr d, bool *same_unqualified) {
  bool drops = false;
  while (s->kind == tk_pointer && d->kind == tk_pointer) {
    a_type_ptr sp = s->variant.pointer.type, dp = d->variant.pointer.type;
    drops |= (get_type_qualifiers(sp) & TQ_CONST) != 0 && (get_type_qualifiers(dp) & TQ_CONST) == 0;
    s = skip_typerefs(sp);
    d = skip_typerefs(dp);
  }
  *same_unqualified = identical_types(s, d);
  return drops;
}

static bool tokfix_function_like(a_type_ptr t) {
  t = skip_typerefs(t);
  if (t->kind == tk_pointer) t = skip_typerefs(t->variant.pointer.type);
  return t->kind == tk_routine;
}

static bool tokfix_arithmetic(a_type_ptr t) {
  return t->kind == tk_integer || t->kind == tk_float || t->kind == tk_nullptr;
}

static void tokfix_casting(an_expr_node_ptr e) {
  if (e->kind != enk_operation || e->compiler_generated || e->expr_range.start.seq == 0) return;
  const an_expr_operator_kind op = e->variant.operation.kind;
  if (op != eok_cast && op != eok_bool_cast && op != eok_base_class_cast && op != eok_derived_class_cast &&
      op != eok_lvalue_cast) {
    return;
  }
  if (e->is_static_cast) return;
  an_expr_node_ptr in = e->variant.operation.operands;
  if (in == NULL || e->type == NULL || (in->expr_range.start.seq == e->expr_range.start.seq &&
                                        in->expr_range.start.column == e->expr_range.start.column)) {
    return;
  }
  /* The operand as written, behind what the front end added. */
  while (in->kind == enk_operation && in->variant.operation.operands != NULL &&
         in->variant.operation.kind != eok_ref_indirect &&
         in->variant.operation.kind != eok_points_to_field && in->variant.operation.kind != eok_dot_field && (in->compiler_generated || in->variant.operation.kind == eok_array_to_pointer ||
          (tidy_is_conversion(in->variant.operation.kind) &&
           in->expr_range.start.seq == in->variant.operation.operands->expr_range.start.seq &&
           in->expr_range.start.column == in->variant.operation.operands->expr_range.start.column))) {
    in = in->variant.operation.operands;
  }
  if (in->type == NULL) return;
  a_type_ptr from = in->type;
  if (skip_typerefs(from)->kind == tk_pointer && skip_typerefs(from)->variant.pointer.is_reference) {
    from = skip_typerefs(from)->variant.pointer.type;
  }
  a_type_ptr written_from = make_unqualified_type(from), written_to = make_unqualified_type(e->type);
  a_type_ptr s = skip_typerefs(written_from), d = skip_typerefs(written_to);
  if (d->kind == tk_void || d->kind == tk_class || d->kind == tk_struct || d->kind == tk_union) return;
  const char *use = "static_cast/const_cast/reinterpret_cast";
  const bool dependent = is_template_dependent_type(s) || is_template_dependent_type(d);
  if (!dependent) {
    bool same_unqualified = false;
    const bool drops = tokfix_needs_const_cast(s, d, &same_unqualified);
    const bool pointers = s->kind == tk_pointer && d->kind == tk_pointer && !s->variant.pointer.is_reference &&
                          !d->variant.pointer.is_reference;
    /* A folded number may already carry the cast's type. */
    const bool folded = in->kind == enk_constant && s->kind != tk_pointer;
    if (!folded && tidy_quoted_type(written_from) == tidy_quoted_type(written_to)) {
      tidy_report(&e->expr_range.start, "google-readability-casting", "redundant cast to the same type");
      return;
    }
    if ((s->kind == tk_routine && pointers == false && d->kind == tk_pointer &&
         tokfix_function_like(d)) ||
        (tokfix_function_like(s) && tokfix_function_like(d))) {
      use = "static_cast";
    } else if (identical_types(s, d)) {
      /* a different spelling of one type: clang-tidy names a cast for numbers only */
      if (tokfix_arithmetic(s)) use = "static_cast";
    } else if (drops && same_unqualified) {
      use = "const_cast";
    } else if (op == eok_derived_class_cast) {
      use = "static_cast";
    } else if (tokfix_arithmetic(s) && tokfix_arithmetic(d)) {
      use = "static_cast";
    } else if (op != eok_base_class_cast && !drops && d->kind == tk_pointer && !d->variant.pointer.is_reference &&
               (pointers || s->kind == tk_array || s->kind == tk_routine)) {
      /* An array to a pointer to its own element is no bit cast. */
      if (!(s->kind == tk_array && identical_types(skip_typerefs(s->variant.array.element_type),
                                                   skip_typerefs(d->variant.pointer.type)))) {
        a_type_ptr to = s->kind == tk_pointer ? skip_typerefs(s->variant.pointer.type) : NULL;
        use = to != NULL && to->kind == tk_void ? "static_cast" : "reinterpret_cast";
      }
    }
  }
  /* The builtin's type is not the one it is used at here. */
  if (in->kind == enk_builtin_operation && !dependent) use = "static_cast/const_cast/reinterpret_cast";
  const std::string message = std::string("C-style casts are discouraged; use ") + use;
  tidy_report(&e->expr_range.start, "google-readability-casting", message.c_str());
}

/* readability-use-std-min-max: the fix names the type where the compared
   operands, as written, are not of one type. */
static void tokfix_min_max(a_statement_ptr s) {
  if (s->kind != stmk_if || s->expr == NULL) return;
  an_expr_node_ptr c = s->expr;
  while (c->kind == enk_operation && c->compiler_generated && c->variant.operation.operands != NULL &&
         c->variant.operation.operands->next == NULL) {
    c = c->variant.operation.operands;
  }
  if (c->kind != enk_operation || (c->variant.operation.kind != eok_lt && c->variant.operation.kind != eok_gt &&
                                   c->variant.operation.kind != eok_le && c->variant.operation.kind != eok_ge)) {
    return;
  }
  a_type_ptr written[2], converted = NULL;
  int i = 0, constants = 0;
  for (an_expr_node_ptr o = c->variant.operation.operands; o != NULL && i < 2; o = o->next, ++i) {
    an_expr_node_ptr in = o;
    while (in->kind == enk_operation && in->compiler_generated && in->variant.operation.operands != NULL &&
           in->variant.operation.kind != eok_ref_indirect && tidy_is_conversion(in->variant.operation.kind)) {
      in = in->variant.operation.operands;
    }
    if (in->kind == enk_constant) constants |= 1 << i;
    if (o->type == NULL || in->type == NULL) return;
    written[i] = in->type;
    if (skip_typerefs(written[i])->kind == tk_pointer && skip_typerefs(written[i])->variant.pointer.is_reference) {
      written[i] = skip_typerefs(written[i])->variant.pointer.type;
    }
    written[i] = make_unqualified_type(written[i]);
    converted = o->type;
  }
  if (i != 2 || is_template_dependent_type(written[0]) || is_template_dependent_type(written[1])) return;
  /* A folded literal carries the converted type: fixes.cc reads it from the
     text, and needs the other operand's. */
  if (constants == 3) return;
  converted = skip_typerefs(converted);
  a_type_ptr named = converted;
  for (int k = 1; k >= 0; --k) {
    if ((constants & (1 << k)) == 0 && identical_types(skip_typerefs(written[k]), converted)) named = written[k];
  }
  a_boolean sugared = FALSE;
  /* `std::int64_t`, as the file may only know it that way. */
  const a_boolean qualify = g_qualify_types;
  g_qualify_types = TRUE;
  std::string type = "<" + tidy_type_str(named, FALSE, &sugared) + ">";
  g_qualify_types = qualify;
  if (constants != 0) {
    type += "|" + std::to_string(constants) + "|" +
            tidy_type_str(skip_typerefs(written[constants == 1 ? 1 : 0]), TRUE, NULL);
  } else if (identical_types(skip_typerefs(written[0]), skip_typerefs(written[1]))) {
    type = "=";
  }
  tidy_report(&s->position, "readability-use-std-min-max", "<hint>", type.c_str());
}
static RegisterSem tokfix_min_max_sem({NULL, tokfix_min_max, NULL, NULL, NULL});

/* readability-named-parameter: the names the fix takes, from the method
   overridden or from the other declarations; `,` separated by position. */
static a_routine_ptr tokfix_overridden(a_routine_ptr m, a_type_ptr cls, int depth) {
  a_class_type_supplement_ptr supp = class_type_supp(skip_typerefs(cls));
  for (a_base_class_ptr bc = supp ? supp->base_classes : NULL; bc != NULL && depth < 8; bc = bc->next) {
    if (!bc->direct) continue;
    a_class_type_supplement_ptr bs = class_type_supp(skip_typerefs(bc->type));
    a_scope_ptr sc = bs ? bs->assoc_scope : NULL;
    for (a_routine_ptr b = sc ? sc->routines : NULL; b != NULL; b = b->next) {
      if (!b->is_virtual || b->source_corresp.name == NULL || m->source_corresp.name == NULL ||
          strcmp(b->source_corresp.name, m->source_corresp.name) != 0) continue;
      a_param_type_ptr p = skip_typerefs(b->type)->variant.routine.extra_info->param_type_list;
      a_param_type_ptr q = skip_typerefs(m->type)->variant.routine.extra_info->param_type_list;
      while (p != NULL && q != NULL && identical_types(p->type, q->type)) p = p->next, q = q->next;
      if (p == NULL && q == NULL) return b;
    }
    if (a_routine_ptr b = tokfix_overridden(m, bc->type, depth + 1)) return b;
  }
  return NULL;
}
static void tokfix_parameter_names(a_routine_ptr r, a_type_ptr owner) {
  if (r->compiler_generated || !r->defined) return;
  if (owner == NULL && r->source_corresp.is_class_member) owner = parent_class_of(r);
  a_routine_ptr from = r;
  if (owner != NULL && r->is_virtual) {
    if (a_routine_ptr base = tokfix_overridden(r, owner, 0)) from = base;
  }
  std::string names;
  bool any = false;
  for (a_param_type_ptr p = skip_typerefs(from->type)->variant.routine.extra_info->param_type_list; p != NULL;
       p = p->next) {
    if (p->name != NULL) names += p->name, any = true;
    names += ',';
  }
  if (any) tidy_report(&r->source_corresp.decl_position, "readability-named-parameter", "<hint>", names.c_str());
}
static RegisterSem tokfix_names_sem({NULL, NULL, tokfix_parameter_names, NULL, NULL});

static RegisterSem tokfix_casting_sem({tokfix_casting, NULL, NULL, NULL, NULL});
static RegisterSem tokfix_sem({tokfix_throw_copy, NULL, tokfix_copy_constructor_init, NULL, NULL});
