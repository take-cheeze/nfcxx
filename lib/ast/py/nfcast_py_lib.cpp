// nfcast-py: built-in types, functions and methods; the prelude (helpers written in Python).
//
// A built-in that needs to call Python (a key function, iterating a generator) does not call it from C: it hands the work
// to a prelude function with a tail call (NRes::Internal), so that the Python it runs can suspend like any other.
#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdio>

#include "nfcast_py_impl.hpp"

namespace nfcast {
namespace py {

int str_to_int_code(std::string_view s, int base, std::int64_t& out);
int getitem_builtin(StateImpl* I, Value o, Value k, Value& out);
bool slice_indices(StateImpl* I, Slice* s, std::int64_t len, std::int64_t& start, std::int64_t& stop, std::int64_t& step, std::int64_t& n);

#define NATIVE(name) static NRes name(State& S, const CallArgs& a, void* data)
#define II (S.I)
#define UNUSED (void)data

namespace {

bool check_args(StateImpl* I, const CallArgs& a, const char* fname, int mn, int mx, bool kw_ok = false) {
  if (!kw_ok && a.nkw) {
    I->raise_fmt(I->e_type, "%s() takes no keyword arguments", fname);
    return false;
  }
  if (a.npos < mn || (mx >= 0 && a.npos > mx)) {
    if (mn == mx)
      I->raise_fmt(I->e_type, "%s() takes exactly %d argument%s (%d given)", fname, mn, mn == 1 ? "" : "s", a.npos);
    else if (a.npos < mn)
      I->raise_fmt(I->e_type, "%s expected at least %d argument%s, got %d", fname, mn, mn == 1 ? "" : "s", a.npos);
    else
      I->raise_fmt(I->e_type, "%s expected at most %d argument%s, got %d", fname, mx, mx == 1 ? "" : "s", a.npos);
    return false;
  }
  return true;
}

// keyword or positional argument K / NAME
Value arg_or_kw(const CallArgs& a, int k, const char* name) {
  if (k < a.npos) return a.pos[k];
  return a.kw(name);
}

bool unknown_kw(StateImpl* I, const CallArgs& a, const char* fname, std::initializer_list<const char*> allowed) {
  for (int k = 0; k < a.nkw; k++) {
    bool ok = false;
    for (const char* n : allowed)
      if (as_str(a.kwnames[k])->s == n) ok = true;
    if (!ok) {
      I->raise_fmt(I->e_type, "%s() got an unexpected keyword argument '%s'", fname, as_str(a.kwnames[k])->s.c_str());
      return true;
    }
  }
  return false;
}

Value S_(StateImpl* I, std::string_view s) { return vobj(I->new_str(s)); }

NRes ret_str(StateImpl* I, const std::string& s) { return NRes::ret(vobj(I->new_str(s))); }

bool get_int(StateImpl* I, Value v, std::int64_t& out, const char* what = nullptr) {
  if (v.is_int()) {
    out = v.i;
    return true;
  }
  I->raise_fmt(I->e_type, "'%s' object cannot be interpreted as an integer", I->tname(v));
  (void)what;
  return false;
}

// stable merge sort with a comparator that may fail (returns -1)
bool merge_sort(std::vector<std::size_t>& idx, const std::function<int(std::size_t, std::size_t)>& lt) {
  std::size_t n = idx.size();
  std::vector<std::size_t> tmp(n);
  for (std::size_t w = 1; w < n; w *= 2) {
    for (std::size_t lo = 0; lo < n; lo += 2 * w) {
      std::size_t mid = std::min(lo + w, n), hi = std::min(lo + 2 * w, n);
      std::size_t i = lo, j = mid, k = lo;
      while (i < mid && j < hi) {
        int r = lt(idx[j], idx[i]);
        if (r < 0) return false;
        if (r)
          tmp[k++] = idx[j++];
        else
          tmp[k++] = idx[i++];
      }
      while (i < mid) tmp[k++] = idx[i++];
      while (j < hi) tmp[k++] = idx[j++];
    }
    idx.swap(tmp);
  }
  return true;
}

bool sort_values(StateImpl* I, std::vector<Value>& v, const std::vector<Value>* keys, bool reverse) {
  std::vector<std::size_t> idx(v.size());
  for (std::size_t k = 0; k < idx.size(); k++) idx[k] = k;
  const std::vector<Value>& kv = keys ? *keys : v;
  bool ok = merge_sort(idx, [&](std::size_t x, std::size_t y) { return reverse ? I->cmp_lt(kv[y], kv[x]) : I->cmp_lt(kv[x], kv[y]); });
  if (!ok) return false;
  std::vector<Value> out;
  out.reserve(v.size());
  for (std::size_t k : idx) out.push_back(v[k]);
  v.swap(out);
  return true;
}

}  // namespace

// ---- iteration ---------------------------------------------------------------------------------------------------------------
bool StateImpl::is_native_iterable(Value v) {
  if (v.t != T_OBJ) return false;
  switch (v.o->kind) {
    case K_LIST:
    case K_TUPLE:
    case K_STR:
    case K_DICT:
    case K_SET:
    case K_RANGE:
    case K_VIEW:
    case K_ITER:
      return true;
    default:
      return false;
  }
}

Value StateImpl::get_iter_native(Value v) {
  if (v.t != T_OBJ) return Value::null();
  if (v.o->kind == K_ITER) return v;
  Iter* it = nullptr;
  auto mk = [&](IterKind k, Value src) {
    it = alloc<Iter>(K_ITER);
    it->ik = k;
    it->src = src;
    it->i = 0;
    it->aux = 0;
    it->snap = 0;
  };
  switch (v.o->kind) {
    case K_LIST:
    case K_TUPLE: mk(I_SEQ, v); break;
    case K_STR: mk(I_STR, v); break;
    case K_DICT:
    case K_SET:
      mk(I_DICT_K, v);
      it->snap = static_cast<Dict*>(v.o)->used;
      break;
    case K_VIEW: {
      View* vw = static_cast<View*>(v.o);
      mk(vw->ik, vobj(vw->d));
      it->snap = vw->d->used;
      break;
    }
    case K_RANGE: {
      Range* r = static_cast<Range*>(v.o);
      mk(I_RANGE, v);
      it->i = r->start;
      it->aux = r->len();
      break;
    }
    default:
      return Value::null();
  }
  return vobj(it);
}

bool StateImpl::iter_native(Value v, Value& out, bool& done) {
  Iter* it = static_cast<Iter*>(v.o);
  done = false;
  switch (it->ik) {
    case I_SEQ: {
      auto& xs = is_kind(it->src, K_LIST) ? static_cast<List*>(it->src.o)->v : static_cast<Tuple*>(it->src.o)->v;
      if (it->i >= static_cast<std::int64_t>(xs.size())) {
        done = true;
        return true;
      }
      out = xs[it->i++];
      return true;
    }
    case I_REV: {
      auto& xs = is_kind(it->src, K_LIST) ? static_cast<List*>(it->src.o)->v : static_cast<Tuple*>(it->src.o)->v;
      if (it->i < 0 || it->i >= static_cast<std::int64_t>(xs.size())) {
        done = true;
        return true;
      }
      out = xs[it->i--];
      return true;
    }
    case I_STR: {
      Str* s = as_str(it->src);
      std::size_t p = static_cast<std::size_t>(it->i);
      if (p >= s->s.size()) {
        done = true;
        return true;
      }
      std::size_t b = p;
      utf8_get(s->s, p);
      it->i = static_cast<std::int64_t>(p);
      out = p - b == 1 ? vobj(intern(std::string_view(s->s).substr(b, 1))) : vobj(new_str(std::string_view(s->s).substr(b, p - b)));
      return true;
    }
    case I_DICT_K:
    case I_DICT_V:
    case I_DICT_I: {
      Dict* d = static_cast<Dict*>(it->src.o);
      if (d->used != it->snap) {
        raise(e_runtime, d->kind == K_SET ? "Set changed size during iteration" : "dictionary changed size during iteration");
        return false;
      }
      while (it->i < static_cast<std::int64_t>(d->e.size()) && d->e[it->i].k.is_null()) it->i++;
      if (it->i >= static_cast<std::int64_t>(d->e.size())) {
        done = true;
        return true;
      }
      DEntry& e = d->e[it->i++];
      out = it->ik == I_DICT_K ? e.k : it->ik == I_DICT_V ? e.v : mk_tuple({e.k, e.v});
      return true;
    }
    case I_RANGE: {
      Range* r = static_cast<Range*>(it->src.o);
      if (it->aux <= 0) {
        done = true;
        return true;
      }
      out = Value::integer(it->i);
      it->i += r->step;
      it->aux--;
      return true;
    }
    case I_ZIP: {
      if (it->subs.empty()) {
        done = true;
        return true;
      }
      Tuple* t = new_tuple();
      for (Value& s : it->subs) {
        Value x;
        bool d2;
        if (!iter_native(s, x, d2)) return false;
        if (d2) {
          done = true;
          return true;
        }
        t->v.push_back(x);
      }
      out = vobj(t);
      return true;
    }
    case I_ENUM: {
      Value x;
      bool d2;
      if (!iter_native(it->subs[0], x, d2)) return false;
      if (d2) {
        done = true;
        return true;
      }
      out = mk_tuple({Value::integer(it->aux++), x});
      return true;
    }
  }
  done = true;
  return true;
}

bool StateImpl::to_vector(Value v, std::vector<Value>& out) {
  if (is_kind(v, K_LIST)) {
    out = static_cast<List*>(v.o)->v;
    return true;
  }
  if (is_kind(v, K_TUPLE)) {
    out = static_cast<Tuple*>(v.o)->v;
    return true;
  }
  Value it = get_iter_native(v);
  if (it.is_null()) {
    raise_fmt(e_type, "'%s' object is not iterable", tname(v));
    return false;
  }
  for (;;) {
    Value x;
    bool done;
    if (!iter_native(it, x, done)) return false;
    if (done) return true;
    // list(range(10**12)) must stop at the limit, not at the allocator
    if (out.size() == out.capacity() && !reserve((out.size() + 1) * std::uint64_t(sizeof(Value)))) return false;
    out.push_back(x);
  }
}

Value StateImpl::prelude_fn(const char* name) { return dict_get_str(prelude, intern(name)); }

NRes StateImpl::tail_call(Value fn, std::vector<Value> args) {
  req = RQ_TAILCALL;
  req_fn = fn;
  req_args = std::move(args);
  req_kwn.clear();
  req_kwv.clear();
  return NRes{NRes::Internal, Value()};
}

NRes StateImpl::resume_gen(Gen* g, Value v, SendMode m, RetKind how, Value aux) {
  req = RQ_GEN;
  req_gen = g;
  req_val = v;
  req_mode = m;
  req_ret = how;
  req_aux = aux;
  return NRes{NRes::Internal, Value()};
}

// ---- builtins ----------------------------------------------------------------------------------------------------------------
NATIVE(bi_print) {
  UNUSED;
  StateImpl* I = II;
  if (unknown_kw(I, a, "print", {"sep", "end", "file", "flush"})) return NRes::err();
  Value sep = a.kw("sep"), end = a.kw("end");
  std::string out;
  for (int k = 0; k < a.npos; k++) {
    if (k) out += sep.is_null() || sep.is_none() ? " " : as_str(sep)->s;
    if (!I->str(a.pos[k], out)) return NRes::err();
  }
  out += end.is_null() || end.is_none() ? "\n" : as_str(end)->s;
  Value file = a.kw("file");
  if (!file.is_null() && !file.is_none()) {
    Value w;
    if (!I->getattr(file, I->intern("write"), w)) return NRes::err();
    Value r;
    if (!I->call_nested(w, {vobj(I->new_str(out))}, r)) return NRes::err();
    return NRes::ret(Value());
  }
  S.out(out);
  return NRes::ret(Value());
}

NATIVE(bi_len) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "len", 1, 1)) return NRes::err();
  Value v = a.pos[0];
  if (v.t == T_OBJ) {
    switch (v.o->kind) {
      case K_STR: return NRes::ret(Value::integer(I->str_len(as_str(v))));
      case K_LIST: return NRes::ret(Value::integer(static_cast<std::int64_t>(static_cast<List*>(v.o)->v.size())));
      case K_TUPLE: return NRes::ret(Value::integer(static_cast<std::int64_t>(static_cast<Tuple*>(v.o)->v.size())));
      case K_DICT:
      case K_SET: return NRes::ret(Value::integer(static_cast<std::int64_t>(static_cast<Dict*>(v.o)->used)));
      case K_VIEW: return NRes::ret(Value::integer(static_cast<std::int64_t>(static_cast<View*>(v.o)->d->used)));
      case K_RANGE: return NRes::ret(Value::integer(static_cast<Range*>(v.o)->len()));
      case K_INST: {
        Value m = I->lookup_type(I->type_of(v), I->s_len);
        if (!m.is_null()) return I->tail_call(m, {v});
        break;
      }
      case K_HOST: {
        Value m;
        bool found;
        if (!I->getattr_opt(v, I->s_len, m, found)) return NRes::err();
        if (found) return I->tail_call(m, {});
        break;
      }
      default: break;
    }
  }
  return I->raise_fmt(I->e_type, "object of type '%s' has no len()", I->tname(v));
}

NATIVE(bi_range) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "range", 1, 3)) return NRes::err();
  std::int64_t st = 0, sp, step = 1;
  for (int k = 0; k < a.npos; k++)
    if (!a.pos[k].is_int()) return I->raise_fmt(I->e_type, "'%s' object cannot be interpreted as an integer", I->tname(a.pos[k]));
  if (a.npos == 1) {
    sp = a.pos[0].i;
  } else {
    st = a.pos[0].i;
    sp = a.pos[1].i;
    if (a.npos == 3) step = a.pos[2].i;
  }
  if (step == 0) return I->raise(I->e_value, "range() arg 3 must not be zero");
  Range* r = I->alloc<Range>(K_RANGE);
  r->start = st;
  r->stop = sp;
  r->step = step;
  return NRes::ret(vobj(r));
}

NATIVE(bi_enumerate) {
  UNUSED;
  StateImpl* I = II;
  if (unknown_kw(I, a, "enumerate", {"start"})) return NRes::err();
  if (a.npos < 1 || a.npos > 2) return I->raise(I->e_type, "enumerate() takes at most 2 arguments");
  Value start = a.npos > 1 ? a.pos[1] : a.kw("start");
  std::int64_t s0 = 0;
  if (!start.is_null() && !get_int(I, start, s0)) return NRes::err();
  if (!I->is_native_iterable(a.pos[0])) return I->tail_call(I->prelude_fn("_enumerate"), {a.pos[0], Value::integer(s0)});
  Iter* it = I->alloc<Iter>(K_ITER);
  it->ik = I_ENUM;
  it->src = Value();
  it->i = 0;
  it->aux = s0;
  it->snap = 0;
  it->subs.push_back(I->get_iter_native(a.pos[0]));
  return NRes::ret(vobj(it));
}

