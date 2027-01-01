/* flow: bugprone-unchecked-optional-access and
   abseil-unchecked-statusor-access, included into edg_tidy_bridge.cc.

   A path-sensitive walk over the structured IL of one routine.  A state is a
   set of paths; a path holds facts about storage locations: whether an optional
   (or a StatusOr) there has a value, and the value of a bool or a pointer.
   A branch on an unknown atom splits the path, so correlated conditions cost
   nothing extra.  An access is reported when some path reaching it does not
   know that the value is there.  Where the analysis cannot follow what
   clang-tidy would do, it stays silent: a routine with an unsupported jump or
   too many paths is dropped whole. */

#include <algorithm>
#include <map>
#include <set>

namespace flow {

typedef std::map<std::string, char> Facts; /* 'h'+key: T F S; 'b'+key: T F */
typedef std::set<Facts> State;             /* the empty set is unreachable */

enum { LOC_UNKNOWN, LOC_KNOWN, LOC_FRESH };
struct Loc {
  int kind = LOC_UNKNOWN;
  std::string key; /* "v<var>;" then "*;", "f<field>;", "m<routine>;", "V;" */
};

enum { CLS_NONE, CLS_OPTIONAL, CLS_STATUSOR, CLS_STATUS };

static const size_t max_paths = 48;
static const long max_steps = 100000;

static a_type_ptr deref_type(a_type_ptr t) {
  if (t == NULL) return NULL;
  t = skip_typerefs(t);
  if (t->kind == tk_pointer && (t->variant.pointer.is_reference || t->variant.pointer.is_rvalue_reference)) {
    t = skip_typerefs(t->variant.pointer.type);
  }
  return t;
}

static std::unordered_map<a_type_ptr, int> g_class_cache;

static int class_of(a_type_ptr t) {
  t = deref_type(t);
  if (t == NULL || (t->kind != tk_class && t->kind != tk_struct)) return CLS_NONE;
  std::unordered_map<a_type_ptr, int>::iterator it = g_class_cache.find(t);
  if (it != g_class_cache.end()) return it->second;
  const std::string n = lib_qname(&t->source_corresp);
  int c = CLS_NONE;
  if (n == "std::optional" || n == "absl::optional" || n == "base::Optional" || n == "folly::Optional" ||
      n == "bsl::optional") {
    c = CLS_OPTIONAL;
  } else if (n == "absl::StatusOr") {
    c = CLS_STATUSOR;
  } else if (n == "absl::Status") {
    c = CLS_STATUS;
  }
  g_class_cache[t] = c;
  return c;
}
static bool is_wrapper(a_type_ptr t) {
  const int c = class_of(t);
  return c == CLS_OPTIONAL || c == CLS_STATUSOR;
}
static bool is_bool_like(a_type_ptr t) {
  t = deref_type(t);
  return t != NULL && ((t->kind == tk_integer && t->variant.integer.bool_type) || t->kind == tk_pointer);
}
static bool is_const_type(a_type_ptr t) { return t != NULL && (f_get_type_qualifiers(t, FALSE) & TQ_CONST) != 0; }

static bool is_lambda_member(a_routine_ptr r) {
  if (r == NULL || !r->source_corresp.is_class_member) return false;
  a_type_ptr c = parent_class_of(r);
  return c != NULL && tidy_is_lambda_class(c);
}

static std::string ptr_key(char tag, const void *p) {
  char buf[32];
  snprintf(buf, sizeof(buf), "%c%p;", tag, p);
  return buf;
}

struct Call {
  a_routine_ptr routine = NULL;
  an_expr_node_ptr object = NULL;
  std::vector<an_expr_node_ptr> args; /* without the object */
  std::string name;
};

static bool call_of(an_expr_node_ptr e, Call &c) {
  if (e == NULL || e->kind != enk_operation) return false;
  const an_expr_operator_kind op = e->variant.operation.kind;
  if (op != eok_call && op != eok_dot_member_call && op != eok_points_to_member_call) return false;
  an_expr_node_ptr f = e->variant.operation.operands;
  if (f == NULL) return false;
  an_expr_node_ptr a = f->next;
  while (f->kind == enk_operation && f->variant.operation.operands != NULL) f = f->variant.operation.operands;
  if (f->kind != enk_routine || f->variant.routine.ptr == NULL) return false;
  c.routine = f->variant.routine.ptr;
  if (op != eok_call && a != NULL) {
    c.object = a;
    a = a->next;
  }
  for (; a != NULL; a = a->next) c.args.push_back(a);
  const char *n = c.routine->source_corresp.name;
  c.name = n != NULL ? n : "";
  return true;
}

static bool member_is_const(a_routine_ptr r) {
  a_type_ptr t = skip_typerefs(r->type);
  return t->kind == tk_routine && t->variant.routine.extra_info != NULL &&
         (t->variant.routine.extra_info->qualifiers & TQ_CONST) != 0;
}
static bool is_noreturn(a_routine_ptr r) {
  a_type_ptr t = r->type;
  for (int guard = 0; t != NULL && guard < 8; ++guard) {
    if (t->kind == tk_routine) {
      return t->variant.routine.extra_info != NULL && t->variant.routine.extra_info->does_not_return;
    }
    if (t->kind != tk_typeref) break;
    t = t->variant.typeref.type;
  }
  return false;
}

/* Behind references, conversions, temporaries and copies. */
static an_expr_node_ptr strip(an_expr_node_ptr e) {
  for (int guard = 0; e != NULL && guard < 32; ++guard) {
    an_expr_node_ptr in = lib_strip(e);
    if (in != NULL && in->kind == enk_operation && in->variant.operation.operands != NULL) {
      const an_expr_operator_kind op = in->variant.operation.kind;
      if (op == eok_reference_to || op == eok_lvalue_adjust || op == eok_class_rvalue_adjust ||
          op == eok_lvalue_cast || op == eok_ref_cast || op == eok_base_class_cast ||
          (op == eok_cast && in->compiler_generated)) {
        in = in->variant.operation.operands;
      }
    }
    if (in == e) break;
    e = in;
  }
  return e;
}

class Analysis {
 public:
  Analysis(a_routine_ptr r, std::set<a_routine_ptr> &done) : done_(done), routine_(r) {}

  void run(a_scope_ptr fscope) {
    if (is_lambda_member(routine_)) silent_.insert("this;"); /* captures */
    State s;
    s.insert(Facts());
    for (a_constructor_init_ptr ci = fscope->variant.routine.constructor_inits; ci != NULL; ci = ci->next) {
      if (!ci->compiler_generated && !ci->use_field_initializer) dinit(ci->initializer, s);
    }
    stmts(fscope->assoc_block, s);
    if (gave_up_) return;
    for (const Report &r : reports_) {
      a_source_position pos = r.pos;
      if (r.cls == CLS_OPTIONAL) {
        tidy_report(&pos, "bugprone-unchecked-optional-access", "unchecked access to optional value",
                    r.prefixed ? "prefixed" : NULL);
      } else {
        tidy_report(&pos, "abseil-unchecked-statusor-access", "unchecked access to 'absl::StatusOr' value");
      }
    }
  }

 private:
  struct Report {
    a_source_position pos;
    int cls;
    bool prefixed;
  };
  struct Jumps {
    State breaks, continues;
  };

  std::set<a_routine_ptr> &done_;
  a_routine_ptr routine_;
  std::set<std::string> silent_;
  std::map<a_variable_ptr, std::string> alias_; /* references to a location */
  std::vector<Report> reports_;
  std::vector<Jumps *> loops_, switches_;
  bool gave_up_ = false;
  long steps_ = 0;

  bool step() {
    if (++steps_ > max_steps) gave_up_ = true;
    return !gave_up_;
  }
  /* Keep a state small without changing what it says: a path that knows more
     than another adds nothing, and two that differ only in one atom's truth
     are one path that does not know it. */
  /* Whether two paths are one; if so, shrink `s` by it. */
  static bool reduce_pair(State &s, State::iterator a, State::iterator b) {
    /* A larger one is no part of a smaller, and differs from it in size. */
    if (a->size() > b->size()) return false;
    if (std::includes(b->begin(), b->end(), a->begin(), a->end())) {
      s.erase(b);
      return true;
    }
    if (a->size() != b->size()) return false;
    Facts::const_iterator x = a->begin(), y = b->begin();
    std::string atom;
    int differ = 0;
    for (; x != a->end() && differ < 2; ++x, ++y) {
      if (x->first != y->first) return false;
      if (x->second == y->second) continue;
      if (x->second == 'S' || y->second == 'S') return false;
      ++differ;
      atom = x->first;
    }
    if (differ != 1) return false;
    Facts joined = *a;
    joined.erase(atom);
    s.erase(b);
    s.erase(a);
    s.insert(joined);
    return true;
  }
  static void reduce(State &s) {
    for (bool changed = s.size() > 1; changed;) {
      changed = false;
      for (State::iterator a = s.begin(); !changed && a != s.end(); ++a) {
        for (State::iterator b = s.begin(); b != s.end(); ++b) {
          if (a != b && reduce_pair(s, a, b)) {
            changed = true;
            break;
          }
        }
        if (changed) break;
      }
    }
  }
  void merge(State &into, const State &from) {
    into.insert(from.begin(), from.end());
    if (into.size() > 1 && into.size() <= 4 * max_paths) reduce(into);
    if (into.size() > max_paths) {
      gave_up_ = true;
      into.clear();
    }
  }

  /* ---- facts ---- */

  static void erase_under(State &s, const std::string &key) {
    State out;
    for (Facts f : s) {
      for (int t = 0; t < 2; ++t) {
        const std::string from = (t ? "b" : "h") + key;
        Facts::iterator it = f.lower_bound(from);
        while (it != f.end() && it->first.compare(0, from.size(), from) == 0) it = f.erase(it);
      }
      out.insert(f);
    }
    s.swap(out);
  }
  static void set_fact(State &s, const std::string &atom, char v) {
    State out;
    for (Facts f : s) {
      if (v == 0) f.erase(atom);
      else f[atom] = v;
      out.insert(f);
    }
    s.swap(out);
  }
  /* The paths of `s` on which `atom` is `want`; an unknown one splits. */
  State filter(const State &s, const std::string &atom, bool want) {
    State out;
    for (const Facts &f : s) {
      Facts::const_iterator it = f.find(atom);
      if (it == f.end()) {
        Facts g = f;
        g[atom] = want ? 'T' : 'F';
        out.insert(g);
      } else if (it->second == 'S' || (it->second == 'T') == want) {
        out.insert(f);
      }
    }
    return out;
  }
  bool silenced(const std::string &key) const {
    for (size_t at = key.find(';'); at != std::string::npos; at = key.find(';', at + 1)) {
      if (silent_.count(key.substr(0, at + 1))) return true;
    }
    return false;
  }
  /* Copy what is known under `from` to `to`. */
  void copy_under(State &s, const std::string &to, const std::string &from) {
    State out;
    for (const Facts &f : s) {
      Facts g = f;
      for (int t = 0; t < 2; ++t) {
        const std::string tag = t ? "b" : "h";
        for (Facts::const_iterator it = f.lower_bound(tag + from);
             it != f.end() && it->first.compare(0, from.size() + 1, tag + from) == 0; ++it) {
          g[tag + to + it->first.substr(from.size() + 1)] = it->second;
        }
      }
      out.insert(g);
    }
    s.swap(out);
    if (silenced(from)) silent_.insert(to);
  }

