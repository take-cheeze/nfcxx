/* bugprone: checks over function bodies and initializers. Included by bugprone.inc. */

static a_source_position *at(an_expr_node_ptr e) { return &e->expr_range.start; }

static a_variable_ptr named_variable(an_expr_node_ptr e);

static void report(an_expr_node_ptr e, const char *check, const std::string &msg) {
  tidy_report(at(e), check, msg.c_str());
}

/* An implicit conversion the front end added around `e`'s first operand. */
static bool is_implicit_cast(an_expr_node_ptr e) {
  return (is_op(e, eok_cast) || is_op(e, eok_bool_cast)) && operands(e) != NULL &&
         tidy_as_written(e) != e;
}

/* The conversion kinds that a swapped argument pair goes through, or false. */
static bool swap_conversion(an_expr_node_ptr arg, a_type_ptr *from, a_type_ptr *to) {
  an_expr_node_ptr e = arg;
  if (e != NULL && e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
  e = unfold(e);
  if (e == NULL) return false;
  if (!(is_op(e, eok_cast) || is_op(e, eok_bool_cast)) || operands(e) == NULL ||
      tidy_as_written(e) == e) {
    return false;
  }
  a_type_ptr src = skip(operands(e)->type), dst = skip(e->type);
  if (src == NULL || dst == NULL) return false;
  const bool sf = src->kind == tk_float, df = dst->kind == tk_float;
  const bool to_bool = is_bool(dst);
  if (!((sf && is_plain_int(dst)) || (is_plain_int(src) && df) ||
        (to_bool && (sf || src->kind == tk_pointer || src->kind == tk_ptr_to_member ||
                     is_plain_int(src))))) {
    return false;
  }
  *from = operands(e)->type;
  *to = e->type;
  return true;
}

static void check_swapped(an_expr_node_ptr call) {
  an_expr_node_ptr a = args_of(call);
  for (; a != NULL && a->next != NULL; a = a->next) {
    a_type_ptr f1, t1, f2, t2;
    if (!swap_conversion(a, &f1, &t1) || !swap_conversion(a->next, &f2, &t2)) continue;
    if (skip(t1) != skip(f2) || skip(t2) != skip(f1)) continue;
    report(call, "bugprone-swapped-arguments",
           "argument with implicit conversion from " + quoted(f1) + " to " + quoted(t1) +
               " followed by argument converted from " + quoted(f2) + " to " + quoted(t2) +
               ", potentially swapped arguments.");
  }
}

/* ---- misplaced-widening-cast ---- */

static int int_width(a_type_ptr t) {
  t = skip(t);
  return (t != NULL && t->kind == tk_integer) ? (int)(t->size * 8) : 0;
}

static int significant_bits(long long v) {
  unsigned long long u = v < 0 ? (unsigned long long)(-(v + 1)) : (unsigned long long)v;
  int n = 0;
  while (u != 0) {
    ++n;
    u >>= 1;
  }
  return n == 0 ? 1 : n;
}

static int calc_width(an_expr_node_ptr e, int depth) {
  e = strip(e);
  if (e == NULL || depth > 16) return 0;
  long long v;
  if (const_int(e, &v)) return significant_bits(v);
  if (e->kind == enk_operation) {
    an_expr_node_ptr l = operands(e), r = l != NULL ? l->next : NULL;
    switch (e->variant.operation.kind) {
      case eok_add:
        return std::max(calc_width(l, depth + 1), calc_width(r, depth + 1)) + 1;
      case eok_multiply: return calc_width(l, depth + 1) + calc_width(r, depth + 1);
      case eok_shiftl: {
        if (const_int(r, &v)) return calc_width(l, depth + 1) + (int)v;
        break;
      }
      default: break;
    }
  }
  return int_width(e->type);
}

/* CheckImplicitCasts: the computation itself is converted to the wider type. */
static void check_implicit_widening(an_expr_node_ptr w) {
  if (w == NULL || !is_op(w, eok_cast) || !is_implicit_cast(w)) return;
  an_expr_node_ptr in = operands(w);
  if (in == NULL || !is_plain_int(w->type) || !is_plain_int(in->type)) return;
  if (int_width(w->type) <= int_width(in->type)) return;
  if (!(is_op(in, eok_add) || is_op(in, eok_multiply) || is_op(in, eok_shiftl))) return;
  if (calc_width(in, 0) <= int_width(in->type)) return;
  report(in, "bugprone-misplaced-widening-cast",
         "either cast from " + quoted(in->type) + " to " + quoted(w->type) +
             " is ineffective, or there is loss of precision before the conversion");
}

static void check_widening(an_expr_node_ptr e) {
  an_expr_node_ptr w = e;
  if (w != NULL && w->kind == enk_object_lifetime) w = w->variant.object_lifetime.expr;
  static const bool implicit = edg_tidy_option_bool("bugprone-misplaced-widening-cast", "CheckImplicitCasts", FALSE);
  if (implicit) check_implicit_widening(w);
  /* An implicit conversion may sit on top of the written cast. */
  while (w != NULL && is_implicit_cast(w)) w = operands(w);
  while (w != NULL && is_op(w, eok_parens)) w = operands(w);
  if (w == NULL || !is_op(w, eok_cast) || is_implicit_cast(w)) return;
  an_expr_node_ptr in = strip(operands(w));
  if (in == NULL || !is_plain_int(w->type) || !is_plain_int(in->type)) return;
  if (int_width(w->type) <= int_width(in->type)) return;
  if (!(is_op(in, eok_add) || is_op(in, eok_multiply) || is_op(in, eok_shiftl))) return;
  if (calc_width(in, 0) <= int_width(in->type)) return;
  /* Converted straight back, the cast is not what the value is widened by. */
  if (e->type != NULL && is_plain_int(e->type) && int_width(e->type) <= int_width(in->type)) return;
  report(w, "bugprone-misplaced-widening-cast",
         "either cast from " + quoted(in->type) + " to " + quoted(w->type) +
             " is ineffective, or there is loss of precision before the conversion");
}

/* ---- suspicious-enum-usage ---- */

static bool enum_range(a_type_ptr t, long long *lo, long long *hi) {
  t = skip(t);
  bool any = false;
  for (a_constant_ptr c = enumerators(t); c != NULL; c = c->next) {
    if (c->kind != ck_integer) return false;
    a_host_large_integer v = 0;
    a_boolean err = FALSE;
    conv_integer_value_to_host_large_integer(
        &c->variant.integer_value, int_kind_is_signed[(int)skip(c->type)->variant.integer.int_kind],
        &v, &err);
    if (err) return false;
    if (!any || v < *lo) *lo = v;
    if (!any || v > *hi) *hi = v;
    any = true;
  }
  return any;
}

/* StrictMode: an operand of `+`, `|`, `+=` or `|=` whose enum looks like a
   bitmask (not a plain sequence, one or two literals, fewer than half, that are
   no power of two). */
static void check_enum_bitmask(an_expr_node_ptr side) {
  if (side == NULL || !is_enum(side->type)) return;
  /* A typedef's name is not the enum's to the matcher. */
  if (side->type->kind == tk_typeref && side->type->source_corresp.name != NULL) return;
  a_type_ptr t = skip(side->type);
  long long lo = 0, hi = 0;
  if (!enum_range(t, &lo, &hi)) return;
  long long length = 0, odd = 0;
  auto power_of_two = [](a_constant_ptr c) {
    a_host_large_integer v = 0;
    a_boolean err = FALSE;
    conv_integer_value_to_host_large_integer(
        &c->variant.integer_value, int_kind_is_signed[(int)skip(c->type)->variant.integer.int_kind], &v, &err);
    return !err && (v & (v - 1)) == 0;
  };
  a_constant_ptr used = NULL;
  const char *name = side->kind == enk_constant ? tidy_name(&side->variant.constant.ptr->source_corresp) : NULL;
  for (a_constant_ptr c = enumerators(t); c != NULL; c = c->next) {
    ++length;
    odd += !power_of_two(c);
    const char *n = tidy_name(&c->source_corresp);
    if (name != NULL && n != NULL && strcmp(name, n) == 0) used = c;
  }
  if (hi - lo == length - 1 || odd < 1 || odd > 2 || odd >= length / 2) return;
  if (used != NULL) {
    if (!power_of_two(used)) {
      tidy_report(&used->source_corresp.decl_position, "bugprone-suspicious-enum-usage",
                  "enum type seems like a bitmask (contains mostly power-of-2 literals), but this literal is not a "
                  "power-of-2");
    }
    return;
  }
  a_decl_position_supplement_ptr d = t->source_corresp.decl_pos_info;
  tidy_report(d != NULL && d->specifiers_range.start.seq != 0 ? &d->specifiers_range.start
                                                              : &t->source_corresp.decl_position,
              "bugprone-suspicious-enum-usage",
              odd == 1 ? "enum type seems like a bitmask (contains mostly power-of-2 literals) but a literal is not "
                         "power-of-2"
                       : "enum type seems like a bitmask (contains mostly power-of-2 literals) but some literals are "
                         "not power-of-2");
}

static void check_enum_or(an_expr_node_ptr e) {
  if (e == NULL || e->kind != enk_operation) return;
  const an_expr_operator_kind k = e->variant.operation.kind;
  const bool assign = k == eok_or_assign || k == eok_add_assign;
  if (!assign && k != eok_or && k != eok_add) return;
  an_expr_node_ptr l = strip(operands(e)), r = operands(e) ? strip(operands(e)->next) : NULL;
  if (l == NULL || r == NULL) return;
  /* Operands of two enum types are only compared with each other. */
  if (!assign && is_enum(l->type) && is_enum(r->type) && skip(l->type) != skip(r->type)) {
    if (k != eok_or) return;
    long long a = 0, b = 0, c = 0, d = 0;
    if (!enum_range(l->type, &a, &b) || !enum_range(r->type, &c, &d) || b < c || d < a) return;
    tidy_report(&e->position, "bugprone-suspicious-enum-usage", "enum values are from different enum types");
    return;
  }
  static const bool strict = edg_tidy_option_bool("bugprone-suspicious-enum-usage", "StrictMode", FALSE);
  if (!strict) return;
  if (!assign) check_enum_bitmask(l);
  check_enum_bitmask(r);
}

/* ---- multi-level-implicit-pointer-conversion ---- */

static void check_multilevel(an_expr_node_ptr e) {
  if (e != NULL && e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
  if (e == NULL || !is_op(e, eok_cast) || !is_implicit_cast(e)) return;
  a_type_ptr to = pointee(e->type);
  a_type_ptr from = operands(e)->type;
  if (to == NULL || skip(to)->kind != tk_void) return;
  a_type_ptr inner = pointee(from);
  if (inner == NULL || pointee(inner) == NULL) return;
  report(operands(e), "bugprone-multi-level-implicit-pointer-conversion",
         "multilevel pointer conversion from " + quoted(from) + " to " + quoted(e->type) +
             ", please use explicit cast");
}

/* ---- pointer-arithmetic-on-polymorphic-object ---- */

/* Whether the class itself writes `virtual` on a member function. */
static bool writes_virtual(a_type_ptr cls) {
  a_class_type_supplement_ptr supp = class_type_supp(cls);
  if (supp == NULL) return false;
  for (an_il_entity_list_entry_ptr m = supp->member_declarations; m != NULL; m = m->next) {
    if (m->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)m->entity.ptr;
    if (r != NULL && r->is_virtual && !r->compiler_generated &&
        tidymod::declaration_says(&r->source_corresp.decl_position, "virtual")) {
      return true;
    }
  }
  return false;
}

static void check_poly_arithmetic(an_expr_node_ptr e) {
  if (e->kind != enk_operation) return;
  an_expr_node_ptr l = operands(e), r = l != NULL ? l->next : NULL;
  an_expr_node_ptr ptr = NULL;
  switch (e->variant.operation.kind) {
    case eok_padd:
    case eok_psubtract:
    case eok_pdiff:
    case eok_padd_assign:
    case eok_psubtract_assign:
    case eok_subscript:
      ptr = l;
      if (ptr != NULL && pointee(ptr->type) == NULL) ptr = r;
      break;
    case eok_pre_incr:
    case eok_pre_decr:
    case eok_post_incr:
    case eok_post_decr: ptr = l; break;
    default: return;
  }
  if (ptr == NULL) return;
  an_expr_node_ptr written = strip(ptr);
  if (written == NULL || is_op(written, eok_array_to_pointer)) return;
  a_type_ptr cls = skip(pointee(written->type));
  static const bool own = edg_tidy_option_bool("bugprone-pointer-arithmetic-on-polymorphic-object",
                                               "IgnoreInheritedVirtualFunctions", FALSE);
  if (own && cls != NULL && is_class(cls) && !writes_virtual(cls)) return;
  if (cls == NULL || !(cls->kind == tk_class || cls->kind == tk_struct) ||
      !cls->variant.class_struct_union.any_virtual_functions_including_in_base_classes ||
      cls->variant.class_struct_union.final) {
    return;
  }
  report(written, "bugprone-pointer-arithmetic-on-polymorphic-object",
         "pointer arithmetic on polymorphic object of type '" +
             std::string(name_of(&cls->source_corresp)) +
             "' can result in undefined behavior if the dynamic type differs from the pointer type");
}

/* ---- compare-pointer-to-member-virtual-function ---- */

static a_routine_ptr pmf_constant(an_expr_node_ptr e) {
  e = strip(e);
  while (e != NULL && e->kind == enk_operation &&
         (e->variant.operation.kind == eok_pm_derived_class_cast ||
          e->variant.operation.kind == eok_pm_base_class_cast)) {
    e = strip(e->variant.operation.operands);
  }
  if (e == NULL || e->kind != enk_constant) return NULL;
  a_constant_ptr c = e->variant.constant.ptr;
  if (c == NULL || c->kind != ck_ptr_to_member || !c->variant.ptr_to_member.is_function_ptr) {
    return NULL;
  }
  return c->variant.ptr_to_member.variant.routine;
}

static bool same_signature(a_routine_ptr a, a_routine_ptr b) {
  a_param_type_ptr p = param_types(a), q = param_types(b);
  for (; p != NULL && q != NULL; p = p->next, q = q->next) {
    if (skip(p->type) != skip(q->type)) return false;
  }
  return p == NULL && q == NULL && skip(function_return(a)) == skip(function_return(b));
}

static bool has_virtual_like(a_type_ptr cls, a_routine_ptr like, int depth) {
  cls = skip(cls);
  a_class_type_supplement_ptr supp = is_class(cls) ? class_type_supp(cls) : NULL;
  if (supp == NULL || depth > 8) return false;
  for (an_il_entity_list_entry_ptr m = supp->member_declarations; m != NULL; m = m->next) {
    if (m->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)m->entity.ptr;
    if (r != NULL && r->is_virtual && r->special_kind == sfk_none && same_signature(r, like)) {
      return true;
    }
  }
  for (a_base_class_ptr b = supp->base_classes; b != NULL; b = b->next) {
    if (has_virtual_like(b->type, like, depth + 1)) return true;
  }
  return false;
}

static void check_pmf_compare(an_expr_node_ptr e) {
  if (!(is_op(e, eok_eq) || is_op(e, eok_ne))) return;
  an_expr_node_ptr l = operands(e), r = l != NULL ? l->next : NULL;
  if (l == NULL || r == NULL) return;
  a_type_ptr lt = skip(l->type);
  if (lt == NULL || lt->kind != tk_ptr_to_member) return;
  a_routine_ptr m = pmf_constant(l);
  if (m == NULL) m = pmf_constant(r);
  if (m == NULL || owner_of(m) == NULL || !has_virtual_like(owner_of(m), m, 0)) return;
  tidy_report(&e->position, "bugprone-compare-pointer-to-member-virtual-function",
              "comparing a pointer to member virtual function with other pointer is unspecified "
              "behavior, only compare it with a null-pointer constant for equality.");
}

/* ---- missing-end-comparison ---- */

static bool is_extra_algorithm(a_routine_ptr r) {
  static const std::vector<std::string> extra =
      tidy_option_items("bugprone-missing-end-comparison", "ExtraAlgorithms", "");
  return r != NULL && !extra.empty() && tidy_has_name(extra, tidy_qualified_name(&r->source_corresp));
}

static bool is_end_algorithm(a_routine_ptr r) {
  if (r == NULL) return false;
  if (is_extra_algorithm(r)) return true;
  if (!in_std(&r->source_corresp)) return false;
  static const std::unordered_set<std::string> names = {
      "find",        "find_if",     "find_if_not", "search",          "search_n",
      "find_end",    "find_first_of", "lower_bound", "upper_bound",   "partition_point",
      "min_element", "max_element", "adjacent_find", "is_sorted_until"};
  return names.count(name_of(&r->source_corresp)) != 0;
}


static void check_bool_use(an_expr_node_ptr e) {
  e = strip(e);
  if (e == NULL || !is_end_algorithm(callee_of(e)) || pointee(e->type) == NULL) return;
  report(e, "bugprone-missing-end-comparison",
         "result of standard algorithm used as 'bool'; did you mean to compare with the end iterator?");
}

/* ---- fold-init-type ---- */

static a_type_ptr iterator_value(a_type_ptr t) {
  if (a_type_ptr p = pointee(t)) return p;
  a_type_ptr c = skip(t);
  if (c == NULL || !is_class(c)) return NULL;
  const std::string n = name_of(&c->source_corresp);
  a_type_ptr a = first_type_arg(c);
  if (a == NULL) return NULL;
  if (n == "__normal_iterator") return pointee(a);
  if (n == "_List_iterator" || n == "_List_const_iterator" || n == "_Deque_iterator" ||
      n == "_Rb_tree_iterator" || n == "_Rb_tree_const_iterator") {
    return a;
  }
  return NULL;
}

static bool fold_fits(a_type_ptr value, a_type_ptr init) {
  value = skip(value);
  init = skip(init);
  const bool vf = value->kind == tk_float, inf = init->kind == tk_float;
  if (vf) return inf && init->size >= value->size;
  if (value->kind == tk_integer) {
    if (init->kind == tk_integer) {
      const bool vs = int_kind_is_signed[(int)value->variant.integer.int_kind] != 0;
      const bool is = int_kind_is_signed[(int)init->variant.integer.int_kind] != 0;
      return vs == is ? init->size >= value->size : init->size > value->size;
    }
    if (inf) return init->size >= value->size;
  }
  return true;
}

static void check_fold(an_expr_node_ptr call) {
  a_routine_ptr r = callee_of(call);
  if (r == NULL || !in_std(&r->source_corresp)) return;
  const std::string n = name_of(&r->source_corresp);
  int it_index, init_index;
  an_expr_node_ptr a = args_of(call);
  int count = 0;
  for (an_expr_node_ptr p = a; p != NULL; p = p->next) ++count;
  if (n == "accumulate" && count == 3) {
    it_index = 0;
    init_index = 2;
  } else if (n == "reduce" && count >= 3) {
    /* With an execution policy the arguments move up by one. */
    const bool policy = is_class(skip(deref(a->type))) && iterator_value(a->type) == NULL;
    it_index = policy ? 1 : 0;
    init_index = policy ? 3 : 2;
  } else if (n == "inner_product" && count >= 4) {
    it_index = 0;
    init_index = 3;
  } else {
    return;
  }
  an_expr_node_ptr it = NULL, init = NULL;
  int i = 0;
  for (an_expr_node_ptr p = a; p != NULL; p = p->next, ++i) {
    if (i == it_index) it = p;
    if (i == init_index) init = p;
  }
  if (it == NULL || init == NULL) return;
  a_type_ptr value = iterator_value(it->type);
  if (value == NULL || init->type == NULL) return;
  const a_type_kind vk = skip(value)->kind, ik = skip(init->type)->kind;
  if ((vk != tk_float && vk != tk_integer) || (ik != tk_float && ik != tk_integer)) return;
  if (fold_fits(value, init->type)) return;
  report(call, "bugprone-fold-init-type",
         "folding type '" + type_str(skip(value)) + "' into type '" + type_str(skip(init->type)) +
             "' might result in loss of precision");
}

/* ---- unintended-char-ostream-output ---- */

static void check_char_ostream(an_expr_node_ptr call) {
  a_routine_ptr r = callee_of(call);
  if (r == NULL || r->special_kind != sfk_operator || r->variant.opname_kind != onk_shift_left) {
    return;
  }
  an_expr_node_ptr lhs, rhs;
  if (call->variant.operation.kind == eok_call) {
    lhs = args_of(call);
    rhs = lhs != NULL ? lhs->next : NULL;
  } else {
    lhs = object_of(call);
    rhs = args_of(call);
  }
  if (lhs == NULL || rhs == NULL) return;
  a_type_ptr os = skip(deref(lhs->type));
  if (os != NULL && os->kind == tk_pointer) os = skip(os->variant.pointer.type);
  if (os == NULL || !std_class(os, "basic_ostream")) return;
  a_type_ptr ch = skip(first_type_arg(os));
  if (ch == NULL || ch->kind != tk_integer || ch->variant.integer.int_kind != ik_char ||
      ch->variant.integer.wchar_t_type) {
    return;
  }
  an_expr_node_ptr v = strip(rhs);
  if (v == NULL) return;
  a_type_ptr t = v->type;
  /* Reading through a reference loses the typedef the declaration wrote. */
  an_expr_node_ptr read = is_op(v, eok_ref_indirect) ? strip(operands(v)) : v;
  if (read != NULL && read->kind == enk_variable) t = deref(read->variant.variable.ptr->type);
  while (t != NULL && t->kind == tk_typeref && t->source_corresp.name == NULL) {
    t = t->variant.typeref.type;
  }
  a_type_ptr c = skip(t);
  if (c == NULL || c->kind != tk_integer || c->variant.integer.bool_type ||
      c->variant.integer.enum_type ||
      (c->variant.integer.int_kind != ik_signed_char &&
       c->variant.integer.int_kind != ik_unsigned_char)) {
    return;
  }
  const bool plain = t->kind != tk_typeref || t->source_corresp.name == NULL;
  /* AllowedTypes: the types, as written, that are meant to print characters. */
  const std::vector<std::string> allowed = tidy_option_items(
      "bugprone-unintended-char-ostream-output", "AllowedTypes", "unsigned char;signed char");
  const std::string written = !plain ? std::string(t->source_corresp.name)
                              : c->variant.integer.int_kind == ik_signed_char ? "signed char" : "unsigned char";
  const bool listed = std::find(allowed.begin(), allowed.end(), written) != allowed.end();
  if (!plain && listed) return;
  if (plain && listed && (v->kind == enk_variable || is_op(v, eok_cast))) return;
  an_expr_node_ptr raw = rhs;
  while (raw != NULL && (raw->kind == enk_object_lifetime || is_implicit_cast(raw))) {
    raw = raw->kind == enk_object_lifetime ? raw->variant.object_lifetime.expr : operands(raw);
  }
  if (plain && listed && raw != NULL && raw->kind == enk_constant && raw->variant.constant.ptr->expr != NULL &&
      raw->variant.constant.ptr->expr->kind == enk_variable) {
    return;
  }
  /* A reference variable reads through an indirection. */
  if (plain && is_op(v, eok_ref_indirect)) return;
  tidy_report(&call->position, "bugprone-unintended-char-ostream-output",
              (quoted(t) +
               " passed to 'operator<<' outputs as character instead of integer. cast to "
               "'unsigned int' to print numeric value or cast to 'char' to print as character")
                  .c_str());
}

/* ---- stringview-nullptr ---- */

static bool is_string_view(a_type_ptr t) { return std_class(t, "basic_string_view"); }

static bool is_null_expr(an_expr_node_ptr e) {
  while (e != NULL && e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
  if (e == NULL) return false;
  if (e->kind == enk_constant && e->variant.constant.ptr != NULL) {
    a_constant_ptr c = e->variant.constant.ptr;
    return c->orig_type != NULL && skip(c->orig_type)->kind == tk_nullptr;
  }
  e = strip(e);
  a_type_ptr t = skip(e->type);
  return t != NULL && t->kind == tk_nullptr;
}

/* The null a string_view is constructed from, if that is what `d` does. */
static an_expr_node_ptr null_view(a_dynamic_init_ptr d) {
  if (d == NULL || d->kind != dik_constructor) return NULL;
  a_routine_ptr ctor = d->variant.constructor.ptr;
  if (ctor == NULL || owner_of(ctor) == NULL || !is_string_view(owner_of(ctor))) return NULL;
  an_expr_node_ptr a = d->variant.constructor.args;
  if (a == NULL || a->next != NULL || !is_null_expr(a)) return NULL;
  return a;
}

static an_expr_node_ptr null_view_temp(an_expr_node_ptr e, a_dynamic_init_ptr *init) {
  for (int guard = 0; e != NULL && guard < 16; ++guard) {
    if (e->kind == enk_object_lifetime) {
      e = e->variant.object_lifetime.expr;
    } else if (e->kind == enk_temp_init) {
      *init = e->variant.init.dynamic_init;
      return null_view(*init);
    } else if (e->kind == enk_operation && operands(e) != NULL &&
               (is_op(e, eok_cast) || is_op(e, eok_reference_to) || is_op(e, eok_ref_indirect) ||
                is_op(e, eok_lvalue_adjust) || is_op(e, eok_class_rvalue_adjust))) {
      e = operands(e);
    } else {
      break;
    }
  }
  return NULL;
}

/* ---- suspicious-stringview-data-usage ---- */

static an_expr_node_ptr view_data_object(an_expr_node_ptr e, const char *member) {
  e = strip(e);
  a_routine_ptr r = callee_of(e);
  if (r == NULL || strcmp(name_of(&r->source_corresp), member) != 0) return NULL;
  a_type_ptr o = owner_of(r);
  static const std::vector<std::string> views = tidy_option_items(
      "bugprone-suspicious-stringview-data-usage", "StringViewTypes", "::std::basic_string_view;::llvm::StringRef");
  if (o == NULL) return NULL;
  /* `size` and `length` of any of them, and std::span, pair with data(). */
  const std::string owner = tidy_qualified_name(&skip(o)->source_corresp);
  if (!tidy_has_name(views, owner) && !std_class(o, "span")) return NULL;
  return object_of(e);
}

static a_variable_ptr named_variable(an_expr_node_ptr e) {
  e = strip(e);
  while (e != NULL && e->kind == enk_operation && operands(e) != NULL &&
         (is_op(e, eok_address_of) || is_op(e, eok_reference_to) || is_op(e, eok_ref_indirect) ||
          is_op(e, eok_indirect) || is_op(e, eok_lvalue_adjust))) {
    e = strip(operands(e));
  }
  return (e != NULL && e->kind == enk_variable) ? e->variant.variable.ptr : NULL;
}

static void check_view_data(an_expr_node_ptr args, a_routine_ptr callee) {
  for (an_expr_node_ptr a = args; a != NULL; a = a->next) {
    an_expr_node_ptr obj = view_data_object(a, "data");
    if (obj == NULL) continue;
    a_variable_ptr var = named_variable(obj);
    bool sized = false;
    for (an_expr_node_ptr b = args; b != NULL && var != NULL; b = b->next) {
      an_expr_node_ptr other = view_data_object(b, "size");
      if (other == NULL) other = view_data_object(b, "length");
      if (other != NULL && named_variable(other) == var) sized = true;
    }
    if (sized) continue;
    an_expr_node_ptr call = strip(a);
    static const std::vector<std::string> callees =
        tidy_option_items("bugprone-suspicious-stringview-data-usage", "AllowedCallees", "");
    a_routine_ptr to = callee != NULL ? callee : NULL;
    if (to != NULL && !callees.empty() && tidy_has_name(callees, tidy_qualified_name(&to->source_corresp))) continue;
    tidy_report(&operands(call)->position, "bugprone-suspicious-stringview-data-usage",
                "result of a `data()` call may not be null terminated, provide size information to "
                "the callee to prevent potential issues");
  }
}

/* ---- optional-value-conversion ---- */

static bool is_optional(a_type_ptr t) {
  static const std::vector<std::string> types = tidy_option_items(
      "bugprone-optional-value-conversion", "OptionalTypes", "::std::optional;::absl::optional;::boost::optional");
  t = skip(t);
  return t != NULL && is_class(t) && tidy_has_name(types, tidy_qualified_name(&t->source_corresp));
}

/* `o.value()` or `*o` on an optional: the optional's type, else NULL. */
static a_type_ptr optional_unwrap(an_expr_node_ptr e) {
  e = strip(e);
  if (e != NULL && is_op(e, eok_ref_indirect)) e = strip(operands(e));
  a_routine_ptr r = callee_of(e);
  if (r == NULL) return NULL;
  a_type_ptr o = owner_of(r);
  /* value() and operator* come from a base of optional in libstdc++. */
  an_expr_node_ptr obj = object_of(e);
  if (obj == NULL) return NULL;
  a_type_ptr ot = skip(deref(obj->type));
  if (ot != NULL && ot->kind == tk_pointer) ot = skip(ot->variant.pointer.type);
  if (!(o != NULL && is_optional(o)) && !(ot != NULL && is_optional(ot))) return NULL;
  const bool star = r->special_kind == sfk_operator && r->variant.opname_kind == onk_star;
  static const std::vector<std::string> methods =
      tidy_option_items("bugprone-optional-value-conversion", "ValueMethods", "::value$;::get$");
  if (!star && !tidy_matches_any(methods, tidy_qualified_name(&r->source_corresp))) return NULL;
  return (ot != NULL && is_optional(ot)) ? ot : skip(o);
}

/* `d` builds an optional out of the value taken from another one of the same type. */
static void check_optional_init(a_dynamic_init_ptr d, const a_source_position *start = NULL) {
  if (d == NULL || d->kind != dik_constructor) return;
  a_routine_ptr ctor = d->variant.constructor.ptr;
  if (ctor == NULL || owner_of(ctor) == NULL || !is_optional(owner_of(ctor))) return;
  an_expr_node_ptr a = d->variant.constructor.args;
  if (a == NULL || a->next != NULL) return;
  an_expr_node_ptr e = a, moved = NULL;
  for (int guard = 0; e != NULL && guard < 8; ++guard) {
    if (e->kind == enk_object_lifetime) {
      e = e->variant.object_lifetime.expr;
    } else if (is_op(e, eok_reference_to) || is_op(e, eok_cast) || is_op(e, eok_lvalue_adjust) ||
               (is_op(e, eok_ref_indirect) && callee_of(operands(e)) != NULL &&
                strcmp(name_of(&callee_of(operands(e))->source_corresp), "move") == 0)) {
      if (tidy_as_written(e) == e && is_op(e, eok_cast)) break;
      e = operands(e);
    } else {
      break;
    }
  }
  if (callee_of(strip(e)) != NULL && in_std(&callee_of(strip(e))->source_corresp) &&
      strcmp(name_of(&callee_of(strip(e))->source_corresp), "move") == 0) {
    moved = strip(e);
    e = args_of(moved);
    for (int guard = 0; e != NULL && guard < 4 && (is_op(e, eok_reference_to) || is_op(e, eok_lvalue_adjust)); ++guard) {
      e = operands(e);
    }
  }
  a_type_ptr from = optional_unwrap(e);
  a_type_ptr to = skip(owner_of(ctor));
  if (from == NULL || from != to) return;
  an_expr_node_ptr w = strip(e);
  if (w != NULL && is_op(w, eok_ref_indirect)) w = strip(operands(w));
  a_type_ptr value = first_type_arg(to);
  if (value == NULL) return;
  std::string opt = tidy_qualified_name(&to->source_corresp).substr(2) + "<" + type_str(value) + ">";
  const std::string msg = "conversion from '" + opt + "' into '" + type_str(value) + "' and back into '" + opt +
                          "', remove potentially error-prone optional dereference";
  /* clang points at where the construction starts. */
  a_source_position pos = start != NULL ? *start : moved != NULL ? moved->expr_range.start : w->expr_range.start;
  if (pos.seq == 0) pos = w->position;
  tidy_report(&pos, "bugprone-optional-value-conversion", msg.c_str());
}

/* ---- bitwise-pointer-cast ---- */

static void check_memcpy_cast(an_expr_node_ptr call) {
  a_routine_ptr r = callee_of(call);
  if (r == NULL || strcmp(name_of(&r->source_corresp), "memcpy") != 0 ||
      r->source_corresp.is_class_member) {
    return;
  }
  an_expr_node_ptr a = args_of(call);
  if (a == NULL || a->next == NULL) return;
  for (an_expr_node_ptr p = a; p != a->next->next; p = p->next) {
    an_expr_node_ptr w = strip(p);
    if (w == NULL || pointee(w->type) == NULL || pointee(pointee(w->type)) == NULL) return;
  }
  report(call, "bugprone-bitwise-pointer-cast", "do not use 'memcpy' to cast between pointers");
}

/* ---- unchecked-string-to-number-conversion ---- */

/* The number the first numeric conversion of a scanf format reads: its words
   and the function to use instead. */
static bool scanned_number(const std::string &f, const char **kind, const char **use) {
  for (size_t i = 0; i + 1 < f.size(); ++i) {
    if (f[i] != '%') continue;
    size_t j = i + 1;
    if (f[j] == '%' || f[j] == '*') {
      i = j;
      continue;
    }
    while (j < f.size() && isdigit((unsigned char)f[j])) ++j;
    std::string length;
    while (j < f.size() && strchr("hljztLq", f[j]) != NULL) length += f[j++];
    if (j >= f.size()) return false;
    const char c = f[j];
    if (c == '[') return false;
    const bool wide = length == "ll" || length == "q";
    if (strchr("di", c) != NULL) {
      *kind = "an integer value";
      *use = wide ? "strtoll" : length == "j" ? "strtoimax" : "strtol";
      return true;
    }
    if (strchr("ouxX", c) != NULL) {
      *kind = "an unsigned integer value";
      *use = wide ? "strtoull" : length == "j" ? "strtoumax" : "strtoul";
      return true;
    }
    if (strchr("aAeEfFgG", c) != NULL) {
      *kind = "a floating-point value";
      *use = length == "l" ? "strtod" : length == "L" ? "strtold" : "strtof";
      return true;
    }
    i = j;
  }
  return false;
}

static void check_string_to_number(an_expr_node_ptr call) {
  a_routine_ptr r = callee_of(call);
  if (r == NULL || r->source_corresp.is_class_member) return;
  const std::string n = name_of(&r->source_corresp);
  const char *kind = "an integer value", *use = "strtol";
  if (n == "atoll") {
    use = "strtoll";
  } else if (n == "atof") {
    kind = "a floating-point value";
    use = "strtod";
  } else if (n != "atoi" && n != "atol") {
    int format;
    if (n == "scanf" || n == "vscanf") format = 0;
    else if (n == "sscanf" || n == "fscanf" || n == "vsscanf" || n == "vfscanf") format = 1;
    else return;
    an_expr_node_ptr a = args_of(call);
    for (int i = 0; i < format && a != NULL; ++i) a = a->next;
    a = strip(a);
    while (a != NULL && a->kind == enk_operation) a = strip(operands(a));
    if (a == NULL || a->kind != enk_constant) return;
    a_constant_ptr c = a->variant.constant.ptr;
    if (c->kind == ck_address && c->variant.address.kind == abk_constant) {
      c = c->variant.address.variant.constant;
    }
    if (c == NULL || c->kind != ck_string) return;
    const std::string text(c->variant.string.value, (size_t)c->variant.string.length);
    if (!scanned_number(text, &kind, &use)) return;
  }
  report(call, "bugprone-unchecked-string-to-number-conversion",
         "'" + n + "' used to convert a string to " + kind +
             ", but function will not report conversion errors; consider using '" + use +
             "' instead");
}

/* ---- allocations ---- */

static bool is_throwing_new(an_expr_node_ptr e) {
  if (e->kind != enk_new_delete || e->variant.new_delete == NULL) return false;
  a_new_delete_supplement_ptr nd = e->variant.new_delete;
  if (!nd->is_new) return false;
  return nd->routine == NULL || declared_noexcept(nd->routine) != 1;
}

/* The first throwing `new` under `e`, in source order. */
static an_expr_node_ptr find_new(an_expr_node_ptr e, int depth) {
  if (e == NULL || depth > 24) return NULL;
  switch (e->kind) {
    case enk_new_delete: return is_throwing_new(e) ? e : NULL;
    case enk_operation:
      for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) {
        if (an_expr_node_ptr n = find_new(o, depth + 1)) return n;
      }
      return NULL;
    case enk_object_lifetime: return find_new(e->variant.object_lifetime.expr, depth + 1);
    case enk_temp_init: {
      a_dynamic_init_ptr d = e->variant.init.dynamic_init;
      if (d == NULL) return NULL;
      if (d->kind == dik_expression) return find_new(d->variant.expression, depth + 1);
      if (d->kind == dik_constructor) {
        for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) {
          if (an_expr_node_ptr n = find_new(a, depth + 1)) return n;
        }
      }
      return NULL;
    }
    default: return NULL;
  }
}

/* Arguments are evaluated in no fixed order. */
static void check_two_news(an_expr_node_ptr args) {
  an_expr_node_ptr first = NULL;
  int count = 0;
  for (an_expr_node_ptr a = args; a != NULL; a = a->next) {
    if (an_expr_node_ptr n = find_new(a, 0)) {
      if (first == NULL) first = n;
      ++count;
    }
  }
  if (count < 2) return;
  report(first, "bugprone-multiple-new-in-one-expression",
         "memory allocation may leak if an other allocation is sequenced after it and throws an "
         "exception; order of these allocations is undefined");
}

/* ---- argument-comment ---- */

/* Every named argument is a candidate; bugprone.cc keeps those with a comment. */
static void argument_candidates(a_routine_ptr r, an_expr_node_ptr a, an_expr_node_ptr call = NULL) {
  static std::unordered_set<unsigned long long> seen;
  if (r == NULL || r->compiler_generated) return;
  a_param_type_ptr p = param_types(r);
  for (int index = 0; p != NULL && a != NULL; p = p->next, a = a->next, ++index) {
    /* A comment does not name one element of a pack. */
    if (p->name == NULL || p->is_parameter_pack || p->is_pack_element) continue;
    an_expr_node_ptr e = strip(a);
    if (e == NULL) continue;
    a_line_number line = 0;
    a_source_position *pos = at(e);
    if (pos->seq == 0) pos = &e->position; /* a literal the front end converted */
    if (!tidy_in_primary(pos, &line)) pos = at(a);
    /* A converted `{}` has no position: bugprone.cc finds argument `index`
       after the call's. */
    std::string entity = p->name;
    if (!tidy_in_primary(pos, &line)) {
      if (call == NULL || pos->seq != 0) continue;
      pos = &call->position;
      if (!tidy_in_primary(pos, &line)) pos = at(call);
      if (!tidy_in_primary(pos, &line)) continue;
      entity = "\001" + std::to_string(index) + ":" + entity;
    } else if (e->kind == enk_temp_init && is_class(skip(e->type))) {
      /* A temporary of a class, as opposed to what a function returns. */
      entity = "\002" + entity;
    }
    const unsigned long long where = ((unsigned long long)line << 24) | (unsigned long long)pos->column;
    if (!seen.insert(entity[0] == '\001' ? where ^ ((unsigned long long)(index + 1) << 56) : where).second) {
      continue;
    }
    push_sem_diag(EDG_SEM_PLAIN, "bugprone-argument-comment", (uint32_t)line,
                  (uint32_t)pos->column, "", entity.c_str());
  }
}

/* ---- capturing-this-in-member-variable ---- */

static bool captures_this(a_lambda_ptr l) {
  if (l == NULL) return false;
  for (a_lambda_capture_ptr c = l->capture_list; c != NULL; c = c->next) {
    /* A member's default initializer has no `this` variable to name. */
    if (c->is_param_ref_capture ||
        (!c->is_init_capture && c->captured.variable != NULL && c->captured.variable->is_this_parameter)) {
      return true;
    }
  }
  return false;
}

struct ThisLambda : Visitor {
  an_expr_node_ptr found = NULL;
  void expr(an_expr_node_ptr e) override {
    a_lambda_ptr l = NULL;
    if (e->kind == enk_lambda) {
      l = e->variant.init.source.lambda;
    } else if (e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL &&
               e->variant.init.dynamic_init->kind == dik_lambda) {
      l = e->variant.init.dynamic_init->variant.constant.lambda;
    }
    if (found == NULL && captures_this(l)) found = e;
  }
};

/* A class that declares its own move takes care of the stored `this`. */
static bool moves_itself(a_type_ptr t) {
  a_class_type_supplement_ptr supp = class_type_supp(t);
  for (an_il_entity_list_entry_ptr m = supp != NULL ? supp->member_declarations : NULL; m != NULL;
       m = m->next) {
    if (m->entity.kind != iek_routine) continue;
    a_routine_ptr r = (a_routine_ptr)m->entity.ptr;
    if (r == NULL || r->compiler_generated || r->is_defaulted) continue;
    if (r->special_kind != sfk_constructor &&
        !(r->special_kind == sfk_operator && r->variant.opname_kind == onk_assign)) {
      continue;
    }
    a_param_type_ptr p = param_types(r);
    a_type_ptr pt = p != NULL && p->next == NULL ? skip(p->type) : NULL;
    if (pt != NULL && pt->kind == tk_pointer && pt->variant.pointer.is_rvalue_reference &&
        skip(pt->variant.pointer.type) == t) {
      return true;
    }
  }
  return false;
}

static bool stored_function(a_type_ptr t) {
  const char *check = "bugprone-capturing-this-in-member-variable";
  if (edg_tidy_option(check, "FunctionWrapperTypes") != NULL) {
    return tidy_type_allowed(check, t, "FunctionWrapperTypes");
  }
  t = skip(t);
  return std_class(t, "function") || std_class(t, "move_only_function");
}

static an_expr_node_ptr this_lambda(a_dynamic_init_ptr d, const void *within) {
  ThisLambda find;
  Walker w(find);
  /* The lambda's own body is not searched: it was not stored by it. */
  w.seen.insert(within);
  w.dynamic(d);
  return find.found;
}

/* One finding a class: a constructor's initializer, else a member's default. */
static void check_captured_this(a_type_ptr t) {
  a_class_type_supplement_ptr supp = class_type_supp(t);
  a_scope_ptr scope = supp != NULL ? supp->assoc_scope : NULL;
  if (scope == NULL || moves_itself(t)) return;
  an_expr_node_ptr found = NULL;
  for (a_routine_ptr r = scope->routines; r != NULL && found == NULL; r = r->next) {
    if (r->special_kind != sfk_constructor || r->compiler_generated || !r->defined ||
        r->function_def_number == NULL_function_def_number || r->is_defaulted || r->is_deleted) {
      continue;
    }
    a_scope_ptr f = scope_for_routine_or_null(r);
    for (a_constructor_init_ptr ci = f != NULL ? f->variant.routine.constructor_inits : NULL;
         ci != NULL && found == NULL; ci = ci->next) {
      if (ci->kind == cik_field && ci->initializer != NULL && !ci->use_field_initializer &&
          stored_function(ci->variant.field->type)) {
        found = this_lambda(ci->initializer, r);
      }
    }
  }
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL && found == NULL; f = f->next) {
    if (f->has_initializer && f->initializer != NULL && stored_function(f->type)) {
      found = this_lambda(f->initializer, t);
    }
  }
  if (found == NULL) return;
  report(found, "bugprone-capturing-this-in-member-variable",
         "'this' captured by a lambda and stored in a class member variable; disable implicit "
         "class copying/moving to prevent potential use-after-free");
}

