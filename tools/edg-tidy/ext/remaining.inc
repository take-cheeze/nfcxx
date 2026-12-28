/* remaining: semantic facts for the last group of checks, included into
   edg_tidy_bridge.cc.  The naming logic is in ext/remaining.cc: for
   readability-identifier-naming the front end only says what each
   declaration is (see the post filter there). */

#include <string>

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

/* One declaration: "kind|flags|name" at the name's position. */
static void rem_decl(a_source_position *pos, char kind, const std::string &flags, const char *name) {
  if (name == NULL || *name == '\0') return;
  a_source_position p = *pos;
  a_line_number line = 0;
  if (!tidy_in_primary(&p, &line)) return;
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
    rem_decl(pos, 'P', f, tidy_name(sc));
    return;
  }
  if (sc->is_class_member) f += 'm';
  else if (!sc->is_local_to_function) f += 'g';
  else {
    f += 'l';
    if (v->storage_class == sc_static) f += 's';
  }
  rem_decl(pos, 'V', f, tidy_name(sc));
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
    if (!f.empty() && !r->is_specialized) rem_decl(pos, kind, f, tidy_name(&r->source_corresp));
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
    for (a_variable_ptr p = body->variant.routine.parameters; p != NULL && !is_main; p = p->next) {
      if (rem_named.insert(p).second) {
        rem_variable(p, &p->source_corresp.decl_position, pt != NULL && pt->is_parameter_pack);
      }
      if (pt != NULL) pt = pt->next;
    }
    rem_scope(body);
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
    rem_decl(pos, 'p', f, "?");
  }
}

static void rem_type(a_type_ptr t, a_source_position *pos) {
  if (t == NULL) return;
  const char *name = tidy_name(&t->source_corresp);
  if (t->kind == tk_typeref) {
    if (t->variant.typeref.kind == trk_is_alias || t->variant.typeref.kind == trk_is_template_alias) {
      if (rem_named.insert(t).second) rem_decl(pos, 'A', "", name);
    } else if (t->variant.typeref.kind == trk_none && name != NULL) {
      if (rem_named.insert(t).second) rem_decl(pos, 'T', "", name);
    }
    return;
  }
  if (t->kind == tk_integer && t->variant.integer.enum_type) {
    if (!rem_named.insert(t).second) return;
    const bool scoped = t->variant.integer.is_scoped_enum;
    rem_decl(pos, 'E', scoped ? "d" : "", name);
    for (a_constant_ptr c = tidy_enum_constants(t); c != NULL; c = c->next) {
      if (rem_named.insert(c).second) {
        rem_decl(&c->source_corresp.decl_position, 'C', scoped ? "d" : "", tidy_name(&c->source_corresp));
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
               tidy_name(&fd->source_corresp));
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
    if (ds != NULL && ds->assoc_scope != NULL && !t->variant.class_struct_union.originally_unnamed) rem_decl(pos, 'R', f, name);
  }
  a_class_type_supplement_ptr supp = class_type_supp(t);
  a_scope_ptr inner = supp != NULL ? supp->assoc_scope : NULL;
  if (inner != NULL && !rem_named.insert(inner).second) return;
  for (a_field_ptr fd = t->variant.class_struct_union.field_list; fd != NULL; fd = fd->next) {
    if (fd->is_anonymous_parent_object || !rem_named.insert(fd).second) continue;
    std::string f;
    if (rem_const(fd->type)) f += 'c';
    f += rem_access(&fd->source_corresp);
    rem_decl(&fd->source_corresp.decl_position, 'D', f, tidy_name(&fd->source_corresp));
  }
  if (inner != NULL) rem_scope(inner);
}

static void rem_template(a_template_ptr tp) {
  if (tp == NULL || !rem_named.insert(tp).second) return;
  a_template_decl_ptr td = tp->template_decl;
  for (a_template_parameter_ptr p = td != NULL ? td->param_list : NULL; p != NULL; p = p->next) {
    if (p->is_abbreviated) continue;
    const char k = p->kind == tpk_type ? 'Y' : p->kind == tpk_nontype ? 'W' : 'Z';
    a_source_correspondence *sc = &p->source_corresp;
    if (p->kind != tpk_error && rem_named.insert(p).second) rem_decl(&sc->decl_position, k, "", tidy_name(sc));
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
          if (!f.empty() && !r->is_specialized) rem_decl(at, kind, f, tidy_name(&r->source_corresp));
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
      rem_decl(&tp->source_corresp.decl_position, 'O', "", tidy_name(&tp->source_corresp));
      break;
    default:
      break;
  }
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
          rem_decl(&ns->source_corresp.decl_position, 'N', "", tidy_name(&ns->source_corresp));
        }
        break;
      }
      if (rem_named.insert(ns).second) {
        rem_decl(&ns->source_corresp.decl_position, 'N', ns->is_inline ? "i" : "", tidy_name(&ns->source_corresp));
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
}

static void rem_scope_hook(a_scope_ptr scope) {
  if (scope != il_header.primary_scope) return;
  rem_naming = rem_configured();
  if (rem_naming) {
    rem_named.clear();
    rem_scope(scope);
  }
}

static RegisterSem rem_sem({NULL, NULL, NULL, NULL, rem_scope_hook});