  /* ---- locations ---- */

  Loc known(const std::string &k) const {
    Loc l;
    l.kind = LOC_KNOWN;
    l.key = k;
    return l;
  }
  static Loc other(int kind) {
    Loc l;
    l.kind = kind;
    return l;
  }
  Loc under(Loc base, const std::string &suffix) const {
    if (base.kind == LOC_KNOWN) base.key += suffix;
    return base;
  }

  Loc variable(a_variable_ptr v) const {
    if (v->is_this_parameter) return known("this;");
    std::map<a_variable_ptr, std::string>::const_iterator it = alias_.find(v);
    if (it != alias_.end()) return known(it->second);
    return known(ptr_key('v', v));
  }

  /* What a pointer expression points at. */
  Loc pointee(an_expr_node_ptr e) {
    e = strip(e);
    if (e == NULL) return other(LOC_UNKNOWN);
    if (e->kind == enk_variable && e->variant.variable.ptr != NULL) {
      a_variable_ptr v = e->variant.variable.ptr;
      if (v->is_this_parameter) return known("this;*;");
      return under(variable(v), "*;");
    }
    if (e->kind == enk_operation && e->variant.operation.kind == eok_address_of) {
      return locate(e->variant.operation.operands);
    }
    Loc l = locate(e);
    return under(l, "*;");
  }

  Loc locate(an_expr_node_ptr e) {
    e = strip(e);
    if (e == NULL) return other(LOC_UNKNOWN);
    if (e->kind == enk_variable) {
      return e->variant.variable.ptr != NULL ? variable(e->variant.variable.ptr) : other(LOC_UNKNOWN);
    }
    if (e->kind == enk_temp_init) {
      a_dynamic_init_ptr d = e->variant.init.dynamic_init;
      if (d != NULL && (d->kind == dik_expression || d->kind == dik_class_result_via_ctor)) {
        return locate(d->variant.expression);
      }
      return other(LOC_UNKNOWN);
    }
    if (e->kind != enk_operation) return other(LOC_UNKNOWN);
    const an_expr_operator_kind op = e->variant.operation.kind;
    an_expr_node_ptr a = e->variant.operation.operands;
    if (a == NULL) return other(LOC_UNKNOWN);
    if (op == eok_dot_field || op == eok_points_to_field) {
      if (a->next == NULL || a->next->kind != enk_field) return other(LOC_UNKNOWN);
      const std::string f = ptr_key('f', a->next->variant.field.ptr);
      return under(op == eok_dot_field ? locate(a) : pointee(a), f);
    }
    if (op == eok_indirect || op == eok_ref_indirect) {
      an_expr_node_ptr in = strip(a);
      Call c;
      if (in != NULL && call_of(in, c)) return locate(in); /* a returned reference */
      if (op == eok_ref_indirect && in != NULL && in->kind == enk_variable &&
          in->variant.variable.ptr != NULL && !in->variant.variable.ptr->is_this_parameter) {
        return variable(in->variant.variable.ptr);
      }
      if (op == eok_ref_indirect) return locate(a);
      return pointee(a);
    }
    Call c;
    if (!call_of(e, c)) return other(LOC_UNKNOWN);
    if ((c.name == "move" || c.name == "forward") && c.object == NULL && c.args.size() == 1) {
      return locate(c.args[0]);
    }
    if (c.object == NULL) return other(LOC_FRESH);
    const bool arrow = c.object->type != NULL && deref_type(c.object->type) != NULL &&
                       deref_type(c.object->type)->kind == tk_pointer;
    if (is_wrapper(arrow ? deref_type(c.object->type)->variant.pointer.type : c.object->type) &&
        (c.name == "operator*" || c.name == "operator->" || c.name == "value" || c.name == "ValueOrDie")) {
      return under(object_loc(c), "V;");
    }
    if (c.name == "status" && is_wrapper(c.object->type)) return other(LOC_UNKNOWN);
    if (!c.args.empty()) return other(LOC_FRESH);
    if (!member_is_const(c.routine)) {
      /* A smart pointer's or an iterator's operator, or something like
         front(): clang-tidy's model of these is not followed. */
      return other(LOC_UNKNOWN);
    }
    return under(object_loc(c), ptr_key('m', c.routine));
  }

  /* The object a member function is called on. */
  Loc object_loc(const Call &c) {
    an_expr_node_ptr o = c.object;
    if (o == NULL) return other(LOC_UNKNOWN);
    a_type_ptr t = o->type != NULL ? skip_typerefs(o->type) : NULL;
    if (t != NULL && t->kind == tk_pointer && !t->variant.pointer.is_reference &&
        !t->variant.pointer.is_rvalue_reference) {
      return pointee(o);
    }
    return locate(o);
  }

  /* ---- what an expression says about a wrapper ---- */

  /* `e` is x.status() of a wrapper, or a Status variable copied from one. */
  bool status_of(an_expr_node_ptr e, std::string &atom) {
    e = strip(e);
    Call c;
    if (call_of(e, c) && c.name == "status" && c.object != NULL && is_wrapper(c.object->type)) {
      Loc l = object_loc(c);
      if (l.kind != LOC_KNOWN) return false;
      atom = "h" + l.key;
      return true;
    }
    if (e != NULL && class_of(e->type) == CLS_STATUS) {
      Loc l = locate(e);
      if (l.kind == LOC_KNOWN) {
        atom = "h" + l.key;
        return true;
      }
    }
    return false;
  }
  static bool is_named_call(an_expr_node_ptr e, const char *name) {
    Call c;
    return call_of(strip(e), c) && c.name == name;
  }
  static bool is_nullopt(an_expr_node_ptr e) {
    e = strip(e);
    if (e == NULL || e->type == NULL) return false;
    a_type_ptr t = deref_type(e->type);
    if (t->kind != tk_class && t->kind != tk_struct) return false;
    const char *n = t->source_corresp.name;
    return n != NULL && strcmp(n, "nullopt_t") == 0;
  }

  /* ---- assignment of a value to an optional or StatusOr ---- */

  enum { RHS_UNCHECKED, RHS_TRUE, RHS_FALSE, RHS_COPY, RHS_SILENT };

  int classify(an_expr_node_ptr e, a_type_ptr target, std::string &from) {
    an_expr_node_ptr s = strip(e);
    if (s == NULL) return RHS_SILENT;
    if (is_nullopt(s)) return RHS_FALSE;
    const int want = class_of(target);
    const int have = class_of(s->type);
    Call c;
    const bool call = call_of(s, c);
    if (have == CLS_OPTIONAL && s->kind == enk_temp_init && s->is_functional_notation_cast) {
      a_dynamic_init_ptr d = s->variant.init.dynamic_init;
      if (d != NULL && d->kind == dik_constructor && d->variant.constructor.args == NULL) return RHS_FALSE;
    }
    if (have == CLS_OPTIONAL || have == CLS_STATUSOR) {
      if (deref_type(s->type) != deref_type(target)) {
        /* optional<optional<T>> from optional<T> holds a value. */
        return want == CLS_OPTIONAL && have == CLS_STATUSOR ? RHS_TRUE : RHS_SILENT;
      }
      if (call && c.name == "make_optional") return RHS_TRUE;
      if (s->kind == enk_temp_init) return RHS_SILENT;
      Loc l = locate(s);
      if (l.kind == LOC_KNOWN) {
        from = l.key;
        return RHS_COPY;
      }
      return call ? RHS_UNCHECKED : RHS_SILENT;
    }
    if (want == CLS_STATUSOR && have == CLS_STATUS) return call && c.name == "OkStatus" ? RHS_SILENT : RHS_FALSE;
    if (s->kind == enk_temp_init && have == CLS_NONE) {
      a_dynamic_init_ptr d = s->variant.init.dynamic_init;
      if (d != NULL && (d->kind == dik_zero || d->kind == dik_none)) return RHS_SILENT;
    }
    return RHS_TRUE;
  }

  void store(State &s, const std::string &key, int rhs, const std::string &from) {
    if (rhs == RHS_COPY) {
      /* Split first: both sides then carry the same answer. */
      if (from == key) return;
      State yes = filter(s, "h" + from, true), no = filter(s, "h" + from, false);
      erase_under(yes, key);
      copy_under(yes, key, from);
      erase_under(no, key);
      copy_under(no, key, from);
      merge(yes, no); /* after the copy: the two now differ in two atoms */
      s.swap(yes);
      return;
    }
    erase_under(s, key);
    if (rhs == RHS_TRUE) set_fact(s, "h" + key, 'T');
    else if (rhs == RHS_FALSE) set_fact(s, "h" + key, 'F');
    else if (rhs == RHS_SILENT) set_fact(s, "h" + key, 'S');
  }

  /* A value that is not a wrapper is stored into `key`. */
  void copy_value(State &s, const std::string &key, an_expr_node_ptr rhs) {
    an_expr_node_ptr r = strip(rhs);
    erase_under(s, key);
    if (r == NULL) return;
    if (r->kind == enk_operation && r->variant.operation.kind == eok_address_of) {
      silent_.insert(key + "*;");
      escape(r->variant.operation.operands, s);
      return;
    }
    if (r->kind == enk_operation && r->variant.operation.kind == eok_question) {
      silent_.insert(key);
      return;
    }
    Loc l = locate(r);
    if (l.kind == LOC_KNOWN) copy_under(s, key, l.key);
  }

  /* `bool b = cond`, `b = cond`. */
  void store_bool(State &s, const std::string &key, an_expr_node_ptr rhs) {
    State t, f;
    cond(rhs, s, t, f);
    erase_under(s, key);
    a_type_ptr type = rhs != NULL ? deref_type(rhs->type) : NULL;
    if (type != NULL && type->kind == tk_pointer) {
      merge(t, f);
      s.swap(t);
      copy_value(s, key, rhs);
      return;
    }
    erase_under(t, key);
    erase_under(f, key);
    set_fact(t, "b" + key, 'T');
    set_fact(f, "b" + key, 'F');
    merge(t, f);
    s.swap(t);
  }

  /* Someone gets to write what `e` designates. */
  void escape(an_expr_node_ptr e, State &s) {
    Loc l = locate(e);
    if (l.kind != LOC_KNOWN) return;
    for (const Facts &f : s) {
      Facts::const_iterator it = f.find("h" + l.key);
      if (e != NULL && is_wrapper(strip(e)->type) && (it == f.end() || it->second != 'T')) silent_.insert(l.key);
    }
    set_fact(s, "b" + l.key, 0);
  }