/* ---- misleading-setter-of-reference ---- */

static void check_setter(a_routine_ptr r) {
  if (owner_of(r) == NULL || r->special_kind != sfk_none || !r->defined ||
      r->function_def_number == NULL_function_def_number) {
    return;
  }
  a_param_type_ptr p = param_types(r);
  if (p == NULL || p->next != NULL || pointee(p->type) == NULL ||
      (f_get_type_qualifiers(pointee(p->type), TRUE) & TQ_CONST) != 0) {
    return;
  }
  a_scope_ptr f = scope_for_routine_or_null(r);
  if (f == NULL || f->assoc_block == NULL) return;
  a_statement_ptr s = f->assoc_block;
  if (s->kind == stmk_block) s = s->variant.block.statements;
  if (s == NULL || s->kind != stmk_expr || (s->next != NULL && !s->next->compiler_generated) ||
      !is_op(s->expr, eok_assign)) {
    return;
  }
  an_expr_node_ptr l = operands(s->expr), v = l != NULL ? l->next : NULL;
  if (l == NULL || v == NULL || !is_op(l, eok_ref_indirect)) return;
  l = operands(l);
  if (!(is_op(l, eok_dot_field) || is_op(l, eok_points_to_field))) return;
  an_expr_node_ptr field = operands(l) != NULL ? operands(l)->next : NULL;
  if (field == NULL || field->kind != enk_field) return;
  v = strip(v);
  if (!is_op(v, eok_indirect)) return;
  a_variable_ptr var = named_variable(operands(v));
  if (var == NULL || !var->is_parameter) return;
  const std::string msg =
      "function '" + std::string(name_of(&r->source_corresp)) +
      "' can be mistakenly used in order to change the reference '" +
      std::string(name_of(&field->variant.field.ptr->source_corresp)) +
      "' instead of the value of it; consider not using a pointer as argument";
  /* bugprone.cc moves it to the start of the declaration. */
  tidy_report(&r->source_corresp.decl_position, "bugprone-misleading-setter-of-reference",
              msg.c_str());
}

