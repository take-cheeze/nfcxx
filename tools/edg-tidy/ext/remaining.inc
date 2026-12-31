/* remaining: semantic facts for the last group of checks, included into
   edg_tidy_bridge.cc.  The naming logic is in ext/remaining.cc: for
   readability-identifier-naming the front end only says what each
   declaration is (see the post filter there). */

#include <algorithm>
#include <map>
#include <string>
#include <vector>

/* ---- readability-identifier-naming ---- */

static std::unordered_set<const void *> rem_named; /* entities already seen */
static bool rem_naming = false;
static void rem_routine(a_routine_ptr r, a_source_position *pos, bool definition);

/* clang-tidy says nothing until some kind has a style. */
static bool rem_configured() {
  static const char *const kinds[] = {
      "Namespace", "InlineNamespace", "EnumConstant", "ScopedEnumConstant", "ConstexprVariable",
      "ConstantMember", "PrivateMember", "ProtectedMember", "PublicMember", "Member", "ClassConstant",
      "ClassMember", "GlobalConstant", "GlobalConstantPointer", "GlobalPointer", "GlobalVariable",
      "LocalConstant", "LocalConstantPointer", "LocalPointer", "LocalVariable", "StaticConstant",
      "StaticVariable", "Constant", "Variable", "ConstantParameter", "ParameterPack", "Parameter",
      "PointerParameter", "ConstantPointerParameter", "AbstractClass", "Struct", "Class", "Union", "Enum",
      "ScopedEnum", "GlobalFunction", "ConstexprFunction", "ClassMethod", "ConstexprMethod",
      "VirtualMethod", "PrivateMethod", "ProtectedMethod", "PublicMethod", "Method", "Function",
      "TypeTemplateParameter", "ValueTemplateParameter", "TemplateTemplateParameter", "TemplateParameter",
      "TypeAlias", "Typedef", "Concept"};
  static const char *const parts[] = {"Case", "Prefix", "Suffix"};
  for (const char *k : kinds) {
    for (const char *p : parts) {
      if (edg_tidy_option("readability-identifier-naming", (std::string(k) + p).c_str()) != NULL) return true;
    }
  }
  return false;
}

/* ---- misc-confusable-identifiers ---- */

struct RemName {
  std::string name;
  a_source_position pos;
  std::vector<const void *> context;
};
static std::vector<const void *> rem_context;
static std::vector<RemName> rem_names;

/* One declaration: "kind|flags|name" at the name's position. */
/* EDG keeps other letters as universal character names: back to UTF-8. */
static std::string rem_utf8(const char *n) {
  std::string out;
  for (const char *p = n; *p != '\0'; ++p) {
    if (p[0] != '\\' || (p[1] != 'u' && p[1] != 'U')) {
      out += *p;
      continue;
    }
    const int digits = p[1] == 'u' ? 4 : 8;
    char hex[9] = {0};
    strncpy(hex, p + 2, digits);
    const unsigned long c = strtoul(hex, NULL, 16);
    if (c < 0x80) {
      out += (char)c;
    } else {
      const int len = c >= 0x10000 ? 4 : c >= 0x800 ? 3 : 2;
      out += (char)(((0xF0 << (4 - len)) & 0xFF) | (c >> (6 * (len - 1))));
      for (int k = len - 2; k >= 0; --k) out += (char)(0x80 | ((c >> (6 * k)) & 0x3F));
    }
    p += 1 + digits;
  }
  return out;
}

/* The namespaces and classes around `sc`, outermost first. */
static std::vector<const void *> rem_chain(a_source_correspondence *sc) {
  std::vector<const void *> out;
  for (a_scope_ptr s = sc->parent_scope; s != NULL;) {
    out.insert(out.begin(), s);
    if (s->kind == sck_namespace && s->variant.assoc_namespace != NULL) {
      s = s->variant.assoc_namespace->source_corresp.parent_scope;
    } else if (s->kind == sck_class_struct_union && s->variant.assoc_type != NULL) {
      s = s->variant.assoc_type->source_corresp.parent_scope;
    } else {
      break;
    }
  }
  return out;
}