  static void last_bool(a_constant_ptr c, int &v, int depth) {
    if (c == NULL || depth > 8) return;
    if (c->kind == ck_aggregate) {
      for (a_constant_ptr e = c->variant.aggregate.first_constant; e != NULL; e = e->next) last_bool(e, v, depth + 1);
    } else if (c->kind == ck_integer && c->type != NULL) {
      a_type_ptr t = skip_typerefs(c->type);
      if (t->kind == tk_integer && t->variant.integer.bool_type) v = cmplit_integer_constant(c, 0) != 0;
    }
  }

  /* ---- initialization ---- */

  void init_variable(a_variable_ptr v, a_dynamic_init_ptr d, State &s) {
    if (d == NULL) return;
    const std::string key = ptr_key('v', v);
    a_type_ptr t = skip_typerefs(v->type);
    const bool ref = t->kind == tk_pointer && (t->variant.pointer.is_reference || t->variant.pointer.is_rvalue_reference);
    an_expr_node_ptr e = d->kind == dik_expression || d->kind == dik_class_result_via_ctor ? d->variant.expression : NULL;
    if (ref) {
      expr(e, s);
      Loc l = e != NULL ? locate(e) : other(LOC_UNKNOWN);
      an_expr_node_ptr in = strip(e);
      std::string atom;
      if (class_of(t) == CLS_STATUS && status_of(e, atom)) {
        store_status(s, key, e);
        return;
      }
      if (l.kind == LOC_KNOWN && in != NULL && in->kind != enk_temp_init) alias_[v] = l.key;
      else erase_under(s, key);
      return;
    }
    if (is_wrapper(t)) {
      std::string from;
      int rhs = RHS_SILENT;
      if (d->kind == dik_constructor) {
        rhs = construction(d, t, s, from);
      } else if (e != NULL) {
        expr(e, s);
        rhs = classify(e, t, from);
      } else if (d->kind == dik_zero) {
        rhs = RHS_FALSE;
      } else if (d->kind == dik_constant) {
        /* A constexpr constructor was evaluated: the "engaged" member is the
           last bool of the object. */
        int engaged = -1;
        last_bool(d->variant.constant.ptr, engaged, 0);
        rhs = engaged == 0 ? RHS_FALSE : engaged == 1 ? RHS_TRUE : RHS_SILENT;
      }
      store(s, key, rhs, from);
      return;
    }
    if (class_of(t) == CLS_STATUS) {
      an_expr_node_ptr from = e;
      if (d->kind == dik_constructor && d->variant.constructor.args != NULL) from = d->variant.constructor.args;
      dinit(d, s);
      store_status(s, key, from);
      return;
    }
    if (is_bool_like(t) && d->kind == dik_constant) {
      const a_constant_ptr k = d->variant.constant.ptr;
      erase_under(s, key);
      if (k != NULL && k->kind == ck_integer) set_fact(s, "b" + key, cmplit_integer_constant(k, 0) != 0 ? 'T' : 'F');
      return;
    }
    if (is_bool_like(t) && e != NULL) {
      store_bool(s, key, e);
      return;
    }
    dinit(d, s);
    erase_under(s, key);
    if (e != NULL) {
      copy_value(s, key, e);
    } else if (d->kind == dik_constructor && d->variant.constructor.args != NULL &&
               deref_type(d->variant.constructor.args->type) == t) {
      copy_value(s, key, d->variant.constructor.args);
    } else if (d->kind == dik_bitwise_copy) {
      copy_value(s, key, d->variant.bitwise_copy.source);
    }
  }

  void store_status(State &s, const std::string &key, an_expr_node_ptr from) {
    std::string atom;
    erase_under(s, key);
    if (from == NULL) return;
    if (status_of(from, atom)) {
      State yes = filter(s, atom, true), no = filter(s, atom, false);
      set_fact(yes, "h" + key, 'T');
      set_fact(no, "h" + key, 'F');
      merge(yes, no);
      s.swap(yes);
    } else if (is_named_call(from, "OkStatus")) {
      set_fact(s, "h" + key, 'T');
    }
  }

  /* A constructor call that builds a wrapper. */
  int construction(a_dynamic_init_ptr d, a_type_ptr t, State &s, std::string &from) {
    an_expr_node_ptr a = d->variant.constructor.args;
    for (an_expr_node_ptr x = a; x != NULL; x = x->next) expr(x, s);
    if (a == NULL) return RHS_FALSE;
    a_type_ptr at = deref_type(a->type);
    if (at != NULL && (at->kind == tk_class || at->kind == tk_struct) && at->source_corresp.name != NULL &&
        strcmp(at->source_corresp.name, "in_place_t") == 0) {
      return RHS_TRUE;
    }
    if (a->next != NULL && !a->next->generated_default_arg) return RHS_SILENT;
    return classify(a, t, from);
  }

  /* An initialization that names no variable of ours. */
  void dinit(a_dynamic_init_ptr d, State &s) {
    if (d == NULL || !step()) return;
    /* A temporary such as LOG(FATAL) ends the path when it goes away. */
    const bool fatal = d->destructor != NULL && d->variable == NULL && is_noreturn(d->destructor);
    switch (d->kind) {
      case dik_expression:
      case dik_class_result_via_ctor:
        expr(d->variant.expression, s);
        break;
      case dik_constructor: {
        a_routine_ptr r = d->variant.constructor.ptr;
        for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) expr(a, s);
        if (r != NULL) {
          pass_args(r, d->variant.constructor.args, s);
          if (is_noreturn(r)) s.clear();
        }
        break;
      }
      case dik_bitwise_copy:
        expr(d->variant.bitwise_copy.source, s);
        break;
      case dik_lambda:
        lambda(d->variant.constant.lambda, s);
        break;
      case dik_constant:
      case dik_nonconstant_aggregate:
        lambda(d->variant.constant.lambda, s);
        constant(d->variant.constant.ptr, s);
        break;
      default:
        break;
    }
    if (fatal) s.clear();
  }
  void constant(a_constant_ptr c, State &s) {
    if (c == NULL || !step()) return;
    if (c->kind == ck_dynamic_init) {
      dinit(c->variant.dynamic_init.ptr, s);
    } else if (c->kind == ck_aggregate) {
      for (a_constant_ptr e = c->variant.aggregate.first_constant; e != NULL; e = e->next) constant(e, s);
    }
  }
  void lambda(a_lambda_ptr l, State &s) {
    if (l == NULL) return;
    for (a_lambda_capture_ptr c = l->capture_list; c != NULL; c = c->next) {
      if (c->is_init_capture) {
        dinit(c->captured.initializer, s);
      } else if (!c->is_indirect_init_capture && c->captured.variable != NULL && c->capture_by_reference) {
        silent_.insert(ptr_key('v', c->captured.variable));
      }
    }
    if (l->lambda_routine != NULL && !l->is_generic) analyze(l->lambda_routine, done_);
  }

  /* References and pointers to non-const let the callee write. */
  void pass_args(a_routine_ptr r, an_expr_node_ptr a, State &s) {
    a_type_ptr ft = skip_typerefs(r->type);
    if (ft->kind != tk_routine || ft->variant.routine.extra_info == NULL) return;
    for (a_param_type_ptr p = ft->variant.routine.extra_info->param_type_list; p != NULL && a != NULL;
         p = p->next, a = a->next) {
      a_type_ptr t = skip_typerefs(p->type);
      if (t->kind != tk_pointer || is_const_type(t->variant.pointer.type)) continue;
      an_expr_node_ptr x = strip(a);
      if (x != NULL && x->kind == enk_operation && x->variant.operation.kind == eok_address_of) {
        x = x->variant.operation.operands;
      } else if (!t->variant.pointer.is_reference) {
        continue;
      }
      if (x != NULL) escape(x, s);
    }
  }

  /* ---- expressions ---- */

  /* Where the source has `e`: what the front end added has no position. */
  static a_source_position written_at(an_expr_node_ptr e) {
    an_expr_node_ptr at = e;
    while (at != NULL && at->expr_range.start.seq == 0 && at->kind == enk_operation) {
      at = at->variant.operation.operands;
      if (at != NULL && at->kind == enk_routine) at = at->next;
    }
    return at != NULL && at->expr_range.start.seq != 0 ? at->expr_range.start : e->expr_range.start;
  }

  void access(an_expr_node_ptr call_node, const Call &c, int cls, State &s) {
    an_expr_node_ptr object = c.object;
    Loc l = object_loc(c);
    if (l.kind == LOC_UNKNOWN || s.empty()) return;
    if (l.kind == LOC_KNOWN) {
      if (silenced(l.key)) return;
      bool bad = false;
      for (const Facts &f : s) {
        Facts::const_iterator it = f.find("h" + l.key);
        if (it == f.end() || it->second == 'F') bad = true;
      }
      if (!bad) return;
    } else {
      /* A fresh temporary: nothing can have checked it, unless it was just
         made from a value. */
      Call made;
      an_expr_node_ptr o = strip(object);
      while (o != NULL && o->kind == enk_operation && o->variant.operation.operands != NULL &&
             (o->variant.operation.kind == eok_indirect || o->variant.operation.kind == eok_ref_indirect)) {
        o = strip(o->variant.operation.operands);
      }
      if (!call_of(o, made) || made.name == "make_optional") return;
    }
    Report r;
    /* clang-tidy places a StatusOr finding at the operator, an optional one at
       the object. */
    r.pos = written_at(cls == CLS_STATUSOR ? call_node : object);
    r.prefixed = false;
    if (r.pos.seq == 0) {
      /* An implicit `this->m` has no position: flow.cc steps past the `*`. */
      r.pos = written_at(call_node);
      r.prefixed = true;
    }
    r.cls = cls;
    reports_.push_back(r);
  }

