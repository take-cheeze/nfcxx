/* libs: semantic checks of the library groups (abseil, altera, boost, darwin,
   fuchsia, linuxkernel, llvmlibc, mpi), included into edg_tidy_bridge.cc.
   Where a check depends on how something is spelled, the diagnostic carries
   positions of the source text in its entity and ext/libs.cc decides. */

#include <functional>
#include <string>

static std::unordered_set<const void *> lib_skip;   /* nodes a parent reported */
static std::unordered_set<const void *> lib_id_vars; /* altera ID-dependent */

/* "a::b::name", without inline namespaces; class members get the class. */
static std::string lib_qname(a_source_correspondence *sc) {
  const char *n = tidy_name(sc);
  std::string out = n != NULL ? n : "";
  for (a_scope_ptr p = sc->parent_scope; p != NULL;) {
    a_source_correspondence *up = NULL;
    a_boolean skip = FALSE;
    if (p->kind == sck_namespace && p->variant.assoc_namespace != NULL) {
      skip = p->variant.assoc_namespace->is_inline;
      up = &p->variant.assoc_namespace->source_corresp;
    } else if (p->kind == sck_class_struct_union && p->variant.assoc_type != NULL) {
      up = &p->variant.assoc_type->source_corresp;
    } else {
      break;
    }
    if (!skip && tidy_name(up) != NULL) out = std::string(tidy_name(up)) + "::" + out;
    p = up->parent_scope;
  }
  return out;
}

static std::string lib_type_name(a_type_ptr t) {
  if (t == NULL) return "";
  t = skip_typerefs(t);
  if (t->kind == tk_pointer && t->variant.pointer.is_reference) {
    t = skip_typerefs(t->variant.pointer.type);
  }
  if (t->kind != tk_class && t->kind != tk_struct) return "";
  return lib_qname(&t->source_corresp);
}

/* Behind what the front end added: conversions, temporaries, bindings. With
   `ctors`, also behind a one-argument constructor (an implicit conversion). */
static an_expr_node_ptr lib_strip(an_expr_node_ptr e, a_boolean ctors = FALSE) {
  for (int guard = 0; e != NULL && guard < 32; ++guard) {
    if (e->kind == enk_object_lifetime) {
      e = e->variant.object_lifetime.expr;
    } else if (e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL &&
               !e->is_static_cast && !e->is_functional_notation_cast) {
      a_dynamic_init_ptr d = e->variant.init.dynamic_init;
      if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) {
        e = d->variant.expression;
      } else if (ctors && d->kind == dik_constructor && d->variant.constructor.args != NULL &&
                 (d->variant.constructor.args->next == NULL ||
                  d->variant.constructor.args->next->generated_default_arg)) {
        e = d->variant.constructor.args;
      } else {
        break;
      }
    } else if (e->kind == enk_operation && e->variant.operation.operands != NULL &&
               e->variant.operation.operands->next == NULL &&
               (e->variant.operation.kind == eok_parens ||
                (e->compiler_generated && e->variant.operation.kind != eok_call))) {
      e = e->variant.operation.operands;
    } else if (e->kind == enk_operation && e->variant.operation.kind == eok_cast &&
               !e->is_static_cast && !e->is_functional_notation_cast &&
               e->variant.operation.operands != NULL &&
               (e->expr_range.start.seq == 0 ||
                (e->expr_range.start.seq == e->variant.operation.operands->expr_range.start.seq &&
                 e->expr_range.start.column ==
                     e->variant.operation.operands->expr_range.start.column))) {
      e = e->variant.operation.operands;
    } else {
      break;
    }
  }
  return e;
}

struct LibCall {
  an_expr_node_ptr node = NULL; /* the call operation */
  an_expr_node_ptr fn = NULL;   /* the routine node */
  a_routine_ptr routine = NULL;
  an_expr_node_ptr args = NULL; /* first argument (after the object) */
  an_expr_node_ptr object = NULL;
  std::string name;             /* qualified */
  explicit operator bool() const { return routine != NULL; }
};

static LibCall lib_call_at(an_expr_node_ptr e) {
  LibCall c;
  if (e == NULL || e->kind != enk_operation) return c;
  const an_expr_operator_kind op = e->variant.operation.kind;
  if (op != eok_call && op != eok_dot_member_call && op != eok_points_to_member_call) return c;
  an_expr_node_ptr fn = e->variant.operation.operands;
  if (fn == NULL) return c;
  an_expr_node_ptr args = fn->next;
  an_expr_node_ptr f = fn;
  while (f != NULL && f->kind == enk_operation && f->variant.operation.operands != NULL) {
    /* `p->fn(x)` through a function pointer calls no routine by name, whatever
       the object's own `operator->` is. */
    const an_expr_operator_kind k = f->variant.operation.kind;
    if (k == eok_call || k == eok_dot_field || k == eok_points_to_field || k == eok_subscript) break;
    f = f->variant.operation.operands;
  }
  if (f == NULL || f->kind != enk_routine || f->variant.routine.ptr == NULL) return c;
  c.node = e;
  c.fn = f;
  c.routine = f->variant.routine.ptr;
  if (op != eok_call) {
    c.object = args;
    args = args != NULL ? args->next : NULL;
  }
  c.args = args;
  c.name = lib_qname(&c.routine->source_corresp);
  return c;
}

static LibCall lib_call(an_expr_node_ptr e) { return lib_call_at(lib_strip(e)); }

/* "line:byte-column" of a position in the primary file, else "0:0". */
static std::string lib_at(const a_source_position &pos) {
  a_source_position p = pos;
  a_line_number line = 0;
  if (!tidy_in_primary(&p, &line)) return "0:0";
  return std::to_string((long)line) + ":" +
         std::to_string((long)g_columns.byte_col((uint32_t)line, (uint32_t)p.column));
}

static void lib_report(const a_source_position &pos, const char *check, const std::string &msg,
                       const std::string &entity = std::string()) {
  a_source_position p = pos;
  tidy_report(&p, check, msg.c_str(), entity.empty() ? NULL : entity.c_str());
}

/* ---- abseil ---- */

static const char *const lib_factories[] = {"Hours",        "Minutes",      "Seconds",
                                            "Milliseconds", "Microseconds", "Nanoseconds"};
static const char *const lib_unix_names[] = {"Hours",  "Minutes", "Seconds",
                                             "Millis", "Micros",  "Nanos"};

static int lib_scale_of(const std::string &name, const char *prefix, const char *const *names) {
  const size_t n = strlen(prefix);
  if (name.compare(0, n, prefix) != 0) return -1;
  for (int i = 0; i < 6; ++i) {
    if (name.compare(n, std::string::npos, names[i]) == 0) return i;
  }
  return -1;
}
static int lib_factory_scale(const LibCall &c) {
  return c ? lib_scale_of(c.name, "absl::", lib_factories) : -1;
}
static int lib_to_double(const LibCall &c) {
  return c ? lib_scale_of(c.name, "absl::ToDouble", lib_factories) : -1;
}
static int lib_to_int(const LibCall &c) {
  return c ? lib_scale_of(c.name, "absl::ToInt64", lib_factories) : -1;
}
static int lib_to_unix(const LibCall &c) {
  return c ? lib_scale_of(c.name, "absl::ToUnix", lib_unix_names) : -1;
}

static a_boolean lib_is_duration(a_type_ptr t) { return lib_type_name(t) == "absl::Duration"; }

static a_boolean lib_explicit_cast(an_expr_node_ptr e) {
  if (e->kind != enk_operation || e->variant.operation.kind != eok_cast ||
      e->variant.operation.operands == NULL) return FALSE;
  an_expr_node_ptr in = e->variant.operation.operands;
  if (e->is_static_cast || e->is_functional_notation_cast) return TRUE;
  return !e->compiler_generated && e->expr_range.start.seq != 0 &&
         (e->expr_range.start.seq != in->expr_range.start.seq ||
          e->expr_range.start.column != in->expr_range.start.column);
}

static a_boolean lib_is_integer(a_type_ptr t) {
  if (t == NULL) return FALSE;
  t = skip_typerefs(t);
  return t->kind == tk_integer && !t->variant.integer.bool_type;
}
static a_boolean lib_is_float(a_type_ptr t) {
  return t != NULL && skip_typerefs(t)->kind == tk_float;
}

/* x / Factory(1) or FDivDuration(x, Factory(1)) in units of `scale`. */
static a_boolean lib_divides_by_unit(const LibCall &c, int scale) {
  if (!c || (c.name != "absl::operator/" && c.name != "absl::FDivDuration")) return FALSE;
  if (c.args == NULL || c.args->next == NULL) return FALSE;
  const LibCall unit = lib_call(c.args->next);
  if (lib_factory_scale(unit) != scale || unit.args == NULL) return FALSE;
  an_expr_node_ptr one = lib_strip(unit.args);
  return one != NULL && one->kind == enk_constant && lib_is_duration(c.args->type);
}

static void lib_abseil_factory(an_expr_node_ptr expr, const LibCall &c, int scale) {
  if (c.args == NULL || (c.args->next != NULL)) return;
  a_source_position at = expr->expr_range.start;
  an_expr_node_ptr arg = lib_strip(c.args);
  if (arg == NULL) return;
  const LibCall in = lib_call_at(arg);
  if (in && (((lib_to_double(in) == scale || lib_to_int(in) == scale) && in.args != NULL) ||
             lib_divides_by_unit(in, scale))) {
    lib_report(at, "abseil-duration-unnecessary-conversion",
               "remove unnecessary absl::Duration conversions");
    return;
  }
  if (arg->kind == enk_operation && arg->variant.operation.kind == eok_subtract &&
      arg->variant.operation.operands != NULL) {
    an_expr_node_ptr l = arg->variant.operation.operands;
    if (l->next != NULL &&
        (lib_to_unix(lib_call(l)) == scale || lib_to_unix(lib_call(l->next)) == scale)) {
      lib_skip.insert(arg);
      lib_report(at, "abseil-time-subtraction", "perform subtraction in the time domain");
    }
    return;
  }
  /* The literals are read from the text, in ext/libs.cc. */
  const std::string factory = lib_factories[scale];
  if (arg->kind == enk_constant) {
    lib_report(at, "abseil-duration-factory-scale", "use ZeroDuration() for zero-length time intervals",
               "zero;" + lib_at(arg->expr_range.start));
    lib_report(at, "abseil-duration-factory-float", "use the integer version of absl::" + factory,
               "whole;" + lib_at(arg->expr_range.start));
  } else if (lib_explicit_cast(arg) && lib_is_float(arg->type) &&
             lib_is_integer(arg->variant.operation.operands->type)) {
    lib_report(at, "abseil-duration-factory-float", "use the integer version of absl::" + factory);
  } else if (arg->kind == enk_operation &&
             (arg->variant.operation.kind == eok_multiply ||
              arg->variant.operation.kind == eok_divide)) {
    an_expr_node_ptr l = arg->variant.operation.operands;
    if (l == NULL || l->next == NULL) return;
    an_expr_node_ptr a = lib_strip(l), b = lib_strip(l->next);
    const a_boolean div = arg->variant.operation.kind == eok_divide;
    std::string spec = std::string(div ? "div;" : "mul;") + std::to_string(scale) + ";";
    if (b != NULL && b->kind == enk_constant) {
      spec += lib_at(b->expr_range.start);
    } else if (!div && a != NULL && a->kind == enk_constant) {
      spec += lib_at(a->expr_range.start);
    } else {
      return;
    }
    lib_report(at, "abseil-duration-factory-scale", "internal duration scaling can be removed", spec);
  }
}

