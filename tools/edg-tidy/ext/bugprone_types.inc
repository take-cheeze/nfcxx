/* bugprone: checks over class types. Included by bugprone.inc. */

static std::vector<a_field_ptr> declared_fields(a_type_ptr t) {
  std::vector<a_field_ptr> out;
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    if (!f->compiler_generated) out.push_back(f);
  }
  return out;
}

static a_base_class_ptr direct_bases(a_type_ptr t) {
  a_class_type_supplement_ptr supp = class_type_supp(t);
  return supp != NULL ? supp->base_classes : NULL;
}

static bool has_shared_from_this(a_type_ptr t, int depth) {
  t = skip(t);
  if (!is_class(t) || depth > 8) return false;
  if (std_class(t, "enable_shared_from_this")) return true;
  for (a_base_class_ptr b = direct_bases(t); b != NULL; b = b->next) {
    if (b->direct && has_shared_from_this(b->type, depth + 1)) return true;
  }
  return false;
}

static void check_shared_from_this(a_type_ptr t) {
  /* The finding, and the name in it, come from the specializations. */
  if (t->variant.class_struct_union.is_prototype_instantiation) return;
  for (a_base_class_ptr b = direct_bases(t); b != NULL; b = b->next) {
    if (!b->direct || b->derivation == NULL || b->derivation->access == as_public) continue;
    a_type_ptr base = skip(b->type);
    if (!has_shared_from_this(base, 0)) continue;
    const std::string self = t->variant.class_struct_union.is_template_class
                                 ? tidymod::type_text(t) : std::string(name_of(&t->source_corresp));
    std::string msg = "'" + self +
                      "' is not publicly inheriting from ";
    if (std_class(base, "enable_shared_from_this")) {
      msg += "'std::enable_shared_from_this'";
    } else {
      msg += "'" + std::string(name_of(&base->source_corresp)) +
             "' which inherits from 'std::enable_shared_from_this'";
    }
    msg += ", which will cause unintended behaviour when using 'shared_from_this'; make the "
           "inheritance public";
    tidy_report(&t->source_corresp.decl_position, "bugprone-incorrect-enable-shared-from-this",
                msg.c_str());
  }
}

/* The CRTP base `base<derived>` must only be constructible from `derived`. */
static void check_crtp(a_type_ptr derived) {
  for (a_base_class_ptr b = direct_bases(derived); b != NULL; b = b->next) {
    if (!b->direct) continue;
    a_type_ptr base = skip(b->type);
    if (!is_class(base) || !base->variant.class_struct_union.is_template_class) continue;
    bool recurs = false;
    for (a_template_arg_ptr a = targs(base); a != NULL; a = a->next) {
      recurs = recurs || (a->kind == tak_type && skip(a->variant.type) == derived);
    }
    if (!recurs) continue;
    bool befriends = false;
    for (a_class_list_entry_ptr e = class_type_supp(derived)->befriending_classes; e != NULL;
         e = e->next) {
      befriends = befriends || skip(e->class_type) == base;
    }
    const std::string tail =
        befriends ? "" : " and declaring the derived class as friend";
    bool declared = false, any_private = false, any_open = false;
    a_class_type_supplement_ptr supp = class_type_supp(base);
    for (an_il_entity_list_entry_ptr m = supp != NULL ? supp->member_declarations : NULL;
         m != NULL; m = m->next) {
      if (m->entity.kind != iek_routine) continue;
      a_routine_ptr r = (a_routine_ptr)m->entity.ptr;
      if (r == NULL || r->special_kind != sfk_constructor || r->compiler_generated) continue;
      declared = true;
      if (r->is_deleted) continue;
      const an_access_specifier access = (an_access_specifier)r->source_corresp.access;
      if (access == as_private) {
        any_private = true;
        continue;
      }
      any_open = true;
      const std::string msg =
          access == as_public
              ? "public constructor allows the CRTP to be constructed as a regular template "
                "class; consider making it private" + tail
              : "protected constructor allows the CRTP to be inherited from as a regular template "
                "class; consider making it private" + tail;
      tidy_report(&r->source_corresp.decl_position, "bugprone-crtp-constructor-accessibility",
                  msg.c_str());
    }
    if (!declared) {
      const std::string msg = "the implicit default constructor of the CRTP is publicly "
                              "accessible; consider making it private" + tail;
      tidy_report(&base->source_corresp.decl_position, "bugprone-crtp-constructor-accessibility",
                  msg.c_str());
    } else if (any_private && !any_open && !befriends) {
      tidy_report(&base->source_corresp.decl_position, "bugprone-crtp-constructor-accessibility",
                  "the CRTP cannot be constructed from the derived class; consider declaring the "
                  "derived class as friend");
    }
  }
}