  void call(an_expr_node_ptr e, const Call &c, State &s) {
    an_expr_node_ptr ops = e->variant.operation.operands;
    for (an_expr_node_ptr o = ops; o != NULL; o = o->next) expr(o, s);
    a_type_ptr ot = c.object != NULL ? c.object->type : NULL;
    if (ot != NULL) {
      a_type_ptr p = skip_typerefs(ot);
      if (p->kind == tk_pointer && !p->variant.pointer.is_reference) ot = p->variant.pointer.type;
    }
    const int cls = ot != NULL ? class_of(ot) : CLS_NONE;
    if (cls == CLS_OPTIONAL || cls == CLS_STATUSOR) {
      if (c.name == "operator*" || c.name == "operator->" || c.name == "value" || c.name == "ValueOrDie") {
        if (c.name != "value" || !edg_tidy_option_bool("bugprone-unchecked-optional-access", "IgnoreValueCalls", FALSE)) {
          access(e, c, cls, s);
        }
      } else if (c.name == "operator=" || c.name == "reset" || c.name == "emplace" || c.name == "swap") {
        Loc l = object_loc(c);
        if (l.kind != LOC_KNOWN) return;
        if (c.name == "reset") {
          store(s, l.key, RHS_FALSE, "");
        } else if (c.name == "emplace") {
          store(s, l.key, RHS_TRUE, "");
        } else if (c.name == "swap") {
          if (c.args.size() == 1) swap(c.object, c.args[0], l, s);
        } else if (c.args.size() == 1) {
          std::string from;
          const int rhs = classify(c.args[0], ot, from);
          store(s, l.key, rhs, from);
        }
      }
      return;
    }
    if (c.name == "swap" && c.object == NULL && c.args.size() == 2 && is_wrapper(c.args[0]->type)) {
      Loc l = locate(c.args[0]);
      if (l.kind == LOC_KNOWN) swap(c.args[0], c.args[1], l, s);
      return;
    }
    if (cls == CLS_STATUS && c.object != NULL) {
      Loc l = object_loc(c);
      if (l.kind == LOC_KNOWN && c.name == "operator=" && c.args.size() == 1) store_status(s, l.key, c.args[0]);
      /* clang-tidy keeps what a Status said through Update() and the like. */
      return;
    }
    if (!((c.name == "move" || c.name == "forward") && c.object == NULL)) {
      pass_args(c.routine, c.args.empty() ? NULL : c.args[0], s);
    }
    if (c.object != NULL && !member_is_const(c.routine)) {
      Loc l = object_loc(c);
      if (l.kind == LOC_KNOWN && !is_lambda_member(c.routine)) {
        if (c.name == "operator=" && c.args.size() == 1) {
          a_type_ptr lt = deref_type(ot);
          if (lt != NULL && deref_type(c.args[0]->type) == lt) copy_value(s, l.key, c.args[0]);
          else invalidate(s, l.key);
        } else {
          invalidate(s, l.key);
        }
      }
    }
    if (is_noreturn(c.routine)) s.clear();
  }

  /* A non-const member function may reset the optionals (and change the
     bools) of its object.  clang-tidy keeps what it knows of a StatusOr. */
  void invalidate(State &s, const std::string &key) {
    State out;
    for (const Facts &f : s) {
      Facts g = f;
      for (Facts::const_iterator it = f.begin(); it != f.end(); ++it) {
        const std::string k = it->first.substr(1);
        if (k.size() > key.size() && k.compare(0, key.size(), key) == 0 && !statusors_.count(k)) g.erase(it->first);
      }
      out.insert(g);
    }
    s.swap(out);
  }
  std::set<std::string> statusors_;

  void swap(an_expr_node_ptr, an_expr_node_ptr b, const Loc &l, State &s) {
    Loc r = locate(b);
    if (r.kind != LOC_KNOWN) {
      set_fact(s, "h" + l.key, 'S');
      return;
    }
    State out;
    for (Facts f : s) {
      const std::string x = "h" + l.key, y = "h" + r.key;
      const char a = f.count(x) ? f[x] : 0, c = f.count(y) ? f[y] : 0;
      f.erase(x);
      f.erase(y);
      if (c) f[x] = c;
      if (a) f[y] = a;
      out.insert(f);
    }
    s.swap(out);
  }

  void expr(an_expr_node_ptr e, State &s) {
    if (e == NULL || s.empty() || !step()) return;
    switch (e->kind) {
      case enk_temp_init:
        dinit(e->variant.init.dynamic_init, s);
        return;
      case enk_lambda:
        dinit(e->variant.init.dynamic_init, s);
        return;
      case enk_object_lifetime:
        expr(e->variant.object_lifetime.expr, s);
        return;
      case enk_new_delete: {
        a_new_delete_supplement_ptr nd = e->variant.new_delete;
        if (nd == NULL) return;
        for (an_expr_node_ptr a = nd->arg; a != NULL; a = a->next) expr(a, s);
        dinit(nd->dynamic_init, s);
        expr(nd->number_of_elements, s);
        return;
      }
      case enk_throw:
        if (e->variant.throw_info != NULL) dinit(e->variant.throw_info->dynamic_init, s);
        s.clear();
        return;
      case enk_condition:
        if (e->variant.condition != NULL) {
          stmts(e->variant.condition->initialization, s);
          tidy_condition_decls(e->variant.condition->initialization, [&](a_dynamic_init_ptr d) { dinit(d, s); });
        }
        condition_decl(e, s);
        if (e->variant.condition != NULL) expr(e->variant.condition->expr, s);
        return;
      case enk_statement:
        stmts(e->variant.statement, s);
        return;
      case enk_operation:
        break;
      default:
        return;
    }
    const an_expr_operator_kind op = e->variant.operation.kind;
    an_expr_node_ptr a = e->variant.operation.operands;
    if (a == NULL) return;
    if (op == eok_land || op == eok_lor || op == eok_not) {
      State t, f;
      cond(e, s, t, f);
      merge(t, f);
      s.swap(t);
      return;
    }
    if (op == eok_question && a->next != NULL && a->next->next != NULL) {
      State t, f;
      cond(a, s, t, f);
      expr(a->next, t);
      expr(a->next->next, f);
      merge(t, f);
      s.swap(t);
      return;
    }
    Call c;
    if (call_of(e, c)) {
      call(e, c, s);
      return;
    }
    if ((op == eok_assign || op == eok_bassign) && a->next != NULL) {
      expr(a->next, s);
      expr(a, s);
      Loc l = locate(a);
      if (l.kind != LOC_KNOWN) return;
      if (is_wrapper(a->type)) {
        std::string from;
        const int rhs = classify(a->next, a->type, from);
        store(s, l.key, rhs, from);
      } else if (class_of(a->type) == CLS_STATUS) {
        store_status(s, l.key, a->next);
      } else if (is_bool_like(a->type)) {
        store_bool(s, l.key, a->next);
      } else {
        copy_value(s, l.key, a->next);
      }
      return;
    }
    for (an_expr_node_ptr o = a; o != NULL; o = o->next) expr(o, s);
    if (op == eok_address_of) {
      escape(a, s);
    } else if (op >= eok_post_incr && op <= eok_pre_decr) {
      Loc l = locate(a);
      if (l.kind == LOC_KNOWN) erase_under(s, l.key);
    } else if (op >= eok_add_assign && op <= eok_psubtract_assign) {
      Loc l = locate(a);
      if (l.kind == LOC_KNOWN) erase_under(s, l.key);
    }
  }

  /* ---- conditions ---- */

  void condition_decl(an_expr_node_ptr e, State &s) {
    if (e->variant.condition == NULL) return;
    a_dynamic_init_ptr d = e->variant.condition->dynamic_init;
    if (d == NULL) return;
    if (d->variable != NULL) init_variable(d->variable, d, s);
    else dinit(d, s);
  }

  /* Split `in` by the truth of `e` into `t` and `f`. */
  void cond(an_expr_node_ptr e, State in, State &t, State &f) {
    t.clear();
    f.clear();
    if (in.empty() || !step()) return;
    if (e == NULL) {
      t = in;
      return;
    }
    if (e->kind == enk_object_lifetime) {
      cond(e->variant.object_lifetime.expr, in, t, f);
      return;
    }
    if (e->kind == enk_condition && e->variant.condition != NULL) {
      stmts(e->variant.condition->initialization, in);
      tidy_condition_decls(e->variant.condition->initialization, [&](a_dynamic_init_ptr d) { dinit(d, in); });
      condition_decl(e, in);
      cond(e->variant.condition->expr, in, t, f);
      return;
    }
    if (e->kind == enk_constant) {
      a_constant_ptr k = e->variant.constant.ptr;
      if (k != NULL && k->kind == ck_integer) {
        (cmplit_integer_constant(k, 0) != 0 ? t : f) = in;
      } else {
        t = f = in;
      }
      return;
    }
    if (e->kind == enk_operation && e->variant.operation.operands != NULL) {
      const an_expr_operator_kind op = e->variant.operation.kind;
      an_expr_node_ptr a = e->variant.operation.operands;
      if (op == eok_not) {
        cond(a, in, f, t);
        return;
      }
      if (op == eok_parens || op == eok_bool_cast ||
          (op == eok_cast && (e->compiler_generated || is_bool_like(a->type)))) {
        cond(a, in, t, f);
        return;
      }
      if (op == eok_land && a->next != NULL) {
        State at, af, bt, bf;
        cond(a, in, at, af);
        cond(a->next, at, bt, bf);
        t = bt;
        f = af;
        merge(f, bf);
        return;
      }
      if (op == eok_lor && a->next != NULL) {
        State at, af, bt, bf;
        cond(a, in, at, af);
        cond(a->next, af, bt, bf);
        t = at;
        merge(t, bt);
        f = bf;
        return;
      }
      if (op == eok_comma && a->next != NULL) {
        expr(a, in);
        cond(a->next, in, t, f);
        return;
      }
      if (op == eok_question && a->next != NULL && a->next->next != NULL) {
        State ct, cf, xt, xf, yt, yf;
        cond(a, in, ct, cf);
        cond(a->next, ct, xt, xf);
        cond(a->next->next, cf, yt, yf);
        t = xt;
        merge(t, yt);
        f = xf;
        merge(f, yf);
        return;
      }
      if ((op == eok_eq || op == eok_ne) && a->next != NULL) {
        compare(a, a->next, op == eok_eq, in, t, f);
        return;
      }
      Call c;
      if (call_of(e, c)) {
        const int cls = c.object != NULL ? class_of(c.object->type) : CLS_NONE;
        const bool conversion = c.routine->special_kind == sfk_conversion;
        if ((cls == CLS_OPTIONAL && (c.name == "has_value" || conversion)) ||
            (cls == CLS_STATUSOR && c.name == "ok") || (cls == CLS_STATUS && c.name == "ok")) {
          call(e, c, in);
          Loc l = object_loc(c);
          std::string atom;
          if (cls == CLS_STATUS) {
            if (status_of(c.object, atom)) {
              t = filter(in, atom, true);
              f = filter(in, atom, false);
              return;
            }
          } else if (l.kind == LOC_KNOWN) {
            if (cls == CLS_STATUSOR) statusors_.insert(l.key);
            t = filter(in, "h" + l.key, true);
            f = filter(in, "h" + l.key, false);
            return;
          }
          t = f = in;
          return;
        }
        if ((c.name == "operator==" || c.name == "operator!=") && c.args.size() == (c.object ? 1u : 2u)) {
          an_expr_node_ptr x = c.object != NULL ? c.object : c.args[0];
          an_expr_node_ptr y = c.object != NULL ? c.args[0] : c.args[1];
          if (is_wrapper(x->type) || is_wrapper(y->type) || class_of(x->type) == CLS_STATUS ||
              class_of(y->type) == CLS_STATUS) {
            call(e, c, in);
            compare(x, y, c.name == "operator==", in, t, f, false);
            return;
          }
        }
        if (cls == CLS_OPTIONAL && c.name == "value_or") {
          value_or(c, in);
          t = f = in;
          return;
        }
      }
    }
    expr(e, in);
    Loc l = e->type != NULL && is_bool_like(e->type) ? locate(e) : other(LOC_UNKNOWN);
    if (l.kind == LOC_KNOWN) {
      t = filter(in, "b" + l.key, true);
      f = filter(in, "b" + l.key, false);
    } else {
      t = f = in;
    }
  }