static void lib_abseil_operation(an_expr_node_ptr expr) {
  const an_expr_operator_kind op = expr->variant.operation.kind;
  an_expr_node_ptr l = expr->variant.operation.operands;
  if (l == NULL) return;
  an_expr_node_ptr r = l->next;
  a_source_position at = expr->expr_range.start;
  if (r != NULL && (op == eok_add || op == eok_subtract || op == eok_eq || op == eok_lt ||
                    op == eok_gt || op == eok_le || op == eok_ge)) {
    const LibCall a = lib_call(l), b = lib_call(r);
    if (op == eok_add) {
      if (lib_to_unix(a) >= 0 || lib_to_unix(b) >= 0) {
        lib_report(at, "abseil-duration-addition", "perform addition in the duration domain");
      }
    } else if (op == eok_subtract) {
      if (lib_to_double(a) >= 0 || lib_to_int(a) >= 0) {
        lib_report(at, "abseil-duration-subtraction", "perform subtraction in the duration domain");
      }
      if (lib_to_unix(b) >= 0 && !lib_skip.count(expr)) {
        lib_report(at, "abseil-time-subtraction", "perform subtraction in the time domain");
      }
    } else {
      if (lib_to_double(a) >= 0 || lib_to_int(a) >= 0 || lib_to_double(b) >= 0 || lib_to_int(b) >= 0) {
        lib_report(at, "abseil-duration-comparison", "perform comparison in the duration domain");
      }
      if (lib_to_unix(a) >= 0 || lib_to_unix(b) >= 0) {
        lib_report(at, "abseil-time-comparison", "perform comparison in the time domain");
      }
    }
  }
  if (lib_explicit_cast(expr)) {
    const LibCall c = lib_call(l);
    if (lib_to_int(c) >= 0 && lib_is_float(expr->type)) {
      lib_report(at, "abseil-duration-conversion-cast",
                 "duration should be converted directly to a floating-point number rather than through a type cast");
    } else if (lib_to_double(c) >= 0 && lib_is_integer(expr->type)) {
      lib_report(at, "abseil-duration-conversion-cast",
                 "duration should be converted directly to an integer rather than through a type cast");
    }
  } else if (op == eok_cast && lib_is_float(expr->type) && lib_is_integer(l->type)) {
    const LibCall c = lib_call_at(lib_strip(l));
    if (c && c.name == "absl::operator/" && c.args != NULL && c.args->next != NULL &&
        lib_is_duration(c.args->type) && lib_is_duration(c.args->next->type)) {
      lib_report(c.node->position, "abseil-duration-division",
                 "operator/ on absl::Duration objects performs integer division; did you mean to use FDivDuration()?");
    }
  }
}

/* An argument of an absl::Duration operator or factory template that reaches
   an integer through a conversion function. */
static void lib_upgrade_args(const LibCall &c) {
  if (!c.routine->is_template_function) return;
  const a_boolean member = c.object != NULL;
  const a_boolean is_op = c.routine->special_kind == sfk_operator &&
                          ((member && lib_is_duration(c.object->type)) || c.name == "absl::operator*" ||
                           c.name == "absl::operator/");
  if (!is_op && lib_factory_scale(c) < 0) return;
  for (an_expr_node_ptr a = c.args; a != NULL; a = a->next) {
    an_expr_node_ptr w = lib_strip(a, TRUE);
    if (w == NULL || lib_type_name(w->type).empty() || lib_is_duration(w->type)) continue;
    a_type_ptr t = skip_typerefs(w->type);
    a_class_type_supplement_ptr supp = class_type_supp(t);
    a_boolean converts = FALSE;
    for (an_il_entity_list_entry_ptr m = supp ? supp->member_declarations : NULL; m != NULL; m = m->next) {
      if (m->entity.kind == iek_routine &&
          ((a_routine_ptr)m->entity.ptr)->special_kind == sfk_conversion) converts = TRUE;
    }
    if (converts) {
      lib_report(w->expr_range.start, "abseil-upgrade-duration-conversions",
                 "implicit conversion to 'int64_t' is deprecated in this context; use an explicit cast instead");
    }
  }
}

static a_boolean lib_is_strcat(const LibCall &c) { return c && c.name == "absl::StrCat"; }

/* Marks the StrCat calls nested in `c`; true if there is one. */
static a_boolean lib_mark_nested(const LibCall &c) {
  a_boolean found = FALSE;
  for (an_expr_node_ptr a = c.args; a != NULL; a = a->next) {
    const LibCall in = lib_call_at(lib_strip(a, TRUE));
    if (lib_is_strcat(in)) {
      found = TRUE;
      lib_skip.insert(in.node);
      lib_mark_nested(in);
    }
  }
  return found;
}

static a_boolean lib_mentions(an_expr_node_ptr e, const std::function<a_boolean(an_expr_node_ptr)> &pred,
                              int depth = 0) {
  if (e == NULL || depth > 64) return FALSE;
  if (pred(e)) return TRUE;
  if (e->kind == enk_operation) {
    for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) {
      if (lib_mentions(o, pred, depth + 1)) return TRUE;
    }
  } else if (e->kind == enk_object_lifetime) {
    return lib_mentions(e->variant.object_lifetime.expr, pred, depth + 1);
  } else if (e->kind == enk_temp_init && e->variant.init.dynamic_init != NULL) {
    a_dynamic_init_ptr d = e->variant.init.dynamic_init;
    if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) {
      return lib_mentions(d->variant.expression, pred, depth + 1);
    }
    if (d->kind == dik_constructor) {
      for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) {
        if (lib_mentions(a, pred, depth + 1)) return TRUE;
      }
    }
  }
  return FALSE;
}

static void lib_str_append(an_expr_node_ptr expr, const LibCall &assign) {
  if (assign.routine->special_kind != sfk_operator || assign.routine->variant.opname_kind != onk_assign ||
      assign.name.find("basic_string") == std::string::npos) return;
  an_expr_node_ptr lhs = assign.object != NULL ? assign.object : assign.args;
  an_expr_node_ptr rhs = assign.object != NULL ? assign.args : (assign.args ? assign.args->next : NULL);
  an_expr_node_ptr v = lib_strip(lhs);
  if (v == NULL || v->kind != enk_variable || rhs == NULL) return;
  const LibCall cat = lib_call_at(lib_strip(rhs));
  if (!lib_is_strcat(cat) || cat.args == NULL) return;
  an_expr_node_ptr first = lib_strip(cat.args, TRUE);
  if (first == NULL || first->kind != enk_variable ||
      first->variant.variable.ptr != v->variant.variable.ptr) return;
  for (an_expr_node_ptr a = cat.args->next; a != NULL; a = a->next) {
    if (lib_mentions(a, [&](an_expr_node_ptr n) {
          return (a_boolean)(n->kind == enk_variable &&
                             n->variant.variable.ptr == v->variant.variable.ptr);
        })) return;
  }
  lib_report(expr->expr_range.start, "abseil-str-cat-append",
             cat.args->next == NULL
                 ? "call to 'absl::StrCat' has no effect"
                 : "call 'absl::StrAppend' instead of 'absl::StrCat' when appending to a string to avoid a performance penalty");
}

/* s.find(x) == 0 / == npos, also rfind(x, 0) == 0. */
static void lib_string_find(an_expr_node_ptr expr) {
  const an_expr_operator_kind op = expr->variant.operation.kind;
  an_expr_node_ptr l = expr->variant.operation.operands;
  if ((op != eok_eq && op != eok_ne) || l == NULL || l->next == NULL) return;
  an_expr_node_ptr other = l->next;
  LibCall c = lib_call(l);
  if (!c) {
    c = lib_call(l->next);
    other = l;
  }
  if (!c || c.object == NULL || c.args == NULL) return;
  const char *fname = tidy_name(&c.routine->source_corresp);
  if (fname == NULL || (strcmp(fname, "find") != 0 && strcmp(fname, "rfind") != 0)) return;
  /* The type of the object, written before a `.`: `p->find` and an inherited
     or implicit `this->find` are not matched. */
  if (c.node->variant.operation.kind != eok_dot_member_call) return;
  an_expr_node_ptr object = lib_strip(c.object);
  if (object == NULL) return;
  std::string cls = lib_type_name(object->type);
  cls = "::" + cls.substr(0, cls.find('<'));
  const a_boolean starts = bp::tidy_has_name(tidy_option_items("abseil-string-find-startswith", "StringLikeClasses",
                                                           "::std::basic_string;::std::basic_string_view"),
                                         cls);
  const a_boolean contains = bp::tidy_has_name(
      tidy_option_items("abseil-string-find-str-contains", "StringLikeClasses",
                        "::std::basic_string;::std::basic_string_view;::absl::string_view"),
      cls);
  if (!starts && !contains) return;
  an_expr_node_ptr value = lib_strip(other);
  if (value == NULL) return;
  const a_boolean reverse = fname[0] == 'r';
  an_expr_node_ptr pos = c.args->next;
  const a_boolean pos_default = pos == NULL || pos->generated_default_arg;
  an_expr_node_ptr pos_value = pos != NULL ? lib_strip(pos) : NULL;
  const a_boolean pos_const = pos_value != NULL && pos_value->kind == enk_constant && !pos_default;
  const std::string spec = lib_at(value->expr_range.start) + ";" +
                           (pos_const ? lib_at(pos_value->expr_range.start) : std::string("0:0"));
  const std::string cmp = op == eok_eq ? "==" : "!=";
  /* A class's npos, of the class searched or another. */
  a_boolean npos = FALSE;
  if (value->kind == enk_variable && value->variant.variable.ptr != NULL) {
    a_variable_ptr v = value->variant.variable.ptr;
    const char *vn = tidy_name(&v->source_corresp);
    npos = vn != NULL && strcmp(vn, "npos") == 0 && v->source_corresp.is_class_member;
  }
  /* C++20 has starts_with of its own: the check is off there. */
  if (starts && std_version < 202002 && (reverse ? pos_const : (pos_default || pos_const))) {
    if (value->kind == enk_constant) {
      lib_report(expr->expr_range.start, "abseil-string-find-startswith",
                 std::string("use ") + (op == eok_eq ? "" : "!") + "absl::StartsWith instead of " + fname +
                     "() " + cmp + " 0",
                 "starts;" + spec);
    }
  }
  /* Only a character or a character pointer is looked for: a parameter of
     class type, or a reference to one, is not. */
  a_type_ptr ft = skip_typerefs(c.routine->type);
  a_param_type_ptr first = ft->kind == tk_routine && ft->variant.routine.extra_info != NULL
                               ? ft->variant.routine.extra_info->param_type_list : NULL;
  a_type_ptr needle = first != NULL ? skip_typerefs(first->type) : NULL;
  /* find(s, pos, n) is not matched, nor a lone wide character. */
  const a_boolean counted = pos != NULL && pos->next != NULL && !pos->next->generated_default_arg;
  if (contains && !reverse && !counted && (pos_default || pos_const) && (npos || value->kind == enk_constant) &&
      needle != NULL &&
      ((needle->kind == tk_integer && !needle->variant.integer.wchar_t_type && !needle->variant.integer.char8_t_type &&
        !needle->variant.integer.char16_t_type && !needle->variant.integer.char32_t_type) ||
       (needle->kind == tk_pointer && !needle->variant.pointer.is_reference &&
        !needle->variant.pointer.is_rvalue_reference))) {
    lib_report(expr->expr_range.start, "abseil-string-find-str-contains",
               std::string("use ") + (op == eok_eq ? "!" : "") + "absl::StrContains instead of find() " +
                   cmp + " npos",
               "npos;" + spec);
  }
}