NATIVE(bi_zip) {
  UNUSED;
  StateImpl* I = II;
  if (unknown_kw(I, a, "zip", {"strict"})) return NRes::err();
  for (int k = 0; k < a.npos; k++)
    if (!I->is_native_iterable(a.pos[k])) return I->tail_call(I->prelude_fn("_zip"), std::vector<Value>(a.pos, a.pos + a.npos));
  Iter* it = I->alloc<Iter>(K_ITER);
  it->ik = I_ZIP;
  it->src = Value();
  it->i = 0;
  it->aux = 0;
  it->snap = 0;
  for (int k = 0; k < a.npos; k++) it->subs.push_back(I->get_iter_native(a.pos[k]));
  return NRes::ret(vobj(it));
}

NATIVE(bi_reversed) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "reversed", 1, 1)) return NRes::err();
  Value v = a.pos[0];
  if (is_kind(v, K_LIST) || is_kind(v, K_TUPLE)) {
    Iter* it = I->alloc<Iter>(K_ITER);
    it->ik = I_REV;
    it->src = v;
    it->i = static_cast<std::int64_t>(is_kind(v, K_LIST) ? static_cast<List*>(v.o)->v.size() : static_cast<Tuple*>(v.o)->v.size()) - 1;
    it->aux = 0;
    it->snap = 0;
    return NRes::ret(vobj(it));
  }
  if (is_kind(v, K_RANGE)) {
    Range* r = static_cast<Range*>(v.o);
    Range* nr = I->alloc<Range>(K_RANGE);
    std::int64_t n = r->len();
    nr->start = r->start + (n - 1) * r->step;
    nr->step = -r->step;
    nr->stop = r->start - r->step;
    return NRes::ret(I->get_iter_native(vobj(nr)));
  }
  if (is_kind(v, K_STR) || is_kind(v, K_DICT) || is_kind(v, K_VIEW)) {
    std::vector<Value> xs;
    if (!I->to_vector(v, xs)) return NRes::err();
    std::reverse(xs.begin(), xs.end());
    List* l = I->new_list();
    l->v.swap(xs);
    return NRes::ret(I->get_iter_native(vobj(l)));
  }
  if (is_kind(v, K_INST)) {
    Value m = I->lookup_type(I->type_of(v), I->intern("__reversed__"));
    if (!m.is_null()) return I->tail_call(m, {v});
  }
  return I->raise_fmt(I->e_type, "'%s' object is not reversible", I->tname(v));
}

NATIVE(bi_iter) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "iter", 1, 1)) return NRes::err();
  Value v = a.pos[0];
  if (is_kind(v, K_GEN) || is_kind(v, K_ITER)) return NRes::ret(v);
  Value it = I->get_iter_native(v);
  if (!it.is_null()) return NRes::ret(it);
  if (is_kind(v, K_INST)) {
    Value m = I->lookup_type(I->type_of(v), I->s_iter);
    if (!m.is_null()) return I->tail_call(m, {v});
  }
  return I->raise_fmt(I->e_type, "'%s' object is not iterable", I->tname(v));
}

NATIVE(bi_next) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "next", 1, 2)) return NRes::err();
  Value v = a.pos[0];
  if (is_kind(v, K_ITER)) {
    Value out;
    bool done;
    if (!I->iter_native(v, out, done)) return NRes::err();
    if (!done) return NRes::ret(out);
    if (a.npos > 1) return NRes::ret(a.pos[1]);
    I->exc = vobj(I->new_inst(I->e_stop));
    return NRes::err();
  }
  if (is_kind(v, K_GEN)) return I->resume_gen(static_cast<Gen*>(v.o), Value(), SM_SEND, a.npos > 1 ? R_GEN_DEF : R_GEN_NEXT, a.npos > 1 ? a.pos[1] : Value());
  if (is_kind(v, K_INST) || is_kind(v, K_HOST)) {
    if (a.npos > 1) return I->tail_call(I->prelude_fn("_next_default"), {v, a.pos[1]});
    Value m;
    if (!I->getattr(v, I->s_next, m)) return NRes::err();
    return I->tail_call(m, {});
  }
  return I->raise_fmt(I->e_type, "'%s' object is not an iterator", I->tname(v));
}

NATIVE(bi_sorted) {
  UNUSED;
  StateImpl* I = II;
  if (unknown_kw(I, a, "sorted", {"key", "reverse"})) return NRes::err();
  if (a.npos != 1) return I->raise_fmt(I->e_type, "sorted expected 1 argument, got %d", a.npos);
  Value key = a.kw("key"), rev = a.kw("reverse");
  bool reverse = false;
  if (!rev.is_null()) {
    bool ok;
    reverse = I->truthy(rev, ok);
  }
  if ((key.is_null() || key.is_none()) && I->is_native_iterable(a.pos[0])) {
    std::vector<Value> v;
    if (!I->to_vector(a.pos[0], v)) return NRes::err();
    if (!sort_values(I, v, nullptr, reverse)) return NRes::err();
    List* l = I->new_list();
    l->v.swap(v);
    return NRes::ret(vobj(l));
  }
  return I->tail_call(I->prelude_fn("_sorted"), {a.pos[0], key.is_null() ? Value() : key, Value::boolean(reverse)});
}

static NRes minmax(State& S, const CallArgs& a, bool ismax) {
  StateImpl* I = II;
  const char* nm = ismax ? "max" : "min";
  if (unknown_kw(I, a, nm, {"key", "default"})) return NRes::err();
  if (a.npos == 0) return I->raise_fmt(I->e_type, "%s expected at least 1 argument, got 0", nm);
  Value key = a.kw("key"), def = a.kw("default");
  bool has_key = !key.is_null() && !key.is_none();
  std::vector<Value> items;
  if (a.npos == 1) {
    if (!has_key && I->is_native_iterable(a.pos[0])) {
      if (!I->to_vector(a.pos[0], items)) return NRes::err();
    } else {
      if (a.pos[0].t != T_OBJ || (!I->is_native_iterable(a.pos[0]) && !is_kind(a.pos[0], K_GEN) && !is_kind(a.pos[0], K_INST)))
        return I->raise_fmt(I->e_type, "'%s' object is not iterable", I->tname(a.pos[0]));
      return I->tail_call(I->prelude_fn("_minmax"),
                          {a.pos[0], has_key ? key : Value(), def.is_null() ? Value() : def, Value::boolean(!def.is_null()), Value::boolean(ismax)});
    }
  } else {
    if (!def.is_null()) return I->raise_fmt(I->e_type, "Cannot specify a default for %s() with multiple positional arguments", nm);
    items.assign(a.pos, a.pos + a.npos);
    if (has_key) {
      List* l = I->new_list();
      l->v = items;
      return I->tail_call(I->prelude_fn("_minmax"), {vobj(l), key, Value(), Value::boolean(false), Value::boolean(ismax)});
    }
  }
  if (items.empty()) {
    if (!def.is_null()) return NRes::ret(def);
    return I->raise_fmt(I->e_value, "%s() iterable argument is empty", nm);
  }
  Value best = items[0];
  for (std::size_t k = 1; k < items.size(); k++) {
    int r = ismax ? I->cmp_lt(best, items[k]) : I->cmp_lt(items[k], best);
    if (r < 0) return NRes::err();
    if (r) best = items[k];
  }
  return NRes::ret(best);
}
NATIVE(bi_min) {
  UNUSED;
  return minmax(S, a, false);
}
NATIVE(bi_max) {
  UNUSED;
  return minmax(S, a, true);
}

NATIVE(bi_sum) {
  UNUSED;
  StateImpl* I = II;
  if (unknown_kw(I, a, "sum", {"start"})) return NRes::err();
  if (a.npos < 1 || a.npos > 2) return I->raise_fmt(I->e_type, "sum() takes at most 2 arguments (%d given)", a.npos);
  Value start = a.npos > 1 ? a.pos[1] : a.kw("start");
  if (start.is_null()) start = Value::integer(0);
  if (is_kind(start, K_STR)) return I->raise(I->e_type, "sum() can't sum strings [use ''.join(seq) instead]");
  if (!I->is_native_iterable(a.pos[0])) {
    if (!is_kind(a.pos[0], K_GEN) && !is_kind(a.pos[0], K_INST)) return I->raise_fmt(I->e_type, "'%s' object is not iterable", I->tname(a.pos[0]));
    return I->tail_call(I->prelude_fn("_sum"), {a.pos[0], start});
  }
  std::vector<Value> items;
  if (!I->to_vector(a.pos[0], items)) return NRes::err();
  extern int binop_builtin(StateImpl * I, int op, Value a, Value b, Value& out, bool inplace);
  Value acc = start;
  for (std::size_t k = 0; k < items.size(); k++) {
    Value r;
    int s = binop_builtin(I, B_ADD, acc, items[k], r, false);
    if (s == 1) return NRes::err();
    if (s == 2) {
      // an instance with __add__: the rest in Python
      List* rest = I->new_list();
      rest->v.assign(items.begin() + k, items.end());
      return I->tail_call(I->prelude_fn("_sum"), {vobj(rest), acc});
    }
    acc = r;
  }
  return NRes::ret(acc);
}

static NRes anyall(State& S, const CallArgs& a, bool isany) {
  StateImpl* I = II;
  if (!check_args(I, a, isany ? "any" : "all", 1, 1)) return NRes::err();
  if (!I->is_native_iterable(a.pos[0])) {
    if (!is_kind(a.pos[0], K_GEN) && !is_kind(a.pos[0], K_INST)) return I->raise_fmt(I->e_type, "'%s' object is not iterable", I->tname(a.pos[0]));
    return I->tail_call(I->prelude_fn(isany ? "_any" : "_all"), {a.pos[0]});
  }
  std::vector<Value> items;
  if (!I->to_vector(a.pos[0], items)) return NRes::err();
  for (Value& v : items) {
    bool ok;
    bool t = I->truthy(v, ok);
    if (!ok) return NRes::err();
    if (t == isany) return NRes::ret(Value::boolean(isany));
  }
  return NRes::ret(Value::boolean(!isany));
}
NATIVE(bi_any) {
  UNUSED;
  return anyall(S, a, true);
}
NATIVE(bi_all) {
  UNUSED;
  return anyall(S, a, false);
}

NATIVE(bi_abs) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "abs", 1, 1)) return NRes::err();
  Value v = a.pos[0];
  if (v.is_int()) {
    if (v.i == INT64_MIN) return NRes::ret(make_big(I, false, std::vector<std::uint32_t>{0, 0x80000000u}));
    return NRes::ret(Value::integer(v.i < 0 ? -v.i : v.i));
  }
  if (is_big(v)) {
    Big* bg = static_cast<Big*>(v.o);
    return NRes::ret(make_big(I, false, bg->limbs));
  }
  if (v.t == T_FLOAT) return NRes::ret(Value::number(std::fabs(v.d)));
  if (is_kind(v, K_INST)) {
    Value m = I->lookup_type(I->type_of(v), I->s_abs);
    if (!m.is_null()) return I->tail_call(m, {v});
  }
  return I->raise_fmt(I->e_type, "bad operand type for abs(): '%s'", I->tname(v));
}

NATIVE(bi_isinstance) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "isinstance", 2, 2)) return NRes::err();
  Type* t = I->type_of(a.pos[0]);
  auto one = [&](Value c, bool& r) -> bool {
    if (!is_kind(c, K_TYPE)) {
      I->raise(I->e_type, "isinstance() arg 2 must be a type, a tuple of types, or a union");
      return false;
    }
    if (I->is_subtype(t, static_cast<Type*>(c.o))) r = true;
    return true;
  };
  bool r = false;
  if (is_kind(a.pos[1], K_TUPLE)) {
    for (Value& c : static_cast<Tuple*>(a.pos[1].o)->v)
      if (!one(c, r)) return NRes::err();
  } else if (!one(a.pos[1], r)) {
    return NRes::err();
  }
  return NRes::ret(Value::boolean(r));
}

NATIVE(bi_issubclass) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "issubclass", 2, 2)) return NRes::err();
  if (!is_kind(a.pos[0], K_TYPE)) return I->raise(I->e_type, "issubclass() arg 1 must be a class");
  Type* t = static_cast<Type*>(a.pos[0].o);
  bool r = false;
  auto one = [&](Value c) -> bool {
    if (!is_kind(c, K_TYPE)) {
      I->raise(I->e_type, "issubclass() arg 2 must be a class, a tuple of classes, or a union");
      return false;
    }
    if (I->is_subtype(t, static_cast<Type*>(c.o))) r = true;
    return true;
  };
  if (is_kind(a.pos[1], K_TUPLE)) {
    for (Value& c : static_cast<Tuple*>(a.pos[1].o)->v)
      if (!one(c)) return NRes::err();
  } else if (!one(a.pos[1])) {
    return NRes::err();
  }
  return NRes::ret(Value::boolean(r));
}

NATIVE(bi_repr) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "repr", 1, 1)) return NRes::err();
  std::string s;
  if (!I->repr(a.pos[0], s)) return NRes::err();
  return ret_str(I, s);
}

NATIVE(bi_round) {
  UNUSED;
  StateImpl* I = II;
  if (unknown_kw(I, a, "round", {"ndigits"})) return NRes::err();
  if (a.npos < 1 || a.npos > 2) return I->raise(I->e_type, "round() takes at most 2 arguments");
  Value x = a.pos[0];
  Value nd = a.npos > 1 ? a.pos[1] : a.kw("ndigits");
  bool has_nd = !nd.is_null() && !nd.is_none();
  if (has_nd && !nd.is_int()) return I->raise_fmt(I->e_type, "'%s' object cannot be interpreted as an integer", I->tname(nd));
  if (x.is_int()) {
    if (!has_nd || nd.i >= 0) return NRes::ret(Value::integer(x.i));
    std::int64_t p = 1;
    for (std::int64_t k = 0; k < -nd.i && k < 19; k++) p *= 10;
    std::int64_t q = x.i / p, r = x.i % p;
    if (r < 0) {
      q -= 1;
      r += p;
    }
    if (2 * r > p || (2 * r == p && (q & 1))) q += 1;
    return NRes::ret(Value::integer(q * p));
  }
  if (x.t == T_FLOAT) {
    double d = x.d;
    if (!has_nd) {
      if (std::isnan(d)) return I->raise(I->e_value, "cannot convert float NaN to integer");
      if (std::isinf(d)) return I->raise(I->e_overflow, "cannot convert float infinity to integer");
      double r = std::nearbyint(d);
      if (std::fabs(r) >= 9.2e18) return I->raise(I->e_overflow, "integer overflow (bigints are not supported yet)");
      return NRes::ret(Value::integer(static_cast<std::int64_t>(r)));
    }
    if (std::isnan(d) || std::isinf(d)) return NRes::ret(x);
    std::int64_t n = nd.i;
    if (n > 300) return NRes::ret(x);
    if (n >= 0) {
      char buf[512];
      snprintf(buf, sizeof buf, "%.*f", static_cast<int>(n), d);
      return NRes::ret(Value::number(strtod(buf, nullptr)));
    }
    double p = std::pow(10.0, static_cast<double>(-n));
    double y = std::nearbyint(d / p) * p;
    return NRes::ret(Value::number(y));
  }
  if (is_kind(x, K_INST)) {
    Value m = I->lookup_type(I->type_of(x), I->intern("__round__"));
    if (!m.is_null()) return has_nd ? I->tail_call(m, {x, nd}) : I->tail_call(m, {x});
  }
  return I->raise_fmt(I->e_type, "type %s doesn't define __round__ method", I->tname(x));
}