  void value_or(const Call &c, State &s) {
    Loc l = object_loc(c);
    if (l.kind == LOC_KNOWN) set_fact(s, "h" + l.key, 'S');
  }

  /* `e` is a constant standing for a bool, compared with `other`. */
  static bool bool_constant(an_expr_node_ptr e, an_expr_node_ptr other, bool &v) {
    if (e->kind != enk_constant || other->type == NULL) return false;
    a_type_ptr t = deref_type(other->type);
    a_constant_ptr k = e->variant.constant.ptr;
    if (k == NULL || k->kind != ck_integer || t->kind != tk_integer || !t->variant.integer.bool_type) {
      return false;
    }
    v = cmplit_integer_constant(k, 0) != 0;
    return true;
  }

  void compare(an_expr_node_ptr x, an_expr_node_ptr y, bool equal, State in, State &t, State &f,
               bool evaluate = true) {
    if (evaluate) {
      x = strip(x);
      y = strip(y);
      if (x == NULL || y == NULL) {
        t = f = in;
        return;
      }
    }
    State yes, no; /* operands equal / different */
    yes = no = in;
    std::string ax, ay;
    bool v = false;
    Call c;
    const bool xk = evaluate && bool_constant(x, y, v);
    const bool yk = evaluate && !xk && bool_constant(y, x, v);
    if (xk || yk) {
      State bt, bf;
      cond(xk ? y : x, in, bt, bf);
      yes = v ? bt : bf;
      no = v ? bf : bt;
      t = equal ? yes : no;
      f = equal ? no : yes;
      return;
    }
    if (evaluate) {
      expr(x, in);
      expr(y, in);
      yes = no = in;
    }
    for (an_expr_node_ptr side : {x, y}) {
      if (call_of(strip(side), c) && c.name == "value_or" && c.object != NULL && is_wrapper(c.object->type)) {
        value_or(c, in);
        t = f = in;
        return;
      }
    }
    const bool sx = status_of(x, ax), sy = status_of(y, ay);
    const bool okx = is_named_call(x, "OkStatus"), oky = is_named_call(y, "OkStatus");
    Loc lx = is_wrapper(x->type) ? locate(x) : other(LOC_UNKNOWN);
    Loc ly = is_wrapper(y->type) ? locate(y) : other(LOC_UNKNOWN);
    if ((sx && oky) || (sy && okx)) {
      const std::string &atom = sx ? ax : ay;
      yes = filter(in, atom, true);
      no = filter(in, atom, false);
    } else if (sx && sy) {
      yes = same(in, ax, ay);
    } else if (lx.kind == LOC_KNOWN && ly.kind == LOC_KNOWN) {
      yes = same(in, "h" + lx.key, "h" + ly.key);
    } else if ((lx.kind == LOC_KNOWN && is_nullopt(y)) || (ly.kind == LOC_KNOWN && is_nullopt(x))) {
      const std::string atom = "h" + (lx.kind == LOC_KNOWN ? lx.key : ly.key);
      yes = filter(in, atom, false);
      no = filter(in, atom, true);
    } else if (lx.kind == LOC_KNOWN && !is_wrapper(y->type)) {
      yes = filter(in, "h" + lx.key, true);
    } else if (ly.kind == LOC_KNOWN && !is_wrapper(x->type)) {
      yes = filter(in, "h" + ly.key, true);
    } else if (evaluate && is_bool_like(x->type) && is_bool_like(y->type)) {
      Loc a = locate(x), b = locate(y);
      if (a.kind == LOC_KNOWN && b.kind == LOC_KNOWN) yes = same(in, "b" + a.key, "b" + b.key);
    }
    t = equal ? yes : no;
    f = equal ? no : yes;
  }
  State same(const State &in, const std::string &a, const std::string &b) {
    State yes = filter(filter(in, a, true), b, true);
    merge(yes, filter(filter(in, a, false), b, false));
    return yes;
  }

  /* ---- statements ---- */

  void stmts(a_statement_ptr s, State &st) {
    for (; s != NULL && !gave_up_; s = s->next) one(s, st);
  }

  /* One loop: `test` before (or after) `body`, then `next`. */
  void loop(an_expr_node_ptr test, a_statement_ptr body, an_expr_node_ptr next, bool test_last,
            a_variable_ptr iterator, State &st) {
    State head = st, exit;
    for (int round = 0; round < 12 && !gave_up_; ++round) {
      State in = head, out;
      if (!test_last) {
        State t, f;
        cond(test, in, t, f);
        if (test == NULL && iterator == NULL) f.clear();
        if (iterator != NULL) f = in;
        merge(exit, f);
        in.swap(t);
      }
      if (iterator != NULL) erase_under(in, ptr_key('v', iterator));
      Jumps j;
      loops_.push_back(&j);
      Jumps *none = NULL;
      switches_.push_back(none);
      stmts(body, in);
      switches_.pop_back();
      loops_.pop_back();
      merge(in, j.continues);
      merge(exit, j.breaks);
      expr(next, in);
      if (test_last) {
        State t, f;
        cond(test, in, t, f);
        merge(exit, f);
        in.swap(t);
      }
      State grown = head;
      merge(grown, in);
      if (grown == head) {
        st = exit;
        return;
      }
      head.swap(grown);
    }
    gave_up_ = true;
  }

  void one(a_statement_ptr s, State &st) {
    if (!step()) return;
    switch (s->kind) {
      case stmk_block:
        stmts(s->variant.block.statements, st);
        break;
      case stmk_expr:
        expr(s->expr, st);
        break;
      case stmk_decl:
        for (an_il_entity_list_entry_ptr en = s->variant.decl.entities; en != NULL; en = en->next) {
          if (en->entity.kind != iek_variable || en->entity.ptr == NULL) continue;
          a_variable_ptr v = (a_variable_ptr)en->entity.ptr;
          if (v->init_kind != initk_static || v->storage_class == sc_static) continue;
          const std::string key = ptr_key('v', v);
          erase_under(st, key);
          a_constant_ptr k = v->initializer.constant;
          if (is_bool_like(v->type) && k != NULL && k->kind == ck_integer) {
            set_fact(st, "b" + key, cmplit_integer_constant(k, 0) != 0 ? 'T' : 'F');
          } else if (is_wrapper(v->type)) {
            set_fact(st, "h" + key, 'S');
          }
        }
        break;
      case stmk_init: {
        a_dynamic_init_ptr d = s->variant.dynamic_init;
        if (d != NULL && d->variable != NULL && d->variable->storage_class != sc_static) {
          init_variable(d->variable, d, st);
        } else {
          dinit(d, st);
        }
        break;
      }
      case stmk_return:
        expr(s->expr, st);
        dinit(s->variant.return_dynamic_init, st);
        st.clear();
        break;
      case stmk_goto: {
        a_label_ptr l = s->variant.label.ptr;
        if (l != NULL && l->continue_label && !loops_.empty()) {
          merge(loops_.back()->continues, st);
        } else if (l != NULL && l->break_label && l->switch_break_label && !switches_.empty() &&
                   switches_.back() != NULL) {
          merge(switches_.back()->breaks, st);
        } else if (l != NULL && l->break_label && !loops_.empty()) {
          merge(loops_.back()->breaks, st);
        } else {
          gave_up_ = true;
        }
        st.clear();
        break;
      }
      case stmk_label: {
        a_label_ptr l = s->variant.label.ptr;
        if (l == NULL || !(l->break_label || l->continue_label)) gave_up_ = true;
        break;
      }
      case stmk_if: {
        State t, f;
        cond(s->expr, st, t, f);
        stmts(s->variant.if_stmt.then_statement, t);
        stmts(s->variant.if_stmt.else_statement, f);
        merge(t, f);
        st.swap(t);
        break;
      }
      case stmk_while:
        loop(s->expr, s->variant.loop_statement, NULL, false, NULL, st);
        break;
      case stmk_end_test_while:
        loop(s->expr, s->variant.loop_statement, NULL, true, NULL, st);
        break;
      case stmk_for: {
        a_for_loop_ptr x = s->variant.for_loop.extra_info;
        if (x != NULL) stmts(x->initialization, st);
        loop(s->expr, s->variant.for_loop.statement, x != NULL ? x->increment : NULL, false, NULL, st);
        break;
      }
      case stmk_range_based_for: {
        a_range_based_for_loop_ptr x = s->variant.range_based_for_loop.extra_info;
        if (x == NULL || x->iterator == NULL) {
          gave_up_ = true;
          break;
        }
        stmts(x->initialization, st);
        if (x->range != NULL && x->range->init_kind == initk_dynamic) dinit(x->range->initializer.dynamic, st);
        loop(NULL, s->variant.range_based_for_loop.statement, NULL, false, x->iterator, st);
        break;
      }
      case stmk_switch: {
        expr(s->expr, st);
        Jumps j;
        State entry = st;
        st.clear();
        switches_.push_back(&j);
        entries_.push_back(entry);
        stmts(s->variant.switch_stmt.body_statement, st);
        entries_.pop_back();
        switches_.pop_back();
        merge(st, j.breaks);
        a_switch_stmt_descr_ptr d = s->variant.switch_stmt.extra_info;
        if (d == NULL || d->default_case == NULL) merge(st, entry);
        break;
      }
      case stmk_switch_case:
        if (entries_.empty()) gave_up_ = true;
        else merge(st, entries_.back());
        break;
      case stmk_try_block:
        /* Handlers are not reached, as for clang-tidy. */
        if (s->variant.try_block != NULL) stmts(s->variant.try_block->statement, st);
        break;
      case stmk_empty:
      case stmk_set_vla_size:
      case stmk_vla_decl:
        break;
      case stmk_constexpr_if:
      default:
        gave_up_ = true;
        break;
    }
  }
  std::vector<State> entries_;

 public:
  static void analyze(a_routine_ptr r, std::set<a_routine_ptr> &done) {
    if (r == NULL || r->compiler_generated || r->is_defaulted || r->is_deleted || !r->defined ||
        r->is_prototype_instantiation || r->function_def_number == NULL_function_def_number) {
      return;
    }
    a_line_number line = 0;
    if (!tidy_in_primary(&r->source_corresp.decl_position, &line)) return;
    if (!done.insert(r).second) return;
    a_scope_ptr fscope = scope_for_routine_or_null(r);
    if (fscope == NULL || fscope->assoc_block == NULL) return;
    Analysis a(r, done);
    a.run(fscope);
  }
};

static std::set<a_routine_ptr> g_done;
static void routine_hook(a_routine_ptr r, a_type_ptr) { Analysis::analyze(r, g_done); }

static RegisterSem reg([] {
  SemExtension e;
  e.routine = routine_hook;
  return e;
}());

}  // namespace flow