/* ---- boost ---- */

static void lib_boost_to_string(an_expr_node_ptr expr, const LibCall &c) {
  if (c.name != "boost::lexical_cast" || c.args == NULL) return;
  a_type_ptr ret = skip_typerefs(c.routine->type);
  if (ret == NULL || ret->kind != tk_routine) return;
  ret = skip_typerefs(ret->variant.routine.return_type);
  const std::string rn = lib_type_name(ret);
  if (rn.find("basic_string") == std::string::npos) return;
  a_class_type_supplement_ptr supp = class_type_supp(ret);
  a_template_arg_ptr ta = supp != NULL ? supp->template_arg_list : NULL;
  if (ta == NULL || ta->kind != tak_type || ta->variant.type == NULL) return;
  a_type_ptr ch = skip_typerefs(ta->variant.type);
  if (ch->kind != tk_integer) return;
  const a_boolean wide = ch->variant.integer.wchar_t_type;
  if (!wide && (ch->variant.integer.int_kind != ik_char || ch->variant.integer.char8_t_type)) return;
  an_expr_node_ptr a = lib_strip(c.args);
  a_type_ptr t = a != NULL && a->type != NULL ? skip_typerefs(a->type) : NULL;
  if (t == NULL || t->kind != tk_integer || t->variant.integer.bool_type ||
      t->variant.integer.enum_type || t->variant.integer.wchar_t_type ||
      t->variant.integer.char8_t_type || t->variant.integer.char16_t_type ||
      t->variant.integer.char32_t_type || t->variant.integer.int_kind == ik_char ||
      t->variant.integer.int_kind == ik_signed_char ||
      t->variant.integer.int_kind == ik_unsigned_char) return;
  lib_report(expr->expr_range.start, "boost-use-to-string",
             wide ? "use std::to_wstring instead of boost::lexical_cast<std::wstring>"
                  : "use std::to_string instead of boost::lexical_cast<std::string>");
}

/* ---- fuchsia ---- */

static const char *const lib_default_msg = "calling a function that uses a default argument is disallowed";

static a_boolean lib_has_default(an_expr_node_ptr args) {
  for (an_expr_node_ptr a = args; a != NULL; a = a->next) {
    if (a->generated_default_arg) return TRUE;
  }
  return FALSE;
}

/* The initializations already reported, at the position their context gives. */
static std::unordered_set<a_dynamic_init_ptr> lib_default_seen;

static void lib_default_ctor(a_dynamic_init_ptr d, const a_source_position &pos,
                             const std::string &entity = std::string()) {
  if (pos.seq != 0 && d != NULL && d->kind == dik_constructor && lib_has_default(d->variant.constructor.args) &&
      lib_default_seen.insert(d).second) {
    lib_report(pos, "fuchsia-default-arguments-calls", lib_default_msg, entity);
  }
}

/* The first written thing inside an argument that records no position of its
   own (EDG has none for a braced list), and how many lists surround it. */
static a_boolean lib_written_leaf(an_expr_node_ptr e, a_source_position *pos, int *lists, int depth);

static a_boolean lib_written_leaf(a_constant_ptr c, a_source_position *pos, int *lists, int depth) {
  if (c == NULL || depth > 24) return FALSE;
  if (c->expr != NULL && c->kind != ck_aggregate && c->kind != ck_dynamic_init) {
    return lib_written_leaf(c->expr, pos, lists, depth + 1);
  }
  if (c->kind == ck_dynamic_init) {
    a_dynamic_init_ptr d = c->variant.dynamic_init.ptr;
    if (d == NULL) return FALSE;
    if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) {
      return lib_written_leaf(d->variant.expression, pos, lists, depth + 1);
    }
    if (d->kind == dik_constructor) {
      const int before = *lists;
      if (d->is_braced_initializer) ++*lists; /* `{"x", y}` for an element */
      if (lib_written_leaf(d->variant.constructor.args, pos, lists, depth + 1)) return TRUE;
      *lists = before;
      return FALSE;
    }
    if (d->kind == dik_nonconstant_aggregate || d->kind == dik_constant) {
      /* An aggregate element, with braces of its own. */
      const int before = *lists;
      ++*lists;
      if (lib_written_leaf(d->variant.constant.ptr, pos, lists, depth + 1)) return TRUE;
      *lists = before;
    }
    return FALSE;
  }
  if (c->kind == ck_aggregate) {
    for (a_constant_ptr e = c->variant.aggregate.first_constant; e != NULL; e = e->next) {
      const int before = *lists;
      if (e->kind == ck_aggregate) ++*lists; /* its own braces */
      if (lib_written_leaf(e, pos, lists, depth + 1)) return TRUE;
      *lists = before;
    }
  }
  return FALSE;
}

static a_boolean lib_written_leaf(an_expr_node_ptr e, a_source_position *pos, int *lists, int depth) {
  if (e == NULL || e->generated_default_arg || depth > 24) return FALSE;
  if (e->expr_range.start.seq != 0) {
    *pos = e->expr_range.start;
    return TRUE;
  }
  if (e->kind == enk_temp_init) {
    a_dynamic_init_ptr d = e->variant.init.dynamic_init;
    if (d == NULL) return FALSE;
    if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) {
      return lib_written_leaf(d->variant.expression, pos, lists, depth + 1);
    }
    if (d->kind == dik_constructor) {
      return lib_written_leaf(d->variant.constructor.args, pos, lists, depth + 1);
    }
    if (d->kind == dik_nonconstant_aggregate || d->kind == dik_constant) {
      ++*lists;
      return lib_written_leaf(d->variant.constant.ptr, pos, lists, depth + 1);
    }
    return FALSE;
  }
  if (e->kind == enk_operation) {
    if (lib_written_leaf(e->variant.operation.operands, pos, lists, depth + 1)) return TRUE;
    /* A member named without `this->`: only the access has a position. */
    if (e->variant.operation.kind == eok_points_to_field && e->position.seq != 0) {
      *pos = e->position;
      return TRUE;
    }
    return FALSE;
  }
  if (e->kind == enk_constant) return lib_written_leaf(e->variant.constant.ptr, pos, lists, depth + 1);
  return FALSE;
}

/* A conversion inside a braced list or a `return` is reported at its argument. */
static void lib_default_element(a_dynamic_init_ptr d) {
  an_expr_node_ptr a = d->variant.constructor.args;
  /* A member initializer is reported at the member, which is not recorded. */
  if (a == NULL || a->generated_default_arg || d->is_constructor_init) return;
  /* A braced list that makes a temporary records its brace only here. */
  if (a->kind == enk_temp_init && a->expr_range.start.seq == 0 && a->position.seq != 0 && d->is_braced_initializer) {
    lib_default_ctor(d, a->position);
    return;
  }
  a_source_position pos = a->expr_range.start;
  if (pos.seq == 0 && g_element_pos != NULL) pos = *g_element_pos;
  /* A converted argument shares its position with this construction, which
     clang starts further back, at the type or the brace. */
  if (pos.seq != 0 && a->kind != enk_temp_init && !d->is_braced_initializer) {
    lib_default_ctor(d, pos, d->is_explicit_cast ? std::string("list;0;x") : std::string());
    return;
  }
  int lists = 0;
  if (pos.seq == 0 && !lib_written_leaf(a, &pos, &lists, 0)) return;
  /* tier2 walks back from there to where clang starts the construction. */
  lib_default_ctor(d, pos,
                   "list;" + std::to_string(lists) + (d->is_explicit_cast ? ";x" : "") +
                       (d->has_temporary_lifetime || g_element_pos != NULL ? ";t" : "") + (d->is_braced_initializer ? ";b" : ""));
}

/* ---- llvmlibc ---- */

static a_boolean lib_outer_namespace_is_libc(a_source_correspondence *sc, a_boolean *in_class) {
  const char *outer = NULL;
  *in_class = sc->is_class_member;
  /* Out through classes and, for local entities, the function around them. */
  for (int depth = 0; sc != NULL && depth < 64; ++depth) {
    if (sc->enclosing_routine != NULL) {
      sc = &sc->enclosing_routine->source_corresp;
      continue;
    }
    a_scope_ptr p = sc->parent_scope;
    if (p == NULL) break;
    if (p->kind == sck_namespace && p->variant.assoc_namespace != NULL) {
      sc = &p->variant.assoc_namespace->source_corresp;
      outer = tidy_name(sc);
    } else if (p->kind == sck_class_struct_union && p->variant.assoc_type != NULL) {
      sc = &p->variant.assoc_type->source_corresp;
    } else {
      break;
    }
  }
  return outer != NULL && strncmp(outer, "__llvm_libc", 11) == 0;
}