/* ---- invalid-enum-default-initialization ---- */

static a_type_ptr zeroless_enum(a_type_ptr t) {
  t = skip(t);
  if (t == NULL || !is_enum(t) || enumerators(t) == NULL) return NULL;
  static const std::vector<std::string> ignored =
      tidy_option_items("bugprone-invalid-enum-default-initialization", "IgnoredEnums", "::std::errc");
  if (tidy_matches_any(ignored, tidy_qualified_name(&t->source_corresp))) return NULL;
  for (a_constant_ptr c = enumerators(t); c != NULL; c = c->next) {
    if (c->kind != ck_integer) return NULL;
    a_host_large_integer v = 0;
    a_boolean err = FALSE;
    conv_integer_value_to_host_large_integer(
        &c->variant.integer_value, int_kind_is_signed[(int)skip(c->type)->variant.integer.int_kind],
        &v, &err);
    if (!err && v == 0) return NULL;
  }
  return t;
}

/* Which of these is value-initialized is read from the source by bugprone.cc. */
static void enum_candidates(a_variable_ptr v) {
  a_type_ptr t = skip(v->type);
  char bound[24] = "";
  if (t->kind == tk_array) {
    if (t->variant.array.variant.number_of_elements > 0) {
      snprintf(bound, sizeof(bound), "%llu",
               (unsigned long long)t->variant.array.variant.number_of_elements);
    }
    t = skip(t->variant.array.element_type);
  }
  a_type_ptr e = zeroless_enum(t);
  if (e == NULL && t->kind == tk_struct) {
    for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL && e == NULL;
         f = f->next) {
      if (!f->has_initializer) e = zeroless_enum(f->type);
    }
    bound[0] = '\0';
  }
  if (e == NULL) return;
  const std::string msg = "enum value of type '" + std::string(name_of(&e->source_corresp)) +
                          "' initialized with invalid value of 0, enum doesn't have a zero-value "
                          "enumerator";
  const std::string entity = std::string(bound) + ":" + name_of(&e->source_corresp);
  tidy_report(&v->source_corresp.decl_position, "bugprone-invalid-enum-default-initialization",
              msg.c_str(), entity.c_str());
}