/* cppcoreguidelines-owning-memory: what gsl::owner<> marks. */
namespace own {

static const char *const check = "cppcoreguidelines-owning-memory";

static bool is_owner(a_type_ptr t) {
  for (int guard = 0; t != NULL && guard < 32; ++guard) {
    if (t->kind == tk_typeref) {
      const char *n = tidy_name(&t->source_corresp);
      if (n != NULL && strncmp(n, "owner", 5) == 0 && (n[5] == '\0' || n[5] == '<')) {
        a_scope_ptr p = t->source_corresp.parent_scope;
        if (p != NULL && p->kind == sck_namespace && p->variant.assoc_namespace != NULL) {
          const char *ns = tidy_name(&p->variant.assoc_namespace->source_corresp);
          if (ns != NULL && strcmp(ns, "gsl") == 0) return true;
        }
      }
      t = t->variant.typeref.type;
      continue;
    }
    /* A reference to an owner. */
    if (t->kind == tk_pointer && (t->variant.pointer.is_reference || t->variant.pointer.is_rvalue_reference)) {
      t = t->variant.pointer.type;
      continue;
    }
    break;
  }
  return false;
}

static bool is_null_type(a_type_ptr t) { return t != NULL && skip_typerefs(t)->kind == tk_nullptr; }

static std::string quoted(a_type_ptr t) {
  if (is_null_type(t)) return "'std::nullptr_t'";
  /* The owner alias itself is not named. */
  while (t != NULL && t->kind == tk_typeref && is_owner(t) && t->source_corresp.name != NULL) {
    t = t->variant.typeref.type;
  }
  return tidy_quoted_type(t);
}

/* Without the conversions nobody wrote. */
static an_expr_node_ptr implicit_off(an_expr_node_ptr e) { return tidy_as_written(flow::strip(e)); }

static an_expr_node_ptr casts_off(an_expr_node_ptr e) {
  for (int guard = 0; e != NULL && guard < 16; ++guard) {
    e = flow::strip(e);
    if (e == NULL || e->kind != enk_operation || e->variant.operation.operands == NULL) break;
    const an_expr_operator_kind op = e->variant.operation.kind;
    if (op != eok_cast && op != eok_parens && op != eok_base_class_cast && op != eok_derived_class_cast) break;
    e = e->variant.operation.operands;
  }
  return e;
}

static bool creates(an_expr_node_ptr e);

/* Whether `r` is one of the functions the option names. */
static bool listed(a_routine_ptr r, const char *option, const char *def) {
  const std::string name = tidy_qualified_name(&r->source_corresp);
  for (const std::string &n : tidy_option_items(check, option, def)) {
    if (n.compare(0, 2, "::") == 0 ? name == n
        : name.size() >= n.size() + 2 && name.compare(name.size() - n.size() - 2, std::string::npos, "::" + n) == 0) {
      return true;
    }
  }
  return false;
}

static bool creates(an_expr_node_ptr e) {
  e = casts_off(e);
  if (e == NULL) return false;
  if (e->kind == enk_new_delete) return e->variant.new_delete != NULL && e->variant.new_delete->is_new;
  if (e->kind == enk_temp_init) {
    a_dynamic_init_ptr d = e->variant.init.dynamic_init;
    return d != NULL && d->kind == dik_expression && creates(d->variant.expression);
  }
  flow::Call c;
  if (!flow::call_of(e, c)) return false;
  if (listed(c.routine, "LegacyResourceProducers",
             "::malloc;::aligned_alloc;::realloc;::calloc;::fopen;::freopen;::tmpfile")) {
    return true;
  }
  a_type_ptr f = skip_typerefs(c.routine->type);
  return f->kind == tk_routine && is_owner(f->variant.routine.return_type);
}

/* A temporary to destroy makes clang wrap the whole initializer. */
static bool builds_temporaries(a_new_delete_supplement_ptr nd) {
  a_dynamic_init_ptr d = nd != NULL ? nd->dynamic_init : NULL;
  if (d == NULL || d->kind != dik_constructor) return false;
  for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) {
    if (a->kind == enk_temp_init && a->variant.init.dynamic_init != NULL &&
        a->variant.init.dynamic_init->destructor != NULL) {
      return true;
    }
  }
  return false;
}

/* A declaration initialized with exactly such a value: a conversion of the
   result of `new` is not followed, one of malloc() and the like is. */
static bool creates_directly(an_expr_node_ptr e) {
  /* Temporaries to clean up wrap the value, for clang too. */
  if (e == NULL || e->kind == enk_object_lifetime) return false;
  if (e->kind == enk_operation && e->variant.operation.operands != NULL &&
      (e->variant.operation.kind == eok_cast || e->variant.operation.kind == eok_base_class_cast)) {
    an_expr_node_ptr in = e->variant.operation.operands;
    while (in->kind == enk_operation && in->variant.operation.kind == eok_cast && in->variant.operation.operands != NULL) {
      in = in->variant.operation.operands;
    }
    flow::Call c;
    return flow::call_of(in, c) && creates(in);
  }
  if (e->kind == enk_new_delete && builds_temporaries(e->variant.new_delete)) return false;
  return (e->kind == enk_new_delete || e->kind == enk_temp_init || e->kind == enk_operation) && creates(e);
}

static bool owner_expr(an_expr_node_ptr e) {
  e = implicit_off(e);
  if (e == NULL) return false;
  if (creates(e)) return true;
  if (e->kind == enk_variable && e->variant.variable.ptr != NULL) return is_owner(e->variant.variable.ptr->type);
  if (e->kind == enk_operation && e->variant.operation.operands != NULL) {
    an_expr_node_ptr a = e->variant.operation.operands;
    const an_expr_operator_kind op = e->variant.operation.kind;
    if ((op == eok_dot_field || op == eok_points_to_field) && a->next != NULL && a->next->kind == enk_field) {
      return is_owner(a->next->variant.field.ptr->type);
    }
    if ((op == eok_ref_indirect || op == eok_reference_to) && a->next == NULL) return owner_expr(a);
    if (op == eok_question && a->next != NULL && a->next->next != NULL) {
      an_expr_node_ptr x = implicit_off(a->next), y = implicit_off(a->next->next);
      if (x == NULL || y == NULL) return false;
      const bool xo = owner_expr(x) && !creates(x), yo = owner_expr(y) && !creates(y);
      return (xo || is_null_type(x->type)) && (yo || is_null_type(y->type)) && (xo || yo);
    }
  }
  return is_owner(e->type);
}

static bool deref(a_type_ptr t) { return t != NULL && skip_typerefs(t)->kind == tk_pointer; }

static void report(const a_source_position &at, const std::string &msg, const char *move = NULL) {
  a_source_position p = at;
  tidy_report(&p, check, msg.c_str(), move);
}

/* A variable of type `t` starts out as `e`. */
static void init_of(a_type_ptr t, an_expr_node_ptr e, const a_source_position &decl) {
  if (e == NULL) return;
  if (is_owner(t)) {
    an_expr_node_ptr x = implicit_off(e);
    if (x != NULL && !owner_expr(x) && !is_null_type(x->type) &&
        !(x->kind == enk_constant && skip_typerefs(t)->kind == tk_pointer && x->variant.constant.ptr != NULL &&
          x->variant.constant.ptr->kind == ck_integer)) {
      report(decl, "expected initialization with value of type 'gsl::owner<>'; got " + quoted(x->type), "decl");
    }
  } else if (deref(t) && creates_directly(e)) {
    report(decl, "initializing non-owner " + quoted(t) + " with a newly created 'gsl::owner<>'", "init");
  }
}

static void variable_from(a_variable_ptr v, an_init_kind kind, const an_initializer &init) {
  if (v == NULL || v->compiler_generated || v->is_parameter || v->type == NULL) return;
  a_line_number line = 0;
  if (!tidy_in_primary(&v->source_corresp.decl_position, &line)) return;
  if (skip_typerefs(v->type)->kind != tk_pointer ||
      skip_typerefs(v->type)->variant.pointer.is_reference ||
      skip_typerefs(v->type)->variant.pointer.is_rvalue_reference) {
    return;
  }
  if (kind == initk_dynamic && init.dynamic != NULL) {
    a_dynamic_init_ptr d = init.dynamic;
    if (d->kind == dik_expression || d->kind == dik_class_result_via_ctor) {
      init_of(v->type, d->variant.expression, v->source_corresp.decl_position);
    }
  } else if (kind == initk_static && is_owner(v->type) && init.constant != NULL &&
             init.constant->kind == ck_address) {
    a_type_ptr from = init.constant->type;
    report(v->source_corresp.decl_position,
           "expected initialization with value of type 'gsl::owner<>'; got " + quoted(from), "decl");
  }
}

static void variable(a_variable_ptr v) {
  if (v != NULL && v->init_kind != initk_function_local) variable_from(v, v->init_kind, v->initializer);
}

static void arguments(a_routine_ptr r, const std::vector<an_expr_node_ptr> &args) {
  a_type_ptr f = skip_typerefs(r->type);
  if (f->kind != tk_routine || f->variant.routine.extra_info == NULL) return;
  a_param_type_ptr p = f->variant.routine.extra_info->param_type_list;
  for (size_t i = 0; p != NULL && i < args.size(); p = p->next, ++i) {
    if (args[i]->generated_default_arg) continue;
    if (!is_owner(p->type)) {
      an_expr_node_ptr made = casts_off(args[i]);
      if (made != NULL && creates(made)) {
        report(made->expr_range.start, "initializing non-owner argument of type " + tidy_quoted_type(p->type) +
                                           " with a newly created 'gsl::owner<>'");
      }
      continue;
    }
    an_expr_node_ptr x = implicit_off(args[i]);
    if (x != NULL && !owner_expr(x)) {
      report(x->expr_range.start, "expected argument of type 'gsl::owner<>'; got " + quoted(x->type));
    }
  }
}

/* The first name in `e` that does not stand for an owner. */
static bool names_non_owner(an_expr_node_ptr e) {
  if (e == NULL) return false;
  if (e->kind == enk_variable) {
    a_variable_ptr v = e->variant.variable.ptr;
    return v != NULL && !v->is_this_parameter && !is_owner(v->type);
  }
  if (e->kind == enk_routine) return true;
  if (e->kind == enk_object_lifetime) return names_non_owner(e->variant.object_lifetime.expr);
  if (e->kind == enk_temp_init) {
    a_dynamic_init_ptr d = e->variant.init.dynamic_init;
    return d != NULL && d->kind == dik_expression && names_non_owner(d->variant.expression);
  }
  if (e->kind != enk_operation) return false;
  for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) {
    if (names_non_owner(o)) return true;
  }
  return false;
}