NATIVE(bi_hasattr) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "hasattr", 2, 2)) return NRes::err();
  if (!is_kind(a.pos[1], K_STR)) return I->raise(I->e_type, "hasattr(): attribute name must be string");
  Value out;
  bool found;
  if (!I->getattr_opt(a.pos[0], I->intern(as_str(a.pos[1])->s), out, found)) {
    if (is_kind(I->exc, K_INST) && I->is_subtype(static_cast<Inst*>(I->exc.o)->type, I->e_attr)) {
      I->exc = Value::null();
      return NRes::ret(Value::boolean(false));
    }
    return NRes::err();
  }
  return NRes::ret(Value::boolean(found));
}

NATIVE(bi_getattr) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "getattr", 2, 3)) return NRes::err();
  if (!is_kind(a.pos[1], K_STR)) return I->raise(I->e_type, "attribute name must be string");
  Str* nm = I->intern(as_str(a.pos[1])->s);
  if (a.npos == 3) {
    Value out;
    bool found;
    if (!I->getattr_opt(a.pos[0], nm, out, found)) {
      if (is_kind(I->exc, K_INST) && I->is_subtype(static_cast<Inst*>(I->exc.o)->type, I->e_attr)) {
        I->exc = Value::null();
        return NRes::ret(a.pos[2]);
      }
      return NRes::err();
    }
    return NRes::ret(found ? out : a.pos[2]);
  }
  Value out;
  if (!I->getattr(a.pos[0], nm, out)) return NRes::err();
  return NRes::ret(out);
}

NATIVE(bi_setattr) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "setattr", 3, 3)) return NRes::err();
  if (!is_kind(a.pos[1], K_STR)) return I->raise(I->e_type, "attribute name must be string");
  if (!I->setattr(a.pos[0], I->intern(as_str(a.pos[1])->s), a.pos[2])) return NRes::err();
  return NRes::ret(Value());
}

NATIVE(bi_delattr) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "delattr", 2, 2)) return NRes::err();
  if (!is_kind(a.pos[1], K_STR)) return I->raise(I->e_type, "attribute name must be string");
  if (!I->delattr(a.pos[0], I->intern(as_str(a.pos[1])->s))) return NRes::err();
  return NRes::ret(Value());
}

NATIVE(bi_id) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "id", 1, 1)) return NRes::err();
  Value v = a.pos[0];
  if (v.t == T_OBJ) return NRes::ret(Value::integer(static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(v.o))));
  return NRes::ret(Value::integer(v.i * 2 + v.t));
}

NATIVE(bi_hash) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "hash", 1, 1)) return NRes::err();
  std::uint32_t h;
  if (!I->hash(a.pos[0], h)) return NRes::err();
  if (a.pos[0].is_int()) return NRes::ret(Value::integer(a.pos[0].i));
  if (a.pos[0].t == T_FLOAT && a.pos[0].d == std::floor(a.pos[0].d) && std::fabs(a.pos[0].d) < 9.2e18)
    return NRes::ret(Value::integer(static_cast<std::int64_t>(a.pos[0].d)));
  return NRes::ret(Value::integer(static_cast<std::int64_t>(h)));
}

NATIVE(bi_chr) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "chr", 1, 1)) return NRes::err();
  std::int64_t c;
  if (!get_int(I, a.pos[0], c)) return NRes::err();
  if (c < 0 || c > 0x10FFFF) return I->raise(I->e_value, "chr() arg not in range(0x110000)");
  std::string s;
  utf8_put(s, static_cast<std::uint32_t>(c));
  return ret_str(I, s);
}

NATIVE(bi_ord) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "ord", 1, 1)) return NRes::err();
  if (!is_kind(a.pos[0], K_STR)) return I->raise_fmt(I->e_type, "ord() expected string of length 1, but %s found", I->tname(a.pos[0]));
  Str* s = as_str(a.pos[0]);
  std::int64_t n = I->str_len(s);
  if (n != 1) return I->raise_fmt(I->e_type, "ord() expected a character, but string of length %" PRId64 " found", n);
  std::size_t p = 0;
  return NRes::ret(Value::integer(utf8_get(s->s, p)));
}

static NRes radix(State& S, const CallArgs& a, const char* nm, char type) {
  StateImpl* I = II;
  if (!check_args(I, a, nm, 1, 1)) return NRes::err();
  if (!a.pos[0].is_int()) return I->raise_fmt(I->e_type, "'%s' object cannot be interpreted as an integer", I->tname(a.pos[0]));
  std::string out;
  char spec[3] = {'#', type, 0};
  if (!format_spec(I, a.pos[0], spec, out)) return NRes::err();
  return ret_str(I, out);
}
NATIVE(bi_hex) {
  UNUSED;
  return radix(S, a, "hex", 'x');
}
NATIVE(bi_oct) {
  UNUSED;
  return radix(S, a, "oct", 'o');
}
NATIVE(bi_bin) {
  UNUSED;
  return radix(S, a, "bin", 'b');
}

NATIVE(bi_divmod) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "divmod", 2, 2)) return NRes::err();
  extern int binop_builtin(StateImpl * I, int op, Value a, Value b, Value& out, bool inplace);
  Value q, r;
  if (binop_builtin(I, B_FLOORDIV, a.pos[0], a.pos[1], q, false) != 0) {
    if (I->exc.is_null()) I->raise_fmt(I->e_type, "unsupported operand type(s) for divmod(): '%s' and '%s'", I->tname(a.pos[0]), I->tname(a.pos[1]));
    return NRes::err();
  }
  if (binop_builtin(I, B_MOD, a.pos[0], a.pos[1], r, false) != 0) return NRes::err();
  return NRes::ret(I->mk_tuple({q, r}));
}

NATIVE(bi_pow) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "pow", 2, 3)) return NRes::err();
  extern int binop_builtin(StateImpl * I, int op, Value a, Value b, Value& out, bool inplace);
  if (a.npos == 3 && !a.pos[2].is_none()) {
    if (!a.pos[0].is_int() || !a.pos[1].is_int() || !a.pos[2].is_int())
      return I->raise(I->e_type, "pow() 3rd argument not allowed unless all arguments are integers");
    std::int64_t b = a.pos[0].i, e = a.pos[1].i, m = a.pos[2].i;
    if (m == 0) return I->raise(I->e_value, "pow() 3rd argument cannot be 0");
    if (e < 0) return I->raise(I->e_value, "negative exponents with a modulus are not supported yet");
    // modular multiplication by doubling: no 128-bit type on the 32-bit targets
    std::uint64_t um = static_cast<std::uint64_t>(m < 0 ? -m : m);
    auto mulmod = [um](std::uint64_t x, std::uint64_t y) {
      std::uint64_t r = 0;
      x %= um;
      while (y) {
        if (y & 1) r = r >= um - x ? r - (um - x) : r + x;
        x = x >= um - x ? x - (um - x) : x + x;
        y >>= 1;
      }
      return r;
    };
    std::int64_t bm = b % static_cast<std::int64_t>(um);
    std::uint64_t bb = static_cast<std::uint64_t>(bm < 0 ? bm + static_cast<std::int64_t>(um) : bm), r = 1 % um;
    while (e) {
      if (e & 1) r = mulmod(r, bb);
      bb = mulmod(bb, bb);
      e >>= 1;
    }
    std::int64_t rr = static_cast<std::int64_t>(r);
    if (m < 0 && rr > 0) rr += m;  // the result takes the modulus' sign
    return NRes::ret(Value::integer(rr));
  }
  Value out;
  int s = binop_builtin(I, B_POW, a.pos[0], a.pos[1], out, false);
  if (s == 1) return NRes::err();
  if (s == 2) {
    Value m = I->lookup_type(I->type_of(a.pos[0]), I->s_binop[B_POW]);
    if (!m.is_null()) return I->tail_call(m, {a.pos[0], a.pos[1]});
    return I->raise_fmt(I->e_type, "unsupported operand type(s) for ** or pow(): '%s' and '%s'", I->tname(a.pos[0]), I->tname(a.pos[1]));
  }
  return NRes::ret(out);
}

NATIVE(bi_callable) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "callable", 1, 1)) return NRes::err();
  Value v = a.pos[0];
  bool r = v.t == T_OBJ && (v.o->kind == K_FUNC || v.o->kind == K_NATIVE || v.o->kind == K_BOUND || v.o->kind == K_TYPE || v.o->kind == K_HOST ||
                            (v.o->kind == K_INST && !I->lookup_type(I->type_of(v), I->s_call).is_null()));
  return NRes::ret(Value::boolean(r));
}

NATIVE(bi_format) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "format", 1, 2)) return NRes::err();
  std::string out;
  std::string_view spec = a.npos > 1 && is_kind(a.pos[1], K_STR) ? std::string_view(as_str(a.pos[1])->s) : std::string_view();
  if (!format_spec(I, a.pos[0], spec, out)) return NRes::err();
  return ret_str(I, out);
}

NATIVE(bi_vars) {
  UNUSED;
  StateImpl* I = II;
  if (a.npos == 0) return NRes::ret(vobj(I->globals));
  if (is_kind(a.pos[0], K_INST)) {
    Inst* x = static_cast<Inst*>(a.pos[0].o);
    if (!x->dict) x->dict = I->new_dict();
    return NRes::ret(vobj(x->dict));
  }
  if (is_kind(a.pos[0], K_TYPE)) return NRes::ret(vobj(static_cast<Type*>(a.pos[0].o)->dict));
  return I->raise(I->e_type, "vars() argument must have __dict__ attribute");
}

NATIVE(bi_globals) {
  UNUSED;
  return NRes::ret(vobj(II->globals));
}

NATIVE(bi_super) {
  UNUSED;
  StateImpl* I = II;
  if (a.npos != 2) return I->raise(I->e_runtime, "super(): __class__ cell not found");
  if (!is_kind(a.pos[0], K_TYPE)) return I->raise(I->e_type, "super() argument 1 must be a type");
  Super* sp = I->alloc<Super>(K_SUPER);
  sp->start = static_cast<Type*>(a.pos[0].o);
  sp->self = a.pos[1];
  return NRes::ret(vobj(sp));
}

static NRes make_wrap(State& S, const CallArgs& a, WrapKind k) {
  StateImpl* I = II;
  if (a.npos < 1) return I->raise(I->e_type, "expected 1 argument");
  Wrap* w = I->alloc<Wrap>(K_WRAP);
  w->wk = k;
  w->fn = a.pos[0];
  w->setter = a.npos > 1 ? a.pos[1] : Value();
  return NRes::ret(vobj(w));
}
NATIVE(bi_staticmethod) {
  UNUSED;
  return make_wrap(S, a, W_STATIC);
}
NATIVE(bi_classmethod) {
  UNUSED;
  return make_wrap(S, a, W_CLASS);
}
NATIVE(bi_property) {
  UNUSED;
  return make_wrap(S, a, W_PROPERTY);
}
NATIVE(m_property_setter) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "setter", 2, 2)) return NRes::err();
  Wrap* old = static_cast<Wrap*>(a.pos[0].o);
  Wrap* w = I->alloc<Wrap>(K_WRAP);
  w->wk = W_PROPERTY;
  w->fn = old->fn;
  w->setter = a.pos[1];
  return NRes::ret(vobj(w));
}

// ---- type constructors ---------------------------------------------------------------------------------------------------------
NATIVE(ctor_object) {
  UNUSED;
  StateImpl* I = II;
  if (a.npos) return I->raise(I->e_type, "object() takes no arguments");
  return NRes::ret(vobj(I->new_inst(I->t_object)));
}

NATIVE(ctor_type) {
  UNUSED;
  StateImpl* I = II;
  if (a.npos == 1) return NRes::ret(vobj(I->type_of(a.pos[0])));
  return I->raise(I->e_type, "type() with 3 arguments is not supported yet");
}

NATIVE(ctor_int) {
  UNUSED;
  StateImpl* I = II;
  if (unknown_kw(I, a, "int", {"base"})) return NRes::err();
  if (a.npos == 0) return NRes::ret(Value::integer(0));
  Value v = a.pos[0];
  Value basev = a.npos > 1 ? a.pos[1] : a.kw("base");
  if (!basev.is_null()) {
    if (!is_kind(v, K_STR)) return I->raise(I->e_type, "int() can't convert non-string with explicit base");
    std::int64_t base = basev.i;
    if (base != 0 && (base < 2 || base > 36)) return I->raise(I->e_value, "int() base must be >= 2 and <= 36, or 0");
    std::int64_t out;
    int r = str_to_int_code(as_str(v)->s, static_cast<int>(base), out);
    if (r == 0) return NRes::ret(Value::integer(out));
    if (r == 2) {  // past int64: parse as a bigint
      Value big;
      if (parse_big_str(I, as_str(v)->s, static_cast<int>(base), big)) return NRes::ret(big);
    }
    std::string rp;
    I->repr(v, rp);
    return I->raise_fmt(I->e_value, "invalid literal for int() with base %d: %s", static_cast<int>(base), rp.c_str());
  }
  if (v.is_int()) return NRes::ret(Value::integer(v.i));
  if (is_big(v)) return NRes::ret(v);
  if (v.t == T_FLOAT) {
    if (std::isnan(v.d)) return I->raise(I->e_value, "cannot convert float NaN to integer");
    if (std::isinf(v.d)) return I->raise(I->e_overflow, "cannot convert float infinity to integer");
    if (std::fabs(v.d) >= 9.2233720368547758e18) return I->raise(I->e_overflow, "integer overflow (bigints are not supported yet)");
    return NRes::ret(Value::integer(static_cast<std::int64_t>(v.d)));
  }
  if (is_kind(v, K_STR)) {
    std::int64_t out;
    int r = str_to_int_code(as_str(v)->s, 10, out);
    if (r == 0) return NRes::ret(Value::integer(out));
    if (r == 2) {  // past int64: parse as a bigint
      Value big;
      if (parse_big_str(I, as_str(v)->s, 10, big)) return NRes::ret(big);
    }
    std::string rp;
    I->repr(v, rp);
    return I->raise_fmt(I->e_value, "invalid literal for int() with base 10: %s", rp.c_str());
  }
  if (is_kind(v, K_INST)) {
    Value m = I->lookup_type(I->type_of(v), I->s_int);
    if (!m.is_null()) return I->tail_call(m, {v});
  }
  return I->raise_fmt(I->e_type, "int() argument must be a string, a bytes-like object or a real number, not '%s'", I->tname(v));
}

NATIVE(ctor_float) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "float", 0, 1)) return NRes::err();
  if (a.npos == 0) return NRes::ret(Value::number(0));
  Value v = a.pos[0];
  if (v.is_int()) return NRes::ret(Value::number(static_cast<double>(v.i)));
  if (v.t == T_FLOAT) return NRes::ret(v);
  if (is_kind(v, K_STR)) {
    double d;
    if (str_to_float(as_str(v)->s, d)) return NRes::ret(Value::number(d));
    std::string rp;
    I->repr(v, rp);
    return I->raise_fmt(I->e_value, "could not convert string to float: %s", rp.c_str());
  }
  if (is_kind(v, K_INST)) {
    Value m = I->lookup_type(I->type_of(v), I->s_float);
    if (!m.is_null()) return I->tail_call(m, {v});
  }
  return I->raise_fmt(I->e_type, "float() argument must be a string or a real number, not '%s'", I->tname(v));
}