static void check_tagged_union(a_type_ptr t) {
  if (t->kind == tk_union) return;
  int unions = 0, enums = 0;
  a_type_ptr u = NULL, e = NULL;
  for (a_field_ptr f : declared_fields(t)) {
    a_type_ptr ft = skip(f->type);
    if (ft->kind == tk_union) {
      ++unions;
      u = ft;
    } else if (is_enum(ft)) {
      ++enums;
      e = ft;
    }
  }
  if (unions != 1 || enums != 1) return;
  const size_t members = declared_fields(u).size();
  std::vector<long long> values;
  std::string last;
  for (a_constant_ptr c = enumerators(e); c != NULL; c = c->next) {
    if (c->kind != ck_integer) return;
    a_host_large_integer v = 0;
    a_boolean err = FALSE;
    conv_integer_value_to_host_large_integer(
        &c->variant.integer_value, int_kind_is_signed[(int)skip(c->type)->variant.integer.int_kind],
        &v, &err);
    bool seen = false;
    for (long long o : values) seen = seen || o == v;
    if (!seen) values.push_back(v);
    last = name_of(&c->source_corresp);
  }
  size_t tags = values.size();
  /* A trailing `Count` enumerator only counts the others. */
  const char *const check = "bugprone-tagged-union-member-count";
  for (char &ch : last) ch = (char)tolower((unsigned char)ch);
  bool counter = false;
  if (edg_tidy_option_bool(check, "EnableCountingEnumHeuristic", TRUE)) {
    for (std::string p : tidy_option_items(check, "CountingEnumPrefixes", "")) {
      for (char &ch : p) ch = (char)tolower((unsigned char)ch);
      counter = counter || (!p.empty() && last.compare(0, p.size(), p) == 0);
    }
    for (std::string p : tidy_option_items(check, "CountingEnumSuffixes", "count")) {
      for (char &ch : p) ch = (char)tolower((unsigned char)ch);
      counter = counter || (!p.empty() && last.size() >= p.size() &&
                            last.compare(last.size() - p.size(), p.size(), p) == 0);
    }
  }
  if (tags > 0 && counter) --tags;
  if (members == tags ||
      (members < tags && !edg_tidy_option_bool(check, "StrictMode", FALSE))) {
    return;
  }
  char msg[160];
  snprintf(msg, sizeof(msg), "tagged union has %s data members (%zu) than tags (%zu)!",
           members > tags ? "more" : "fewer", members, tags);
  tidy_report(&t->source_corresp.decl_position, "bugprone-tagged-union-member-count", msg);
}

static void on_type(a_type_ptr t) {
  if (!is_class(t) || class_type_supp(t) == NULL) return;
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    if (f->has_initializer) enum_member(f->type, f->source_corresp.decl_position);
  }
  check_captured_this(t);
  /* Out-of-class definitions of static members. */
  a_scope_ptr members = class_type_supp(t)->assoc_scope;
  for (a_variable_ptr v = members != NULL ? members->variables : NULL; v != NULL; v = v->next) {
    tidy_check_static_object(v);
  }
  /* clang's finding, and the class name in it, are the specialization's. */
  check_shared_from_this(t);
  if (t->variant.class_struct_union.is_template_class &&
      !t->variant.class_struct_union.is_prototype_instantiation) {
    return;
  }
  /* Positions in other files are dropped when reported. */
  check_crtp(t);
  check_tagged_union(t);
}