static void rem_decl(a_source_position *pos, char kind, const std::string &flags, a_source_correspondence *sc) {
  const char *raw = sc != NULL ? tidy_name(sc) : "?";
  if (raw == NULL || *raw == '\0') return;
  const std::string name = rem_utf8(raw);
  if (kind != 'p' && kind != 'I' && pos->seq != 0) {
    /* Locals and parameters are placed by the walk, the rest by their scopes. */
    const bool local = sc->is_local_to_function || kind == 'P' || kind == 'Y' || kind == 'W' || kind == 'Z' ||
                       sc->parent_scope == NULL;
    rem_names.push_back({name, *pos, local ? rem_context : rem_chain(sc)});
  }
  a_source_position p = *pos;
  a_line_number line = 0;
  if (!rem_naming || !tidy_in_primary(&p, &line)) return;
  /* Not tidy_report: rem_named already says each thing once, and its search
     would be quadratic over the declarations of a file. */
  const std::string e = std::string(1, kind) + "|" + flags + "|" + name;
  push_sem_diag(EDG_SEM_PLAIN, "readability-identifier-naming", (uint32_t)line, (uint32_t)p.column,
                e.c_str(), e.c_str());
}

static bool rem_pointer(a_type_ptr t) {
  t = t != NULL ? skip_typerefs(t) : NULL;
  return t != NULL && t->kind == tk_pointer && !t->variant.pointer.is_reference &&
         !t->variant.pointer.is_rvalue_reference;
}

static bool rem_const(a_type_ptr t) {
  if (t == NULL) return false;
  a_type_ptr s = skip_typerefs(t);
  if (s->kind == tk_array) return rem_const(s->variant.array.element_type);
  return (f_get_type_qualifiers(t, TRUE) & TQ_CONST) != 0;
}

static char rem_access(a_source_correspondence *sc) {
  return sc->access == as_private ? 'R' : sc->access == as_protected ? 'T' : 'U';
}

static void rem_variable(a_variable_ptr v, a_source_position *pos, bool pack = false) {
  if (v->compiler_generated || v->is_this_parameter || v->is_struct_binding_container || v->is_anonymous_parent_object || v->is_specialized) return;
  a_source_correspondence *sc = &v->source_corresp;
  std::string f;
  if (v->is_constexpr) f += 'x';
  if (rem_const(v->type)) f += 'c';
  if (rem_pointer(v->type)) f += 'p';
  if (pack) f += 'k';
  if (v->is_parameter) {
    rem_decl(pos, 'P', f, sc);
    return;
  }
  if (sc->is_class_member) f += 'm';
  else if (!sc->is_local_to_function) f += 'g';
  else {
    f += 'l';
    if (v->storage_class == sc_static) f += 's';
  }
  rem_decl(pos, 'V', f, sc);
}

/* Does a base of `cls`, however far, declare a function named `name`? */
static bool rem_in_base(a_type_ptr cls, const char *name) {
  a_class_type_supplement_ptr supp = cls != NULL ? class_type_supp(skip_typerefs(cls)) : NULL;
  for (a_base_class_ptr bc = supp ? supp->base_classes : NULL; bc != NULL; bc = bc->next) {
    a_type_ptr b = skip_typerefs(bc->type);
    if (b->kind != tk_class && b->kind != tk_struct) continue;
    a_class_type_supplement_ptr bs = class_type_supp(b);
    a_scope_ptr s = bs ? bs->assoc_scope : NULL;
    for (a_routine_ptr r = s ? s->routines : NULL; r != NULL; r = r->next) {
      const char *n = tidy_name(&r->source_corresp);
      if (n != NULL && strcmp(n, name) == 0) return true;
    }
    if (rem_in_base(b, name)) return true;
  }
  return false;
}