NATIVE(ctor_str) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "str", 0, 1)) return NRes::err();
  if (a.npos == 0) return ret_str(I, "");
  if (is_kind(a.pos[0], K_STR)) return NRes::ret(a.pos[0]);
  if (is_kind(a.pos[0], K_INST)) {
    Value m = I->lookup_type(I->type_of(a.pos[0]), I->s_str);
    if (!m.is_null() && is_kind(m, K_FUNC)) return I->tail_call(m, {a.pos[0]});
  }
  std::string s;
  if (!I->str(a.pos[0], s)) return NRes::err();
  return ret_str(I, s);
}

NATIVE(ctor_bool) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "bool", 0, 1)) return NRes::err();
  if (a.npos == 0) return NRes::ret(Value::boolean(false));
  bool ok;
  bool t = I->truthy(a.pos[0], ok);
  if (!ok) return NRes::err();
  return NRes::ret(Value::boolean(t));
}

static NRes from_iterable(State& S, const CallArgs& a, const char* nm, const char* fallback, OKind k) {
  StateImpl* I = II;
  if (!check_args(I, a, nm, 0, 1)) return NRes::err();
  std::vector<Value> items;
  if (a.npos == 1) {
    if (!I->is_native_iterable(a.pos[0])) {
      if (is_kind(a.pos[0], K_GEN) || is_kind(a.pos[0], K_INST) || is_kind(a.pos[0], K_HOST)) return I->tail_call(I->prelude_fn(fallback), {a.pos[0]});
      return I->raise_fmt(I->e_type, "'%s' object is not iterable", I->tname(a.pos[0]));
    }
    if (!I->to_vector(a.pos[0], items)) return NRes::err();
  }
  if (k == K_LIST) {
    List* l = I->new_list();
    l->v.swap(items);
    return NRes::ret(vobj(l));
  }
  if (k == K_TUPLE) {
    if (a.npos == 1 && is_kind(a.pos[0], K_TUPLE)) return NRes::ret(a.pos[0]);
    Tuple* t = I->new_tuple();
    t->v.swap(items);
    return NRes::ret(vobj(t));
  }
  Dict* d = I->new_dict(K_SET);
  for (Value& v : items)
    if (!I->dict_set(d, v, Value())) return NRes::err();
  return NRes::ret(vobj(d));
}
NATIVE(ctor_list) {
  UNUSED;
  return from_iterable(S, a, "list", "_unpack_list", K_LIST);
}
NATIVE(ctor_tuple) {
  UNUSED;
  return from_iterable(S, a, "tuple", "_tuple", K_TUPLE);
}
NATIVE(ctor_set) {
  UNUSED;
  return from_iterable(S, a, "set", "_set", K_SET);
}

static bool dict_update_from(StateImpl* I, Dict* d, Value src, bool& need_python) {
  need_python = false;
  if (is_kind(src, K_DICT)) {
    for (DEntry& e : static_cast<Dict*>(src.o)->e)
      if (!e.k.is_null()) I->dict_set(d, e.k, e.v);
    return true;
  }
  if (!I->is_native_iterable(src)) {
    if (is_kind(src, K_GEN) || is_kind(src, K_INST)) {
      need_python = true;
      return true;
    }
    I->raise_fmt(I->e_type, "'%s' object is not iterable", I->tname(src));
    return false;
  }
  std::vector<Value> items;
  if (!I->to_vector(src, items)) return false;
  for (std::size_t k = 0; k < items.size(); k++) {
    Value p = items[k];
    std::vector<Value> kv;
    if (is_kind(p, K_TUPLE) || is_kind(p, K_LIST)) {
      kv = is_kind(p, K_TUPLE) ? static_cast<Tuple*>(p.o)->v : static_cast<List*>(p.o)->v;
    } else if (I->is_native_iterable(p)) {
      if (!I->to_vector(p, kv)) return false;
    } else {
      I->raise_fmt(I->e_type, "cannot convert dictionary update sequence element #%zu to a sequence", k);
      return false;
    }
    if (kv.size() != 2) {
      I->raise_fmt(I->e_value, "dictionary update sequence element #%zu has length %zu; 2 is required", k, kv.size());
      return false;
    }
    if (!I->dict_set(d, kv[0], kv[1])) return false;
  }
  return true;
}

NATIVE(ctor_dict) {
  UNUSED;
  StateImpl* I = II;
  if (a.npos > 1) return I->raise_fmt(I->e_type, "dict expected at most 1 argument, got %d", a.npos);
  Dict* d = I->new_dict();
  if (a.npos == 1) {
    bool py;
    if (!dict_update_from(I, d, a.pos[0], py)) return NRes::err();
    if (py) {
      Dict* kw = I->new_dict();
      for (int k = 0; k < a.nkw; k++) I->dict_set(kw, a.kwnames[k], a.kwvals[k]);
      return I->tail_call(I->prelude_fn("_dict"), {a.pos[0], vobj(kw)});
    }
  }
  for (int k = 0; k < a.nkw; k++) I->dict_set(d, a.kwnames[k], a.kwvals[k]);
  return NRes::ret(vobj(d));
}

NATIVE(ctor_range) {
  return bi_range(S, a, data);
}

NATIVE(ctor_slice) {
  UNUSED;
  StateImpl* I = II;
  if (!check_args(I, a, "slice", 1, 3)) return NRes::err();
  Slice* s = I->alloc<Slice>(K_SLICE);
  if (a.npos == 1) {
    s->lo = Value();
    s->hi = a.pos[0];
    s->step = Value();
  } else {
    s->lo = a.pos[0];
    s->hi = a.pos[1];
    s->step = a.npos > 2 ? a.pos[2] : Value();
  }
  return NRes::ret(vobj(s));
}

// ---- exceptions ------------------------------------------------------------------------------------------------------------------
NATIVE(m_exc_init) {
  UNUSED;
  StateImpl* I = II;
  if (a.npos < 1 || !is_kind(a.pos[0], K_INST)) return I->raise(I->e_type, "BaseException.__init__ needs an instance");
  Inst* x = static_cast<Inst*>(a.pos[0].o);
  Tuple* t = I->new_tuple();
  t->v.assign(a.pos + 1, a.pos + a.npos);
  x->args = vobj(t);
  return NRes::ret(Value());
}
NATIVE(m_exc_with_traceback) {
  UNUSED;
  return NRes::ret(a.pos[0]);
}
NATIVE(m_object_init) {
  UNUSED;
  StateImpl* I = II;
  if (a.npos > 1) return I->raise(I->e_type, "object.__init__() takes exactly one argument (the instance to initialize)");
  return NRes::ret(Value());
}

// ---- generators --------------------------------------------------------------------------------------------------------------------
static Gen* gen_self(StateImpl* I, const CallArgs& a, const char* nm) {
  if (a.npos < 1 || !is_kind(a.pos[0], K_GEN)) {
    I->raise_fmt(I->e_type, "descriptor '%s' requires a 'generator' object", nm);
    return nullptr;
  }
  return static_cast<Gen*>(a.pos[0].o);
}
NATIVE(m_gen_send) {
  UNUSED;
  StateImpl* I = II;
  Gen* g = gen_self(I, a, "send");
  if (!g) return NRes::err();
  if (a.npos != 2) return I->raise_fmt(I->e_type, "generator.send() takes exactly one argument (%d given)", a.npos - 1);
  return I->resume_gen(g, a.pos[1], SM_SEND, R_GEN_NEXT);
}
NATIVE(m_gen_next) {
  UNUSED;
  StateImpl* I = II;
  Gen* g = gen_self(I, a, "__next__");
  if (!g) return NRes::err();
  return I->resume_gen(g, Value(), SM_SEND, R_GEN_NEXT);
}
NATIVE(m_gen_iter) {
  UNUSED;
  return NRes::ret(a.pos[0]);
}
NATIVE(m_gen_throw) {
  UNUSED;
  StateImpl* I = II;
  Gen* g = gen_self(I, a, "throw");
  if (!g) return NRes::err();
  if (a.npos < 2) return I->raise(I->e_type, "throw expected at least 1 argument, got 0");
  Value e = a.pos[1];
  if (is_kind(e, K_TYPE) && static_cast<Type*>(e.o)->is_exc) {
    Inst* x = I->new_inst(static_cast<Type*>(e.o));
    if (a.npos > 2 && !a.pos[2].is_none()) static_cast<Tuple*>(x->args.o)->v.push_back(a.pos[2]);
    e = vobj(x);
  }
  if (!is_kind(e, K_INST) || !static_cast<Inst*>(e.o)->type->is_exc) return I->raise(I->e_type, "exceptions must be classes or instances deriving from BaseException, not " + std::string(I->tname(e)));
  return I->resume_gen(g, e, SM_THROW, R_GEN_NEXT);
}
NATIVE(m_gen_close) {
  UNUSED;
  StateImpl* I = II;
  Gen* g = gen_self(I, a, "close");
  if (!g) return NRes::err();
  return I->resume_gen(g, Value(), SM_CLOSE, R_CLOSE);
}

// ---- str methods ----------------------------------------------------------------------------------------------------------------
static Str* self_str(StateImpl* I, const CallArgs& a, const char* nm) {
  if (a.npos < 1 || !is_kind(a.pos[0], K_STR)) {
    I->raise_fmt(I->e_type, "descriptor '%s' for 'str' objects doesn't apply to a '%s' object", nm, a.npos ? I->tname(a.pos[0]) : "nothing");
    return nullptr;
  }
  return as_str(a.pos[0]);
}
#define SELF_STR(nm)                \
  StateImpl* I = II;                \
  Str* self = self_str(I, a, nm);   \
  if (!self) return NRes::err();    \
  const std::string& s = self->s;   \
  (void)s;

