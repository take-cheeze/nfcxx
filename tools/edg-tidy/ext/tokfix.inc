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
         in->variant.operation.kind != eok_ref_indirect && (in->compiler_generated || in->variant.operation.kind == eok_array_to_pointer ||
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
      /* a different spelling of one type: clang-tidy names no cast */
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
  const std::string message = std::string("C-style casts are discouraged; use ") + use;
  tidy_report(&e->expr_range.start, "google-readability-casting", message.c_str());
}

static RegisterSem tokfix_casting_sem({tokfix_casting, NULL, NULL, NULL, NULL});
static RegisterSem tokfix_sem({tokfix_throw_copy, NULL, tokfix_copy_constructor_init, NULL, NULL});