/* What the function is, or "" when clang-tidy never names it. */
static std::string rem_function_flags(a_routine_ptr r, char *kind) {
  a_source_correspondence *sc = &r->source_corresp;
  const char *name = tidy_name(sc);
  if (name == NULL || r->special_kind != sfk_none || r->compiler_generated) return "";
  std::string f = "-";
  if (r->is_declared_constexpr) f += 'x';
  if (sc->is_class_member) {
    *kind = 'M';
    a_type_ptr owner = parent_class_of(r);
    if (r->is_defaulted || r->is_deleted || r->overrides_base_member || r->override ||
        rem_in_base(owner, name)) return "";
    if (tidy_is_static_member(r)) f += 's';
    if (r->is_virtual) f += 'v';
    f += rem_access(sc);
  } else {
    *kind = 'F';
    if (strcmp(name, "main") == 0 && sc->parent_scope != NULL && sc->parent_scope->kind == sck_file) return "";
    bool local = r->storage_class == sc_static;
    for (a_scope_ptr s = sc->parent_scope; s != NULL && s->kind == sck_namespace;) {
      a_namespace_ptr ns = s->variant.assoc_namespace;
      if (ns == NULL) break;
      if (tidy_name(&ns->source_corresp) == NULL) local = true;
      s = ns->source_corresp.parent_scope;
    }
    if (!local) f += 'g';
  }
  return f;
}

static void rem_sequence(a_source_sequence_entry_ptr e);
static void rem_scope(a_scope_ptr scope);
static void rem_type(a_type_ptr t, a_source_position *pos);

static void rem_routine(a_routine_ptr r, a_source_position *pos, bool definition) {
  if (r == NULL || r->compiler_generated) return;
  if (r->is_template_function && !r->is_prototype_instantiation && !r->is_specialized) return;
  if (rem_named.insert(r).second) {
    char kind = 'F';
    const std::string f = rem_function_flags(r, &kind);
    if (!f.empty() && !r->is_specialized) rem_decl(pos, kind, f, &r->source_corresp);
  }
  a_scope_ptr body = definition && r->function_def_number != NULL_function_def_number
                         ? scope_for_routine_or_null(r)
                         : NULL;
  if (body != NULL) {
    if (!rem_named.insert(body).second) return;
    a_type_ptr ft = r->type != NULL ? skip_typerefs(r->type) : NULL;
    a_param_type_ptr pt = ft != NULL && ft->kind == tk_routine
                              ? ft->variant.routine.extra_info->param_type_list
                              : NULL;
    const bool is_main = !r->source_corresp.is_class_member && tidy_name(&r->source_corresp) != NULL &&
                         strcmp(tidy_name(&r->source_corresp), "main") == 0;
    const std::vector<const void *> outer = rem_context;
    rem_context = rem_chain(&r->source_corresp);
    rem_context.push_back(body);
    for (a_variable_ptr p = body->variant.routine.parameters; p != NULL && !is_main; p = p->next) {
      if (rem_named.insert(p).second) {
        rem_variable(p, &p->source_corresp.decl_position, pt != NULL && pt->is_parameter_pack);
      }
      if (pt != NULL) pt = pt->next;
    }
    rem_context.pop_back();
    rem_scope(body);
    rem_context = outer;
    return;
  }
  /* A prototype's parameter names are only in the text. */
  a_type_ptr t = r->type != NULL ? skip_typerefs(r->type) : NULL;
  if (t == NULL || t->kind != tk_routine) return;
  int i = 0;
  for (a_param_type_ptr p = t->variant.routine.extra_info->param_type_list; p != NULL; p = p->next, ++i) {
    std::string f = std::to_string(i) + "#";
    if (rem_const(p->type) || (p->qualifiers & TQ_CONST) != 0) f += 'c';
    if (rem_pointer(p->type)) f += 'p';
    if (p->is_parameter_pack) f += 'k';
    rem_decl(pos, 'p', f, NULL);
  }
}