/* C library and std functions clang knows as builtins, which it lets pass. */
static a_boolean lib_is_builtin(a_source_correspondence *sc) {
  static const std::unordered_set<std::string> c = {
      "_Exit", "_setjmp", "abort", "abs", "acos", "acosf", "acosh", "acoshf", "acoshl", "acosl", "aligned_alloc",
      "asin", "asinf", "asinh", "asinhf", "asinhl", "asinl", "atan", "atan2", "atan2f", "atan2l", "atanf", "atanh",
      "atanhf", "atanhl", "atanl", "calloc", "cbrt", "cbrtf", "cbrtl", "ceil", "ceilf", "ceill", "copysign",
      "copysignf", "copysignl", "cos", "cosf", "cosh", "coshf", "coshl", "cosl", "erf", "erfc", "erfcf", "erfcl",
      "erff", "erfl", "exit", "exp", "exp2", "exp2f", "exp2l", "expf", "expl", "expm1", "expm1f", "expm1l", "fabs",
      "fabsf", "fabsl", "fdim", "fdimf", "fdiml", "floor", "floorf", "floorl", "fma", "fmaf", "fmal", "fmax",
      "fmaxf", "fmaximum_num", "fmaximum_numf", "fmaximum_numl", "fmaxl", "fmin", "fminf", "fminimum_num",
      "fminimum_numf", "fminimum_numl", "fminl", "fmod", "fmodf", "fmodl", "fopen", "fprintf", "fread", "free",
      "frexp", "frexpf", "frexpl", "fscanf", "fwrite", "hypot", "hypotf", "hypotl", "ilogb", "ilogbf", "ilogbl",
      "isalnum", "isalpha", "isblank", "iscntrl", "isdigit", "isgraph", "islower", "isprint", "ispunct", "isspace",
      "isupper", "isxdigit", "labs", "ldexp", "ldexpf", "ldexpl", "lgamma", "lgammaf", "lgammal", "llabs", "llrint",
      "llrintf", "llrintl", "llround", "llroundf", "llroundl", "log", "log10", "log10f", "log10l", "log1p", "log1pf",
      "log1pl", "log2", "log2f", "log2l", "logb", "logbf", "logbl", "logf", "logl", "longjmp", "lrint", "lrintf",
      "lrintl", "lround", "lroundf", "lroundl", "malloc", "memchr", "memcmp", "memcpy", "memmove", "memset", "modf",
      "modff", "modfl", "nan", "nanf", "nanl", "nearbyint", "nearbyintf", "nearbyintl", "nextafter", "nextafterf",
      "nextafterl", "nexttoward", "nexttowardf", "nexttowardl", "pow", "powf", "powl", "printf", "realloc",
      "remainder", "remainderf", "remainderl", "remquo", "remquof", "remquol", "rint", "rintf", "rintl", "round",
      "roundeven", "roundevenf", "roundevenl", "roundf", "roundl", "scalbln", "scalblnf", "scalblnl", "scalbn",
      "scalbnf", "scalbnl", "scanf", "setjmp", "sin", "sinf", "sinh", "sinhf", "sinhl", "sinl", "snprintf",
      "sprintf", "sqrt", "sqrtf", "sqrtl", "sscanf", "strcat", "strchr", "strcmp", "strcpy", "strcspn", "strerror",
      "strlen", "strncat", "strncmp", "strncpy", "strpbrk", "strrchr", "strspn", "strstr", "strtod", "strtof",
      "strtok", "strtol", "strtold", "strtoll", "strtoul", "strtoull", "strxfrm", "tan", "tanf", "tanh", "tanhf",
      "tanhl", "tanl", "tgamma", "tgammaf", "tgammal", "tolower", "toupper", "trunc", "truncf", "truncl", "vfork",
      "vfprintf", "vfscanf", "vprintf", "vscanf", "vsnprintf", "vsprintf", "vsscanf", "wcschr", "wcscmp", "wcslen",
      "wcsncmp", "wmemchr", "wmemcmp", "wmemcpy", "wmemmove"};
  static const std::unordered_set<std::string> cxx = {"move", "forward", "move_if_noexcept",
                                                      "addressof", "as_const", "__addressof"};
  const std::string q = lib_qname(sc);
  /* The C++ overloads, such as `std::sqrt(float)`, are not builtins. */
  const a_boolean c_linkage = sc->name_linkage != nlk_cplusplus_external;
  if (q.compare(0, 5, "std::") == 0) {
    /* std::move(first, last, out) is the algorithm, not the builtin. */
    const std::string rest = q.substr(5);
    return (c.count(rest) != 0 && c_linkage) || cxx.count(rest) != 0;
  }
  return c.count(q) != 0 && c_linkage;
}

/* clang names an instantiation with its arguments: `pow<double, float>`,
   `get<0UL, int, int>`. */
static std::string lib_instance_name(a_routine_ptr r, const char *n) {
  std::string shown = n, args;
  if (!r->is_template_function) return shown;
  for (a_template_arg_ptr a = r->template_arg_list; a != NULL; a = a->next) {
    std::string one;
    if (a->kind == tak_type && a->variant.type != NULL) {
      g_qualify_types = TRUE;
      one = tidy_type_str(a->variant.type, TRUE, NULL);
      g_qualify_types = FALSE;
    } else if (a->kind == tak_nontype && !a->is_array_bound_of_unknown_type && a->variant.constant != NULL &&
               a->variant.constant->kind == ck_integer) {
      a_type_ptr t = skip_typerefs(a->variant.constant->type);
      a_boolean overflow = FALSE;
      one = std::to_string((long long)value_of_integer_constant(a->variant.constant, &overflow));
      if (t != NULL && t->kind == tk_integer) {
        const an_integer_kind k = t->variant.integer.int_kind;
        if (k == ik_unsigned_int) one += "U";
        else if (k == ik_long) one += "L";
        else if (k == ik_unsigned_long) one += "UL";
        else if (k == ik_long_long) one += "LL";
        else if (k == ik_unsigned_long_long) one += "ULL";
      }
    } else {
      continue;
    }
    args += (args.empty() ? "" : ", ") + one;
  }
  if (!args.empty()) shown += "<" + args + ">";
  return shown;
}

static void lib_instantiation(a_routine_ptr r);
/* The instantiation being walked, or NULL, and the parts of its range-based
   for loops, which are reported at the `:`. */
static a_routine_ptr lib_instance_routine = NULL;
static std::unordered_set<an_expr_node_ptr> lib_instance_skip;
static void lib_expr(an_expr_node_ptr expr);
static void lib_statement(a_statement_ptr s);

static void lib_callee_namespace(an_expr_node_ptr e) {
  if (e->kind != enk_routine || e->variant.routine.ptr == NULL || e->compiler_generated) return;
  a_routine_ptr r = e->variant.routine.ptr;
  /* A literal operator's call is at the literal. */
  const a_boolean literal = r->special_kind == sfk_udl_operator;
  lib_instantiation(r);
  if ((r->special_kind != sfk_none && !literal) || r->compiler_generated) return;
  const char *n = tidy_name(&r->source_corresp);
  if (n == NULL || strncmp(n, "__builtin", 9) == 0) return;
  a_type_ptr ft = skip_typerefs(r->type);
  int params = 0;
  for (a_param_type_ptr p = ft->kind == tk_routine && ft->variant.routine.extra_info != NULL
                                ? ft->variant.routine.extra_info->param_type_list : NULL;
       p != NULL; p = p->next) ++params;
  /* For misc-include-cleaner: which function the name written here is. */
  a_line_number line = 0;
  a_source_position start = e->expr_range.start, in_arg;
  const a_source_position written = *tidy_in_argument(&start, &in_arg);
  in_arg = written;
  if (g_in_instance == 0 && g_target == NULL && tidy_in_primary(&in_arg, &line)) {
    char id[32];
    snprintf(id, sizeof(id), "ref %p%s", (void *)r, r->source_corresp.is_class_member ? " m" : "");
    push_sem_diag(EDG_SEM_PLAIN, "misc-include-cleaner", (uint32_t)line, (uint32_t)written.column, id, NULL);
  }
  if (lib_is_builtin(&r->source_corresp) && !(strcmp(n, "move") == 0 && params > 1)) return;
  a_boolean in_class = FALSE;
  if (lib_outer_namespace_is_libc(&r->source_corresp, &in_class) || in_class) return;
  std::string shown = lib_instance_name(r, n);
  if (literal && shown.compare(0, 9, "operator ") == 0) shown.erase(8, 1);
  /* A binding's `get<N>` was not written: clang has it at the binding. */
  const a_source_position &at = literal ? e->position
                                : e->expr_range.start.seq == 0 && g_binding_pos != NULL ? *g_binding_pos
                                : e->expr_range.start;
  lib_report(at, "llvmlibc-callee-namespace",
             std::string("'") + shown +
                 "' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro",
             literal ? "udl" : "callee");
}

static void lib_report_callee(const a_source_position &pos, const char *n) {
  lib_report(pos, "llvmlibc-callee-namespace",
             std::string("'") + n +
                 "' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro",
             "callee");
}

/* An overloaded operator names its function too, at the operator. */
/* A lambda used as a function pointer: clang calls the closure's `__invoke`. */
static void lib_lambda_pointer(an_expr_node_ptr expr, const LibCall &c) {
  a_routine_ptr r = c.routine;
  if (r->special_kind != sfk_conversion || !r->source_corresp.is_class_member ||
      !tidy_is_lambda_class((a_type_ptr)parent_class_of(r))) return;
  an_expr_node_ptr o = c.object != NULL ? c.object : c.args;
  if (o == NULL) return;
  const a_source_position &at = o->expr_range.start.seq != 0 ? o->expr_range.start
                                : expr->expr_range.start.seq != 0 ? expr->expr_range.start : expr->position;
  tidy_check_lambda_swappable((a_type_ptr)parent_class_of(r), TRUE);
  lib_report_callee(at, "__invoke");
}