static bool is_space(unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f' || c == 0x1c || c == 0x1d || c == 0x1e || c == 0x1f; }

// The code point index of byte offset B in S.
static std::int64_t cp_index(StateImpl* I, Str* s, std::size_t b) {
  if (I->str_len(s) == static_cast<std::int64_t>(s->s.size())) return static_cast<std::int64_t>(b);
  return utf8_len(std::string_view(s->s).substr(0, b));
}

NATIVE(m_str_join) {
  UNUSED;
  SELF_STR("join");
  if (a.npos != 2) return I->raise_fmt(I->e_type, "str.join() takes exactly one argument (%d given)", a.npos - 1);
  if (!I->is_native_iterable(a.pos[1])) {
    if (is_kind(a.pos[1], K_GEN) || is_kind(a.pos[1], K_INST)) return I->tail_call(I->prelude_fn("_join"), {a.pos[0], a.pos[1]});
    return I->raise(I->e_type, "can only join an iterable");
  }
  std::vector<Value> items;
  if (!I->to_vector(a.pos[1], items)) return NRes::err();
  std::uint64_t total = items.empty() ? 0 : s.size() * static_cast<std::uint64_t>(items.size() - 1);
  for (const Value& x : items)
    if (is_kind(x, K_STR)) total += as_str(x)->s.size();
  if (!I->reserve(total)) return NRes::err();
  std::string out;
  for (std::size_t k = 0; k < items.size(); k++) {
    if (!is_kind(items[k], K_STR)) return I->raise_fmt(I->e_type, "sequence item %zu: expected str instance, %s found", k, I->tname(items[k]));
    if (k) out += s;
    out += as_str(items[k])->s;
  }
  return ret_str(I, out);
}

static bool split_args(StateImpl* I, const CallArgs& a, const char* nm, Value& sep, std::int64_t& maxsplit) {
  if (unknown_kw(I, a, nm, {"sep", "maxsplit"})) return false;
  sep = arg_or_kw(a, 1, "sep");
  Value ms = arg_or_kw(a, 2, "maxsplit");
  maxsplit = -1;
  if (!ms.is_null() && !get_int(I, ms, maxsplit)) return false;
  if (!sep.is_null() && !sep.is_none() && !is_kind(sep, K_STR)) {
    I->raise_fmt(I->e_type, "must be str or None, not %s", I->tname(sep));
    return false;
  }
  if (is_kind(sep, K_STR) && as_str(sep)->s.empty()) {
    I->raise(I->e_value, "empty separator");
    return false;
  }
  return true;
}

NATIVE(m_str_split) {
  UNUSED;
  SELF_STR("split");
  Value sep;
  std::int64_t maxsplit;
  if (!split_args(I, a, "split", sep, maxsplit)) return NRes::err();
  List* out = I->new_list();
  if (sep.is_null() || sep.is_none()) {
    std::size_t p = 0, n = s.size();
    while (p < n) {
      while (p < n && is_space(s[p])) p++;
      if (p >= n) break;
      if (maxsplit >= 0 && static_cast<std::int64_t>(out->v.size()) >= maxsplit) {
        std::size_t e = n;
        while (e > p && is_space(s[e - 1])) e--;
        out->v.push_back(S_(I, s.substr(p, e - p)));
        break;
      }
      std::size_t b = p;
      while (p < n && !is_space(s[p])) p++;
      out->v.push_back(S_(I, s.substr(b, p - b)));
    }
    return NRes::ret(vobj(out));
  }
  const std::string& sp = as_str(sep)->s;
  std::size_t p = 0;
  for (;;) {
    if (maxsplit >= 0 && static_cast<std::int64_t>(out->v.size()) >= maxsplit) break;
    std::size_t f = s.find(sp, p);
    if (f == std::string::npos) break;
    out->v.push_back(S_(I, s.substr(p, f - p)));
    p = f + sp.size();
  }
  out->v.push_back(S_(I, s.substr(p)));
  return NRes::ret(vobj(out));
}

NATIVE(m_str_rsplit) {
  UNUSED;
  SELF_STR("rsplit");
  Value sep;
  std::int64_t maxsplit;
  if (!split_args(I, a, "rsplit", sep, maxsplit)) return NRes::err();
  std::vector<Value> parts;
  if (sep.is_null() || sep.is_none()) {
    std::int64_t e = static_cast<std::int64_t>(s.size());
    while (e > 0) {
      while (e > 0 && is_space(s[e - 1])) e--;
      if (e <= 0) break;
      if (maxsplit >= 0 && static_cast<std::int64_t>(parts.size()) >= maxsplit) {
        std::size_t b = 0;
        while (b < static_cast<std::size_t>(e) && is_space(s[b])) b++;
        parts.push_back(S_(I, s.substr(b, e - b)));
        break;
      }
      std::int64_t b = e;
      while (b > 0 && !is_space(s[b - 1])) b--;
      parts.push_back(S_(I, s.substr(b, e - b)));
      e = b;
    }
  } else {
    const std::string& sp = as_str(sep)->s;
    std::size_t e = s.size();
    for (;;) {
      if (maxsplit >= 0 && static_cast<std::int64_t>(parts.size()) >= maxsplit) break;
      if (e < sp.size()) break;
      std::size_t f = s.rfind(sp, e - sp.size());
      if (f == std::string::npos) break;
      parts.push_back(S_(I, s.substr(f + sp.size(), e - f - sp.size())));
      e = f;
    }
    parts.push_back(S_(I, s.substr(0, e)));
  }
  std::reverse(parts.begin(), parts.end());
  List* out = I->new_list();
  out->v.swap(parts);
  return NRes::ret(vobj(out));
}

NATIVE(m_str_splitlines) {
  UNUSED;
  SELF_STR("splitlines");
  Value ke = arg_or_kw(a, 1, "keepends");
  bool keep = false;
  if (!ke.is_null()) {
    bool ok;
    keep = I->truthy(ke, ok);
  }
  List* out = I->new_list();
  std::size_t p = 0, n = s.size();
  while (p < n) {
    std::size_t b = p;
    while (p < n && s[p] != '\n' && s[p] != '\r') p++;
    std::size_t e = p;
    if (p < n) {
      if (s[p] == '\r' && p + 1 < n && s[p + 1] == '\n')
        p += 2;
      else
        p++;
    }
    out->v.push_back(S_(I, s.substr(b, (keep ? p : e) - b)));
  }
  return NRes::ret(vobj(out));
}

static NRes strip_impl(State& S, const CallArgs& a, int which, const char* nm) {
  SELF_STR(nm);
  if (!check_args(I, a, nm, 1, 2)) return NRes::err();
  Value chars = a.npos > 1 ? a.pos[1] : Value();
  std::vector<std::uint32_t> set;
  bool ws = chars.is_none();
  if (!ws) {
    if (!is_kind(chars, K_STR)) return I->raise_fmt(I->e_type, "%s arg must be None or str", nm);
    const std::string& cs = as_str(chars)->s;
    for (std::size_t p = 0; p < cs.size();) set.push_back(utf8_get(cs, p));
  }
  auto drop = [&](std::uint32_t c) { return ws ? (c < 0x80 && is_space(static_cast<unsigned char>(c))) : std::find(set.begin(), set.end(), c) != set.end(); };
  std::size_t b = 0, e = s.size();
  if (which & 1) {
    while (b < e) {
      std::size_t q = b;
      std::uint32_t c = utf8_get(s, q);
      if (!drop(c)) break;
      b = q;
    }
  }
  if (which & 2) {
    while (e > b) {
      std::size_t q = e - 1;
      while (q > b && (static_cast<unsigned char>(s[q]) & 0xC0) == 0x80) q--;
      std::size_t q2 = q;
      std::uint32_t c = utf8_get(s, q2);
      if (!drop(c)) break;
      e = q;
    }
  }
  if (b == 0 && e == s.size()) return NRes::ret(a.pos[0]);
  return ret_str(I, s.substr(b, e - b));
}
NATIVE(m_str_strip) {
  UNUSED;
  return strip_impl(S, a, 3, "strip");
}
NATIVE(m_str_lstrip) {
  UNUSED;
  return strip_impl(S, a, 1, "lstrip");
}
NATIVE(m_str_rstrip) {
  UNUSED;
  return strip_impl(S, a, 2, "rstrip");
}

NATIVE(m_str_replace) {
  UNUSED;
  SELF_STR("replace");
  if (unknown_kw(I, a, "replace", {"count"})) return NRes::err();
  if (a.npos < 3) return I->raise_fmt(I->e_type, "replace expected at least 2 arguments, got %d", a.npos - 1);
  if (!is_kind(a.pos[1], K_STR) || !is_kind(a.pos[2], K_STR)) return I->raise(I->e_type, "replace() arguments must be str");
  std::int64_t count = -1;
  Value cv = arg_or_kw(a, 3, "count");
  if (!cv.is_null() && !get_int(I, cv, count)) return NRes::err();
  const std::string& old = as_str(a.pos[1])->s;
  const std::string& nw = as_str(a.pos[2])->s;
  std::string out;
  if (old.empty()) {
    std::int64_t n = 0;
    std::size_t p = 0;
    if (count != 0) {
      out += nw;
      n++;
    }
    while (p < s.size()) {
      std::size_t q = p;
      utf8_get(s, q);
      out += s.substr(p, q - p);
      p = q;
      if (count < 0 || n < count) {
        out += nw;
        n++;
      }
    }
    return ret_str(I, out);
  }
  std::size_t p = 0;
  std::int64_t n = 0;
  for (;;) {
    std::size_t f = count >= 0 && n >= count ? std::string::npos : s.find(old, p);
    if (f == std::string::npos) {
      out += s.substr(p);
      break;
    }
    out += s.substr(p, f - p);
    out += nw;
    p = f + old.size();
    n++;
  }
  return ret_str(I, out);
}

// [start, end) of a str method's optional range, as byte offsets
static bool str_range(StateImpl* I, Str* self, const CallArgs& a, int k, std::size_t& b, std::size_t& e) {
  std::int64_t len = I->str_len(self);
  std::int64_t st = 0, en = len;
  if (k < a.npos && !a.pos[k].is_none()) {
    if (!get_int(I, a.pos[k], st)) return false;
  }
  if (k + 1 < a.npos && !a.pos[k + 1].is_none()) {
    if (!get_int(I, a.pos[k + 1], en)) return false;
  }
  if (st < 0) st = std::max<std::int64_t>(0, st + len);
  if (en < 0) en = std::max<std::int64_t>(0, en + len);
  if (st > len) st = len + 1;
  if (en > len) en = len;
  if (st > len) {
    b = self->s.size() + 1;
    e = self->s.size();
    return true;
  }
  b = utf8_offset(self->s, st);
  e = utf8_offset(self->s, en);
  return true;
}

static NRes affix(State& S, const CallArgs& a, bool start, const char* nm) {
  SELF_STR(nm);
  if (a.npos < 2) return I->raise_fmt(I->e_type, "%s() takes at least 1 argument (0 given)", nm);
  std::size_t b, e;
  if (!str_range(I, self, a, 2, b, e)) return NRes::err();
  if (b > e) return NRes::ret(Value::boolean(false));
  std::string_view sub = std::string_view(s).substr(b, e - b);
  auto one = [&](Value x, bool& r) -> bool {
    if (!is_kind(x, K_STR)) {
      I->raise_fmt(I->e_type, "%s first arg must be str or a tuple of str, not %s", nm, I->tname(x));
      return false;
    }
    const std::string& p = as_str(x)->s;
    if (p.size() <= sub.size() && (start ? sub.substr(0, p.size()) == p : sub.substr(sub.size() - p.size()) == p)) r = true;
    return true;
  };
  bool r = false;
  if (is_kind(a.pos[1], K_TUPLE)) {
    for (Value& x : static_cast<Tuple*>(a.pos[1].o)->v)
      if (!one(x, r)) return NRes::err();
  } else if (!one(a.pos[1], r)) {
    return NRes::err();
  }
  return NRes::ret(Value::boolean(r));
}
NATIVE(m_str_startswith) {
  UNUSED;
  return affix(S, a, true, "startswith");
}
NATIVE(m_str_endswith) {
  UNUSED;
  return affix(S, a, false, "endswith");
}

static NRes remove_affix(State& S, const CallArgs& a, bool prefix, const char* nm) {
  SELF_STR(nm);
  if (!check_args(I, a, nm, 2, 2)) return NRes::err();
  if (!is_kind(a.pos[1], K_STR))
    return I->raise_fmt(I->e_type, "%s() argument must be str, not %s", nm, I->tname(a.pos[1]));
  const std::string& p = as_str(a.pos[1])->s;
  if (p.empty() || p.size() > s.size()) return NRes::ret(a.pos[0]);
  if (prefix ? s.compare(0, p.size(), p) != 0 : s.compare(s.size() - p.size(), p.size(), p) != 0)
    return NRes::ret(a.pos[0]);
  return ret_str(I, prefix ? s.substr(p.size()) : s.substr(0, s.size() - p.size()));
}
NATIVE(m_str_removeprefix) {
  UNUSED;
  return remove_affix(S, a, true, "removeprefix");
}
NATIVE(m_str_removesuffix) {
  UNUSED;
  return remove_affix(S, a, false, "removesuffix");
}

static NRes find_impl(State& S, const CallArgs& a, bool rev, bool raise, const char* nm) {
  SELF_STR(nm);
  if (a.npos < 2 || !is_kind(a.pos[1], K_STR)) return I->raise_fmt(I->e_type, "%s() argument must be str", nm);
  std::size_t b, e;
  if (!str_range(I, self, a, 2, b, e)) return NRes::err();
  const std::string& sub = as_str(a.pos[1])->s;
  std::size_t f = std::string::npos;
  if (b <= e && e - b >= sub.size()) {
    std::string_view hay = std::string_view(s).substr(b, e - b);
    std::size_t r = rev ? hay.rfind(sub) : hay.find(sub);
    if (r != std::string_view::npos) f = b + r;
  }
  if (f == std::string::npos) {
    if (raise) return I->raise(I->e_value, "substring not found");
    return NRes::ret(Value::integer(-1));
  }
  return NRes::ret(Value::integer(cp_index(I, self, f)));
}
NATIVE(m_str_find) {
  UNUSED;
  return find_impl(S, a, false, false, "find");
}
NATIVE(m_str_rfind) {
  UNUSED;
  return find_impl(S, a, true, false, "rfind");
}
NATIVE(m_str_index) {
  UNUSED;
  return find_impl(S, a, false, true, "index");
}
NATIVE(m_str_rindex) {
  UNUSED;
  return find_impl(S, a, true, true, "rindex");
}

NATIVE(m_str_count) {
  UNUSED;
  SELF_STR("count");
  if (a.npos < 2 || !is_kind(a.pos[1], K_STR)) return I->raise(I->e_type, "count() argument must be str");
  std::size_t b, e;
  if (!str_range(I, self, a, 2, b, e)) return NRes::err();
  if (b > e) return NRes::ret(Value::integer(0));
  const std::string& sub = as_str(a.pos[1])->s;
  std::string_view hay = std::string_view(s).substr(b, e - b);
  if (sub.empty()) return NRes::ret(Value::integer(utf8_len(hay) + 1));
  std::int64_t n = 0;
  for (std::size_t p = hay.find(sub); p != std::string_view::npos; p = hay.find(sub, p + sub.size())) n++;
  return NRes::ret(Value::integer(n));
}

static NRes casemap(State& S, const CallArgs& a, int mode, const char* nm) {
  SELF_STR(nm);
  std::string out = s;
  bool word_start = true;
  for (std::size_t k = 0; k < out.size(); k++) {
    unsigned char c = out[k];
    bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    switch (mode) {
      case 0: out[k] = static_cast<char>(toupper(c)); break;
      case 1: out[k] = static_cast<char>(tolower(c)); break;
      case 2: out[k] = static_cast<char>(k == 0 ? toupper(c) : tolower(c)); break;
      case 3:
        if (alpha) out[k] = static_cast<char>(word_start ? toupper(c) : tolower(c));
        word_start = !alpha && !(c >= 0x80);
        break;
      case 4:
        if (alpha) out[k] = static_cast<char>(isupper(c) ? tolower(c) : toupper(c));
        break;
    }
    if (c >= 0x80) out[k] = static_cast<char>(c);
  }
  return ret_str(I, out);
}
NATIVE(m_str_upper) {
  UNUSED;
  return casemap(S, a, 0, "upper");
}
NATIVE(m_str_lower) {
  UNUSED;
  return casemap(S, a, 1, "lower");
}
NATIVE(m_str_capitalize) {
  UNUSED;
  return casemap(S, a, 2, "capitalize");
}
NATIVE(m_str_title) {
  UNUSED;
  return casemap(S, a, 3, "title");
}
NATIVE(m_str_swapcase) {
  UNUSED;
  return casemap(S, a, 4, "swapcase");
}

static NRes predicate(State& S, const CallArgs& a, int (*pred)(int), const char* nm, bool cased = false) {
  SELF_STR(nm);
  if (s.empty()) return NRes::ret(Value::boolean(false));
  bool any_cased = false;
  for (unsigned char c : s) {
    if (c >= 0x80) {
      if (cased) continue;
      return NRes::ret(Value::boolean(pred == isalpha || pred == isalnum));
    }
    if (cased) {
      if (isalpha(c)) {
        any_cased = true;
        if (!pred(c)) return NRes::ret(Value::boolean(false));
      }
      continue;
    }
    if (!pred(c)) return NRes::ret(Value::boolean(false));
  }
  return NRes::ret(Value::boolean(cased ? any_cased : true));
}
NATIVE(m_str_isdigit) {
  UNUSED;
  return predicate(S, a, isdigit, "isdigit");
}
NATIVE(m_str_isalpha) {
  UNUSED;
  return predicate(S, a, isalpha, "isalpha");
}
NATIVE(m_str_isalnum) {
  UNUSED;
  return predicate(S, a, isalnum, "isalnum");
}
NATIVE(m_str_isspace) {
  UNUSED;
  return predicate(S, a, isspace, "isspace");
}
NATIVE(m_str_isupper) {
  UNUSED;
  return predicate(S, a, isupper, "isupper", true);
}
NATIVE(m_str_islower) {
  UNUSED;
  return predicate(S, a, islower, "islower", true);
}

static NRes pad(State& S, const CallArgs& a, int mode, const char* nm) {
  SELF_STR(nm);
  if (a.npos < 2) return I->raise_fmt(I->e_type, "%s expected at least 1 argument, got 0", nm);
  std::int64_t w;
  if (!get_int(I, a.pos[1], w)) return NRes::err();
  std::string fill = " ";
  if (a.npos > 2) {
    if (!is_kind(a.pos[2], K_STR) || I->str_len(as_str(a.pos[2])) != 1)
      return I->raise(I->e_type, "The fill character must be exactly one character long");
    fill = as_str(a.pos[2])->s;
  }
  std::int64_t len = I->str_len(self);
  if (w <= len) return NRes::ret(a.pos[0]);
  std::int64_t padn = w - len, left = mode == 0 ? 0 : mode == 1 ? padn : padn / 2 + (padn & w & 1);
  if (!I->reserve(static_cast<std::uint64_t>(padn) * fill.size() + s.size())) return NRes::err();
  std::string out;
  for (std::int64_t k = 0; k < left; k++) out += fill;
  out += s;
  for (std::int64_t k = 0; k < padn - left; k++) out += fill;
  return ret_str(I, out);
}
NATIVE(m_str_ljust) {
  UNUSED;
  return pad(S, a, 0, "ljust");
}
NATIVE(m_str_rjust) {
  UNUSED;
  return pad(S, a, 1, "rjust");
}
NATIVE(m_str_center) {
  UNUSED;
  return pad(S, a, 2, "center");
}
NATIVE(m_str_zfill) {
  UNUSED;
  SELF_STR("zfill");
  if (!check_args(I, a, "zfill", 2, 2)) return NRes::err();
  std::int64_t w;
  if (!get_int(I, a.pos[1], w)) return NRes::err();
  std::int64_t len = I->str_len(self);
  if (w <= len) return NRes::ret(a.pos[0]);
  if (!I->reserve(static_cast<std::uint64_t>(w - len) + s.size())) return NRes::err();
  std::string out = s;
  std::size_t at = !out.empty() && (out[0] == '-' || out[0] == '+') ? 1 : 0;
  out.insert(at, std::string(w - len, '0'));
  return ret_str(I, out);
}

static NRes partition(State& S, const CallArgs& a, bool rev, const char* nm) {
  SELF_STR(nm);
  if (!check_args(I, a, nm, 2, 2)) return NRes::err();
  if (!is_kind(a.pos[1], K_STR)) return I->raise_fmt(I->e_type, "must be str, not %s", I->tname(a.pos[1]));
  const std::string& sep = as_str(a.pos[1])->s;
  if (sep.empty()) return I->raise(I->e_value, "empty separator");
  std::size_t f = rev ? s.rfind(sep) : s.find(sep);
  if (f == std::string::npos)
    return NRes::ret(rev ? I->mk_tuple({S_(I, ""), S_(I, ""), a.pos[0]}) : I->mk_tuple({a.pos[0], S_(I, ""), S_(I, "")}));
  return NRes::ret(I->mk_tuple({S_(I, s.substr(0, f)), a.pos[1], S_(I, s.substr(f + sep.size()))}));
}
NATIVE(m_str_partition) {
  UNUSED;
  return partition(S, a, false, "partition");
}
NATIVE(m_str_rpartition) {
  UNUSED;
  return partition(S, a, true, "rpartition");
}

// str.format: {} {0} {name} {name.attr} {name[key]} {!r} {:spec}, nested fields in the spec
static bool format_str(StateImpl* I, const std::string& fmt, const CallArgs& a, int argbase, std::string& out, int& autoidx, int depth) {
  if (depth > 2) {
    I->raise(I->e_value, "Max string recursion exceeded");
    return false;
  }
  for (std::size_t p = 0; p < fmt.size();) {
    char c = fmt[p];
    if (c == '{' && p + 1 < fmt.size() && fmt[p + 1] == '{') {
      out += '{';
      p += 2;
      continue;
    }
    if (c == '}' && p + 1 < fmt.size() && fmt[p + 1] == '}') {
      out += '}';
      p += 2;
      continue;
    }
    if (c == '}') {
      I->raise(I->e_value, "Single '}' encountered in format string");
      return false;
    }
    if (c != '{') {
      out += c;
      p++;
      continue;
    }
    std::size_t q = p + 1;
    int d = 1;
    while (q < fmt.size() && d) {
      if (fmt[q] == '{') d++;
      if (fmt[q] == '}') d--;
      if (d) q++;
    }
    if (q >= fmt.size()) {
      I->raise(I->e_value, "expected '}' before end of string");
      return false;
    }
    std::string field = fmt.substr(p + 1, q - p - 1);
    p = q + 1;
    std::string spec;
    int conv = 0;
    std::size_t colon = std::string::npos;
    int br = 0;
    for (std::size_t k = 0; k < field.size(); k++) {
      if (field[k] == '[') br++;
      if (field[k] == ']') br--;
      if (br == 0 && (field[k] == ':' || field[k] == '!')) {
        colon = k;
        break;
      }
    }
    std::string name = colon == std::string::npos ? field : field.substr(0, colon);
    if (colon != std::string::npos) {
      std::string rest = field.substr(colon);
      if (rest[0] == '!') {
        if (rest.size() < 2) {
          I->raise(I->e_value, "end of string while looking for conversion specifier");
          return false;
        }
        conv = rest[1];
        rest = rest.substr(2);
      }
      if (!rest.empty()) {
        if (rest[0] != ':') {
          I->raise(I->e_value, "expected ':' after conversion specifier");
          return false;
        }
        int ai = autoidx;
        if (!format_str(I, rest.substr(1), a, argbase, spec, ai, depth + 1)) return false;
        autoidx = ai;
      }
    }
    // first part: index or keyword
    std::size_t e = name.find_first_of(".[");
    std::string first = name.substr(0, e);
    Value v;
    if (first.empty()) {
      if (autoidx < 0) {
        I->raise(I->e_value, "cannot switch from manual field specification to automatic field numbering");
        return false;
      }
      int k = argbase + autoidx++;
      if (k >= a.npos) {
        I->raise_fmt(I->e_index, "Replacement index %d out of range for positional args tuple", k - argbase);
        return false;
      }
      v = a.pos[k];
    } else if (isdigit(static_cast<unsigned char>(first[0]))) {
      if (autoidx > 0) {
        I->raise(I->e_value, "cannot switch from automatic field numbering to manual field specification");
        return false;
      }
      autoidx = -1;
      int k = argbase + atoi(first.c_str());
      if (k >= a.npos) {
        I->raise_fmt(I->e_index, "Replacement index %d out of range for positional args tuple", k - argbase);
        return false;
      }
      v = a.pos[k];
    } else {
      v = a.kw(first);
      if (v.is_null()) {
        I->exc = I->new_exc(I->e_key, "");
        static_cast<Tuple*>(static_cast<Inst*>(I->exc.o)->args.o)->v[0] = S_(I, first);
        return false;
      }
    }
    while (e != std::string::npos && e < name.size()) {
      if (name[e] == '.') {
        std::size_t n2 = name.find_first_of(".[", e + 1);
        std::string attr = name.substr(e + 1, n2 == std::string::npos ? std::string::npos : n2 - e - 1);
        if (!I->getattr(v, I->intern(attr), v)) return false;
        e = n2;
      } else {
        std::size_t close = name.find(']', e);
        if (close == std::string::npos) {
          I->raise(I->e_value, "Missing ']' in format string");
          return false;
        }
        std::string key = name.substr(e + 1, close - e - 1);
        Value kv;
        std::int64_t iv;
        if (!key.empty() && str_to_int(key, 10, iv))
          kv = Value::integer(iv);
        else
          kv = S_(I, key);
        Value r;
        int s = getitem_builtin(I, v, kv, r);
        if (s == 1) return false;
        if (s == 2) {
          Value m = I->lookup_type(I->type_of(v), I->s_getitem);
          if (m.is_null() || !I->call_nested(m, {v, kv}, r)) return false;
        }
        v = r;
        e = close + 1 < name.size() ? close + 1 : std::string::npos;
      }
    }
    if (conv == 'r' || conv == 'a') {
      std::string r;
      if (!I->repr(v, r)) return false;
      v = S_(I, r);
    } else if (conv == 's') {
      std::string r;
      if (!I->str(v, r)) return false;
      v = S_(I, r);
    } else if (conv) {
      I->raise_fmt(I->e_value, "Unknown conversion specifier %c", conv);
      return false;
    }
    if (!format_spec(I, v, spec, out)) return false;
  }
  return true;
}

NATIVE(m_str_format) {
  UNUSED;
  SELF_STR("format");
  std::string out;
  int ai = 0;
  if (!format_str(I, s, a, 1, out, ai, 0)) return NRes::err();
  return ret_str(I, out);
}

NATIVE(m_str_encode) {
  UNUSED;
  SELF_STR("encode");
  return NRes::ret(a.pos[0]);  // no bytes type: the UTF-8 text stands for itself
}

// ---- list methods ----------------------------------------------------------------------------------------------------------------
static List* self_list(StateImpl* I, const CallArgs& a, const char* nm) {
  if (a.npos < 1 || !is_kind(a.pos[0], K_LIST)) {
    if (a.npos < 1)
      I->raise_fmt(I->e_type, "unbound method list.%s() needs an argument", nm);
    else
      I->raise_fmt(I->e_type, "descriptor '%s' for 'list' objects doesn't apply to a '%s' object", nm, I->tname(a.pos[0]));
    return nullptr;
  }
  return static_cast<List*>(a.pos[0].o);
}
#define SELF_LIST(nm)                  \
  StateImpl* I = II;                   \
  List* self = self_list(I, a, nm);    \
  if (!self) return NRes::err();

NATIVE(m_list_append) {
  UNUSED;
  SELF_LIST("append");
  if (!check_args(I, a, "append", 2, 2)) {
    I->exc = Value::null();
    return I->raise_fmt(I->e_type, "list.append() takes exactly one argument (%d given)", a.npos - 1);
  }
  I->list_push(self, a.pos[1]);
  return NRes::ret(Value());
}
NATIVE(m_list_extend) {
  UNUSED;
  SELF_LIST("extend");
  if (!check_args(I, a, "extend", 2, 2)) return NRes::err();
  if (!I->is_native_iterable(a.pos[1])) {
    if (is_kind(a.pos[1], K_GEN) || is_kind(a.pos[1], K_INST)) return I->tail_call(I->prelude_fn("_extend"), {a.pos[0], a.pos[1]});
    return I->raise_fmt(I->e_type, "'%s' object is not iterable", I->tname(a.pos[1]));
  }
  std::vector<Value> items;
  if (!I->to_vector(a.pos[1], items)) return NRes::err();
  std::size_t cap = self->v.capacity();
  self->v.insert(self->v.end(), items.begin(), items.end());
  I->charge_growth(self->v, cap);
  return NRes::ret(Value());
}
NATIVE(m_list_insert) {
  UNUSED;
  SELF_LIST("insert");
  if (!check_args(I, a, "insert", 3, 3)) return NRes::err();
  std::int64_t i;
  if (!get_int(I, a.pos[1], i)) return NRes::err();
  std::int64_t n = static_cast<std::int64_t>(self->v.size());
  if (i < 0) i = std::max<std::int64_t>(0, i + n);
  if (i > n) i = n;
  std::size_t cap = self->v.capacity();
  self->v.insert(self->v.begin() + i, a.pos[2]);
  I->charge_growth(self->v, cap);
  return NRes::ret(Value());
}
NATIVE(m_list_pop) {
  UNUSED;
  SELF_LIST("pop");
  if (!check_args(I, a, "pop", 1, 2)) return NRes::err();
  if (self->v.empty()) return I->raise(I->e_index, "pop from empty list");
  std::int64_t i = -1;
  if (a.npos > 1 && !get_int(I, a.pos[1], i)) return NRes::err();
  std::int64_t n = static_cast<std::int64_t>(self->v.size());
  if (i < 0) i += n;
  if (i < 0 || i >= n) return I->raise(I->e_index, "pop index out of range");
  Value v = self->v[i];
  self->v.erase(self->v.begin() + i);
  return NRes::ret(v);
}
static long seq_find(StateImpl* I, const std::vector<Value>& v, Value x, bool& ok) {
  ok = true;
  for (std::size_t k = 0; k < v.size(); k++) {
    if (v[k].t == T_OBJ && x.t == T_OBJ && v[k].o == x.o) return static_cast<long>(k);
    bool e = I->eq(v[k], x, ok);
    if (!ok) return -1;
    if (e) return static_cast<long>(k);
  }
  return -1;
}
NATIVE(m_list_remove) {
  UNUSED;
  SELF_LIST("remove");
  if (!check_args(I, a, "remove", 2, 2)) return NRes::err();
  bool ok;
  long k = seq_find(I, self->v, a.pos[1], ok);
  if (!ok) return NRes::err();
  if (k < 0) return I->raise(I->e_value, "list.remove(x): x not in list");
  self->v.erase(self->v.begin() + k);
  return NRes::ret(Value());
}
NATIVE(m_list_index) {
  UNUSED;
  SELF_LIST("index");
  if (!check_args(I, a, "index", 2, 4)) return NRes::err();
  bool ok;
  long k = seq_find(I, self->v, a.pos[1], ok);
  if (!ok) return NRes::err();
  if (k < 0) return I->raise(I->e_value, "list.index(x): x not in list");
  return NRes::ret(Value::integer(k));
}
static NRes count_impl(StateImpl* I, const std::vector<Value>& v, Value x) {
  std::int64_t n = 0;
  for (const Value& y : v) {
    bool ok;
    if ((y.t == T_OBJ && x.t == T_OBJ && y.o == x.o) || I->eq(y, x, ok)) n++;
    if (!I->exc.is_null()) return NRes::err();
  }
  return NRes::ret(Value::integer(n));
}
NATIVE(m_list_count) {
  UNUSED;
  SELF_LIST("count");
  if (!check_args(I, a, "count", 2, 2)) return NRes::err();
  return count_impl(I, self->v, a.pos[1]);
}
NATIVE(m_list_reverse) {
  UNUSED;
  SELF_LIST("reverse");
  std::reverse(self->v.begin(), self->v.end());
  return NRes::ret(Value());
}
NATIVE(m_list_clear) {
  UNUSED;
  SELF_LIST("clear");
  self->v.clear();
  return NRes::ret(Value());
}
NATIVE(m_list_copy) {
  UNUSED;
  SELF_LIST("copy");
  List* l = I->new_list();
  l->v = self->v;
  return NRes::ret(vobj(l));
}
NATIVE(m_list_sort) {
  UNUSED;
  SELF_LIST("sort");
  if (unknown_kw(I, a, "sort", {"key", "reverse"})) return NRes::err();
  if (a.npos != 1) return I->raise(I->e_type, "sort() takes no positional arguments");
  Value key = a.kw("key"), rev = a.kw("reverse");
  bool reverse = false;
  if (!rev.is_null()) {
    bool ok;
    reverse = I->truthy(rev, ok);
  }
  if (!key.is_null() && !key.is_none()) return I->tail_call(I->prelude_fn("_sort_key"), {a.pos[0], key, Value::boolean(reverse)});
  std::vector<Value> v = self->v;
  if (!sort_values(I, v, nullptr, reverse)) return NRes::err();
  self->v.swap(v);
  return NRes::ret(Value());
}
// _sort_by_keys(list, keys, reverse): the prelude computed the keys
NATIVE(bi_sort_by_keys) {
  UNUSED;
  StateImpl* I = II;
  List* l = static_cast<List*>(a.pos[0].o);
  std::vector<Value> keys = static_cast<List*>(a.pos[1].o)->v;
  bool ok;
  bool reverse = I->truthy(a.pos[2], ok);
  std::vector<Value> v = l->v;
  if (!sort_values(I, v, &keys, reverse)) return NRes::err();
  l->v.swap(v);
  return NRes::ret(Value());
}

// ---- tuple ----
NATIVE(m_tuple_index) {
  UNUSED;
  StateImpl* I = II;
  if (a.npos < 2 || !is_kind(a.pos[0], K_TUPLE)) return I->raise(I->e_type, "index() takes at least 1 argument");
  bool ok;
  long k = seq_find(I, static_cast<Tuple*>(a.pos[0].o)->v, a.pos[1], ok);
  if (!ok) return NRes::err();
  if (k < 0) return I->raise(I->e_value, "tuple.index(x): x not in tuple");
  return NRes::ret(Value::integer(k));
}
NATIVE(m_tuple_count) {
  UNUSED;
  StateImpl* I = II;
  if (a.npos != 2 || !is_kind(a.pos[0], K_TUPLE)) return I->raise(I->e_type, "count() takes exactly one argument");
  return count_impl(I, static_cast<Tuple*>(a.pos[0].o)->v, a.pos[1]);
}

// ---- dict methods ----------------------------------------------------------------------------------------------------------------
static Dict* self_dict(StateImpl* I, const CallArgs& a, const char* nm, OKind k = K_DICT) {
  if (a.npos < 1 || !is_kind(a.pos[0], k)) {
    I->raise_fmt(I->e_type, "descriptor '%s' requires a '%s' object", nm, k == K_DICT ? "dict" : "set");
    return nullptr;
  }
  return static_cast<Dict*>(a.pos[0].o);
}
#define SELF_DICT(nm)                  \
  StateImpl* I = II;                   \
  Dict* self = self_dict(I, a, nm);    \
  if (!self) return NRes::err();

NATIVE(m_dict_get) {
  UNUSED;
  SELF_DICT("get");
  if (!check_args(I, a, "get", 2, 3)) return NRes::err();
  Value out;
  bool ok;
  if (I->dict_get(self, a.pos[1], out, ok)) return NRes::ret(out);
  if (!ok) return NRes::err();
  return NRes::ret(a.npos > 2 ? a.pos[2] : Value());
}
static NRes view(State& S, const CallArgs& a, IterKind k, const char* nm) {
  SELF_DICT(nm);
  View* v = I->alloc<View>(K_VIEW);
  v->d = self;
  v->ik = k;
  return NRes::ret(vobj(v));
}
NATIVE(m_dict_keys) {
  UNUSED;
  return view(S, a, I_DICT_K, "keys");
}
NATIVE(m_dict_values) {
  UNUSED;
  return view(S, a, I_DICT_V, "values");
}
NATIVE(m_dict_items) {
  UNUSED;
  return view(S, a, I_DICT_I, "items");
}
NATIVE(m_dict_pop) {
  UNUSED;
  SELF_DICT("pop");
  if (!check_args(I, a, "pop", 2, 3)) return NRes::err();
  Value out;
  bool ok;
  if (I->dict_get(self, a.pos[1], out, ok)) {
    bool found;
    I->dict_del(self, a.pos[1], found);
    return NRes::ret(out);
  }
  if (!ok) return NRes::err();
  if (a.npos > 2) return NRes::ret(a.pos[2]);
  Inst* e = static_cast<Inst*>(I->new_exc(I->e_key, "").o);
  static_cast<Tuple*>(e->args.o)->v[0] = a.pos[1];
  I->exc = vobj(e);
  return NRes::err();
}
NATIVE(m_dict_popitem) {
  UNUSED;
  SELF_DICT("popitem");
  for (std::size_t k = self->e.size(); k-- > 0;) {
    if (self->e[k].k.is_null()) continue;
    Value kk = self->e[k].k, vv = self->e[k].v;
    bool found;
    I->dict_del(self, kk, found);
    return NRes::ret(I->mk_tuple({kk, vv}));
  }
  return I->raise(I->e_key, "popitem(): dictionary is empty");
}
NATIVE(m_dict_setdefault) {
  UNUSED;
  SELF_DICT("setdefault");
  if (!check_args(I, a, "setdefault", 2, 3)) return NRes::err();
  Value out;
  bool ok;
  if (I->dict_get(self, a.pos[1], out, ok)) return NRes::ret(out);
  if (!ok) return NRes::err();
  Value d = a.npos > 2 ? a.pos[2] : Value();
  if (!I->dict_set(self, a.pos[1], d)) return NRes::err();
  return NRes::ret(d);
}
NATIVE(m_dict_update) {
  UNUSED;
  SELF_DICT("update");
  if (a.npos > 2) return I->raise_fmt(I->e_type, "update expected at most 1 argument, got %d", a.npos - 1);
  if (a.npos == 2) {
    bool py;
    if (!dict_update_from(I, self, a.pos[1], py)) return NRes::err();
    if (py) {
      Dict* kw = I->new_dict();
      for (int k = 0; k < a.nkw; k++) I->dict_set(kw, a.kwnames[k], a.kwvals[k]);
      return I->tail_call(I->prelude_fn("_dict_update"), {a.pos[0], a.pos[1], vobj(kw)});
    }
  }
  for (int k = 0; k < a.nkw; k++) I->dict_set(self, a.kwnames[k], a.kwvals[k]);
  return NRes::ret(Value());
}
NATIVE(m_dict_clear) {
  UNUSED;
  SELF_DICT("clear");
  I->dict_clear(self);
  return NRes::ret(Value());
}
NATIVE(m_dict_copy) {
  UNUSED;
  SELF_DICT("copy");
  Dict* d = I->new_dict();
  for (DEntry& e : self->e)
    if (!e.k.is_null()) I->dict_set(d, e.k, e.v);
  return NRes::ret(vobj(d));
}
NATIVE(m_dict_fromkeys) {
  UNUSED;
  StateImpl* I = II;
  if (a.npos < 1) return I->raise(I->e_type, "fromkeys expected at least 1 argument, got 0");
  std::vector<Value> keys;
  if (!I->to_vector(a.pos[0], keys)) return NRes::err();
  Dict* d = I->new_dict();
  for (Value& k : keys)
    if (!I->dict_set(d, k, a.npos > 1 ? a.pos[1] : Value())) return NRes::err();
  return NRes::ret(vobj(d));
}

// ---- set methods -------------------------------------------------------------------------------------------------------------------
#define SELF_SET(nm)                         \
  StateImpl* I = II;                         \
  Dict* self = self_dict(I, a, nm, K_SET);   \
  if (!self) return NRes::err();

NATIVE(m_set_add) {
  UNUSED;
  SELF_SET("add");
  if (!check_args(I, a, "add", 2, 2)) return NRes::err();
  if (!I->dict_set(self, a.pos[1], Value())) return NRes::err();
  return NRes::ret(Value());
}
NATIVE(m_set_remove) {
  UNUSED;
  SELF_SET("remove");
  if (!check_args(I, a, "remove", 2, 2)) return NRes::err();
  bool found;
  if (!I->dict_del(self, a.pos[1], found)) return NRes::err();
  if (!found) {
    Inst* e = static_cast<Inst*>(I->new_exc(I->e_key, "").o);
    static_cast<Tuple*>(e->args.o)->v[0] = a.pos[1];
    I->exc = vobj(e);
    return NRes::err();
  }
  return NRes::ret(Value());
}
NATIVE(m_set_discard) {
  UNUSED;
  SELF_SET("discard");
  if (!check_args(I, a, "discard", 2, 2)) return NRes::err();
  bool found;
  if (!I->dict_del(self, a.pos[1], found)) return NRes::err();
  return NRes::ret(Value());
}
NATIVE(m_set_pop) {
  UNUSED;
  SELF_SET("pop");
  for (DEntry& e : self->e)
    if (!e.k.is_null()) {
      Value k = e.k;
      bool found;
      I->dict_del(self, k, found);
      return NRes::ret(k);
    }
  return I->raise(I->e_key, "pop from an empty set");
}
NATIVE(m_set_clear) {
  UNUSED;
  SELF_SET("clear");
  I->dict_clear(self);
  return NRes::ret(Value());
}
NATIVE(m_set_copy) {
  UNUSED;
  SELF_SET("copy");
  Dict* d = I->new_dict(K_SET);
  for (DEntry& e : self->e)
    if (!e.k.is_null()) I->dict_set(d, e.k, Value());
  return NRes::ret(vobj(d));
}
extern int binop_builtin(StateImpl* I, int op, Value a, Value b, Value& out, bool inplace);
static NRes set_op(State& S, const CallArgs& a, int op, bool inplace, const char* nm) {
  SELF_SET(nm);
  Value acc = a.pos[0];
  if (!inplace) {
    Dict* d = I->new_dict(K_SET);
    for (DEntry& e : self->e)
      if (!e.k.is_null()) I->dict_set(d, e.k, Value());
    acc = vobj(d);
  }
  for (int k = 1; k < a.npos; k++) {
    Value other = a.pos[k];
    if (!is_kind(other, K_SET)) {
      std::vector<Value> items;
      if (!I->is_native_iterable(other)) return I->raise_fmt(I->e_type, "'%s' object is not iterable", I->tname(other));
      if (!I->to_vector(other, items)) return NRes::err();
      Dict* d = I->new_dict(K_SET);
      for (Value& x : items)
        if (!I->dict_set(d, x, Value())) return NRes::err();
      other = vobj(d);
    }
    Value r;
    if (binop_builtin(I, op, acc, other, r, true) != 0) return NRes::err();
  }
  return NRes::ret(inplace ? Value() : acc);
}
NATIVE(m_set_union) {
  UNUSED;
  return set_op(S, a, B_OR, false, "union");
}
NATIVE(m_set_intersection) {
  UNUSED;
  return set_op(S, a, B_AND, false, "intersection");
}
NATIVE(m_set_difference) {
  UNUSED;
  return set_op(S, a, B_SUB, false, "difference");
}
NATIVE(m_set_symdiff) {
  UNUSED;
  return set_op(S, a, B_XOR, false, "symmetric_difference");
}
NATIVE(m_set_update) {
  UNUSED;
  return set_op(S, a, B_OR, true, "update");
}
NATIVE(m_set_issubset) {
  UNUSED;
  SELF_SET("issubset");
  if (!check_args(I, a, "issubset", 2, 2)) return NRes::err();
  std::vector<Value> items;
  if (!I->to_vector(a.pos[1], items)) return NRes::err();
  Dict* o = I->new_dict(K_SET);
  for (Value& x : items) I->dict_set(o, x, Value());
  bool ok;
  Value t;
  for (DEntry& e : self->e)
    if (!e.k.is_null() && !I->dict_get(o, e.k, t, ok)) return NRes::ret(Value::boolean(false));
  return NRes::ret(Value::boolean(true));
}
NATIVE(m_set_issuperset) {
  UNUSED;
  SELF_SET("issuperset");
  if (!check_args(I, a, "issuperset", 2, 2)) return NRes::err();
  std::vector<Value> items;
  if (!I->to_vector(a.pos[1], items)) return NRes::err();
  bool ok;
  Value t;
  for (Value& x : items)
    if (!I->dict_get(self, x, t, ok)) return NRes::ret(Value::boolean(false));
  return NRes::ret(Value::boolean(true));
}
NATIVE(m_set_isdisjoint) {
  UNUSED;
  SELF_SET("isdisjoint");
  if (!check_args(I, a, "isdisjoint", 2, 2)) return NRes::err();
  std::vector<Value> items;
  if (!I->to_vector(a.pos[1], items)) return NRes::err();
  bool ok;
  Value t;
  for (Value& x : items)
    if (I->dict_get(self, x, t, ok)) return NRes::ret(Value::boolean(false));
  return NRes::ret(Value::boolean(true));
}

// ---- numbers -------------------------------------------------------------------------------------------------------------------------
NATIVE(m_float_is_integer) {
  UNUSED;
  StateImpl* I = II;
  if (a.npos != 1 || a.pos[0].t != T_FLOAT) return I->raise(I->e_type, "is_integer() requires a float");
  double d = a.pos[0].d;
  return NRes::ret(Value::boolean(std::isfinite(d) && d == std::floor(d)));
}
NATIVE(m_int_bit_length) {
  UNUSED;
  StateImpl* I = II;
  if (a.npos != 1 || !a.pos[0].is_int()) return I->raise(I->e_type, "bit_length() requires an int");
  std::uint64_t m = a.pos[0].i < 0 ? 0 - static_cast<std::uint64_t>(a.pos[0].i) : static_cast<std::uint64_t>(a.pos[0].i);
  int n = 0;
  while (m) {
    n++;
    m >>= 1;
  }
  return NRes::ret(Value::integer(n));
}

// ---- the prelude ------------------------------------------------------------------------------------------------------------------------
static const char* kPrelude = R"PY(
def _unpack_list(it):
    r = []
    for x in it:
        r.append(x)
    return r

def _tuple(it):
    return tuple(_unpack_list(it))

def _set(it):
    return set(_unpack_list(it))

def _dict(it, kw):
    d = {}
    for k, v in it:
        d[k] = v
    d.update(kw)
    return d

def _dict_update(d, it, kw):
    for k, v in it:
        d[k] = v
    d.update(kw)

def _extend(lst, it):
    for x in it:
        lst.append(x)

def _join(sep, it):
    return sep.join(_unpack_list(it))

def _sum(it, start):
    for x in it:
        start = start + x
    return start

def _any(it):
    for x in it:
        if x:
            return True
    return False

def _all(it):
    for x in it:
        if not x:
            return False
    return True

def _minmax(it, key, default, has_default, ismax):
    first = True
    best = None
    bestkey = None
    for x in it:
        k = x if key is None else key(x)
        if first:
            best, bestkey, first = x, k, False
        elif (bestkey < k) if ismax else (k < bestkey):
            best, bestkey = x, k
    if first:
        if has_default:
            return default
        raise ValueError(("max" if ismax else "min") + "() iterable argument is empty")
    return best

def _sort_key(lst, key, reverse):
    keys = [key(x) for x in lst]
    _sort_by_keys(lst, keys, reverse)

def _sorted(it, key, reverse):
    lst = _unpack_list(it)
    if key is None:
        lst.sort(reverse=reverse)
    else:
        _sort_key(lst, key, reverse)
    return lst

def _enumerate(it, start):
    n = start
    for x in it:
        yield (n, x)
        n += 1

def _zip(*its):
    iters = [iter(i) for i in its]
    if not iters:
        return
    while True:
        vals = []
        for i in iters:
            try:
                vals.append(next(i))
            except StopIteration:
                return
        yield tuple(vals)

def _next_default(it, default):
    try:
        return it.__next__()
    except StopIteration:
        return default

def _close(g):
    g.close()

def map(function, *iterables):
    if len(iterables) == 1:
        for x in iterables[0]:
            yield function(x)
    else:
        for args in _zip(*iterables):
            yield function(*args)

def filter(function, iterable):
    for x in iterable:
        if (x if function is None else function(x)):
            yield x
)PY";

