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

static RegisterSem tokfix_sem({tokfix_throw_copy, NULL, tokfix_copy_constructor_init, NULL, NULL});