static void enum_member(a_type_ptr t, const a_source_position &name) {
  t = skip(t);
  char bound[24] = "";
  if (t->kind == tk_array) {
    if (t->variant.array.variant.number_of_elements > 0) {
      snprintf(bound, sizeof(bound), "%llu",
               (unsigned long long)t->variant.array.variant.number_of_elements);
    }
    t = skip(t->variant.array.element_type);
  }
  a_type_ptr e = zeroless_enum(t);
  if (e == NULL && t->kind == tk_struct) {
    for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL && e == NULL; f = f->next) {
      if (!f->has_initializer) e = zeroless_enum(f->type);
    }
    bound[0] = '\0';
  }
  if (e == NULL) return;
  const std::string msg = "enum value of type '" + std::string(name_of(&e->source_corresp)) +
                          "' initialized with invalid value of 0, enum doesn't have a zero-value "
                          "enumerator";
  const std::string entity = std::string(t->kind == tk_struct ? "n" : "m") + bound + ":" + name_of(&e->source_corresp);
  a_source_position pos = name;
  tidy_report(&pos, "bugprone-invalid-enum-default-initialization", msg.c_str(), entity.c_str());
}

static void check_enum_inits(a_routine_ptr r) {
  if (r->special_kind != sfk_constructor || r->function_def_number == NULL_function_def_number) return;
  a_scope_ptr f = scope_for_routine_or_null(r);
  for (a_constructor_init_ptr ci = f != NULL ? f->variant.routine.constructor_inits : NULL; ci != NULL;
       ci = ci->next) {
    if (ci->kind == cik_field && !ci->compiler_generated && !ci->use_field_initializer) {
      enum_member(ci->variant.field->type, ci->ctor_init_range.start);
    }
  }
}