static void rem_type(a_type_ptr t, a_source_position *pos) {
  if (t == NULL) return;
  const char *name = tidy_name(&t->source_corresp);
  if (t->kind == tk_typeref) {
    if (t->variant.typeref.kind == trk_is_alias || t->variant.typeref.kind == trk_is_template_alias) {
      if (rem_named.insert(t).second) rem_decl(pos, 'A', "", &t->source_corresp);
    } else if (t->variant.typeref.kind == trk_none && name != NULL) {
      if (rem_named.insert(t).second) rem_decl(pos, 'T', "", &t->source_corresp);
    }
    return;
  }
  if (t->kind == tk_integer && t->variant.integer.enum_type) {
    if (!rem_named.insert(t).second) return;
    const bool scoped = t->variant.integer.is_scoped_enum;
    rem_decl(pos, 'E', scoped ? "d" : "", &t->source_corresp);
    for (a_constant_ptr c = tidy_enum_constants(t); c != NULL; c = c->next) {
      if (rem_named.insert(c).second) {
        rem_decl(&c->source_corresp.decl_position, 'C', scoped ? "d" : "", &c->source_corresp);
      }
    }
    return;
  }
  if (t->kind != tk_class && t->kind != tk_struct && t->kind != tk_union) return;
  if (t->kind != tk_union && tidy_is_lambda_class(t)) {
    /* A lambda's captures, parameters and locals. */
    for (a_field_ptr fd = t->variant.class_struct_union.field_list; fd != NULL; fd = fd->next) {
      /* ext/remaining.cc keeps those written as init-captures. */
      rem_decl(&fd->source_corresp.decl_position, 'I', rem_pointer(fd->type) ? "lp" : "l",
               &fd->source_corresp);
    }
    a_class_type_supplement_ptr ls = class_type_supp(t);
    a_scope_ptr body = ls != NULL ? ls->assoc_scope : NULL;
    for (a_routine_ptr r = body ? body->routines : NULL; r != NULL; r = r->next) {
      if (!r->compiler_generated) rem_routine(r, &r->source_corresp.decl_position, true);
    }
    return;
  }
  if (t->variant.class_struct_union.is_template_class &&
      !t->variant.class_struct_union.is_prototype_instantiation &&
      !t->variant.class_struct_union.is_specialized) {
    return;
  }
  if (rem_named.insert(t).second && !t->variant.class_struct_union.is_specialized) {
    std::string f = t->kind == tk_struct ? "S" : t->kind == tk_union ? "N" : "K";
    if (t->kind != tk_union && t->variant.class_struct_union.abstract) f += 'a';
    /* A class never defined is not named, as in clang-tidy. */
    a_class_type_supplement_ptr ds = class_type_supp(t);
    if (ds != NULL && ds->assoc_scope != NULL && !t->variant.class_struct_union.originally_unnamed) rem_decl(pos, 'R', f, &t->source_corresp);
  }
  a_class_type_supplement_ptr supp = class_type_supp(t);
  a_scope_ptr inner = supp != NULL ? supp->assoc_scope : NULL;
  if (inner != NULL && !rem_named.insert(inner).second) return;
  for (a_field_ptr fd = t->variant.class_struct_union.field_list; fd != NULL; fd = fd->next) {
    if (fd->is_anonymous_parent_object || !rem_named.insert(fd).second) continue;
    std::string f;
    if (rem_const(fd->type)) f += 'c';
    f += rem_access(&fd->source_corresp);
    rem_decl(&fd->source_corresp.decl_position, 'D', f, &fd->source_corresp);
  }
  if (inner != NULL) rem_scope(inner);
}

static void rem_template(a_template_ptr tp) {
  if (tp == NULL || !rem_named.insert(tp).second) return;
  a_template_decl_ptr td = tp->template_decl;
  const std::vector<const void *> outer = rem_context;
  rem_context = rem_chain(&tp->source_corresp);
  rem_context.push_back(tp);
  for (a_template_parameter_ptr p = td != NULL ? td->param_list : NULL; p != NULL; p = p->next) {
    if (p->is_abbreviated) continue;
    const char k = p->kind == tpk_type ? 'Y' : p->kind == tpk_nontype ? 'W' : 'Z';
    a_source_correspondence *sc = &p->source_corresp;
    if (p->kind != tpk_error && rem_named.insert(p).second) rem_decl(&sc->decl_position, k, "", sc);
  }
  switch (tp->kind) {
    case templk_function:
    case templk_member_function: {
      a_routine_ptr r = tp->prototype_instantiation.routine;
      if (r != NULL) {
        rem_routine(r, &r->source_corresp.decl_position, true);
        /* A template declared in its class and defined outside has a second
           position, which clang-tidy names too. */
        a_source_position *at = &tp->source_corresp.decl_position;
        if (at->seq != 0 && (at->seq != r->source_corresp.decl_position.seq ||
                             at->column != r->source_corresp.decl_position.column)) {
          char kind = 'F';
          const std::string f = rem_function_flags(r, &kind);
          if (!f.empty() && !r->is_specialized) rem_decl(at, kind, f, &r->source_corresp);
        }
      }
      break;
    }
    case templk_class:
    case templk_member_class:
    case templk_member_enum: {
      a_type_ptr t = tp->prototype_instantiation.type;
      if (t != NULL) rem_type(t, &t->source_corresp.decl_position);
      break;
    }
    case templk_variable:
    case templk_static_data_member: {
      a_variable_ptr v = tp->prototype_instantiation.variable;
      if (v != NULL && rem_named.insert(v).second) rem_variable(v, &v->source_corresp.decl_position);
      break;
    }
    case templk_concept:
      rem_context = outer;
      rem_decl(&tp->source_corresp.decl_position, 'O', "", &tp->source_corresp);
      return;
    default:
      break;
  }
  rem_context = outer;
}