static void lib_operator_namespace(an_expr_node_ptr expr, const LibCall &c) {
  a_routine_ptr r = c.routine;
  lib_instantiation(r); /* a generic lambda's `operator()` */
  if (r->special_kind != sfk_operator || expr->compiler_generated || lib_instance_skip.count(expr)) return;
  a_boolean in_class = FALSE;
  if (lib_outer_namespace_is_libc(&r->source_corresp, &in_class)) return;
  const char *n = tidy_name(&r->source_corresp);
  if (n == NULL) return;
  a_source_position at = expr->position.seq != 0 ? expr->position : expr->expr_range.start;
  /* A call of a lambda in a template is dependent: clang resolves it in the
     instantiations only, and has it at the object. */
  an_expr_node_ptr o = lib_strip(c.object != NULL ? c.object : c.args);
  if (o != NULL && o->type != NULL && o->expr_range.start.seq != 0 &&
      r->variant.opname_kind == onk_function_call) {
    a_type_ptr t = skip_typerefs(o->type);
    if (t->kind == tk_pointer && t->variant.pointer.is_reference) t = skip_typerefs(t->variant.pointer.type);
    /* The closure type is dependent when the template deduces it (a parameter)
       or declares the lambda itself; an outer lambda's is not. */
    a_variable_ptr v = o->kind == enk_variable ? o->variant.variable.ptr : NULL;
    if (tidy_is_lambda_class(t)) {
      if (lib_instance_routine != NULL &&
          ((v != NULL && v->is_parameter) || t->source_corresp.enclosing_routine == lib_instance_routine)) {
        at = o->expr_range.start;
      } else if (lib_instance_routine == NULL && g_curr_routine != NULL &&
                 g_curr_routine->is_prototype_instantiation &&
                 t->source_corresp.enclosing_routine == g_curr_routine) {
        return;
      }
    }
  }
  /* `a[i]` and `f(x)` that depend on the template are resolved in the
     instantiations only, and clang has them at the object. */
  if ((r->variant.opname_kind == onk_subscript || r->variant.opname_kind == onk_function_call) &&
      lib_instance_routine == NULL && g_curr_routine != NULL && g_curr_routine->is_prototype_instantiation &&
      o != NULL && o->type != NULL && is_template_dependent_type(o->type)) {
    return;
  }
  if (r->variant.opname_kind == onk_subscript || r->variant.opname_kind == onk_function_call) {
    static std::unordered_set<unsigned long long> resolved; /* outside any instantiation */
    const unsigned long long key = ((unsigned long long)at.seq << 16) | at.column;
    if (lib_instance_routine == NULL) {
      resolved.insert(key);
    } else if (!resolved.count(key) &&
               /* A generic lambda has no prototype walked: only what is of
                  its own parameters depends on it. */
               (!lib_instance_routine->source_corresp.is_class_member ||
                !tidy_is_lambda_class((a_type_ptr)parent_class_of(lib_instance_routine)) ||
                (o != NULL && o->kind == enk_variable && o->variant.variable.ptr->is_parameter))) {
      /* A member of `this` has no position of its own. */
      if (o != NULL && o->expr_range.start.seq != 0) at = o->expr_range.start;
      else if (expr->expr_range.start.seq != 0) at = expr->expr_range.start;
    }
  }
  /* `operator new(n)` written out is at the name. */
  if ((r->variant.opname_kind == onk_new || r->variant.opname_kind == onk_array_new ||
       r->variant.opname_kind == onk_delete || r->variant.opname_kind == onk_array_delete) &&
      c.fn != NULL && c.fn->expr_range.start.seq != 0) {
    at = c.fn->expr_range.start;
  }
  lib_report_callee(at, lib_instance_name(r, n).c_str());
}

/* A static member function called by name; `obj.f()` is not. */
static void lib_static_member_namespace(an_expr_node_ptr expr, const LibCall &c) {
  a_routine_ptr r = c.routine;
  if (expr->variant.operation.kind != eok_call || expr->variant.operation.operands != c.fn ||
      r->special_kind != sfk_none || r->compiler_generated || !r->source_corresp.is_class_member) return;
  a_boolean in_class = FALSE;
  const char *n = tidy_name(&r->source_corresp);
  if (n == NULL || lib_outer_namespace_is_libc(&r->source_corresp, &in_class) || !in_class) return;
  lib_report_callee(c.fn->expr_range.start, n);
}

/* A trivial copy assignment of a class is a call of its `operator=` too. */
static void lib_class_assignment(an_expr_node_ptr expr) {
  if (C_dialect != C_dialect_cplusplus || expr->compiler_generated ||
      expr->variant.operation.kind != eok_assign) return;
  a_type_ptr t = expr->type != NULL ? skip_typerefs(expr->type) : NULL;
  if (t == NULL || (t->kind != tk_class && t->kind != tk_struct && t->kind != tk_union)) return;
  a_boolean in_class = FALSE;
  if (lib_outer_namespace_is_libc(&t->source_corresp, &in_class)) return;
  lib_report_callee(expr->position, "operator=");
}

/* The calls of a range-based for are all at its `:`. */
static void lib_range_for_namespace(a_statement_ptr s) {
  a_range_based_for_loop_ptr x = s->variant.range_based_for_loop.extra_info;
  if (x == NULL || x->ne_call_expr == NULL) return;
  /* tier2 moves them back from the range to the `:`. */
  const a_source_position range = x->ne_call_expr->position;
  an_expr_node_ptr parts[3] = {x->ne_call_expr, x->incr_call_expr, NULL};
  a_dynamic_init_ptr di = x->iterator != NULL && x->iterator->init_kind == initk_dynamic
                              ? x->iterator->initializer.dynamic : NULL;
  if (di != NULL && di->kind == dik_expression) parts[2] = di->variant.expression;
  if (di != NULL && di->kind == dik_constructor) parts[2] = di->variant.constructor.args;
  /* `*__begin` is walked as an expression too, at the range. */
  if (parts[2] != NULL) {
    lib_mentions(parts[2], [](an_expr_node_ptr n) {
      const LibCall c = lib_call_at(n);
      if (c && c.routine->special_kind == sfk_operator) lib_instance_skip.insert(n);
      return (a_boolean)FALSE;
    });
  }
  for (an_expr_node_ptr part : parts) {
    if (part == NULL) continue;
    lib_mentions(part, [&](an_expr_node_ptr n) {
      const LibCall c = lib_call_at(n);
      if (c && c.routine->special_kind == sfk_operator) {
        a_boolean in_class = FALSE;
        const char *name = tidy_name(&c.routine->source_corresp);
        if (name != NULL && !lib_outer_namespace_is_libc(&c.routine->source_corresp, &in_class)) {
          lib_report(range, "llvmlibc-callee-namespace",
                     std::string("'") + lib_instance_name(c.routine, name) +
                         "' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro",
                     "rangefor");
        }
      }
      return (a_boolean)FALSE;
    });
  }
}

static std::vector<const a_linkage_spec_block *> g_lib_linkage_blocks;

static void lib_outside(a_source_correspondence *sc) {
  a_line_number line = 0;
  if (sc->is_class_member || sc->decl_position.seq == 0 || !tidy_in_primary(&sc->decl_position, &line) ||
      tidy_name(sc) == NULL) return;
  if (sc->parent_scope != NULL && sc->parent_scope->kind != sck_file) return;
  /* What is written inside `extern "C" { }` belongs to the block. */
  for (const a_linkage_spec_block *b : g_lib_linkage_blocks) {
    if (sc->decl_position.seq >= b->position.seq && sc->decl_position.seq <= b->end_position.seq &&
        (sc->decl_position.seq != b->position.seq || sc->decl_position.column > b->position.column) &&
        (sc->decl_position.seq != b->end_position.seq || sc->decl_position.column < b->end_position.column)) return;
  }
  /* An unnamed `struct` or `union` is where its keyword is, not its `{`. */
  a_source_position pos = sc->decl_position;
  if (line > 0 && (size_t)line <= g_line_starts.size()) {
    const size_t at = g_line_starts[line - 1] + g_columns.byte_col((uint32_t)line, (uint32_t)pos.column) - 1;
    if (at < g_text.size() && g_text[at] == '{') {
      size_t end = g_text.find_last_not_of(" \t", at == 0 ? 0 : at - 1), from = end;
      while (from != std::string::npos && from > 0 && isalpha((unsigned char)g_text[from - 1])) --from;
      const std::string word = from == std::string::npos ? std::string() : g_text.substr(from, end - from + 1);
      if (from >= g_line_starts[line - 1] && (word == "struct" || word == "union" || word == "class")) {
        pos.column -= (a_column_number)(at - from);
      }
    }
  }
  lib_report(pos, "llvmlibc-implementation-in-namespace",
             "declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace", "outside");
}

/* ---- mpi ---- */

struct LibMpi {
  const char *name;
  int buf, type, buf2, type2;
};
static const LibMpi lib_mpi_calls[] = {
    {"Send", 0, 2, -1, -1},          {"Bsend", 0, 2, -1, -1},        {"Ssend", 0, 2, -1, -1},
    {"Rsend", 0, 2, -1, -1},         {"Isend", 0, 2, -1, -1},        {"Ibsend", 0, 2, -1, -1},
    {"Issend", 0, 2, -1, -1},        {"Irsend", 0, 2, -1, -1},       {"Recv", 0, 2, -1, -1},
    {"Irecv", 0, 2, -1, -1},         {"Bcast", 0, 2, -1, -1},        {"Ibcast", 0, 2, -1, -1},
    {"Send_init", 0, 2, -1, -1},     {"Recv_init", 0, 2, -1, -1},    {"Bsend_init", 0, 2, -1, -1},
    {"Ssend_init", 0, 2, -1, -1},    {"Rsend_init", 0, 2, -1, -1},   {"Sendrecv_replace", 0, 2, -1, -1},
    {"Sendrecv", 0, 2, 5, 7},        {"Reduce", 0, 3, 1, 3},         {"Ireduce", 0, 3, 1, 3},
    {"Allreduce", 0, 3, 1, 3},       {"Iallreduce", 0, 3, 1, 3},     {"Scan", 0, 3, 1, 3},
    {"Iscan", 0, 3, 1, 3},           {"Exscan", 0, 3, 1, 3},         {"Iexscan", 0, 3, 1, 3},
    {"Reduce_scatter", 0, 3, 1, 3},  {"Reduce_scatter_block", 0, 3, 1, 3},
    {"Gather", 0, 2, 3, 5},          {"Igather", 0, 2, 3, 5},        {"Scatter", 0, 2, 3, 5},
    {"Iscatter", 0, 2, 3, 5},        {"Allgather", 0, 2, 3, 5},      {"Iallgather", 0, 2, 3, 5},
    {"Alltoall", 0, 2, 3, 5},        {"Ialltoall", 0, 2, 3, 5},      {"Gatherv", 0, 2, 3, 6},
    {"Allgatherv", 0, 2, 3, 6},      {"Scatterv", 0, 3, 4, 6},       {"Alltoallv", 0, 3, 4, 7},
};

static std::string lib_builtin_name(a_type_ptr t) {
  /* Fixed-width typedefs keep their names; other typedefs are not judged. */
  static const char *const fixed[] = {"int8_t",  "int16_t",  "int32_t",  "int64_t",
                                      "uint8_t", "uint16_t", "uint32_t", "uint64_t"};
  while (t != NULL && t->kind == tk_typeref) {
    const char *n = tidy_name(&t->source_corresp);
    if (n != NULL) {
      for (const char *f : fixed) {
        if (strcmp(n, f) == 0) return n;
      }
      return "";
    }
    t = t->variant.typeref.type;
  }
  if (t == NULL) return "";
  if (t->kind == tk_float) {
    switch (t->variant.float_kind) {
      case fk_float: return "float";
      case fk_double: return "double";
      case fk_long_double: return "long double";
      default: return "";
    }
  }
  if (t->kind != tk_integer || t->variant.integer.enum_type) return "";
  if (t->variant.integer.bool_type) return "bool";
  if (t->variant.integer.wchar_t_type) return "wchar_t";
  if (t->variant.integer.char8_t_type || t->variant.integer.char16_t_type ||
      t->variant.integer.char32_t_type) return "";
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
    default: return "";
  }
}

/* `skip` is how many arguments after the buffer the datatype is; its macro name
   is read from the text. */