/* performance-no-int-to-ptr in a constant initializer, which the bridge's own
   walk does not enter: a named constant is not a literal address. */
static void check_named_address(an_expr_node_ptr e) {
  if (!is_op(e, eok_cast)) return;
  a_type_ptr to = skip(e->type);
  an_expr_node_ptr in = operands(e);
  if (to == NULL || to->kind != tk_pointer || to->variant.pointer.is_reference || in == NULL) return;
  if (in->kind == enk_constant && in->variant.constant.ptr != NULL) in = in->variant.constant.ptr->expr;
  if (in == NULL || in->kind != enk_variable || skip(in->type)->kind != tk_integer) return;
  a_source_position pos = e->expr_range.start;
  tidy_report(&pos, "performance-no-int-to-ptr", "integer to pointer cast pessimizes optimization opportunities");
}

/* ---- sizeof-expression (and cert-arr39-c, the same with other defaults) ---- */

struct SizeofOptions {
  const char *check;
  bool constant, integer, self, compare, loop, aggregate, pointer;
};

static const SizeofOptions *sizeof_options() {
  static SizeofOptions all[2];
  static bool read = false;
  if (!read) {
    read = true;
    int i = 0;
    for (const char *check : {"bugprone-sizeof-expression", "cert-arr39-c"}) {
      const bool cert = i == 1;
      auto on = [&](const char *name, bool def) {
        return edg_tidy_option_bool(check, name, def ? TRUE : FALSE) != 0;
      };
      all[i++] = {check, on("WarnOnSizeOfConstant", !cert), on("WarnOnSizeOfIntegerExpression", false),
                  on("WarnOnSizeOfThis", !cert), on("WarnOnSizeOfCompareToConstant", !cert),
                  on("WarnOnSizeOfInLoopTermination", true), on("WarnOnSizeOfPointerToAggregate", !cert),
                  on("WarnOnSizeOfPointer", false)};
    }
  }
  return all;
}