static void rem_entry(a_tagged_pointer ent, a_source_position *secondary) {
  if (ent.ptr == NULL) return;
  switch (ent.kind) {
    case iek_routine: {
      a_routine_ptr r = (a_routine_ptr)ent.ptr;
      a_source_position *pos = secondary != NULL ? secondary : &r->source_corresp.decl_position;
      const bool definition = secondary == NULL && r->defined;
      rem_routine(r, pos, definition);
      break;
    }
    case iek_variable: {
      a_variable_ptr v = (a_variable_ptr)ent.ptr;
      a_source_position *pos = secondary != NULL ? secondary : &v->source_corresp.decl_position;
      if (v->is_template_variable && !v->is_prototype_instantiation && !v->is_specialized) break;
      if (!v->is_parameter && rem_named.insert(v).second) rem_variable(v, pos);
      break;
    }
    case iek_type: {
      a_type_ptr t = (a_type_ptr)ent.ptr;
      rem_type(t, secondary != NULL ? secondary : &t->source_corresp.decl_position);
      break;
    }
    case iek_namespace: {
      a_namespace_ptr ns = (a_namespace_ptr)ent.ptr;
      if (ns->is_namespace_alias) {
        if (rem_named.insert(ns).second) {
          rem_decl(&ns->source_corresp.decl_position, 'N', "", &ns->source_corresp);
        }
        break;
      }
      if (rem_named.insert(ns).second) {
        rem_decl(&ns->source_corresp.decl_position, 'N', ns->is_inline ? "i" : "", &ns->source_corresp);
      }
      const char *n = tidy_name(&ns->source_corresp);
      if (n == NULL || (strcmp(n, "std") != 0 && strcmp(n, "__gnu_cxx") != 0)) {
        if (ns->variant.assoc_scope != NULL) rem_scope(ns->variant.assoc_scope);
      }
      break;
    }
    case iek_template:
      rem_template((a_template_ptr)ent.ptr);
      break;
    default:
      break;
  }
}

static void rem_sequence(a_source_sequence_entry_ptr e) {
  for (; e != NULL; e = e->next) {
    if (e->entity.kind == iek_src_seq_secondary_decl) {
      a_src_seq_secondary_decl_ptr sec = (a_src_seq_secondary_decl_ptr)e->entity.ptr;
      rem_entry(sec->entity, &sec->decl_position);
    } else {
      rem_entry(e->entity, NULL);
    }
  }
}

static void rem_scope(a_scope_ptr scope) {
  rem_context.push_back(scope);
  rem_sequence(scope->source_sequence_list);
  for (a_template_ptr tp = scope->templates; tp != NULL; tp = tp->next) rem_template(tp);
  /* What a block declares may only be in its own lists. */
  if (scope->kind != sck_file && scope->kind != sck_namespace && scope->kind != sck_class_struct_union) {
    for (a_variable_ptr v = scope->variables; v != NULL; v = v->next) {
      if (rem_named.insert(v).second) rem_variable(v, &v->source_corresp.decl_position);
    }
    for (a_variable_ptr v = scope->nonstatic_variables; v != NULL; v = v->next) {
      if (rem_named.insert(v).second) rem_variable(v, &v->source_corresp.decl_position);
    }
    for (a_type_ptr t = scope->types; t != NULL; t = t->next) rem_type(t, &t->source_corresp.decl_position);
  }
  for (a_scope_ptr s = scope->scopes; s != NULL; s = s->next) rem_scope(s);
  rem_context.pop_back();
}

/* ---- bugprone-default-operator-new-on-overaligned-type ---- */