static void expression(an_expr_node_ptr e) {
  if (e->kind == enk_new_delete) {
    a_new_delete_supplement_ptr nd = e->variant.new_delete;
    if (nd != NULL && !nd->is_new && !e->compiler_generated && names_non_owner(nd->arg)) {
      report(e->expr_range.start,
             "deleting a pointer through a type that is not marked 'gsl::owner<>'; consider using a smart pointer "
             "instead");
    }
    return;
  }
  if (e->kind != enk_operation || e->compiler_generated) return;
  an_expr_node_ptr a = e->variant.operation.operands;
  if (e->variant.operation.kind == eok_assign && a != NULL && a->next != NULL) {
    a_type_ptr t = a->type;
    if (a->kind == enk_variable && a->variant.variable.ptr != NULL) t = a->variant.variable.ptr->type;
    an_expr_node_ptr lhs = flow::strip(a);
    const bool owner = owner_expr(lhs) && !creates(lhs);
    if (owner) {
      an_expr_node_ptr x = implicit_off(a->next);
      if (x != NULL && !owner_expr(x) && !is_null_type(x->type) && x->kind != enk_constant) {
        report(e->expr_range.start,
               "expected assignment source to be of type 'gsl::owner<>'; got " + quoted(x->type));
      }
    } else if (t != NULL && skip_typerefs(t)->kind == tk_pointer && creates(a->next)) {
      report(e->expr_range.start,
             "assigning newly created 'gsl::owner<>' to non-owner " + quoted(t));
    }
    return;
  }
  flow::Call c;
  if (!flow::call_of(e, c)) return;
  arguments(c.routine, c.args);
  if (listed(c.routine, "LegacyResourceConsumers", "::free;::realloc;::freopen;::fclose")) {
    for (an_expr_node_ptr arg : c.args) {
      an_expr_node_ptr x = implicit_off(arg);
      if (x == NULL || x->type == NULL || skip_typerefs(x->type)->kind != tk_pointer || owner_expr(x)) continue;
      report(e->expr_range.start, "calling legacy resource function without passing a 'gsl::owner<>'");
      break;
    }
  }
}

/* Walks one routine body. */
struct Walk {
  a_routine_ptr routine;

  void constant(a_constant_ptr c) {
    if (c == NULL) return;
    if (c->kind == ck_dynamic_init) {
      dinit(c->variant.dynamic_init.ptr);
    } else if (c->kind == ck_aggregate) {
      for (a_constant_ptr e = c->variant.aggregate.first_constant; e != NULL; e = e->next) constant(e);
    }
  }
  void dinit(a_dynamic_init_ptr d) {
    if (d == NULL) return;
    switch (d->kind) {
      case dik_expression:
      case dik_class_result_via_ctor:
        expr(d->variant.expression);
        break;
      case dik_constructor: {
        std::vector<an_expr_node_ptr> args;
        for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) {
          args.push_back(a);
          expr(a);
        }
        break;
      }
      case dik_lambda:
      case dik_constant:
      case dik_nonconstant_aggregate:
        if (d->variant.constant.lambda != NULL && !d->variant.constant.lambda->is_generic) {
          walk(d->variant.constant.lambda->lambda_routine);
        }
        if (d->kind != dik_lambda) constant(d->variant.constant.ptr);
        break;
      default:
        break;
    }
  }
  static void walk(a_routine_ptr r);
  void expr(an_expr_node_ptr e) {
    if (e == NULL) return;
    expression(e);
    switch (e->kind) {
      case enk_temp_init:
      case enk_lambda:
        dinit(e->variant.init.dynamic_init);
        break;
      case enk_object_lifetime:
        expr(e->variant.object_lifetime.expr);
        break;
      case enk_new_delete:
        if (e->variant.new_delete != NULL) {
          for (an_expr_node_ptr a = e->variant.new_delete->arg; a != NULL; a = a->next) expr(a);
          dinit(e->variant.new_delete->dynamic_init);
          expr(e->variant.new_delete->number_of_elements);
        }
        break;
      case enk_throw:
        if (e->variant.throw_info != NULL) dinit(e->variant.throw_info->dynamic_init);
        break;
      case enk_condition:
        if (e->variant.condition != NULL) {
          stmts(e->variant.condition->initialization);
          tidy_condition_decls(e->variant.condition->initialization, [&](a_dynamic_init_ptr d) { dinit(d); });
          if (e->variant.condition->dynamic_init != NULL) variable(e->variant.condition->dynamic_init->variable);
          dinit(e->variant.condition->dynamic_init);
          expr(e->variant.condition->expr);
        }
        break;
      case enk_statement:
        stmts(e->variant.statement);
        break;
      case enk_operation:
        for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) expr(o);
        break;
      default:
        break;
    }
  }
  void returned(a_statement_ptr s) {
    a_dynamic_init_ptr d = s->variant.return_dynamic_init;
    an_expr_node_ptr e = s->expr;
    if (e == NULL && d != NULL && d->kind == dik_expression) e = d->variant.expression;
    a_type_ptr f = skip_typerefs(routine->type);
    if (e == NULL || f->kind != tk_routine) return;
    an_expr_node_ptr x = implicit_off(e);
    if (x == NULL || !owner_expr(x)) return;
    a_type_ptr r = f->variant.routine.return_type;
    if (r == NULL || is_owner(r) || skip_typerefs(r)->kind != tk_pointer) return;
    const bool lambda = flow::is_lambda_member(routine);
    report(s->position, "returning a newly created resource of type " + quoted(r) +
                            " or 'gsl::owner<>' from a " + (lambda ? "lambda" : "function") +
                            " whose return type is not 'gsl::owner<>'");
  }
  void stmts(a_statement_ptr s) {
    for (; s != NULL; s = s->next) one(s);
  }
  void one(a_statement_ptr s) {
    switch (s->kind) {
      case stmk_block:
        stmts(s->variant.block.statements);
        break;
      case stmk_decl:
        for (an_il_entity_list_entry_ptr en = s->variant.decl.entities; en != NULL; en = en->next) {
          if (en->entity.kind != iek_variable || en->entity.ptr == NULL) continue;
          a_variable_ptr v = (a_variable_ptr)en->entity.ptr;
          variable(v);
        }
        break;
      case stmk_init:
        if (s->variant.dynamic_init != NULL) {
          variable(s->variant.dynamic_init->variable);
          dinit(s->variant.dynamic_init);
        }
        break;
      case stmk_return:
        returned(s);
        expr(s->expr);
        dinit(s->variant.return_dynamic_init);
        break;
      case stmk_if:
        expr(s->expr);
        stmts(s->variant.if_stmt.then_statement);
        stmts(s->variant.if_stmt.else_statement);
        break;
      case stmk_while:
      case stmk_end_test_while:
        expr(s->expr);
        stmts(s->variant.loop_statement);
        break;
      case stmk_for:
        if (s->variant.for_loop.extra_info != NULL) {
          stmts(s->variant.for_loop.extra_info->initialization);
          expr(s->variant.for_loop.extra_info->increment);
        }
        expr(s->expr);
        stmts(s->variant.for_loop.statement);
        break;
      case stmk_range_based_for:
        stmts(s->variant.range_based_for_loop.statement);
        break;
      case stmk_switch:
        expr(s->expr);
        stmts(s->variant.switch_stmt.body_statement);
        break;
      case stmk_try_block:
        if (s->variant.try_block != NULL) {
          stmts(s->variant.try_block->statement);
          for (a_handler_ptr h = s->variant.try_block->handlers; h != NULL; h = h->next) stmts(h->statement);
        }
        break;
      case stmk_expr:
        expr(s->expr);
        break;
      default:
        break;
    }
  }
};

static std::set<a_routine_ptr> g_walked;

/* Static locals, and the closures the body declares. */
static void scope_members(a_scope_ptr s) {
  for (a_local_static_variable_init_ptr i = s->local_static_variable_inits; i != NULL; i = i->next) {
    variable_from(i->variable, i->init_kind, i->initializer);
  }
  for (a_type_ptr t = s->types; t != NULL; t = t->next) {
    if ((t->kind != tk_class && t->kind != tk_struct) || !tidy_is_lambda_class(t)) continue;
    a_class_type_supplement_ptr supp = class_type_supp(t);
    for (an_il_entity_list_entry_ptr e = supp ? supp->member_declarations : NULL; e != NULL; e = e->next) {
      if (e->entity.kind == iek_routine) Walk::walk((a_routine_ptr)e->entity.ptr);
    }
  }
  for (a_scope_ptr in = s->scopes; in != NULL; in = in->next) {
    if (in->kind == sck_block) scope_members(in);
  }
}

void Walk::walk(a_routine_ptr r) {
  if (r == NULL || r->compiler_generated || r->is_defaulted || r->is_deleted || !r->defined ||
      r->is_prototype_instantiation || r->function_def_number == NULL_function_def_number) {
    return;
  }
  a_line_number line = 0;
  if (!flow::is_lambda_member(r) && !tidy_in_primary(&r->source_corresp.decl_position, &line)) return;
  if (!g_walked.insert(r).second) return;
  a_scope_ptr fscope = scope_for_routine_or_null(r);
  if (fscope == NULL) return;
  Walk w;
  w.routine = r;
  for (a_constructor_init_ptr ci = fscope->variant.routine.constructor_inits; ci != NULL; ci = ci->next) {
    if (ci->compiler_generated || ci->use_field_initializer || ci->initializer == NULL) continue;
    w.dinit(ci->initializer);
    if (ci->kind != cik_field || !is_owner(ci->variant.field->type) || ci->initializer->kind != dik_expression) continue;
    an_expr_node_ptr x = implicit_off(ci->initializer->variant.expression);
    if (x != NULL && !owner_expr(x) && !is_null_type(x->type) && x->kind != enk_constant) {
      report(ci->ctor_init_range.start,
             "expected initialization of owner member variable with value of type 'gsl::owner<>'; got " +
                 quoted(x->type));
    }
  }
  w.stmts(fscope->assoc_block);
  scope_members(fscope);
}

static void routine_hook(a_routine_ptr r, a_type_ptr) { Walk::walk(r); }

static void type_hook(a_type_ptr t) {
  if (t->kind != tk_class && t->kind != tk_struct) return;
  a_class_type_supplement_ptr supp = class_type_supp(t);
  if (supp == NULL) return;
  for (an_il_entity_list_entry_ptr e = supp->member_declarations; e != NULL; e = e->next) {
    if (e->entity.kind == iek_routine && ((a_routine_ptr)e->entity.ptr)->special_kind == sfk_destructor &&
        !((a_routine_ptr)e->entity.ptr)->compiler_generated) {
      return;
    }
  }
  const char *n = tidy_name(&t->source_corresp);
  std::string name = n != NULL ? n : "";
  name = name.substr(0, name.find('<'));
  for (a_field_ptr f = t->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    a_line_number line = 0;
    if (!is_owner(f->type) || !tidy_in_primary(&f->source_corresp.decl_position, &line)) continue;
    report(f->source_corresp.decl_position,
           "member variable of type 'gsl::owner<>' requires the class '" + name +
               "' to implement a destructor to release the owned resource",
           "decl");
  }
}

static void scope_hook(a_scope_ptr s) {
  if (s->kind != sck_file && s->kind != sck_namespace) return;
  for (a_variable_ptr v = s->variables; v != NULL; v = v->next) variable(v);
}

static RegisterSem reg([] {
  SemExtension e;
  e.routine = routine_hook;
  e.type = type_hook;
  e.scope = scope_hook;
  return e;
}());

}  // namespace own