// ---- setup ---------------------------------------------------------------------------------------------------------------------------------
void StateImpl::init_types() {
  auto T = [this](const char* n, Type* base) {
    Type* t = new_type(n, base, true);
    all_types.push_back(t);
    return t;
  };
  t_object = T("object", nullptr);
  t_type = T("type", t_object);
  t_none = T("NoneType", t_object);
  t_int = T("int", t_object);
  t_bool = T("bool", t_int);
  t_float = T("float", t_object);
  t_str = T("str", t_object);
  t_list = T("list", t_object);
  t_tuple = T("tuple", t_object);
  t_dict = T("dict", t_object);
  t_set = T("set", t_object);
  t_function = T("function", t_object);
  t_builtin = T("builtin_function_or_method", t_object);
  t_method = T("method", t_object);
  t_generator = T("generator", t_object);
  t_range = T("range", t_object);
  t_iter = T("iterator", t_object);
  t_slice = T("slice", t_object);
  t_code = T("code", t_object);
  t_cell = T("cell", t_object);
  t_frame = T("frame", t_object);
  t_host = T("host", t_object);
  t_view = T("dict_view", t_object);
  t_staticmethod = T("staticmethod", t_object);
  t_classmethod = T("classmethod", t_object);
  t_property = T("property", t_object);
  t_super = T("super", t_object);
  t_module = T("module", t_object);
  t_module->builtin = false;  // its instances hold attributes
  auto E = [this, &T](const char* n, Type* base) {
    Type* t = T(n, base);
    t->is_exc = true;
    return t;
  };
  e_base = E("BaseException", t_object);
  e_exc = E("Exception", e_base);
  e_genexit = E("GeneratorExit", e_base);
  e_keyboard = E("KeyboardInterrupt", e_base);
  e_systemexit = E("SystemExit", e_base);
  e_abort = E("TaskAbort", e_base);
  e_arith = E("ArithmeticError", e_exc);
  e_zero = E("ZeroDivisionError", e_arith);
  e_overflow = E("OverflowError", e_arith);
  e_assert = E("AssertionError", e_exc);
  e_attr = E("AttributeError", e_exc);
  e_import = E("ImportError", e_exc);
  e_lookup = E("LookupError", e_exc);
  e_index = E("IndexError", e_lookup);
  e_key = E("KeyError", e_lookup);
  e_name = E("NameError", e_exc);
  e_unbound = E("UnboundLocalError", e_name);
  e_runtime = E("RuntimeError", e_exc);
  e_notimpl = E("NotImplementedError", e_runtime);
  e_recursion = E("RecursionError", e_runtime);
  e_stop = E("StopIteration", e_exc);
  e_syntax = E("SyntaxError", e_exc);
  e_type = E("TypeError", e_exc);
  e_value = E("ValueError", e_exc);
  E("ModuleNotFoundError", e_import);
  E("FloatingPointError", e_arith);
  E("UnicodeError", e_value);
  E("OSError", e_exc);
  E("EOFError", e_exc);
  e_memory = E("MemoryError", e_exc);

  const char* names[] = {"__init__", "__str__", "__repr__", "__call__", "__iter__", "__next__", "__len__", "__getitem__", "__setitem__", "__delitem__",
                         "__contains__", "__eq__", "__ne__", "__lt__", "__le__", "__gt__", "__ge__", "__hash__", "__bool__", "__enter__", "__exit__",
                         "__name__", "__class__", "__dict__", "args", "__module__", "__qualname__", "__doc__", "__annotations__", "__builtins__"};
  Str** slots[] = {&s_init, &s_str, &s_repr, &s_call, &s_iter, &s_next, &s_len, &s_getitem, &s_setitem, &s_delitem, &s_contains, &s_eq, &s_ne, &s_lt, &s_le,
                   &s_gt, &s_ge, &s_hash, &s_bool, &s_enter, &s_exit, &s_name, &s_class, &s_dict, &s_args, &s_module, &s_qualname, &s_doc,
                   &s_annotations, &s_builtins};
  for (std::size_t k = 0; k < sizeof names / sizeof names[0]; k++) *slots[k] = intern(names[k]);
  s_empty = intern("");
  s_lambda = intern("<lambda>");
  s_genexpr = intern("<genexpr>");
  s_listcomp = intern("<listcomp>");
  s_setcomp = intern("<setcomp>");
  s_dictcomp = intern("<dictcomp>");
  s_module_name = intern("<module>");
  s_getattr = intern("__getattr__");
  s_value = intern("value");
  s_neg = intern("__neg__");
  s_pos = intern("__pos__");
  s_abs = intern("__abs__");
  s_int = intern("__int__");
  s_float = intern("__float__");
  s_index = intern("__index__");
  const char* ops[] = {"add", "sub", "mul", "truediv", "floordiv", "mod", "pow", "lshift", "rshift", "and", "or", "xor", "matmul"};
  for (int k = 0; k < 13; k++) {
    s_binop[k] = intern(std::string("__") + ops[k] + "__");
    s_rbinop[k] = intern(std::string("__r") + ops[k] + "__");
    s_ibinop[k] = intern(std::string("__i") + ops[k] + "__");
  }
  Type* nit = T("NotImplementedType", t_object);
  notimpl = vobj(new_inst(nit));
}