static void sizeof_report(const a_source_position &pos, const char *msg, bool SizeofOptions::*option = NULL) {
  const SizeofOptions *o = sizeof_options();
  for (int i = 0; i < 2; ++i) {
    if (option != NULL && !(o[i].*option)) continue;
    a_source_position p = pos;
    tidy_report(&p, o[i].check, msg);
  }
}

/* The operand without the casts, parentheses and temporaries around it. */
static an_expr_node_ptr sizeof_bare(an_expr_node_ptr e) {
  while (e != NULL) {
    if (e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
    else if (e->kind == enk_operation &&
             (is_op(e, eok_parens) || is_op(e, eok_cast) || is_op(e, eok_lvalue_adjust))) e = operands(e);
    else break;
  }
  return e;
}

/* The `sizeof` node `e` is, however it is wrapped: a folded constant keeps it. */
static an_expr_node_ptr as_sizeof(an_expr_node_ptr e) {
  e = sizeof_bare(e);
  if (e != NULL && e->kind == enk_constant && e->variant.constant.ptr != NULL) {
    e = sizeof_bare(e->variant.constant.ptr->expr);
  }
  return e != NULL && e->kind == enk_sizeof ? e : NULL;
}

/* The type a sizeof measures. */
static a_type_ptr sizeof_type(an_expr_node_ptr s) {
  if (s->variant.sizeof_info.is_type) return skip(s->variant.sizeof_info.variant.type);
  an_expr_node_ptr e = s->variant.sizeof_info.variant.expr;
  while (e != NULL && is_op(e, eok_parens)) e = operands(e);
  if (e == NULL) return NULL;
  a_type_ptr t = skip(e->type);
  return t;
}

/* A literal, or arithmetic on literals: not the name of a constant. */
static bool literal_value(an_expr_node_ptr e, int depth) {
  e = sizeof_bare(e);
  if (e == NULL || depth > 8) return false;
  if (e->kind == enk_constant) {
    a_constant_ptr c = e->variant.constant.ptr;
    if (c == NULL || c->kind != ck_integer || c->source_corresp.name != NULL) return false;
    return c->expr == NULL || c->expr->kind == enk_constant || literal_value(c->expr, depth + 1);
  }
  if (e->kind != enk_operation) return false;
  an_expr_node_ptr o = operands(e);
  for (; o != NULL; o = o->next) {
    if (!literal_value(o, depth + 1)) return false;
  }
  return true;
}

static bool is_record(a_type_ptr t) {
  return t != NULL && (t->kind == tk_struct || t->kind == tk_class || t->kind == tk_union);
}

static void check_sizeof(an_expr_node_ptr s) {
  if (s->variant.sizeof_info.is_type) return;
  an_expr_node_ptr e = s->variant.sizeof_info.variant.expr;
  while (e != NULL && (e->kind == enk_object_lifetime || is_op(e, eok_parens))) {
    e = e->kind == enk_object_lifetime ? e->variant.object_lifetime.expr : operands(e);
  }
  if (e == NULL) return;
  const a_source_position &pos = s->position;
  an_expr_node_ptr bare = sizeof_bare(e);
  if (literal_value(e, 0) && as_sizeof(e) == NULL) {
    sizeof_report(pos, "suspicious usage of 'sizeof(K)'; did you mean 'K'?", &SizeofOptions::constant);
  }
  if (bare != NULL && bare->kind == enk_variable && bare->variant.variable.ptr != NULL &&
      bare->variant.variable.ptr->is_this_parameter) {
    sizeof_report(pos, "suspicious usage of 'sizeof(this)'; did you mean 'sizeof(*this)'", &SizeofOptions::self);
    return;
  }
  if (callee_of(bare) != NULL && bare->type != NULL && is_plain_int(bare->type)) {
    sizeof_report(pos, "suspicious usage of 'sizeof()' on an expression of integer type", &SizeofOptions::integer);
  }
  an_expr_node_ptr comma = e;
  const bool is_comma = is_op(e, eok_comma);
  if (is_op(comma, eok_comma)) {
    sizeof_report(comma->position, "suspicious usage of 'sizeof(..., ...)'");
    comma = operands(comma) != NULL ? operands(comma)->next : NULL;
    if (comma == NULL) return;
    e = comma;
  }
  a_type_ptr t = e->type != NULL ? skip(e->type) : NULL;
  a_type_ptr to = t != NULL ? pointee(t) : NULL;
  /* An array named last in a comma has decayed. */
  if (t != NULL && t->kind == tk_array && is_comma) {
    const SizeofOptions *decayed = sizeof_options();
    for (int i = 0; i < 2; ++i) {
      a_source_position p = pos;
      if (decayed[i].aggregate && !decayed[i].pointer) {
        tidy_report(&p, decayed[i].check, "suspicious usage of 'sizeof()' on an expression of pointer type");
      }
    }
    return;
  }
  if (to == NULL || t->variant.pointer.is_reference || t->variant.pointer.is_rvalue_reference) return;
  to = skip(to);
  /* `sizeof(*p)` and `sizeof(p[i])` are how an element is measured. */
  if (is_op(e, eok_ref_indirect)) return;
  if (is_op(e, eok_indirect) || is_op(e, eok_subscript)) return;
  if (to->kind == tk_integer && !to->variant.integer.bool_type && !to->variant.integer.enum_type &&
      to->variant.integer.int_kind == ik_char && !to->variant.integer.wchar_t_type) {
    sizeof_report(pos, "suspicious usage of 'sizeof(char*)'; do you mean 'strlen'?");
    return;
  }
  /* The address of a record or an array, arithmetic on an array, or a pointer
     to a record or an array. */
  bool aggregate = is_record(to) || to->kind == tk_array || is_op(e, eok_array_to_pointer);
  if (e->kind == enk_operation) {
    for (an_expr_node_ptr o = operands(e); o != NULL; o = o->next) {
      an_expr_node_ptr x = o;
      if (is_op(x, eok_array_to_pointer)) aggregate = true;
    }
  }
  const SizeofOptions *opts = sizeof_options();
  for (int i = 0; i < 2; ++i) {
    if (!opts[i].pointer && !(opts[i].aggregate && aggregate)) continue;
    a_source_position p = pos;
    tidy_report(&p, opts[i].check, "suspicious usage of 'sizeof()' on an expression of pointer type");
  }
}

static bool integer_constant(an_expr_node_ptr e, long long *v) {
  e = sizeof_bare(e);
  return e != NULL && e->kind == enk_constant && literal_value(e, 0) && const_int(e, v);
}

static void check_sizeof_operation(an_expr_node_ptr e) {
  an_expr_node_ptr l = operands(e), r = l != NULL ? l->next : NULL;
  if (l == NULL || r == NULL) return;
  switch (e->variant.operation.kind) {
    case eok_lt:
    case eok_gt:
    case eok_le:
    case eok_ge: {
      long long v = 0;
      if (((as_sizeof(l) != NULL && integer_constant(r, &v)) || (as_sizeof(r) != NULL && integer_constant(l, &v))) &&
          (v == 0 || v > 0x80000)) {
        sizeof_report(e->position, "suspicious comparison of 'sizeof(expr)' to a constant", &SizeofOptions::compare);
      }
      break;
    }
    case eok_multiply:
      if (as_sizeof(l) != NULL && as_sizeof(r) != NULL) {
        sizeof_report(e->position, "suspicious 'sizeof' by 'sizeof' multiplication");
      }
      break;
    case eok_divide: {
      an_expr_node_ptr ls = as_sizeof(l), rs = as_sizeof(r);
      if (ls == NULL || rs == NULL) break;
      a_type_ptr num = sizeof_type(ls), den = sizeof_type(rs);
      if (num == NULL || den == NULL || den->size == 0) break;
      a_type_ptr element = num->kind == tk_array ? skip(num->variant.array.element_type) : NULL;
      a_type_ptr np = pointee(num), dp = pointee(den);
      const bool pointers = sizeof_options()[0].pointer || sizeof_options()[1].pointer;
      const char *what = NULL;
      if (num->size % den->size != 0) what = "numerator is not a multiple of denominator";
      else if (element != NULL && (is_record(element) || element->kind == tk_pointer) && element->size != den->size)
        what = "denominator differs from the size of array elements";
      else if (np != NULL && skip(np) == den && !pointers) what = "size of pointer is divided by size of pointed type";
      else if (np != NULL && dp != NULL && !pointers) what = "both expressions have pointer types";
      else if (num == den) what = "both expressions have the same type";
      if (what != NULL) {
        const std::string msg = std::string("suspicious usage of 'sizeof(...)/sizeof(...)'; ") + what;
        sizeof_report(e->position, msg.c_str());
      }
      break;
    }
    default: break;
  }
}

/* `i < sizeof(array)` as a loop's condition counts bytes, not elements. */
static void on_sizeof_loop(a_statement_ptr s) {
  if (s->kind != stmk_for && s->kind != stmk_while && s->kind != stmk_end_test_while) return;
  an_expr_node_ptr c = s->expr;
  while (c != NULL && (c->kind == enk_object_lifetime || is_op(c, eok_bool_cast) || is_op(c, eok_parens))) {
    c = c->kind == enk_object_lifetime ? c->variant.object_lifetime.expr : operands(c);
  }
  if (c == NULL || !(is_op(c, eok_lt) || is_op(c, eok_le) || is_op(c, eok_gt) || is_op(c, eok_ge) ||
                     is_op(c, eok_eq) || is_op(c, eok_ne))) {
    return;
  }
  for (an_expr_node_ptr o = operands(c); o != NULL; o = o->next) {
    an_expr_node_ptr z = as_sizeof(o);
    if (z == NULL) continue;
    a_type_ptr t = sizeof_type(z);
    if (t == NULL || t->kind != tk_array || skip(t->variant.array.element_type)->size <= 1) continue;
    sizeof_report(z->position, "suspicious usage of 'sizeof' in the loop", &SizeofOptions::loop);
    return;
  }
}

/* Every node of an expression a constant was folded from. */
static void sizeof_tree(an_expr_node_ptr e, int depth) {
  if (e == NULL || depth > 32) return;
  if (e->kind == enk_sizeof) {
    check_sizeof(e);
  } else if (e->kind == enk_object_lifetime) {
    sizeof_tree(e->variant.object_lifetime.expr, depth + 1);
  } else if (e->kind == enk_constant) {
    if (e->variant.constant.ptr != NULL) sizeof_tree(e->variant.constant.ptr->expr, depth + 1);
  } else if (e->kind == enk_operation) {
    check_sizeof_operation(e);
    for (an_expr_node_ptr o = operands(e); o != NULL; o = o->next) sizeof_tree(o, depth + 1);
  }
}

/* ---- the visitor ---- */

struct BodyChecks : Visitor {
  a_routine_ptr routine = NULL;
  std::vector<a_try_supplement_ptr> tries;
  std::unordered_set<const void *> handled;

  void enter_try(a_try_supplement_ptr t) override { tries.push_back(t); }
  void leave_try() override { tries.pop_back(); }

  bool bad_alloc_caught() const {
    for (a_try_supplement_ptr t : tries) {
      if (catches_bad_alloc(t)) return true;
    }
    return false;
  }

  void view_report(an_expr_node_ptr arg, const char *msg) {
    tidy_report(at(arg), "bugprone-stringview-nullptr", msg);
  }

  /* A null view temporary among `a`'s nodes, reported with the context's words. */
  void view_context(an_expr_node_ptr a, const char *msg, an_expr_node_ptr where = NULL) {
    a_dynamic_init_ptr d = NULL;
    if (an_expr_node_ptr n = null_view_temp(a, &d)) {
      handled.insert(d);
      view_report(where != NULL ? where : n, msg);
    }
  }

  void call(an_expr_node_ptr e) {
    a_routine_ptr r = callee_of(e);
    if (r != NULL && r->special_kind != sfk_operator) argument_candidates(r, args_of(e), e);
    check_swapped(e);
    check_fold(e);
    check_char_ostream(e);
    check_memcpy_cast(e);
    check_string_to_number(e);
    an_expr_node_ptr a = args_of(e);
    check_view_data(a, r);
    if (bad_alloc_caught()) check_two_news(a);
    const bool oper = r != NULL && r->special_kind == sfk_operator;
    for (an_expr_node_ptr p = a; p != NULL; p = p->next) {
      check_multilevel(p);
      check_widening(p);
      if (oper && r->variant.opname_kind == onk_assign) {
        view_context(p, "assignment to basic_string_view from null is undefined; replace with the "
                        "default constructor");
      } else if (oper && (r->variant.opname_kind == onk_eq || r->variant.opname_kind == onk_ne)) {
        view_context(p, "comparing basic_string_view to null is undefined; replace with the "
                        "emptiness query", e);
      } else if (oper && (r->variant.opname_kind == onk_lt || r->variant.opname_kind == onk_gt ||
                          r->variant.opname_kind == onk_le || r->variant.opname_kind == onk_ge)) {
        view_context(p, "comparing basic_string_view to null is undefined; replace with the empty "
                        "string", e);
      } else {
        view_context(p, "passing null as basic_string_view is undefined; replace with the empty "
                        "string");
      }
    }
  }

  void expr(an_expr_node_ptr e) override {
    if (e->kind == enk_sizeof) check_sizeof(e);
    else if (e->kind == enk_constant && e->variant.constant.ptr != NULL) sizeof_tree(e->variant.constant.ptr->expr, 0);
    else if (e->kind == enk_operation) check_sizeof_operation(e);
    /* `take(std::optional<int>{*o})` is reported where the temporary starts. */
    if (e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL &&
        e->variant.init.dynamic_init->is_explicit_cast && e->expr_range.start.seq != 0 &&
        converted.insert(e->variant.init.dynamic_init).second) {
      check_optional_init(e->variant.init.dynamic_init, &e->expr_range.start);
    }
    if (e->kind == enk_new_delete) {
      if (routine != NULL && is_throwing_new(e) && !e->variant.new_delete->placement_new &&
          !bad_alloc_caught() && declared_noexcept(routine) != -1 &&
          (declared_noexcept(routine) == 1 || routine->special_kind == sfk_destructor)) {
        report(e, "bugprone-unhandled-exception-at-new",
               "missing exception handler for allocation failure at 'new'");
      }
      return;
    }
    if (e->kind != enk_operation) return;
    an_expr_node_ptr l = operands(e), r = l != NULL ? l->next : NULL;
    check_named_address(e);
    check_enum_or(e);
    check_poly_arithmetic(e);
    check_pmf_compare(e);
    switch (e->variant.operation.kind) {
      case eok_call:
      case eok_dot_member_call:
      case eok_points_to_member_call: call(e); break;
      case eok_assign:
        view_context(r, "assignment to basic_string_view from null is undefined; replace with the "
                        "default constructor");
        check_multilevel(r);
        check_widening(r);
        break;
      case eok_lt:
      case eok_gt:
      case eok_le:
      case eok_ge:
        view_context(l, "comparing basic_string_view to null is undefined; replace with the empty string", e);
        view_context(r, "comparing basic_string_view to null is undefined; replace with the empty string", e);
        check_widening(l);
        check_widening(r);
        break;
      case eok_eq:
      case eok_ne:
        check_widening(l);
        check_widening(r);
        break;
      case eok_bool_cast:
      case eok_not: check_bool_use(l); break;
      default: break;
    }
  }

  std::unordered_set<const void *> converted;

  void element(a_dynamic_init_ptr d) override {
    if (d != NULL && !d->is_explicit_cast && null_view(d) != NULL) handled.insert(d);
  }

  void construct(a_dynamic_init_ptr d) override {
    argument_candidates(d->variant.constructor.ptr, d->variant.constructor.args);
    if (converted.count(d) == 0) check_optional_init(d);
    check_view_data(d->variant.constructor.args, d->variant.constructor.ptr);
    if (bad_alloc_caught() && !d->is_braced_initializer) {
      check_two_news(d->variant.constructor.args);
    }
    for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) {
      check_multilevel(a);
    }
    if (handled.count(d) == 0) {
      if (an_expr_node_ptr n = null_view(d)) {
        view_report(n, "constructing basic_string_view from null is undefined; replace with the "
                       "default constructor");
      }
    }
  }

  void init(a_variable_ptr v, a_dynamic_init_ptr d) override {
    a_line_number line = 0;
    if (v->compiler_generated || !tidy_in_primary(&v->source_corresp.decl_position, &line)) return;
    enum_candidates(v);
    /* Direct initialization is reported at the variable's name. */
    if (d != NULL && d->kind == dik_constructor &&
        (v->has_parenthesized_initializer || v->has_direct_braced_initializer)) {
      converted.insert(d);
      check_optional_init(d, &v->source_corresp.decl_position);
    }
    if (d != NULL && d->kind == dik_constant && d->variant.constant.ptr != NULL) {
      sizeof_tree(d->variant.constant.ptr->expr, 0);
    }
    if (d != NULL && d->kind == dik_expression) {
      check_multilevel(d->variant.expression);
      check_widening(d->variant.expression);
      if (is_bool(v->type)) check_bool_use(d->variant.expression);
    }
    if (an_expr_node_ptr n = null_view(d)) {
      handled.insert(d);
      tidy_report(v->has_parenthesized_initializer ? &v->source_corresp.decl_position : at(n),
                  "bugprone-stringview-nullptr",
                  "constructing basic_string_view from null is undefined; replace with the default "
                  "constructor");
    }
  }

  /* ---- statements ---- */

  void condition(an_expr_node_ptr e) {
    if (e != NULL && e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
    if (e != NULL && pointee(e->type) != NULL) check_bool_use(e);
  }

  void loop_variable(a_statement_ptr s) {
    a_for_loop_ptr f = s->variant.for_loop.extra_info;
    if (f == NULL || s->expr == NULL || f->increment == NULL) return;
    an_expr_node_ptr c = strip(s->expr);
    if (c == NULL || !(is_op(c, eok_lt) || is_op(c, eok_le) || is_op(c, eok_gt) ||
                       is_op(c, eok_ge) || is_op(c, eok_ne))) {
      return;
    }
    an_expr_node_ptr inc = strip(f->increment);
    if (inc == NULL || !(is_op(inc, eok_pre_incr) || is_op(inc, eok_post_incr) ||
                         is_op(inc, eok_pre_decr) || is_op(inc, eok_post_decr) ||
                         is_op(inc, eok_add_assign))) {
      return;
    }
    a_variable_ptr var = named_variable(operands(inc));
    if (var == NULL || !is_plain_int(var->type)) return;
    an_expr_node_ptr l = operands(c), r = l != NULL ? l->next : NULL;
    if (l == NULL || r == NULL) return;
    an_expr_node_ptr bound, use;
    if (named_variable(l) == var) {
      bound = r;
      use = l;
    } else if (named_variable(r) == var) {
      bound = l;
      use = r;
    } else {
      return;
    }
    const int var_bits = magnitude(var->type);
    /* clang's MagnitudeBitsUpperLimit: wider loop variables are left alone. */
    if (var_bits > (int)edg_tidy_option_int("bugprone-too-small-loop-variable", "MagnitudeBitsUpperLimit", 16)) return;
    an_expr_node_ptr b = strip(bound);
    /* The variable is the lesser side: `i < n` or `n > i`. */
    if ((is_op(c, eok_gt) || is_op(c, eok_ge)) ? use != r : ((is_op(c, eok_lt) || is_op(c, eok_le)) && use != l)) return;
    if (b == NULL || named_variable(b) == var) return;
    if (bound_bits(b, 0) <= var_bits) return;
    report(strip(use), "bugprone-too-small-loop-variable",
           "loop variable has narrower type " + quoted(var->type) +
               " than iteration's upper bound " + (spells_sizeof(b, 0) ? "'__size_t'" : quoted(b->type)));
  }

  static int magnitude(a_type_ptr t) {
    t = skip(t);
    if (t == NULL || t->kind != tk_integer) return 0;
    const int w = (int)(t->size * 8);
    return int_kind_is_signed[(int)t->variant.integer.int_kind] ? w - 1 : w;
  }

  /* clang keeps the type of `sizeof` as `__size_t`. */
  static bool spells_sizeof(an_expr_node_ptr e, int depth) {
    e = strip(e);
    if (e == NULL || depth > 8) return false;
    if (e->kind == enk_sizeof || e->kind == enk_alignof) return true;
    if (e->kind == enk_constant) {
      return e->variant.constant.ptr != NULL && spells_sizeof(e->variant.constant.ptr->expr, depth + 1);
    }
    if (e->kind != enk_operation || is_op(e, eok_cast)) return false;
    for (an_expr_node_ptr o = operands(e); o != NULL; o = o->next) {
      if (spells_sizeof(o, depth + 1)) return true;
    }
    return false;
  }

  static int bound_bits(an_expr_node_ptr e, int depth) {
    e = strip(e);
    if (e == NULL || depth > 8) return 0;
    if (e->kind == enk_constant) {
      /* A constant's name or literal is left alone; `sizeof` and casts have
         their type's width. */
      an_expr_node_ptr from = e->variant.constant.ptr != NULL ? e->variant.constant.ptr->expr : NULL;
      if (from == NULL) return 0;
      if (from->kind == enk_sizeof || from->kind == enk_alignof) return is_plain_int(e->type) ? magnitude(e->type) : 0;
      return from->kind == enk_operation ? bound_bits(from, depth + 1) : 0;
    }
    if (is_op(e, eok_add) || is_op(e, eok_subtract) || is_op(e, eok_multiply) ||
        is_op(e, eok_divide) || is_op(e, eok_remainder)) {
      an_expr_node_ptr l = operands(e);
      return std::max(bound_bits(l, depth + 1), l ? bound_bits(l->next, depth + 1) : 0);
    }
    return is_plain_int(e->type) ? magnitude(e->type) : 0;
  }

  void switch_paths(a_statement_ptr s) {
    a_switch_stmt_descr_ptr d = s->variant.switch_stmt.extra_info;
    if (d == NULL || d->default_case != NULL || s->expr == NULL) return;
    int cases = 0;
    for (a_switch_case_entry_ptr c = d->cases; c != NULL; c = c->next) ++cases;
    an_expr_node_ptr e = strip(s->expr);
    if (e == NULL) return;
    long long max_cases = 0;
    if (e->kind == enk_variable || is_op(e, eok_ref_indirect)) {
      if (!is_plain_int(e->type) && !is_bool(e->type)) return;
      const int w = is_bool(e->type) ? 1 : (int)(skip(e->type)->size * 8);
      max_cases = w >= 62 ? (1LL << 62) : (1LL << w);
    } else if (is_op(e, eok_dot_field) || is_op(e, eok_points_to_field)) {
      an_expr_node_ptr m = operands(e) != NULL ? operands(e)->next : NULL;
      if (m == NULL || m->kind != enk_field || !m->variant.field.ptr->is_bit_field) return;
      max_cases = 1LL << std::min<int>(m->variant.field.ptr->bit_size, 62);
    } else {
      return;
    }
    if (cases < 2 || cases >= max_cases) return;
    tidy_report(&s->position, "bugprone-unhandled-code-paths",
                "potential uncovered code path; add a default label");
  }

  void range_loop(a_statement_ptr s) {
    a_range_based_for_loop_ptr r = s->variant.range_based_for_loop.extra_info;
    if (r == NULL || r->range == NULL || r->range->init_kind != initk_dynamic ||
        r->range->initializer.dynamic == NULL ||
        r->range->initializer.dynamic->kind != dik_expression) {
      return;
    }
    an_expr_node_ptr e = r->range->initializer.dynamic->variant.expression;
    if (e != NULL && e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
    a_variable_ptr var = named_variable(e);
    if (var == NULL || is_ref(var->type)) return;
    a_type_ptr t = skip(var->type);
    if (!(std_class(t, "unordered_set") || std_class(t, "unordered_multiset") ||
          std_class(t, "unordered_map") || std_class(t, "unordered_multimap"))) {
      return;
    }
    a_type_ptr key = first_type_arg(t);
    if (key == NULL || pointee(key) == NULL) return;
    while (e != NULL && e->kind == enk_operation) e = operands(e);
    if (e == NULL) return;
    tidy_report(at(e), "bugprone-nondeterministic-pointer-iteration-order",
                "iteration of pointers is nondeterministic");
  }

  void stmt(a_statement_ptr s) override {
    on_sizeof_loop(s);
    switch (s->kind) {
      case stmk_if: {
        a_statement_ptr other = s->variant.if_stmt.else_statement;
        /* An `else if` is in a block no brace was written for. */
        if (other != NULL && other->kind == stmk_block && other->variant.block.statements != NULL &&
            other->variant.block.statements->next == NULL) {
          a_statement_ptr only = other->variant.block.statements;
          if (other->position.seq == 0 || (only->position.seq == other->position.seq &&
                                           only->position.column == other->position.column)) {
            other = only;
          }
        }
        if (other != NULL && other->kind == stmk_if && other->variant.if_stmt.else_statement == NULL &&
            edg_tidy_option_bool("bugprone-unhandled-code-paths", "WarnOnMissingElse", FALSE)) {
          tidy_report(&other->position, "bugprone-unhandled-code-paths",
                      "potentially uncovered codepath; add an ending else statement");
        }
        condition(s->expr);
        break;
      }
      case stmk_while:
      case stmk_end_test_while: condition(s->expr); break;
      case stmk_for:
        condition(s->expr);
        loop_variable(s);
        break;
      case stmk_return:
        if (s->expr != NULL) {
          check_multilevel(s->expr);
          check_widening(s->expr);
        }
        break;
      case stmk_switch: switch_paths(s); break;
      case stmk_range_based_for: range_loop(s); break;
      default: break;
    }
  }
};