static void rem_new(an_expr_node_ptr e) {
  if (e->kind != enk_new_delete || e->variant.new_delete == NULL) return;
  a_new_delete_supplement_ptr nd = e->variant.new_delete;
  a_routine_ptr r = nd->routine;
  if (!nd->is_new || nd->placement_new || r == NULL || r->source_corresp.is_class_member) return;
  a_type_ptr t = nd->type;
  while (t != NULL && skip_typerefs(t)->kind == tk_array) t = skip_typerefs(t)->variant.array.element_type;
  if (t == NULL) return;
  const int align = (int)alignment_of_type(t);
  if (align <= 16) return;
  /* The aligned form, which C++17 picks, takes the alignment too. */
  a_type_ptr ft = skip_typerefs(r->type);
  a_param_type_ptr p = ft->variant.routine.extra_info->param_type_list;
  if (p == NULL || p->next != NULL) return;
  char msg[200];
  snprintf(msg, sizeof(msg),
           "allocation function returns a pointer with alignment 16 but the over-aligned type being "
           "allocated requires alignment %d", align);
  tidy_report(&e->expr_range.start, "bugprone-default-operator-new-on-overaligned-type", msg);
}

/* ---- bugprone-raw-memory-call-on-non-trivial-type ---- */

static bool rem_class(a_type_ptr t) {
  return t != NULL && (t->kind == tk_class || t->kind == tk_struct);
}

/* Is the default constructor, or with `copy` the copying, of `t` non-trivial? */
static bool rem_nontrivial(a_type_ptr t, bool copy, int depth) {
  if (t == NULL || depth > 20) return false;
  t = skip_typerefs(t);
  while (t->kind == tk_array) t = skip_typerefs(t->variant.array.element_type);
  if (!rem_class(t)) return false;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  if (supp == NULL) return false;
  if (t->variant.class_struct_union.any_virtual_functions || t->variant.class_struct_union.any_virtual_base_classes) {
    return true;
  }
  bool any_ctor = false, default_ctor = false;
  a_scope_ptr s = supp->assoc_scope;
  for (a_routine_ptr r = s != NULL ? s->routines : NULL; r != NULL; r = r->next) {
    const bool ctor = r->special_kind == sfk_constructor;
    const bool assign = r->special_kind == sfk_operator && r->variant.opname_kind == onk_assign;
    if ((!ctor && !assign) || r->compiler_generated) continue;
    any_ctor |= ctor;
    a_param_type_ptr p = skip_typerefs(r->type)->variant.routine.extra_info->param_type_list;
    const bool is_default = ctor && (p == NULL || p->has_default_arg);
    default_ctor |= is_default;
    if (r->is_defaulted || r->is_deleted) continue;
    if (!copy) {
      if (is_default) return true;
    } else if (p != NULL && (p->next == NULL || p->next->has_default_arg || assign)) {
      a_type_ptr pt = skip_typerefs(p->type);
      if (pt->kind == tk_pointer && pt->variant.pointer.is_rvalue_reference) continue; /* a move */
      if (pt->kind == tk_pointer && pt->variant.pointer.is_reference) pt = skip_typerefs(pt->variant.pointer.type);
      else if (ctor) continue;
      if (pt == t) return true;
    }
  }
  if (!copy && any_ctor && !default_ctor) return true;
  for (a_base_class_ptr bc = supp->base_classes; bc != NULL; bc = bc->next) {
    if (rem_nontrivial(bc->type, copy, depth + 1)) return true;
  }
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    if (!copy && f->has_initializer) return true;
    if (rem_nontrivial(f->type, copy, depth + 1)) return true;
  }
  return false;
}