static void lib_mpi_buffer(an_expr_node_ptr buf, int skip) {
  an_expr_node_ptr b = tidy_as_written(buf);
  /* An array that decayed is still an array in the source. */
  while (b != NULL && b->kind == enk_operation && b->variant.operation.kind == eok_array_to_pointer &&
         b->variant.operation.operands != NULL) {
    b = b->variant.operation.operands;
  }
  if (b == NULL || b->type == NULL) return;
  a_type_ptr t = skip_typerefs(b->type);
  a_type_ptr elem = NULL;
  if (t->kind == tk_pointer) elem = t->variant.pointer.type;
  else if (t->kind == tk_array) elem = t->variant.array.element_type;
  if (elem == NULL) return;
  std::string chain = "pointer";
  int levels = 1;
  for (a_type_ptr u = skip_typerefs(elem); u->kind == tk_pointer || u->kind == tk_array;) {
    chain += u->kind == tk_pointer ? "->pointer" : "->array";
    ++levels;
    u = skip_typerefs(u->kind == tk_pointer ? u->variant.pointer.type : u->variant.array.element_type);
  }
  a_source_position at = buf->expr_range.start.seq != 0 ? buf->expr_range.start : b->expr_range.start;
  if (levels > 1) {
    lib_report(at, "mpi-buffer-deref", "buffer is insufficiently dereferenced: " + chain);
    return;
  }
  const std::string name = lib_builtin_name(elem);
  if (name.empty()) return;
  lib_report(at, "mpi-type-mismatch", "buffer type '" + name + "' does not match the MPI datatype",
             name + ";" + std::to_string(skip));
}

static void lib_mpi_call(const LibCall &c) {
  if (c.name.compare(0, 4, "MPI_") != 0) return;
  std::vector<an_expr_node_ptr> args;
  for (an_expr_node_ptr a = c.args; a != NULL; a = a->next) args.push_back(a);
  for (const LibMpi &m : lib_mpi_calls) {
    if (c.name.compare(4, std::string::npos, m.name) != 0) continue;
    const int pairs[2][2] = {{m.buf, m.type}, {m.buf2, m.type2}};
    for (const auto &p : pairs) {
      if (p[0] >= 0 && p[0] < (int)args.size() && p[1] < (int)args.size()) {
        lib_mpi_buffer(args[p[0]], p[1] - p[0]);
      }
    }
  }
}

/* ---- altera-id-dependent-backward-branch ---- */

static a_boolean lib_is_id_call(an_expr_node_ptr e) {
  const LibCall c = lib_call_at(e);
  return c && (c.name == "get_local_id" || c.name == "get_compute_id");
}

/* A node below `root` that satisfies `pred`. */
static a_boolean lib_has_descendant(an_expr_node_ptr root,
                                    const std::function<a_boolean(an_expr_node_ptr)> &pred) {
  if (root == NULL) return FALSE;
  return lib_mentions(root, [&](an_expr_node_ptr n) { return (a_boolean)(n != root && pred(n)); });
}

static a_boolean lib_is_id_ref(an_expr_node_ptr e) {
  return e->kind == enk_variable && e->variant.variable.ptr != NULL &&
         lib_id_vars.count(e->variant.variable.ptr) != 0;
}

static void lib_id_init(a_variable_ptr v, a_dynamic_init_ptr di, a_constant_ptr) {
  if (v == NULL || di == NULL) return;
  an_expr_node_ptr root = NULL;
  a_boolean dep = FALSE;
  if (di->kind == dik_expression || di->kind == dik_class_result_via_ctor) {
    root = di->variant.expression;
    dep = lib_has_descendant(root, lib_is_id_call) || lib_mentions(root, lib_is_id_ref);
  }
  if (dep) lib_id_vars.insert(v);
}

static void lib_id_loop(a_statement_ptr s) {
  const char *kind = s->kind == stmk_while ? "while"
                     : s->kind == stmk_end_test_while ? "do"
                     : s->kind == stmk_for ? "for" : NULL;
  if (kind == NULL || s->expr == NULL) return;
  an_expr_node_ptr cond = s->expr;
  if (cond->kind == enk_object_lifetime) cond = cond->variant.object_lifetime.expr;
  if (cond == NULL) return;
  const std::string head = std::string("backward branch (") + kind + " loop) is ID-dependent due to ";
  const std::string tail = " and may cause performance degradation";
  a_variable_ptr v = NULL;
  lib_mentions(cond, [&](an_expr_node_ptr n) {
    if (v == NULL && lib_is_id_ref(n)) v = n->variant.variable.ptr;
    return (a_boolean)(v != NULL);
  });
  if (v != NULL) {
    const char *n = tidy_name(&v->source_corresp);
    lib_report(cond->expr_range.start, "altera-id-dependent-backward-branch",
               head + "variable reference to '" + (n ? n : "?") + "'" + tail);
  } else if (lib_has_descendant(cond, lib_is_id_call)) {
    lib_report(cond->expr_range.start, "altera-id-dependent-backward-branch",
               head + "ID function call" + tail);
  }
}

/* ---- hooks ---- */

/* `&L::f` and a function's address that was folded into a constant: no
   expression names the function. */
/* A member function that has no object: naming it is naming a function. */
static a_boolean lib_is_static_member(a_routine_ptr r) {
  const a_type_ptr t = skip_typerefs(r->type);
  return r->source_corresp.is_class_member && t->kind == tk_routine && t->variant.routine.extra_info != NULL &&
         t->variant.routine.extra_info->this_class == NULL;
}

static void lib_constant_reference(an_expr_node_ptr expr) {
  if (expr->kind != enk_constant || expr->compiler_generated || expr->expr_range.start.seq == 0) return;
  a_constant_ptr c = expr->variant.constant.ptr;
  if (c == NULL) return;
  a_routine_ptr r = NULL;
  if (c->kind == ck_address && c->variant.address.kind == abk_routine) r = c->variant.address.variant.routine;
  else if (c->kind == ck_ptr_to_member && c->variant.ptr_to_member.is_function_ptr) {
    r = c->variant.ptr_to_member.variant.routine;
  }
  if (r == NULL || r->compiler_generated || r->special_kind != sfk_none) return;
  const char *n = tidy_name(&r->source_corresp);
  a_boolean in_class = FALSE;
  if (n == NULL || lib_is_builtin(&r->source_corresp) ||
      lib_outer_namespace_is_libc(&r->source_corresp, &in_class) ||
      (in_class && c->kind != ck_ptr_to_member && !lib_is_static_member(r))) {
    return;
  }
  lib_report(expr->expr_range.start, "llvmlibc-callee-namespace",
             std::string("'") + lib_instance_name(r, n) +
                 "' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro",
             "constref");
}

/* `&run` and `p = T::run` name a static member function without calling it. */
static void lib_static_member_address(an_expr_node_ptr expr) {
  if (expr->kind != enk_operation || expr->compiler_generated) return;
  const an_expr_operator_kind op = expr->variant.operation.kind;
  an_expr_node_ptr o = expr->variant.operation.operands;
  if (op == eok_dot_static || op == eok_points_to_static) return; /* `obj.f` is a member access */
  if (op == eok_call || op == eok_dot_member_call || op == eok_points_to_member_call) {
    o = o == NULL ? NULL : o->next; /* the first operand is what is called */
  }
  for (; o != NULL; o = o->next) {
    if (o->kind != enk_routine || o->compiler_generated || o->expr_range.start.seq == 0) continue;
    a_routine_ptr r = o->variant.routine.ptr;
    if (r == NULL || r->compiler_generated || r->special_kind != sfk_none || !lib_is_static_member(r)) continue;
    a_boolean in_class = FALSE;
    const char *n = tidy_name(&r->source_corresp);
    if (n == NULL || lib_outer_namespace_is_libc(&r->source_corresp, &in_class)) continue;
    lib_report_callee(o->expr_range.start, lib_instance_name(r, n).c_str());
  }
}

static void lib_expr(an_expr_node_ptr expr) {
  lib_callee_namespace(expr);
  lib_static_member_address(expr);
  lib_constant_reference(expr);
  if (expr->kind == enk_temp_init) {
    lib_default_ctor(expr->variant.init.dynamic_init, expr->expr_range.start);
    return;
  }
  if (expr->kind == enk_new_delete && expr->variant.new_delete != NULL &&
      expr->variant.new_delete->is_new) {
    /* tier2 moves it past `new`. */
    a_dynamic_init_ptr d = expr->variant.new_delete->dynamic_init;
    lib_default_ctor(d, expr->expr_range.start);
    return;
  }
  if (expr->kind != enk_operation) return;
  lib_abseil_operation(expr);
  lib_string_find(expr);
  lib_class_assignment(expr);
  const an_expr_operator_kind op = expr->variant.operation.kind;
  an_expr_node_ptr ops = expr->variant.operation.operands;
  if (op == eok_assign && ops != NULL && ops->next != NULL) {
    an_expr_node_ptr v = lib_strip(ops);
    if (v != NULL && v->kind == enk_variable && lib_has_descendant(ops->next, lib_is_id_call)) {
      /* only member targets take the value from a call */
    }
    if (v != NULL && v->kind == enk_variable &&
        lib_has_descendant(expr, [&](an_expr_node_ptr n) {
          return (a_boolean)(n != ops && lib_is_id_ref(n));
        })) {
      lib_id_vars.insert(v->variant.variable.ptr);
    }
  }
  if ((op == eok_add_assign || op == eok_subtract_assign || op == eok_multiply_assign) &&
      ops != NULL && ops->next != NULL) {
    an_expr_node_ptr v = lib_strip(ops);
    if (v != NULL && v->kind == enk_variable && lib_mentions(ops->next, lib_is_id_ref)) {
      lib_id_vars.insert(v->variant.variable.ptr);
    }
  }

  const LibCall c = lib_call_at(expr);
  if (!c) return;
  lib_operator_namespace(expr, c);
  lib_lambda_pointer(expr, c);
  lib_static_member_namespace(expr, c);
  if (lib_has_default(c.args)) {
    lib_report(c.object != NULL ? c.fn->expr_range.start : expr->expr_range.start,
               "fuchsia-default-arguments-calls", lib_default_msg);
  }
  const int scale = lib_factory_scale(c);
  if (scale >= 0) lib_abseil_factory(expr, c, scale);
  if (c.name.compare(0, 6, "absl::") == 0 || (c.object != NULL && lib_is_duration(c.object->type))) {
    lib_upgrade_args(c);
  }
  if (c.name == "absl::StrSplit" && c.args != NULL && c.args->next != NULL) {
    an_expr_node_ptr d = lib_strip(c.args->next);
    if (d != NULL) {
      lib_report(d->expr_range.start, "abseil-faster-strsplit-delimiter",
                 "absl::StrSplit() called with a string literal consisting of a single character; consider using the character overload",
                 "onechar");
    }
  }
  if ((lib_is_strcat(c) || c.name == "absl::StrAppend") && !lib_skip.count(expr) &&
      lib_mark_nested(c)) {
    lib_report(expr->expr_range.start, "abseil-redundant-strcat-calls",
               "multiple calls to 'absl::StrCat' can be flattened into a single call");
  }
  lib_str_append(expr, c);
  lib_boost_to_string(expr, c);
  lib_mpi_call(c);
  if (c.name == "OSSpinlockLock" || c.name == "OSSpinlockUnlock" || c.name == "OSSpinlockTry") {
    lib_report(expr->expr_range.start, "darwin-avoid-spinlock",
               "use os_unfair_lock_lock() or dispatch queue APIs instead of the deprecated OSSpinLock");
  }
}