void StateImpl::init_builtins() {
  globals = new_dict();
  builtins = new_dict();
  modules = new_dict();
  prelude = new_dict();
  auto def = [this](const char* n, NativeFn fn) { dict_set_str(builtins, intern(n), vobj(new_native(n, fn, nullptr))); };
  auto meth = [this](Type* t, const char* n, NativeFn fn) { dict_set_str(t->dict, intern(n), vobj(new_native(n, fn, nullptr))); };
  auto ctor = [this](Type* t, NativeFn fn) { dict_set_str(t->dict, intern("__new__"), vobj(new_native(t->name->s, fn, nullptr))); };

  def("print", bi_print);
  def("len", bi_len);
  def("enumerate", bi_enumerate);
  def("zip", bi_zip);
  def("reversed", bi_reversed);
  def("iter", bi_iter);
  def("next", bi_next);
  def("sorted", bi_sorted);
  def("min", bi_min);
  def("max", bi_max);
  def("sum", bi_sum);
  def("any", bi_any);
  def("all", bi_all);
  def("abs", bi_abs);
  def("isinstance", bi_isinstance);
  def("issubclass", bi_issubclass);
  def("repr", bi_repr);
  def("round", bi_round);
  def("hasattr", bi_hasattr);
  def("getattr", bi_getattr);
  def("setattr", bi_setattr);
  def("delattr", bi_delattr);
  def("id", bi_id);
  def("hash", bi_hash);
  def("chr", bi_chr);
  def("ord", bi_ord);
  def("hex", bi_hex);
  def("oct", bi_oct);
  def("bin", bi_bin);
  def("divmod", bi_divmod);
  def("pow", bi_pow);
  def("callable", bi_callable);
  def("format", bi_format);
  def("vars", bi_vars);
  def("globals", bi_globals);
  dict_set_str(prelude, intern("_sort_by_keys"), vobj(new_native("_sort_by_keys", bi_sort_by_keys, nullptr)));

  ctor(t_object, ctor_object);
  ctor(t_type, ctor_type);
  ctor(t_int, ctor_int);
  ctor(t_bool, ctor_bool);
  ctor(t_float, ctor_float);
  ctor(t_str, ctor_str);
  ctor(t_list, ctor_list);
  ctor(t_tuple, ctor_tuple);
  ctor(t_dict, ctor_dict);
  ctor(t_set, ctor_set);
  ctor(t_range, ctor_range);
  ctor(t_slice, ctor_slice);
  ctor(t_super, bi_super);
  ctor(t_staticmethod, bi_staticmethod);
  ctor(t_classmethod, bi_classmethod);
  ctor(t_property, bi_property);
  meth(t_property, "setter", m_property_setter);
  for (Type* t : {t_object, t_type, t_int, t_bool, t_float, t_str, t_list, t_tuple, t_dict, t_set, t_range, t_slice, t_super, t_staticmethod,
                  t_classmethod, t_property})
    dict_set_str(builtins, t->name, vobj(t));
  dict_set_str(builtins, intern("frozenset"), vobj(t_set));
  for (Type* t : all_types)
    if (t->is_exc && t != e_abort) dict_set_str(builtins, t->name, vobj(t));
  dict_set_str(builtins, intern("NotImplemented"), notimpl);
  dict_set_str(builtins, intern("Ellipsis"), vobj(intern("Ellipsis")));
  dict_set_str(builtins, intern("__name__"), vobj(intern("builtins")));

  meth(t_object, "__init__", m_object_init);
  meth(e_base, "__init__", m_exc_init);
  meth(e_base, "with_traceback", m_exc_with_traceback);

  meth(t_generator, "send", m_gen_send);
  meth(t_generator, "throw", m_gen_throw);
  meth(t_generator, "close", m_gen_close);
  meth(t_generator, "__next__", m_gen_next);
  meth(t_generator, "__iter__", m_gen_iter);

  meth(t_str, "join", m_str_join);
  meth(t_str, "split", m_str_split);
  meth(t_str, "rsplit", m_str_rsplit);
  meth(t_str, "splitlines", m_str_splitlines);
  meth(t_str, "strip", m_str_strip);
  meth(t_str, "lstrip", m_str_lstrip);
  meth(t_str, "rstrip", m_str_rstrip);
  meth(t_str, "replace", m_str_replace);
  meth(t_str, "startswith", m_str_startswith);
  meth(t_str, "endswith", m_str_endswith);
  meth(t_str, "removeprefix", m_str_removeprefix);
  meth(t_str, "removesuffix", m_str_removesuffix);
  meth(t_str, "find", m_str_find);
  meth(t_str, "rfind", m_str_rfind);
  meth(t_str, "index", m_str_index);
  meth(t_str, "rindex", m_str_rindex);
  meth(t_str, "count", m_str_count);
  meth(t_str, "upper", m_str_upper);
  meth(t_str, "lower", m_str_lower);
  meth(t_str, "capitalize", m_str_capitalize);
  meth(t_str, "title", m_str_title);
  meth(t_str, "swapcase", m_str_swapcase);
  meth(t_str, "isdigit", m_str_isdigit);
  meth(t_str, "isnumeric", m_str_isdigit);
  meth(t_str, "isdecimal", m_str_isdigit);
  meth(t_str, "isalpha", m_str_isalpha);
  meth(t_str, "isalnum", m_str_isalnum);
  meth(t_str, "isspace", m_str_isspace);
  meth(t_str, "isupper", m_str_isupper);
  meth(t_str, "islower", m_str_islower);
  meth(t_str, "ljust", m_str_ljust);
  meth(t_str, "rjust", m_str_rjust);
  meth(t_str, "center", m_str_center);
  meth(t_str, "zfill", m_str_zfill);
  meth(t_str, "partition", m_str_partition);
  meth(t_str, "rpartition", m_str_rpartition);
  meth(t_str, "format", m_str_format);
  meth(t_str, "encode", m_str_encode);

  meth(t_list, "append", m_list_append);
  meth(t_list, "extend", m_list_extend);
  meth(t_list, "insert", m_list_insert);
  meth(t_list, "pop", m_list_pop);
  meth(t_list, "remove", m_list_remove);
  meth(t_list, "index", m_list_index);
  meth(t_list, "count", m_list_count);
  meth(t_list, "reverse", m_list_reverse);
  meth(t_list, "clear", m_list_clear);
  meth(t_list, "copy", m_list_copy);
  meth(t_list, "sort", m_list_sort);

  meth(t_tuple, "index", m_tuple_index);
  meth(t_tuple, "count", m_tuple_count);

  meth(t_dict, "get", m_dict_get);
  meth(t_dict, "keys", m_dict_keys);
  meth(t_dict, "values", m_dict_values);
  meth(t_dict, "items", m_dict_items);
  meth(t_dict, "pop", m_dict_pop);
  meth(t_dict, "popitem", m_dict_popitem);
  meth(t_dict, "setdefault", m_dict_setdefault);
  meth(t_dict, "update", m_dict_update);
  meth(t_dict, "clear", m_dict_clear);
  meth(t_dict, "copy", m_dict_copy);
  {
    Wrap* w = alloc<Wrap>(K_WRAP);
    w->wk = W_STATIC;
    w->fn = vobj(new_native("fromkeys", m_dict_fromkeys, nullptr));
    w->setter = Value();
    dict_set_str(t_dict->dict, intern("fromkeys"), vobj(w));
  }

  meth(t_set, "add", m_set_add);
  meth(t_set, "remove", m_set_remove);
  meth(t_set, "discard", m_set_discard);
  meth(t_set, "pop", m_set_pop);
  meth(t_set, "clear", m_set_clear);
  meth(t_set, "copy", m_set_copy);
  meth(t_set, "union", m_set_union);
  meth(t_set, "intersection", m_set_intersection);
  meth(t_set, "difference", m_set_difference);
  meth(t_set, "symmetric_difference", m_set_symdiff);
  meth(t_set, "update", m_set_update);
  meth(t_set, "issubset", m_set_issubset);
  meth(t_set, "issuperset", m_set_issuperset);
  meth(t_set, "isdisjoint", m_set_isdisjoint);

  meth(t_float, "is_integer", m_float_is_integer);
  meth(t_int, "bit_length", m_int_bit_length);

  dict_set_str(globals, intern("__name__"), vobj(intern("__main__")));

  // trampolines: a call task's bottom frame, and the frame that runs finalizers
  tramp_call = alloc<Code>(K_CODE);
  tramp_call->name = tramp_call->qualname = intern("<call>");
  tramp_call->filename = intern("<host>");
  tramp_call->code.push_back(Instr{CALL_EX, 0, 0, 1, Value(), nullptr, {0, 0}, false, Value(), nullptr});
  tramp_call->code.push_back(Instr{RETURN_VALUE, 0, 0, 0, Value(), nullptr, {0, 0}, false, Value(), nullptr});
  tramp_call->lines.assign(2, 0);
  tramp_call->stacksize = 4;
  tramp_fin = alloc<Code>(K_CODE);
  tramp_fin->name = tramp_fin->qualname = intern("<finalize>");
  tramp_fin->filename = intern("<host>");
  tramp_fin->consts.push_back(Value());
  tramp_fin->code.push_back(Instr{LOAD_CONST, 0, 0, 0, Value(), nullptr, {0, 0}, false, Value(), nullptr});
  tramp_fin->code.push_back(Instr{RETURN_VALUE, 0, 0, 0, Value(), nullptr, {0, 0}, false, Value(), nullptr});
  tramp_fin->lines.assign(2, 0);
  tramp_fin->stacksize = 2;

  // the prelude: its functions see the builtins through their own globals
  std::string err;
  int line = 0;
  Code* c = compile(kPrelude, "<prelude>", M_EXEC, err, line);
  if (!c) {
    S->err("nfcast-py: the prelude does not compile: " + err + "\n");
    return;
  }
  Dict* saved = globals;
  globals = prelude;
  dict_set_str(prelude, intern("__name__"), vobj(intern("builtins")));
  Result r = run_code(c);
  globals = saved;
  if (r.status != Result::Done) {
    S->err("nfcast-py: the prelude failed: " + r.exc_type + ": " + r.message + "\n");
    return;
  }
  dict_set_str(builtins, intern("map"), prelude_fn("map"));
  dict_set_str(builtins, intern("filter"), prelude_fn("filter"));
}