/* The class of the variable `e` takes the address of, or NULL. */
static a_type_ptr rem_address_of_variable(an_expr_node_ptr e) {
  while (e != NULL && e->kind == enk_operation &&
         (e->variant.operation.kind == eok_cast || e->variant.operation.kind == eok_parens) && e->compiler_generated) {
    e = e->variant.operation.operands;
  }
  e = e != NULL ? tidy_as_written(e) : NULL;
  /* `&ref` is the reference's own value. */
  if (e != NULL && e->kind == enk_variable) {
    a_type_ptr rt = skip_typerefs(e->variant.variable.ptr->type);
    if (rt->kind != tk_pointer || !rt->variant.pointer.is_reference) return NULL;
    rt = skip_typerefs(rt->variant.pointer.type);
    return rem_class(rt) ? rt : NULL;
  }
  if (e == NULL || e->kind != enk_operation || e->variant.operation.kind != eok_address_of) return NULL;
  an_expr_node_ptr v = e->variant.operation.operands;
  while (v != NULL && v->kind == enk_operation &&
         (v->variant.operation.kind == eok_parens || v->variant.operation.kind == eok_ref_indirect)) {
    v = v->variant.operation.operands;
  }
  if (v == NULL || v->kind != enk_variable) return NULL;
  a_type_ptr t = skip_typerefs(v->type);
  if (t->kind == tk_pointer && t->variant.pointer.is_reference) t = skip_typerefs(t->variant.pointer.type);
  return rem_class(t) ? t : NULL;
}

static void rem_raw_memory(an_expr_node_ptr e) {
  if (e->kind != enk_operation || e->variant.operation.kind != eok_call) return;
  an_expr_node_ptr fn = e->variant.operation.operands;
  if (fn == NULL || fn->kind != enk_routine) return;
  a_routine_ptr r = fn->variant.routine.ptr;
  const char *name = tidy_name(&r->source_corresp);
  if (name == NULL || r->source_corresp.is_class_member) return;
  const std::string qualified = tidy_qualified_name(&r->source_corresp);
  /* hasAnyName: `::a::b` is the whole name, `b` any `b`. */
  auto listed = [&](const char *option) {
    for (const std::string &p : tidy_option_items("bugprone-raw-memory-call-on-non-trivial-type", option, "")) {
      const std::string tail = p.compare(0, 2, "::") == 0 ? p : "::" + p;
      if (p.compare(0, 2, "::") == 0 ? qualified == tail
                                     : qualified.size() >= tail.size() &&
                                           qualified.compare(qualified.size() - tail.size(), tail.size(), tail) == 0) {
        return true;
      }
    }
    return false;
  };
  const bool set = strcmp(name, "memset") == 0 || listed("MemSetNames");
  if (!set && strcmp(name, "memcpy") != 0 && strcmp(name, "memmove") != 0 && !listed("MemCpyNames")) return;
  an_expr_node_ptr a = fn->next;
  if (a == NULL || a->next == NULL || a->next->next == NULL) return;
  a_type_ptr t = rem_address_of_variable(a);
  if (t == NULL || (!set && rem_address_of_variable(a->next) == NULL)) return;
  if (!rem_nontrivial(t, !set, 0)) return;
  /* ext/remaining.cc wants `sizeof ...` written as the size. */
  tidy_report(&e->expr_range.start, "bugprone-raw-memory-call-on-non-trivial-type",
              (std::string("calling '") + name + "' on a non-trivially " +
               (set ? "default constructible" : "copyable") + " class is undefined").c_str());
}

/* ---- portability-template-virtual-member-function ---- */

static void rem_instantiated_virtuals(a_scope_ptr scope) {
  for (a_type_ptr t = scope->types; t != NULL; t = t->next) {
    if (t->kind != tk_class && t->kind != tk_struct) continue;
    a_class_type_supplement_ptr supp = class_type_supp(t);
    if (supp == NULL || supp->assoc_scope == NULL) continue;
    if (t->variant.class_struct_union.is_template_class && !t->variant.class_struct_union.is_specialized &&
        !t->variant.class_struct_union.is_prototype_instantiation &&
        !t->variant.class_struct_union.is_nonreal_class) {
      for (a_routine_ptr r = supp->assoc_scope->routines; r != NULL; r = r->next) {
        if (!r->is_virtual || r->pure_virtual || r->compiler_generated || r->is_defaulted || r->defined ||
            r->source_corresp.referenced) continue;
        tidy_report(&r->source_corresp.decl_position, "portability-template-virtual-member-function",
                    "unspecified virtual member function instantiation; the virtual member function is not "
                    "instantiated but it might be with a different compiler");
      }
    }
    rem_instantiated_virtuals(supp->assoc_scope);
  }
  for (a_namespace_ptr ns = scope->namespaces; ns != NULL; ns = ns->next) {
    if (ns->is_namespace_alias || ns->variant.assoc_scope == NULL) continue;
    const char *n = tidy_name(&ns->source_corresp);
    if (n == NULL || strcmp(n, "std") != 0) rem_instantiated_virtuals(ns->variant.assoc_scope);
  }
}