/* openmp-exception-escape.  EDG ignores OpenMP pragmas, so the structured
   block of each is found in the text: the statement starting on the next
   line of code. */
namespace omp {

struct Region {
  std::string directive;
  bool loop;
};

/* (line, column) of a structured block -> the directives in front of it. */
static std::map<std::pair<long, long>, std::vector<Region> > g_regions;
static std::set<std::string> g_read;

static void read_regions(const char *path) {
  if (path == NULL || !g_read.insert(path).second) return;
  FILE *f = fopen(path, "rb");
  if (f == NULL) return;
  std::string text;
  char buf[4096];
  for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
  fclose(f);
  std::vector<Region> pending;
  long line = 0;
  bool comment = false;
  for (size_t at = 0; at < text.size();) {
    size_t end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    std::string l = text.substr(at, end - at);
    at = end + 1;
    ++line;
    while (!l.empty() && l[l.size() - 1] == '\r') l.erase(l.size() - 1);
    size_t p = 0;
    for (;;) {
      if (comment) {
        const size_t c = l.find("*/", p);
        if (c == std::string::npos) {
          p = l.size();
          break;
        }
        comment = false;
        p = c + 2;
      }
      p = l.find_first_not_of(" \t", p);
      if (p == std::string::npos) p = l.size();
      if (l.compare(p, 2, "/*") != 0) break;
      comment = true;
      p += 2;
    }
    if (p >= l.size() || l.compare(p, 2, "//") == 0) continue;
    if (l[p] != '#') {
      if (!pending.empty()) g_regions[std::make_pair(line, (long)p + 1)] = pending;
      pending.clear();
      continue;
    }
    while (!l.empty() && l[l.size() - 1] == '\\' && at < text.size()) {
      end = text.find('\n', at);
      if (end == std::string::npos) end = text.size();
      l.erase(l.size() - 1);
      l += " " + text.substr(at, end - at);
      at = end + 1;
      ++line;
    }
    std::vector<std::string> words;
    std::string word;
    for (size_t i = p + 1; i <= l.size(); ++i) {
      if (i < l.size() && (isalnum((unsigned char)l[i]) || l[i] == '_')) {
        word += l[i];
        continue;
      }
      if (!word.empty()) words.push_back(word);
      word.clear();
      if (i < l.size() && l[i] != ' ' && l[i] != '\t') break;
    }
    if (words.size() < 3 || words[0] != "pragma" || words[1] != "omp") continue;
    static const char *const names[] = {"parallel", "for",      "sections", "section", "single",     "task",
                                        "taskgroup", "taskloop", "simd",    "critical", "master",     "masked",
                                        "ordered",   "target",   "teams",   "distribute", "loop",     "atomic"};
    Region r;
    r.loop = false;
    for (size_t i = 2; i < words.size(); ++i) {
      bool known = false;
      for (const char *n : names) known = known || words[i] == n;
      if (!known) break;
      r.directive += (r.directive.empty() ? "" : " ") + words[i];
      r.loop = r.loop || words[i] == "for" || words[i] == "simd" || words[i] == "taskloop" ||
               words[i] == "distribute" || words[i] == "loop";
    }
    if (!r.directive.empty() && r.directive != "atomic") pending.push_back(r);
  }
}

typedef std::set<a_type_ptr> Thrown;

static a_type_ptr plain(a_type_ptr t) {
  if (t == NULL) return NULL;
  return skip_typerefs(flow::deref_type(t));
}

static std::map<a_routine_ptr, Thrown> g_routines;
static std::set<a_routine_ptr> g_busy;

static Thrown of_routine(a_routine_ptr r);

struct Escape {
  Thrown out;

  void constant(a_constant_ptr c, const Thrown &handled) {
    if (c == NULL) return;
    if (c->kind == ck_dynamic_init) {
      dinit(c->variant.dynamic_init.ptr, handled);
    } else if (c->kind == ck_aggregate) {
      for (a_constant_ptr e = c->variant.aggregate.first_constant; e != NULL; e = e->next) constant(e, handled);
    }
  }
  void called(a_routine_ptr r) {
    const Thrown t = of_routine(r);
    out.insert(t.begin(), t.end());
  }
  void dinit(a_dynamic_init_ptr d, const Thrown &handled) {
    if (d == NULL) return;
    switch (d->kind) {
      case dik_expression:
      case dik_class_result_via_ctor:
        expr(d->variant.expression, handled);
        break;
      case dik_constructor:
        called(d->variant.constructor.ptr);
        for (an_expr_node_ptr a = d->variant.constructor.args; a != NULL; a = a->next) expr(a, handled);
        break;
      case dik_constant:
      case dik_nonconstant_aggregate:
        constant(d->variant.constant.ptr, handled);
        break;
      default:
        break;
    }
  }
  void expr(an_expr_node_ptr e, const Thrown &handled) {
    if (e == NULL) return;
    switch (e->kind) {
      case enk_temp_init:
        dinit(e->variant.init.dynamic_init, handled);
        break;
      case enk_object_lifetime:
        expr(e->variant.object_lifetime.expr, handled);
        break;
      case enk_new_delete:
        if (e->variant.new_delete != NULL) {
          for (an_expr_node_ptr a = e->variant.new_delete->arg; a != NULL; a = a->next) expr(a, handled);
          dinit(e->variant.new_delete->dynamic_init, handled);
        }
        break;
      case enk_throw:
        if (e->variant.throw_info == NULL) {
          out.insert(handled.begin(), handled.end());
        } else {
          dinit(e->variant.throw_info->dynamic_init, handled);
          a_type_ptr t = plain(e->variant.throw_info->type);
          if (t != NULL) out.insert(t);
        }
        break;
      case enk_condition:
        if (e->variant.condition != NULL) {
          stmts(e->variant.condition->initialization, handled);
          tidy_condition_decls(e->variant.condition->initialization,
                               [&](a_dynamic_init_ptr d) { dinit(d, handled); });
          dinit(e->variant.condition->dynamic_init, handled);
          expr(e->variant.condition->expr, handled);
        }
        break;
      case enk_statement:
        stmts(e->variant.statement, handled);
        break;
      case enk_operation: {
        flow::Call c;
        if (flow::call_of(e, c)) called(c.routine);
        for (an_expr_node_ptr o = e->variant.operation.operands; o != NULL; o = o->next) expr(o, handled);
        break;
      }
      default:
        break;
    }
  }
  void stmts(a_statement_ptr s, const Thrown &handled) {
    for (; s != NULL; s = s->next) one(s, handled);
  }
  void one(a_statement_ptr s, const Thrown &handled) {
    switch (s->kind) {
      case stmk_block:
        stmts(s->variant.block.statements, handled);
        break;
      case stmk_init:
        dinit(s->variant.dynamic_init, handled);
        break;
      case stmk_return:
        expr(s->expr, handled);
        dinit(s->variant.return_dynamic_init, handled);
        break;
      case stmk_if:
        expr(s->expr, handled);
        stmts(s->variant.if_stmt.then_statement, handled);
        stmts(s->variant.if_stmt.else_statement, handled);
        break;
      case stmk_while:
      case stmk_end_test_while:
        expr(s->expr, handled);
        stmts(s->variant.loop_statement, handled);
        break;
      case stmk_for:
        if (s->variant.for_loop.extra_info != NULL) {
          stmts(s->variant.for_loop.extra_info->initialization, handled);
          expr(s->variant.for_loop.extra_info->increment, handled);
        }
        expr(s->expr, handled);
        stmts(s->variant.for_loop.statement, handled);
        break;
      case stmk_range_based_for:
        stmts(s->variant.range_based_for_loop.statement, handled);
        break;
      case stmk_switch:
        expr(s->expr, handled);
        stmts(s->variant.switch_stmt.body_statement, handled);
        break;
      case stmk_try_block: {
        if (s->variant.try_block == NULL) break;
        Escape body;
        body.stmts(s->variant.try_block->statement, handled);
        Thrown left = body.out;
        for (a_handler_ptr h = s->variant.try_block->handlers; h != NULL; h = h->next) {
          a_type_ptr want = h->parameter != NULL ? plain(h->parameter->type) : NULL;
          Thrown caught;
          for (Thrown::iterator it = left.begin(); it != left.end();) {
            if (h->parameter == NULL || *it == want || (want != NULL && is_derived_from(*it, want))) {
              caught.insert(*it);
              it = left.erase(it);
            } else {
              ++it;
            }
          }
          stmts(h->statement, caught);
        }
        out.insert(left.begin(), left.end());
        break;
      }
      case stmk_expr:
        expr(s->expr, handled);
        break;
      default:
        break;
    }
  }
};

/* What a call of `r` may throw, from its body; an unknown one says nothing. */
static Thrown of_routine(a_routine_ptr r) {
  if (r == NULL || !r->defined || r->is_deleted || r->function_def_number == NULL_function_def_number) return Thrown();
  std::map<a_routine_ptr, Thrown>::iterator it = g_routines.find(r);
  if (it != g_routines.end()) return it->second;
  if (!g_busy.insert(r).second) return Thrown();
  Escape e;
  a_scope_ptr fscope = scope_for_routine_or_null(r);
  if (fscope != NULL) e.stmts(fscope->assoc_block, Thrown());
  g_busy.erase(r);
  g_routines[r] = e.out;
  return e.out;
}

static void statement_hook(a_statement_ptr s) {
  if (getenv("EDG_TIDY_OPENMP") == NULL || s->position.seq == 0) return;
  a_line_number line = 0;
  a_source_position pos = s->position;
  if (!tidy_in_primary(&pos, &line)) return;
  a_const_char *fname = NULL, *full = NULL;
  a_boolean at_end = FALSE;
  a_line_number physical = 0;
  conv_seq_to_file_and_line(pos.seq, &fname, &full, &physical, &at_end);
  read_regions(full);
  const long col = (long)g_columns.byte_col((uint32_t)line, (uint32_t)pos.column);
  std::map<std::pair<long, long>, std::vector<Region> >::iterator it = g_regions.find(std::make_pair((long)line, col));
  if (it == g_regions.end()) return;
  Escape e;
  e.one(s, Thrown());
  static const std::set<std::string> ignored = bp::name_set("openmp-exception-escape", "IgnoredExceptions", "");
  for (Thrown::iterator t = e.out.begin(); t != e.out.end();) {
    t = bp::ignored_exception(ignored, *t) ? e.out.erase(t) : std::next(t);
  }
  if (e.out.empty()) return;
  for (const Region &r : it->second) {
    a_source_position at = s->position;
    if (r.loop && s->kind == stmk_for && s->variant.for_loop.statement != NULL) {
      at = s->variant.for_loop.statement->position;
    }
    const std::string msg = "an exception thrown inside of the OpenMP '" + r.directive +
                            "' region is not caught in that same region";
    tidy_report(&at, "openmp-exception-escape", msg.c_str());
  }
}

static RegisterSem reg([] {
  SemExtension e;
  e.statement = statement_hook;
  return e;
}());

}  // namespace omp