// ---- State --------------------------------------------------------------------------------------------------------------------------
State::State() {
  I = new StateImpl(this);
  out = [](std::string_view s) { fwrite(s.data(), 1, s.size(), stdout); };
  err = [](std::string_view s) { fwrite(s.data(), 1, s.size(), stderr); };
  I->init_types();
  I->init_builtins();
}

State::~State() {
  Obj* o = I->heap;
  while (o) {
    Obj* n = o->gcnext;
    I->free_obj(o);
    o = n;
  }
  delete I;
}

Value State::globals() { return vobj(I->globals); }
Value State::get_global(std::string_view name) { return I->dict_get_str(I->globals, I->intern(name)); }
void State::set_global(std::string_view name, Value v) { I->dict_set_str(I->globals, I->intern(name), v); }
void State::del_global(std::string_view name) {
  bool found;
  I->dict_del(I->globals, vobj(I->intern(name)), found);
}
void State::register_module(std::string_view name, Value module) {
  if (is_kind(module, K_DICT)) {
    Inst* m = I->new_inst(I->t_module);
    m->dict = static_cast<Dict*>(module.o);
    if (I->dict_get_str(m->dict, I->s_name).is_null()) I->dict_set_str(m->dict, I->s_name, vobj(I->new_str(name)));
    module = vobj(m);
  }
  I->dict_set_str(I->modules, I->intern(name), module);
}
Value State::native(std::string_view name, NativeFn fn, void* data) { return vobj(I->new_native(name, fn, data)); }
void State::def_builtin(std::string_view name, Value v) { I->dict_set_str(I->builtins, I->intern(name), v); }
Value State::builtin(std::string_view name) { return I->dict_get_str(I->builtins, I->intern(name)); }

}  // namespace py
}  // namespace nfcast