/* The functions a local's constant initializer names, which no expression
   holds: `void (*f)() = run;`.  tier2 moves each from the variable to the name. */
static void lib_constant_callees(a_variable_ptr v, a_constant_ptr c, int depth,
                                 std::map<std::string, int> *seen) {
  std::map<std::string, int> first;
  if (seen == NULL) seen = &first;
  if (c == NULL || depth > 8) return;
  a_routine_ptr r = NULL;
  if (c->kind == ck_aggregate) {
    for (a_constant_ptr e = c->variant.aggregate.first_constant; e != NULL; e = e->next) {
      lib_constant_callees(v, e, depth + 1, seen);
    }
  } else if (c->kind == ck_address && c->variant.address.kind == abk_routine) {
    r = c->variant.address.variant.routine;
  } else if (c->kind == ck_ptr_to_member && c->variant.ptr_to_member.is_function_ptr) {
    r = c->variant.ptr_to_member.variant.routine;
  }
  if (r == NULL || r->compiler_generated || r->special_kind != sfk_none) return;
  const char *n = tidy_name(&r->source_corresp);
  a_boolean in_class = FALSE;
  if (n == NULL || lib_is_builtin(&r->source_corresp) || lib_outer_namespace_is_libc(&r->source_corresp, &in_class) ||
      (in_class && c->kind != ck_ptr_to_member && !lib_is_static_member(r))) {
    return;
  }
  /* One column apart, so that two mentions of a name are two diagnostics. */
  const int nth = (*seen)[n]++;
  a_source_position at = v->source_corresp.decl_position;
  at.column += nth;
  lib_report(at, "llvmlibc-callee-namespace",
             std::string("'") + n +
                 "' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro",
             "funcref " + std::to_string(nth));
}

static void lib_statement(a_statement_ptr s) {
  if (s->kind == stmk_decl) {
    for (an_il_entity_list_entry_ptr en = s->variant.decl.entities; en != NULL; en = en->next) {
      if (en->entity.kind != iek_variable || en->entity.ptr == NULL) continue;
      a_variable_ptr v = (a_variable_ptr)en->entity.ptr;
      if (v->init_kind == initk_static) lib_constant_callees(v, v->initializer.constant, 0, NULL);
    }
  }
  if (s->kind == stmk_range_based_for && !s->compiler_generated) lib_range_for_namespace(s);
  if (s->kind == stmk_return && s->expr == NULL && !s->compiler_generated) {
    /* `return x;` converting through a constructor; tier2 moves it past `return`. */
    a_dynamic_init_ptr r = s->variant.return_dynamic_init;
    if (r != NULL && r->kind == dik_constructor) {
      lib_default_ctor(r, s->position);
    }
  }
  if (s->kind == stmk_init && s->variant.dynamic_init != NULL) {
    a_dynamic_init_ptr di = s->variant.dynamic_init;
    lib_id_init(di->variable, di, NULL);
    if (di->variable != NULL && (di->kind == dik_constant || di->kind == dik_nonconstant_aggregate)) {
      lib_constant_callees(di->variable, di->variant.constant.ptr, 0, NULL);
    }
    if (di->variable != NULL && !di->variable->compiler_generated) {
      lib_default_ctor(di, di->variable->source_corresp.decl_position);
    }
  }
  lib_id_loop(s);
  if (s->kind == stmk_block && !s->compiler_generated) {
    static const char *const must[] = {"ERR_PTR",        "PTR_ERR",         "IS_ERR",
                                       "IS_ERR_OR_NULL", "ERR_CAST",        "PTR_ERR_OR_ZERO"};
    a_statement_ptr prev = NULL;
    for (a_statement_ptr k = s->variant.block.statements; k != NULL; prev = k, k = k->next) {
      /* After a label, the call is the label's statement, not the block's. */
      if (prev != NULL && (prev->kind == stmk_switch_case || prev->kind == stmk_label)) continue;
      if (k->kind != stmk_expr || k->expr == NULL || k->compiler_generated) continue;
      an_expr_node_ptr e = k->expr;
      if (e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;
      const LibCall c = lib_call_at(e);
      if (!c) continue;
      for (const char *m : must) {
        if (c.name == m) {
          lib_report(c.node->expr_range.start, "linuxkernel-must-check-errs",
                     "result from function '" + c.name + "' is unused");
        }
      }
    }
  }
}

static void lib_instantiation(a_routine_ptr r);

/* What a class has that no call in the file names: the virtual functions and
   constructors of a template's instantiation, and the instantiations of a
   generic lambda that a library header calls. */
static void lib_class_instantiations(a_type_ptr t) {
  if (t == NULL || (t->kind != tk_class && t->kind != tk_struct)) return;
  const a_boolean lambda = tidy_is_lambda_class(t);
  if (!lambda && (!t->variant.class_struct_union.is_template_class ||
                  t->variant.class_struct_union.is_prototype_instantiation)) return;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  if (supp == NULL || supp->assoc_scope == NULL) return;
  if (lambda) tidy_check_lambda_swappable(t, FALSE);
  for (a_routine_ptr r = supp->assoc_scope->routines; r != NULL; r = r->next) {
    lib_instantiation(r);
  }
}

/* The calls of a default member initializer, which no walked body holds where
   the constructors are implicit. */
static void lib_expr(an_expr_node_ptr expr);
static void lib_field_callees(a_type_ptr t) {
  if (t == NULL || (t->kind != tk_class && t->kind != tk_struct && t->kind != tk_union)) return;
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    a_line_number line = 0;
    if (!f->has_initializer || f->initializer == NULL || !tidy_in_primary(&f->source_corresp.decl_position, &line)) continue;
    const a_dynamic_init_ptr di = f->initializer;
    an_expr_node_ptr e = di->kind == dik_expression || di->kind == dik_call_returning_class_via_cctor
                             ? di->variant.expression
                             : di->kind == dik_constructor ? di->variant.constructor.args : NULL;
    for (; e != NULL; e = di->kind == dik_constructor ? e->next : NULL) {
      lib_mentions(e, [](an_expr_node_ptr n) {
        lib_expr(n);
        return (a_boolean)FALSE;
      });
    }
  }
}

static void lib_scope(a_scope_ptr scope) {
  if (scope == NULL || (scope->kind != sck_file && scope->kind != sck_namespace)) return;
  for (a_variable_ptr v = scope->variables; v != NULL; v = v->next) {
    if (v->compiler_generated) continue;
    if (v->init_kind == initk_dynamic) {
      lib_default_ctor(v->initializer.dynamic, v->source_corresp.decl_position);
    }
    if (v->init_kind == initk_static) lib_constant_callees(v, v->initializer.constant, 0, NULL);
  }
  if (scope->kind != sck_file) return;
  g_lib_linkage_blocks.clear();
  for (a_source_sequence_entry_ptr e = scope->source_sequence_list; e != NULL; e = e->next) {
    if (e->entity.kind == iek_linkage_spec_block) {
      g_lib_linkage_blocks.push_back((const a_linkage_spec_block *)e->entity.ptr);
    }
  }
  /* A declaration with C linkage has its `extern "C"` here; a definition of
     what a header declared so does not. */
  for (a_variable_ptr v = scope->variables; v != NULL; v = v->next) {
    if (!v->compiler_generated && (v->source_corresp.name_linkage != nlk_external || v->storage_class != sc_extern)) {
      lib_outside(&v->source_corresp);
    }
  }
  for (a_routine_ptr r = scope->routines; r != NULL; r = r->next) {
    if (r->compiler_generated) continue;
    if (r->source_corresp.name_linkage == nlk_external &&
        (!r->defined || r->definition_C_name_linkage_specified)) continue;
    lib_outside(&r->source_corresp);
  }
  for (a_type_ptr t = scope->types; t != NULL; t = t->next) {
    /* The stand-ins an instantiation makes for `T::name` are not declarations of this file. */
    if (t->kind == tk_template_param) continue;
    if ((t->kind == tk_class || t->kind == tk_struct) && t->variant.class_struct_union.proxy_class &&
        !t->variant.class_struct_union.is_template_class) {
      /* A named parameter's, as in `E::eval`; an `auto` parameter's is one clang has too. */
      const char *name = tidy_name(&t->source_corresp);
      if (name != NULL && name[0] != '<' && strstr(name, "auto") == NULL) continue;
    }
    lib_outside(&t->source_corresp);
  }
  for (a_namespace_ptr n = scope->namespaces; n != NULL; n = n->next) {
    /* Namespaces themselves are seen by the token pass, at each opening. */
    if (n->is_namespace_alias) lib_outside(&n->source_corresp);
  }
  for (a_using_decl_ptr u = scope->using_declarations; u != NULL; u = u->next) {
    a_line_number line = 0;
    if (u->is_class_member || !tidy_in_primary(&u->position, &line)) continue;
    lib_report(u->position, "llvmlibc-implementation-in-namespace",
               "declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace", "outside");
  }
}

/* The calls a template's instantiation resolves are seen nowhere else: clang's
   matchers visit instantiations too.  Each body written in this file is walked
   once, for this family's expression checks. */