/* ---- portability-restrict-system-includes ---- */

/* The source file the checks report on: the main file, or the header of this pass. */
static a_source_file_ptr rem_find_file(a_source_file_ptr f, const char *name) {
  for (; f != NULL; f = f->next) {
    if (f->full_name != NULL && strcmp(f->full_name, name) == 0) return f;
    a_source_file_ptr child = rem_find_file(f->first_child_file, name);
    if (child != NULL) return child;
  }
  return NULL;
}

/* The system headers the file itself includes; ext/remaining.cc finds the
   directive and applies the Includes option. */
static void rem_system_includes() {
  const char *name = tidy_target_path();
  a_source_file_ptr target = name != NULL ? rem_find_file(il_header.primary_source_file, name) : NULL;
  for (a_source_file_ptr f = target != NULL ? target->first_child_file : NULL; f != NULL; f = f->next) {
    if (!f->from_system_include_dir || f->name_as_written == NULL) continue;
    push_sem_diag(EDG_SEM_PLAIN, "portability-restrict-system-includes", 1, 1, f->name_as_written,
                  f->name_as_written);
  }
}

static void rem_expr(an_expr_node_ptr e) {
  rem_new(e);
  rem_raw_memory(e);
}

struct RemConfusable {
  unsigned long code;
  const char *looks;
};
static const RemConfusable rem_confusables[] = {
#include "remaining_confusables.inc"
};

/* What the UTF-8 name looks like. */
static std::string rem_skeleton(const std::string &name) {
  std::string out;
  const size_t n = sizeof(rem_confusables) / sizeof(rem_confusables[0]);
  for (size_t i = 0; i < name.size();) {
    const unsigned char c = (unsigned char)name[i];
    const size_t len = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
    unsigned long cp = len == 1 ? c : c & (0x7F >> len);
    for (size_t k = 1; k < len && i + k < name.size(); ++k) cp = (cp << 6) | ((unsigned char)name[i + k] & 0x3F);
    size_t lo = 0, hi = n;
    while (lo < hi) {
      const size_t mid = (lo + hi) / 2;
      if (rem_confusables[mid].code < cp) lo = mid + 1;
      else hi = mid;
    }
    if (lo < n && rem_confusables[lo].code == cp) out += rem_confusables[lo].looks;
    else out += name.substr(i, len);
    i += len;
  }
  return out;
}

static void rem_confusable_report() {
  std::map<std::string, std::vector<const RemName *>> groups;
  for (const RemName &n : rem_names) groups[rem_skeleton(n.name)].push_back(&n);
  std::unordered_set<std::string> said;
  for (auto &g : groups) {
    std::vector<const RemName *> &v = g.second;
    if (v.size() < 2) continue;
    std::stable_sort(v.begin(), v.end(), [](const RemName *a, const RemName *b) {
      return a->pos.seq != b->pos.seq ? a->pos.seq < b->pos.seq : a->pos.column < b->pos.column;
    });
    for (size_t j = 1; j < v.size(); ++j) {
      for (size_t i = 0; i < j; ++i) {
        const std::vector<const void *> &a = v[i]->context, &b = v[j]->context;
        /* Visible together: one context holds the other. */
        if (v[i]->name == v[j]->name || !std::equal(a.begin(), a.begin() + std::min(a.size(), b.size()), b.begin())) {
          continue;
        }
        const std::string msg = "'" + v[j]->name + "' is confusable with '" + v[i]->name + "'";
        if (!said.insert(msg).second) continue;
        a_source_position at = v[j]->pos;
        tidy_report(&at, "misc-confusable-identifiers", msg.c_str());
      }
    }
  }
}

static void rem_scope_hook(a_scope_ptr scope) {
  if (scope != il_header.primary_scope) return;
  rem_system_includes();
  rem_instantiated_virtuals(scope);
  rem_naming = rem_configured();
  rem_named.clear();
  rem_names.clear();
  rem_context.clear();
  rem_scope(scope);
  rem_confusable_report();
}

static RegisterSem rem_sem({rem_expr, NULL, NULL, NULL, rem_scope_hook});