static void lib_instantiation(a_routine_ptr r) {
  static std::unordered_set<a_routine_ptr> done;
  if (r == NULL || !r->is_template_function || r->is_specialized || r->is_prototype_instantiation) return;
  a_line_number line = 0;
  if (!tidy_in_primary(&r->source_corresp.decl_position, &line) || !done.insert(r).second) return;
  a_scope_ptr scope = r->function_def_number == NULL_function_def_number ? NULL : scope_for_routine_or_null(r);
  if (scope != NULL && scope->assoc_block != NULL) {
    const a_routine_ptr cur = g_curr_routine, outer = lib_instance_routine;
    g_curr_routine = lib_instance_routine = r;
    const a_type_ptr outer_owner = g_curr_owner_class;
    g_curr_owner_class = r->source_corresp.is_class_member ? (a_type_ptr)parent_class_of(r) : NULL;
    ++g_in_instance;
    tidy_check_stmt(scope->assoc_block);
    /* Lambdas, constructor initializers and folded calls, for this family. */
    tidymod::Visit v;
    v.expr = [](an_expr_node_ptr e) {
      if (lib_instance_skip.count(e)) return;
      lib_expr(e);
      if (e->kind == enk_operation) core_check_call(e);
      /* A folded constexpr call, which the traversal does not enter. */
      if (e->kind == enk_constant && e->variant.constant.ptr != NULL && e->variant.constant.ptr->expr != NULL &&
          e->variant.constant.ptr->expr->kind != enk_constant) {
        lib_mentions(e->variant.constant.ptr->expr, [](an_expr_node_ptr n) {
          lib_expr(n);
          return (a_boolean)FALSE;
        });
      }
    };
    v.stmt = [](a_statement_ptr s) {
      lib_statement(s);
      a_range_based_for_loop_ptr x = s->kind == stmk_range_based_for ? s->variant.range_based_for_loop.extra_info : NULL;
      if (x == NULL) return;
      for (an_expr_node_ptr part : {x->ne_call_expr, x->incr_call_expr}) {
        lib_mentions(part, [](an_expr_node_ptr n) {
          lib_instance_skip.insert(n);
          return (a_boolean)FALSE;
        });
      }
    };
    tidymod::walk_body(r, v);
    --g_in_instance;
    g_curr_routine = cur;
    g_curr_owner_class = outer_owner;
    lib_instance_routine = outer;
  }
}

static void lib_routine(a_routine_ptr r, a_type_ptr owner) {
  (void)owner;
  lib_instantiation(r);
  if (r->compiler_generated || r->is_deleted) return;
  if (!r->is_inline && !r->is_constexpr && !r->is_declared_constexpr) return;
  a_line_number line = 0;
  if (!tidy_in_primary(&r->source_corresp.decl_position, &line)) return;
  const char *n = tidy_name(&r->source_corresp);
  if (n == NULL) return;
  std::string name = n;
  if (r->special_kind == sfk_constructor || r->special_kind == sfk_destructor) {
    a_type_ptr c = parent_class_of(r);
    const char *cn = c ? tidy_name(&c->source_corresp) : NULL;
    if (cn == NULL) return;
    name = (r->special_kind == sfk_destructor ? "~" : "") + std::string(cn);
  }
  lib_report(r->source_corresp.decl_position, "llvmlibc-inline-function-decl",
             "'" + name +
                 "' must be tagged with the LIBC_INLINE macro; the macro should be placed at the beginning of the declaration",
             "inline");
}

static void lib_type(a_type_ptr t) {
  if (t->kind != tk_struct || t->incomplete || t->alignment == 0) return;
  if (t->variant.class_struct_union.is_prototype_instantiation || t->variant.class_struct_union.is_nonreal_class) {
    return; /* a template: only what it is instantiated with has a layout */
  }
  a_line_number line = 0;
  if (!tidy_in_primary(&t->source_corresp.decl_position, &line)) return;
  unsigned long bits = 0;
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    /* A bit-field counts as its whole type, as in clang-tidy. */
    if (f->type != NULL) bits += (unsigned long)skip_typerefs(f->type)->size * 8;
  }
  /* A class of bases and vptr alone still needs one byte. */
  const unsigned long need = bits == 0 ? 1 : (bits + 7) / 8, size = (unsigned long)t->size,
                      align = (unsigned long)t->alignment;
  const unsigned long most = (unsigned long)edg_tidy_option_int("altera-struct-pack-align", "MaxConfiguredAlignment", 128);
  unsigned long best = most;
  if (need <= most) {
    for (best = 1; best < need;) best *= 2;
  }
  const char *tn = tidy_name(&t->source_corresp);
  std::string name = tn != NULL ? tn : "(anonymous)";
  if (t->variant.class_struct_union.is_template_class) name = tidy_type_str(t, FALSE, NULL);
  if (need < size && size != best) {
    lib_report(t->source_corresp.decl_position, "altera-struct-pack-align",
               "accessing fields in struct '" + name + "' is inefficient due to padding; only needs " +
                   std::to_string(need) + " bytes but is using " + std::to_string(size) + " bytes",
               "struct");
  }
  if (best != align) {
    lib_report(t->source_corresp.decl_position, "altera-struct-pack-align",
               "accessing fields in struct '" + name +
                   "' is inefficient due to poor alignment; currently aligned to " + std::to_string(align) +
                   " bytes, but recommended alignment is " + std::to_string(best) + " bytes",
               "struct");
  }
}

/* A member initializer is reported at the member. */
static void lib_default_members(a_routine_ptr r) {
  if (r->compiler_generated || r->is_defaulted || r->is_deleted || !r->defined ||
      r->function_def_number == NULL_function_def_number) {
    return;
  }
  a_scope_ptr fscope = scope_for_routine_or_null(r);
  if (fscope == NULL) return;
  for (a_constructor_init_ptr ci = fscope->variant.routine.constructor_inits; ci != NULL; ci = ci->next) {
    if (ci->compiler_generated || ci->use_field_initializer || ci->initializer == NULL) continue;
    lib_default_ctor(ci->initializer, ci->ctor_init_range.start);
  }
}

/* The class as a name in the source would have it, for misc-include-cleaner. */
static std::string lib_used_class(a_type_ptr t) {
  if (t == NULL) return "";
  t = skip_typerefs(t);
  if (t->kind != tk_class && t->kind != tk_struct && t->kind != tk_union) return "";
  if (tidy_name(&t->source_corresp) == NULL) return "";
  const std::string name = lib_qname(&t->source_corresp);
  a_class_type_supplement_ptr supp = class_type_supp(t);
  if (name.compare(0, 5, "std::") != 0 || supp == NULL || supp->template_arg_list == NULL) return name;
  /* A member of another library template hides nothing; the strings, which
     are written through their typedefs, do. */
  a_template_arg_ptr a = supp->template_arg_list;
  if (a->kind != tak_type || a->variant.type == NULL) return "";
  a_type_ptr c = skip_typerefs(a->variant.type);
  if (c->kind != tk_integer || c->variant.integer.int_kind != ik_char) return "";
  const std::string plain = name.substr(name.rfind(':') + 1);
  return plain == "basic_string" ? "std::string" : plain == "basic_string_view" ? "std::string_view" : "";
}

/* clang's include cleaner counts a member access as a use of the class that
   it reports only once: what is written later is not reported. */
static void lib_member_use(an_expr_node_ptr e) {
  if (g_target != NULL || g_in_instance > 0 || e->kind != enk_operation || e->compiler_generated) return;
  const an_expr_operator_kind op = e->variant.operation.kind;
  an_expr_node_ptr o = e->variant.operation.operands;
  if (o == NULL) return;
  a_source_correspondence *member = NULL;
  an_expr_node_ptr object = NULL;
  if ((op == eok_dot_field || op == eok_points_to_field) && o->next != NULL && o->next->kind == enk_field) {
    member = &o->next->variant.field.ptr->source_corresp;
    object = o;
  } else if (o->kind == enk_routine && o->variant.routine.ptr != NULL && o->next != NULL) {
    a_routine_ptr r = o->variant.routine.ptr;
    if (r->compiler_generated || r->special_kind == sfk_constructor || r->special_kind == sfk_destructor ||
        (op != eok_dot_member_call && op != eok_points_to_member_call && r->special_kind != sfk_operator)) return;
    member = &r->source_corresp;
    object = o->next;
  }
  if (member == NULL || !member->is_class_member || object->type == NULL) return;
  a_line_number line = 0;
  /* Clang visits the access before what it is of: where the expression starts. */
  a_source_position at = e->expr_range.start.seq != 0 ? e->expr_range.start : e->position;
  if (at.seq == 0 || !tidy_in_primary(&at, &line)) return;
  a_type_ptr t = skip_typerefs(object->type);
  if (t->kind == tk_pointer) t = skip_typerefs(t->variant.pointer.type);
  const std::string names[] = {lib_used_class(t), lib_used_class((a_type_ptr)member->parent_scope->variant.assoc_type)};
  for (const std::string &n : names) {
    static std::unordered_set<std::string> noted;
    if (n.empty()) continue;
    const std::string key = n + "@" + std::to_string((long long)line);
    if (!noted.insert(key).second) continue;
    const std::string msg = "use " + n;
    push_sem_diag(EDG_SEM_PLAIN, "misc-include-cleaner", (uint32_t)line, (uint32_t)at.column, msg.c_str(), NULL);
  }
}

/* A local static's constant initializer is kept on the function's or block's
   scope, not on the variable. */
static void lib_local_statics(a_scope_ptr scope) {
  if (scope == NULL) return;
  for (a_local_static_variable_init_ptr i = scope->local_static_variable_inits; i != NULL; i = i->next) {
    if (i->init_kind == initk_static && i->variable != NULL && !i->variable->compiler_generated) {
      lib_constant_callees(i->variable, i->initializer.constant, 0, NULL);
    }
  }
  for (a_scope_ptr s = scope->scopes; s != NULL; s = s->next) {
    if (s->kind == sck_block) lib_local_statics(s);
  }
}

/* A default member initializer calls its constructor whether or not one is
   ever run; `s = ""` is reported at the `""`, the braced forms where they start. */
static void lib_field_initializers(a_type_ptr t) {
  t = t != NULL ? skip_typerefs(t) : NULL;
  if (t == NULL || !tidy_is_class(t)) return;
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    a_dynamic_init_ptr d = f->has_initializer ? f->initializer : NULL;
    if (d == NULL || d->kind != dik_constructor || !lib_has_default(d->variant.constructor.args)) continue;
    a_source_position pos = f->initializer_range.start;
    a_line_number line = 0;
    if (pos.seq == 0 || !tidy_in_primary(&pos, &line) || line <= 0 || (size_t)line > g_line_starts.size()) continue;
    size_t at = g_line_starts[line - 1] + g_columns.byte_col((uint32_t)line, (uint32_t)pos.column) - 1;
    if (at < g_text.size() && g_text[at] == '=') {
      size_t next = g_text.find_first_not_of(" \t", at + 1);
      if (next != std::string::npos && g_text[next] != '{') pos.column += (a_column_number)(next - at);
    }
    lib_default_ctor(d, pos);
  }
}

static RegisterSem lib_reg([] {
  SemExtension e;
  e.expr = [](an_expr_node_ptr x) {
    lib_member_use(x);
    lib_expr(x);
  };
  e.statement = lib_statement;
  e.routine = [](a_routine_ptr r, a_type_ptr owner) {
    lib_routine(r, owner);
    lib_default_members(r);
    if (!r->compiler_generated && r->defined && r->function_def_number != NULL_function_def_number) {
      lib_local_statics(scope_for_routine_or_null(r));
    }
  };
  e.type = [](a_type_ptr t) {
    lib_field_callees(t);
    lib_class_instantiations(t);
    lib_type(t);
    lib_field_initializers(t);
  };
  e.scope = lib_scope;
  e.ctor = lib_default_element;
  return e;
}());
