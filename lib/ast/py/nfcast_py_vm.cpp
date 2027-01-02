// nfcast-py: the evaluator (docs/notes/nfcast-py.md, "Execution model").
//
// Frames are heap objects linked by `back`; one loop runs the top frame of a task. A Python call pushes a frame and the
// loop goes on in it; a return, a yield or an exception hands control to the caller frame through the callee's RetKind,
// which says what the caller was doing (an ordinary call, a for loop over a generator, yield from, close()...). Nothing
// of Python's state is kept on the C stack between instructions, so a task can stop after any instruction (a native
// suspension) and a generator is a frame that is not linked to a caller.
#include <cinttypes>
#include <cmath>

#include "nfcast_py_impl.hpp"

namespace nfcast {
namespace py {

int str_to_int_code(std::string_view s, int base, std::int64_t& out);

namespace {



inline bool both_int(Value a, Value b) { return (a.t == T_INT || a.t == T_BOOL) && (b.t == T_INT || b.t == T_BOOL); }
inline bool is_num(Value a) { return a.t == T_INT || a.t == T_BOOL || a.t == T_FLOAT; }
inline double as_dbl(Value a) {
  if (a.t == T_FLOAT) return a.d;
  if (is_big(a)) return big_to_double(a);
  return static_cast<double>(a.i);
}

const char* binop_sym(int op) {
  static const char* s[] = {"+", "-", "*", "/", "//", "%", "** or pow()", "<<", ">>", "&", "|", "^", "@"};
  return s[op];
}
const char* cmp_sym(int op) {
  static const char* s[] = {"<", "<=", "==", "!=", ">", ">="};
  return s[op];
}

}  // namespace

// ---- arithmetic ------------------------------------------------------------------------------------------------------------
// 0: done, 1: raised, 2: overflow (caller widens to a bigint); not a built-in combination (an instance may define the operator)
static int int_pow(StateImpl* I, std::int64_t b, std::int64_t e, Value& out) {
  if (e < 0) {
    if (b == 0) {
      I->raise(I->e_zero, "zero to a negative power");
      return 1;
    }
    out = Value::number(std::pow(static_cast<double>(b), static_cast<double>(e)));
    return 0;
  }
  std::int64_t r = 1;
  while (e) {
    if (e & 1) {
      if (__builtin_mul_overflow(r, b, &r)) goto over;
    }
    e >>= 1;
    if (e && __builtin_mul_overflow(b, b, &b)) goto over;
  }
  out = Value::integer(r);
  return 0;
over:
  return 2;  // overflow: the caller widens to a bigint instead of raising
}

static void float_divmod(double vx, double wx, double& floordiv, double& mod) {
  mod = std::fmod(vx, wx);
  double div = (vx - mod) / wx;
  if (mod) {
    if ((wx < 0) != (mod < 0)) {
      mod += wx;
      div -= 1.0;
    }
  } else {
    mod = std::copysign(0.0, wx);
  }
  if (div) {
    floordiv = std::floor(div);
    if (div - floordiv > 0.5) floordiv += 1.0;
  } else {
    floordiv = std::copysign(0.0, vx / wx);
  }
}

static int seq_repeat(StateImpl* I, Value seq, std::int64_t n, Value& out) {
  if (n < 0) n = 0;
  if (is_kind(seq, K_STR)) {
    const std::string& s = as_str(seq)->s;
    if (n > 0 && s.size() * static_cast<std::uint64_t>(n) > (1u << 30)) {
      I->raise(I->e_overflow, "repeated string is too long");
      return 1;
    }
    if (!I->reserve(s.size() * static_cast<std::uint64_t>(n))) return 1;
    std::string r;
    r.reserve(s.size() * n);
    for (std::int64_t k = 0; k < n; k++) r += s;
    out = vobj(I->new_str(r));
    return 0;
  }
  auto& v = is_kind(seq, K_LIST) ? static_cast<List*>(seq.o)->v : static_cast<Tuple*>(seq.o)->v;
  if (n > 0 && v.size() * static_cast<std::uint64_t>(n) > (1u << 28)) {
    I->raise(I->e_overflow, "repeated sequence is too long");
    return 1;
  }
  if (!I->reserve(v.size() * static_cast<std::uint64_t>(n) * sizeof(Value))) return 1;
  std::vector<Value> r;
  r.reserve(v.size() * n);
  for (std::int64_t k = 0; k < n; k++) r.insert(r.end(), v.begin(), v.end());
  if (is_kind(seq, K_LIST)) {
    List* l = I->new_list();
    l->v.swap(r);
    out = vobj(l);
  } else {
    Tuple* t = I->new_tuple();
    t->v.swap(r);
    out = vobj(t);
  }
  return 0;
}

int binop_builtin(StateImpl* I, int op, Value a, Value b, Value& out, bool inplace) {
  if (is_big(a) || is_big(b)) {
    if (is_big(a) && b.t == T_FLOAT) goto numeric;
    if (is_big(b) && a.t == T_FLOAT) goto numeric;
    if (a.t == T_INT || a.t == T_BOOL || is_big(a)) return big_binop(I, op, a, b, out);
    if (b.t == T_INT || b.t == T_BOOL || is_big(b)) return big_binop(I, op, a, b, out);
  }
  if (both_int(a, b)) {
    std::int64_t x = a.i, y = b.i, r;
    switch (op) {
      case B_ADD:
        if (__builtin_add_overflow(x, y, &r)) return big_binop(I, op, a, b, out);
        out = Value::integer(r);
        return 0;
      case B_SUB:
        if (__builtin_sub_overflow(x, y, &r)) return big_binop(I, op, a, b, out);
        out = Value::integer(r);
        return 0;
      case B_MUL:
        if (__builtin_mul_overflow(x, y, &r)) return big_binop(I, op, a, b, out);
        out = Value::integer(r);
        return 0;
      case B_TRUEDIV:
        if (y == 0) {
          I->raise(I->e_zero, "division by zero");
          return 1;
        }
        out = Value::number(static_cast<double>(x) / static_cast<double>(y));
        return 0;
      case B_FLOORDIV:
      case B_MOD: {
        if (y == 0) {
          I->raise(I->e_zero, "division by zero");
          return 1;
        }
        if (x == INT64_MIN && y == -1) {
          if (op == B_MOD) {
            out = Value::integer(0);
            return 0;
          }
          return big_binop(I, op, a, b, out);  // 2^63
        }
        std::int64_t q = x / y, m = x % y;
        if (m != 0 && ((m < 0) != (y < 0))) {
          q -= 1;
          m += y;
        }
        out = Value::integer(op == B_FLOORDIV ? q : m);
        return 0;
      }
      case B_POW: {
        int pr = int_pow(I, x, y, out);
        if (pr == 0) return 0;
        if (pr == 2) return big_binop(I, op, a, b, out);
        return 1;
      }
      case B_LSHIFT:
        if (y < 0) {
          I->raise(I->e_value, "negative shift count");
          return 1;
        }
        if (x == 0) {
          out = Value::integer(0);
          return 0;
        }
        if (y >= 63 || (x > 0 ? x > (INT64_MAX >> y) : x < (INT64_MIN >> y))) return big_binop(I, op, a, b, out);
        out = Value::integer(static_cast<std::int64_t>(static_cast<std::uint64_t>(x) << y));
        return 0;
      case B_RSHIFT:
        if (y < 0) {
          I->raise(I->e_value, "negative shift count");
          return 1;
        }
        out = Value::integer(y >= 64 ? (x < 0 ? -1 : 0) : x >> y);
        return 0;
      case B_AND:
        out = a.t == T_BOOL && b.t == T_BOOL ? Value::boolean(x & y) : Value::integer(x & y);
        return 0;
      case B_OR:
        out = a.t == T_BOOL && b.t == T_BOOL ? Value::boolean(x | y) : Value::integer(x | y);
        return 0;
      case B_XOR:
        out = a.t == T_BOOL && b.t == T_BOOL ? Value::boolean(x ^ y) : Value::integer(x ^ y);
        return 0;
      default:
        goto unsupported;
    }
  }
 numeric:
  if (is_num(a) && is_num(b)) {
    double x = as_dbl(a), y = as_dbl(b);
    switch (op) {
      case B_ADD: out = Value::number(x + y); return 0;
      case B_SUB: out = Value::number(x - y); return 0;
      case B_MUL: out = Value::number(x * y); return 0;
      case B_TRUEDIV:
        if (y == 0) {
          I->raise(I->e_zero, "division by zero");
          return 1;
        }
        out = Value::number(x / y);
        return 0;
      case B_FLOORDIV:
      case B_MOD: {
        if (y == 0) {
          I->raise(I->e_zero, "division by zero");
          return 1;
        }
        double fd, md;
        float_divmod(x, y, fd, md);
        out = Value::number(op == B_FLOORDIV ? fd : md);
        return 0;
      }
      case B_POW:
        if (x == 0 && y < 0) {
          I->raise(I->e_zero, "zero to a negative power");
          return 1;
        }
        if (x < 0 && y != std::floor(y)) {
          I->raise(I->e_value, "negative number cannot be raised to a fractional power (complex numbers are not supported)");
          return 1;
        }
        out = Value::number(std::pow(x, y));
        return 0;
      default:
        goto unsupported;
    }
  }
  if (a.t == T_OBJ) {
    OKind ka = a.o->kind;
    if (ka == K_STR) {
      if (op == B_ADD) {
        if (!is_kind(b, K_STR)) {
          I->raise_fmt(I->e_type, "can only concatenate str (not \"%s\") to str", I->tname(b));
          return 1;
        }
        if (!I->reserve(std::uint64_t(as_str(a)->s.size()) + as_str(b)->s.size())) return 1;
        out = vobj(I->new_str(as_str(a)->s + as_str(b)->s));
        return 0;
      }
      if (op == B_MUL && b.is_int()) return seq_repeat(I, a, b.i, out);
      if (op == B_MOD) {
        std::string r;
        if (!percent_format(I, as_str(a), b, r)) return 1;
        out = vobj(I->new_str(r));
        return 0;
      }
    }
    if (ka == K_LIST || ka == K_TUPLE) {
      if (op == B_ADD) {
        if (ka == K_LIST && inplace) {
          std::vector<Value> extra;
          if (I->is_native_iterable(b)) {
            if (!I->to_vector(b, extra)) return 1;
          } else if (is_kind(b, K_GEN) || is_kind(b, K_INST)) {
            Value r;
            if (!I->call_nested(I->prelude_fn("_unpack_list"), {b}, r)) return 1;
            extra = static_cast<List*>(r.o)->v;
          } else {
            I->raise_fmt(I->e_type, "'%s' object is not iterable", I->tname(b));
            return 1;
          }
          List* l = static_cast<List*>(a.o);
          std::size_t cap = l->v.capacity();
          l->v.insert(l->v.end(), extra.begin(), extra.end());
          I->charge_growth(l->v, cap);
          out = a;
          return 0;
        }
        if (!is_kind(b, ka)) {
          I->raise_fmt(I->e_type, "can only concatenate %s (not \"%s\") to %s", I->tname(a), I->tname(b), I->tname(a));
          return 1;
        }
        auto& x = ka == K_LIST ? static_cast<List*>(a.o)->v : static_cast<Tuple*>(a.o)->v;
        auto& y = ka == K_LIST ? static_cast<List*>(b.o)->v : static_cast<Tuple*>(b.o)->v;
        if (!I->reserve((std::uint64_t(x.size()) + y.size()) * sizeof(Value))) return 1;
        std::vector<Value> r(x);
        r.insert(r.end(), y.begin(), y.end());
        if (ka == K_LIST) {
          List* l = I->new_list();
          l->v.swap(r);
          out = vobj(l);
        } else {
          Tuple* t = I->new_tuple();
          t->v.swap(r);
          out = vobj(t);
        }
        return 0;
      }
      if (op == B_MUL && b.is_int()) {
        if (ka == K_LIST && inplace) {
          Value r;
          if (seq_repeat(I, a, b.i, r)) return 1;
          static_cast<List*>(a.o)->v.swap(static_cast<List*>(r.o)->v);
          out = a;
          return 0;
        }
        return seq_repeat(I, a, b.i, out);
      }
    }
    if (ka == K_DICT && op == B_OR && is_kind(b, K_DICT)) {
      Dict* d = inplace ? static_cast<Dict*>(a.o) : I->new_dict();
      if (!inplace)
        for (DEntry& e : static_cast<Dict*>(a.o)->e)
          if (!e.k.is_null()) I->dict_set(d, e.k, e.v);
      for (DEntry& e : static_cast<Dict*>(b.o)->e)
        if (!e.k.is_null()) I->dict_set(d, e.k, e.v);
      out = vobj(d);
      return 0;
    }
    if (ka == K_SET && is_kind(b, K_SET) && (op == B_OR || op == B_AND || op == B_SUB || op == B_XOR)) {
      Dict* x = static_cast<Dict*>(a.o);
      Dict* y = static_cast<Dict*>(b.o);
      Dict* r = I->new_dict(K_SET);
      bool ok;
      Value tmp;
      for (DEntry& e : x->e) {
        if (e.k.is_null()) continue;
        bool in_y = I->dict_get(y, e.k, tmp, ok);
        if ((op == B_OR) || (op == B_AND && in_y) || ((op == B_SUB || op == B_XOR) && !in_y)) I->dict_set(r, e.k, Value());
      }
      if (op == B_OR || op == B_XOR)
        for (DEntry& e : y->e) {
          if (e.k.is_null()) continue;
          bool in_x = I->dict_get(x, e.k, tmp, ok);
          if (op == B_OR || !in_x) I->dict_set(r, e.k, Value());
        }
      if (inplace) {
        x->e.swap(r->e);
        x->idx.swap(r->idx);
        std::swap(x->used, r->used);
        out = a;
      } else {
        out = vobj(r);
      }
      return 0;
    }
  }
  if (b.t == T_OBJ && (b.o->kind == K_LIST || b.o->kind == K_TUPLE || b.o->kind == K_STR) && op == B_MUL && a.is_int())
    return seq_repeat(I, b, a.i, out);
unsupported:
  if ((a.t == T_OBJ && a.o->kind == K_INST) || (b.t == T_OBJ && b.o->kind == K_INST)) return 2;
  I->raise_fmt(I->e_type, "unsupported operand type(s) for %s%s: '%s' and '%s'", binop_sym(op), inplace ? "=" : "", I->tname(a), I->tname(b));
  return 1;
}

// <, <=, >, >= on built-in values. 0 done (out), 1 raised, 2 an instance is involved
static int order_builtin(StateImpl* I, int op, Value a, Value b, bool& out);
static int seq_order(StateImpl* I, int op, const std::vector<Value>& x, const std::vector<Value>& y, bool& out) {
  std::size_t n = x.size() < y.size() ? x.size() : y.size();
  for (std::size_t k = 0; k < n; k++) {
    bool ok;
    bool e = I->eq(x[k], y[k], ok);
    if (!ok) return 1;
    if (!e) return order_builtin(I, op, x[k], y[k], out);
  }
  std::size_t lx = x.size(), ly = y.size();
  switch (op) {
    case C_LT: out = lx < ly; break;
    case C_LE: out = lx <= ly; break;
    case C_GT: out = lx > ly; break;
    case C_GE: out = lx >= ly; break;
  }
  return 0;
}
static int order_builtin(StateImpl* I, int op, Value a, Value b, bool& out) {
  if (both_int(a, b)) {
    switch (op) {
      case C_LT: out = a.i < b.i; break;
      case C_LE: out = a.i <= b.i; break;
      case C_GT: out = a.i > b.i; break;
      case C_GE: out = a.i >= b.i; break;
    }
    return 0;
  }
  if (is_num(a) && is_num(b)) {
    double x = as_dbl(a), y = as_dbl(b);
    switch (op) {
      case C_LT: out = x < y; break;
      case C_LE: out = x <= y; break;
      case C_GT: out = x > y; break;
      case C_GE: out = x >= y; break;
    }
    return 0;
  }
  if (a.t == T_OBJ && b.t == T_OBJ && a.o->kind == b.o->kind) {
    switch (a.o->kind) {
      case K_STR: {
        int c = as_str(a)->s.compare(as_str(b)->s);
        out = op == C_LT ? c < 0 : op == C_LE ? c <= 0 : op == C_GT ? c > 0 : c >= 0;
        return 0;
      }
      case K_LIST: return seq_order(I, op, static_cast<List*>(a.o)->v, static_cast<List*>(b.o)->v, out);
      case K_TUPLE: return seq_order(I, op, static_cast<Tuple*>(a.o)->v, static_cast<Tuple*>(b.o)->v, out);
      case K_SET: {
        Dict* x = static_cast<Dict*>(a.o);
        Dict* y = static_cast<Dict*>(b.o);
        auto subset = [&](Dict* p, Dict* q) {
          bool ok;
          Value t;
          for (DEntry& e : p->e)
            if (!e.k.is_null() && !I->dict_get(q, e.k, t, ok)) return false;
          return true;
        };
        switch (op) {
          case C_LT: out = x->used < y->used && subset(x, y); break;
          case C_LE: out = subset(x, y); break;
          case C_GT: out = x->used > y->used && subset(y, x); break;
          case C_GE: out = subset(y, x); break;
        }
        return 0;
      }
      default: break;
    }
  }
  if ((a.t == T_OBJ && a.o->kind == K_INST) || (b.t == T_OBJ && b.o->kind == K_INST)) return 2;
  I->raise_fmt(I->e_type, "'%s' not supported between instances of '%s' and '%s'", cmp_sym(op), I->tname(a), I->tname(b));
  return 1;
}

// For sort and min/max: a < b with instances' __lt__ called nested. 1 / 0, -1 raised.
int StateImpl::cmp_lt(Value a, Value b) {
  bool out = false;
  int r = order_builtin(this, C_LT, a, b, out);
  if (r == 0) return out ? 1 : 0;
  if (r == 1) return -1;
  Value m = is_kind(a, K_INST) ? lookup_type(type_of(a), s_lt) : Value::null();
  if (!m.is_null()) {
    Value res;
    if (!call_nested(m, {a, b}, res)) return -1;
    bool ok;
    bool t = truthy(res, ok);
    return ok ? (t ? 1 : 0) : -1;
  }
  m = is_kind(b, K_INST) ? lookup_type(type_of(b), s_gt) : Value::null();
  if (!m.is_null()) {
    Value res;
    if (!call_nested(m, {b, a}, res)) return -1;
    bool ok;
    bool t = truthy(res, ok);
    return ok ? (t ? 1 : 0) : -1;
  }
  raise_fmt(e_type, "'<' not supported between instances of '%s' and '%s'", tname(a), tname(b));
  return -1;
}

// ---- subscripts --------------------------------------------------------------------------------------------------------------
static bool index_of(StateImpl* I, Value k, std::int64_t& out) {
  if (k.is_int()) {
    out = k.i;
    return true;
  }
  I->raise_fmt(I->e_type, "indices must be integers or slices, not %s", I->tname(k));
  return false;
}

// Python's slice.indices: start, stop, step and the length for a sequence of LEN.
bool slice_indices(StateImpl* I, Slice* s, std::int64_t len, std::int64_t& start, std::int64_t& stop, std::int64_t& step, std::int64_t& n) {
  step = 1;
  if (!s->step.is_none()) {
    if (!s->step.is_int()) {
      I->raise(I->e_type, "slice indices must be integers or None or have an __index__ method");
      return false;
    }
    step = s->step.i;
    if (step == 0) {
      I->raise(I->e_value, "slice step cannot be zero");
      return false;
    }
  }
  auto norm = [&](Value v, std::int64_t def, std::int64_t& out) -> bool {
    if (v.is_none()) {
      out = def;
      return true;
    }
    if (!v.is_int()) {
      I->raise(I->e_type, "slice indices must be integers or None or have an __index__ method");
      return false;
    }
    std::int64_t x = v.i;
    if (x < 0) {
      x += len;
      if (x < 0) x = step < 0 ? -1 : 0;
    } else if (x >= len) {
      x = step < 0 ? len - 1 : len;
    }
    out = x;
    return true;
  };
  if (!norm(s->lo, step < 0 ? len - 1 : 0, start)) return false;
  if (!norm(s->hi, step < 0 ? -1 : len, stop)) return false;
  if (step > 0)
    n = start < stop ? (stop - start + step - 1) / step : 0;
  else
    n = start > stop ? (start - stop - step - 1) / (-step) : 0;
  return true;
}

// 0 done, 1 raised, 2 an instance (__getitem__)
int getitem_builtin(StateImpl* I, Value o, Value k, Value& out) {
  if (o.t != T_OBJ) {
    I->raise_fmt(I->e_type, "'%s' object is not subscriptable", I->tname(o));
    return 1;
  }
  switch (o.o->kind) {
    case K_LIST:
    case K_TUPLE: {
      bool list = o.o->kind == K_LIST;
      auto& v = list ? static_cast<List*>(o.o)->v : static_cast<Tuple*>(o.o)->v;
      if (is_kind(k, K_SLICE)) {
        std::int64_t st, sp, step, n;
        if (!slice_indices(I, static_cast<Slice*>(k.o), static_cast<std::int64_t>(v.size()), st, sp, step, n)) return 1;
        std::vector<Value> r;
        r.reserve(n);
        for (std::int64_t i = 0, p = st; i < n; i++, p += step) r.push_back(v[p]);
        if (list) {
          List* l = I->new_list();
          l->v.swap(r);
          out = vobj(l);
        } else {
          Tuple* t = I->new_tuple();
          t->v.swap(r);
          out = vobj(t);
        }
        return 0;
      }
      if (!k.is_int()) {
        I->raise_fmt(I->e_type, "%s indices must be integers or slices, not %s", I->tname(o), I->tname(k));
        return 1;
      }
      std::int64_t i = k.i;
      if (i < 0) i += static_cast<std::int64_t>(v.size());
      if (i < 0 || i >= static_cast<std::int64_t>(v.size())) {
        I->raise_fmt(I->e_index, "%s index out of range", list ? "list" : "tuple");
        return 1;
      }
      out = v[i];
      return 0;
    }
    case K_STR: {
      Str* s = as_str(o);
      bool ascii = I->str_len(s) == static_cast<std::int64_t>(s->s.size());
      std::int64_t len = I->str_len(s);
      if (is_kind(k, K_SLICE)) {
        std::int64_t st, sp, step, n;
        if (!slice_indices(I, static_cast<Slice*>(k.o), len, st, sp, step, n)) return 1;
        std::string r;
        if (ascii) {
          if (step == 1) {
            r = s->s.substr(n > 0 ? st : 0, n);
          } else {
            for (std::int64_t i = 0, p = st; i < n; i++, p += step) r += s->s[p];
          }
        } else {
          std::vector<std::size_t> offs;
          for (std::size_t p = 0; p < s->s.size();) {
            offs.push_back(p);
            utf8_get(s->s, p);
          }
          offs.push_back(s->s.size());
          for (std::int64_t i = 0, p = st; i < n; i++, p += step) r += s->s.substr(offs[p], offs[p + 1] - offs[p]);
        }
        out = vobj(I->new_str(r));
        return 0;
      }
      if (!k.is_int()) {
        I->raise_fmt(I->e_type, "string indices must be integers, not '%s'", I->tname(k));
        return 1;
      }
      std::int64_t i = k.i;
      if (i < 0) i += len;
      if (i < 0 || i >= len) {
        I->raise(I->e_index, "string index out of range");
        return 1;
      }
      if (ascii) {
        out = vobj(I->intern(std::string_view(s->s).substr(i, 1)));
      } else {
        std::size_t b = utf8_offset(s->s, i), e = b;
        utf8_get(s->s, e);
        out = vobj(I->new_str(std::string_view(s->s).substr(b, e - b)));
      }
      return 0;
    }
    case K_DICT: {
      bool ok;
      if (I->dict_get(static_cast<Dict*>(o.o), k, out, ok)) return 0;
      if (!ok) return 1;
      Inst* e = static_cast<Inst*>(I->new_exc(I->e_key, "").o);
      static_cast<Tuple*>(e->args.o)->v[0] = k;
      I->exc = vobj(e);
      return 1;
    }
    case K_RANGE: {
      Range* r = static_cast<Range*>(o.o);
      std::int64_t len = r->len();
      if (is_kind(k, K_SLICE)) {
        std::int64_t st, sp, step, n;
        if (!slice_indices(I, static_cast<Slice*>(k.o), len, st, sp, step, n)) return 1;
        Range* nr = I->alloc<Range>(K_RANGE);
        nr->start = r->start + st * r->step;
        nr->step = r->step * step;
        nr->stop = nr->start + n * nr->step;
        out = vobj(nr);
        return 0;
      }
      std::int64_t i;
      if (!index_of(I, k, i)) return 1;
      if (i < 0) i += len;
      if (i < 0 || i >= len) {
        I->raise(I->e_index, "range object index out of range");
        return 1;
      }
      out = Value::integer(r->start + i * r->step);
      return 0;
    }
    case K_INST:
      return 2;
    case K_TYPE:
      // list[int] and friends: generic aliases are the class itself here
      out = o;
      return 0;
    default:
      I->raise_fmt(I->e_type, "'%s' object is not subscriptable", I->tname(o));
      return 1;
  }
}

int setitem_builtin(StateImpl* I, Value o, Value k, Value v) {
  if (is_kind(o, K_LIST)) {
    List* l = static_cast<List*>(o.o);
    if (is_kind(k, K_SLICE)) {
      std::int64_t st, sp, step, n;
      if (!slice_indices(I, static_cast<Slice*>(k.o), static_cast<std::int64_t>(l->v.size()), st, sp, step, n)) return 1;
      std::vector<Value> items;
      if (!I->is_native_iterable(v)) {
        I->raise(I->e_type, "can only assign an iterable");
        return 1;
      }
      if (!I->to_vector(v, items)) return 1;
      if (step == 1) {
        if (sp < st) sp = st;
        l->v.erase(l->v.begin() + st, l->v.begin() + sp);
        l->v.insert(l->v.begin() + st, items.begin(), items.end());
        return 0;
      }
      if (static_cast<std::int64_t>(items.size()) != n) {
        I->raise_fmt(I->e_value, "attempt to assign sequence of size %zu to extended slice of size %" PRId64, items.size(), n);
        return 1;
      }
      for (std::int64_t i = 0, p = st; i < n; i++, p += step) l->v[p] = items[i];
      return 0;
    }
    if (!k.is_int()) {
      I->raise_fmt(I->e_type, "list indices must be integers or slices, not %s", I->tname(k));
      return 1;
    }
    std::int64_t i = k.i;
    if (i < 0) i += static_cast<std::int64_t>(l->v.size());
    if (i < 0 || i >= static_cast<std::int64_t>(l->v.size())) {
      I->raise(I->e_index, "list assignment index out of range");
      return 1;
    }
    l->v[i] = v;
    return 0;
  }
  if (is_kind(o, K_DICT)) return I->dict_set(static_cast<Dict*>(o.o), k, v) ? 0 : 1;
  if (is_kind(o, K_INST)) return 2;
  I->raise_fmt(I->e_type, "'%s' object does not support item assignment", I->tname(o));
  return 1;
}

int delitem_builtin(StateImpl* I, Value o, Value k) {
  if (is_kind(o, K_LIST)) {
    List* l = static_cast<List*>(o.o);
    if (is_kind(k, K_SLICE)) {
      std::int64_t st, sp, step, n;
      if (!slice_indices(I, static_cast<Slice*>(k.o), static_cast<std::int64_t>(l->v.size()), st, sp, step, n)) return 1;
      std::vector<bool> drop(l->v.size(), false);
      for (std::int64_t i = 0, p = st; i < n; i++, p += step) drop[p] = true;
      std::vector<Value> keep;
      for (std::size_t i = 0; i < l->v.size(); i++)
        if (!drop[i]) keep.push_back(l->v[i]);
      l->v.swap(keep);
      return 0;
    }
    if (!k.is_int()) {
      I->raise_fmt(I->e_type, "list indices must be integers or slices, not %s", I->tname(k));
      return 1;
    }
    std::int64_t i = k.i;
    if (i < 0) i += static_cast<std::int64_t>(l->v.size());
    if (i < 0 || i >= static_cast<std::int64_t>(l->v.size())) {
      I->raise(I->e_index, "list assignment index out of range");
      return 1;
    }
    l->v.erase(l->v.begin() + i);
    return 0;
  }
  if (is_kind(o, K_DICT)) {
    bool found;
    if (!I->dict_del(static_cast<Dict*>(o.o), k, found)) return 1;
    if (!found) {
      Inst* e = static_cast<Inst*>(I->new_exc(I->e_key, "").o);
      static_cast<Tuple*>(e->args.o)->v[0] = k;
      I->exc = vobj(e);
      return 1;
    }
    return 0;
  }
  if (is_kind(o, K_INST)) return 2;
  I->raise_fmt(I->e_type, "'%s' object doesn't support item deletion", I->tname(o));
  return 1;
}

// ---- attributes ----------------------------------------------------------------------------------------------------------------
Value StateImpl::bind(Value fn, Value self, Type* owner) {
  if (fn.t != T_OBJ) return fn;
  switch (fn.o->kind) {
    case K_FUNC:
    case K_NATIVE: {
      Bound* b = alloc<Bound>(K_BOUND);
      b->self = self;
      b->fn = fn;
      return vobj(b);
    }
    case K_WRAP: {
      Wrap* w = static_cast<Wrap*>(fn.o);
      if (w->wk == W_STATIC) return w->fn;
      if (w->wk == W_CLASS) {
        Bound* b = alloc<Bound>(K_BOUND);
        b->self = vobj(owner);
        b->fn = w->fn;
        return vobj(b);
      }
      return fn;
    }
    default:
      return fn;
  }
}

// Attribute lookup without running Python code, except properties and __getattr__ (nested). FOUND false: absent, nothing
// raised. Returns false when an error was raised.
bool StateImpl::getattr_opt(Value o, Str* name, Value& out, bool& found) {
  found = true;
  if (name == s_class) {
    out = vobj(type_of(o));
    return true;
  }
  if (o.t == T_OBJ) {
    switch (o.o->kind) {
      case K_INST: {
        Inst* x = static_cast<Inst*>(o.o);
        Value tv = lookup_type(x->type, name);
        if (is_kind(tv, K_WRAP) && static_cast<Wrap*>(tv.o)->wk == W_PROPERTY) {
          Value r;
          if (!call_nested(static_cast<Wrap*>(tv.o)->fn, {o}, r)) return false;
          out = r;
          return true;
        }
        if (x->dict) {
          Value v = dict_get_str(x->dict, name);
          if (!v.is_null()) {
            out = v;
            return true;
          }
        }
        if (name == s_dict) {
          if (!x->dict) x->dict = new_dict();
          out = vobj(x->dict);
          return true;
        }
        if (x->type->is_exc) {
          if (name == s_args) {
            out = x->args;
            return true;
          }
          if (name->s == "__cause__") {
            out = x->cause.is_null() ? Value() : x->cause;
            return true;
          }
          if (name->s == "__context__") {
            out = x->context.is_null() ? Value() : x->context;
            return true;
          }
          if (name->s == "__traceback__") {
            out = Value();
            return true;
          }
          if (name == s_value && is_subtype(x->type, e_stop)) {
            auto& a = static_cast<Tuple*>(x->args.o)->v;
            out = a.empty() ? Value() : a[0];
            return true;
          }
        }
        if (!tv.is_null()) {
          out = bind(tv, o, x->type);
          return true;
        }
        Value ga = lookup_type(x->type, s_getattr);
        if (!ga.is_null()) {
          Value r;
          if (!call_nested(ga, {o, vobj(name)}, r)) return false;
          out = r;
          return true;
        }
        found = false;
        return true;
      }
      case K_TYPE: {
        Type* t = static_cast<Type*>(o.o);
        if (name == s_name) {
          out = vobj(t->name);
          return true;
        }
        if (name == s_qualname) {
          Value q = dict_get_str(t->dict, s_qualname);
          out = q.is_null() ? vobj(t->name) : q;
          return true;
        }
        if (name->s == "__base__") {
          out = t->base ? vobj(t->base) : Value();
          return true;
        }
        if (name->s == "__mro__") {
          Tuple* m = new_tuple();
          for (Type* u = t; u; u = u->base) m->v.push_back(vobj(u));
          out = vobj(m);
          return true;
        }
        if (name == s_dict) {
          out = vobj(t->dict);
          return true;
        }
        Value v = lookup_type(t, name);
        if (!v.is_null()) {
          if (is_kind(v, K_WRAP)) {
            Wrap* w = static_cast<Wrap*>(v.o);
            if (w->wk == W_STATIC) v = w->fn;
            else if (w->wk == W_CLASS) v = bind(v, o, t);
          }
          out = v;
          return true;
        }
        found = false;
        return true;
      }
      case K_FUNC: {
        Func* f = static_cast<Func*>(o.o);
        if (name == s_name) {
          out = vobj(f->name);
          return true;
        }
        if (name == s_qualname) {
          out = vobj(f->qualname);
          return true;
        }
        if (name == s_doc) {
          out = Value();
          return true;
        }
        if (name == s_module) {
          out = dict_get_str(f->globals, intern("__name__"));
          if (out.is_null()) out = Value();
          return true;
        }
        if (f->attrs) {
          Value v = dict_get_str(f->attrs, name);
          if (!v.is_null()) {
            out = v;
            return true;
          }
        }
        break;
      }
      case K_NATIVE:
        if (name == s_name || name == s_qualname) {
          out = vobj(static_cast<Native*>(o.o)->name);
          return true;
        }
        break;
      case K_BOUND:
        if (name->s == "__self__") {
          out = static_cast<Bound*>(o.o)->self;
          return true;
        }
        if (name->s == "__func__") {
          out = static_cast<Bound*>(o.o)->fn;
          return true;
        }
        if (name == s_name) return getattr_opt(static_cast<Bound*>(o.o)->fn, name, out, found);
        break;
      case K_GEN:
        if (name == s_name || name == s_qualname) {
          out = vobj(static_cast<Gen*>(o.o)->name);
          return true;
        }
        if (name->s == "gi_running") {
          out = Value::boolean(static_cast<Gen*>(o.o)->st == G_RUNNING);
          return true;
        }
        break;
      case K_HOST: {
        Host* h = static_cast<Host*>(o.o);
        Value before = exc;
        if (h->cls->getattr(*S, o, name->s, out)) return true;
        if (!exc.is_null() && !(before.t == T_OBJ && exc.t == T_OBJ && before.o == exc.o)) return false;
        found = false;
        return true;
      }
      case K_SUPER: {
        Super* sp = static_cast<Super*>(o.o);
        Value v = lookup_type(sp->start->base, name);
        if (v.is_null()) {
          found = false;
          return true;
        }
        Type* owner = is_kind(sp->self, K_TYPE) ? static_cast<Type*>(sp->self.o) : type_of(sp->self);
        if (is_kind(sp->self, K_TYPE) && is_kind(v, K_FUNC)) {
          out = v;
          return true;
        }
        out = bind(v, sp->self, owner);
        return true;
      }
      case K_WRAP: {
        Wrap* w = static_cast<Wrap*>(o.o);
        if (w->wk == W_PROPERTY && (name->s == "setter" || name->s == "getter" || name->s == "deleter")) {
          out = bind(lookup_type(t_property, name), o, t_property);
          return true;
        }
        if (name->s == "__func__") {
          out = w->fn;
          return true;
        }
        break;
      }
      default:
        break;
    }
  }
  Type* t = type_of(o);
  if (name == s_doc) {
    out = Value();
    return true;
  }
  Value v = lookup_type(t, name);
  if (!v.is_null()) {
    out = bind(v, o, t);
    return true;
  }
  found = false;
  return true;
}

bool StateImpl::getattr(Value o, Str* name, Value& out) {
  bool found;
  if (!getattr_opt(o, name, out, found)) return false;
  if (found) return true;
  if (is_kind(o, K_TYPE))
    raise_fmt(e_attr, "type object '%s' has no attribute '%s'", static_cast<Type*>(o.o)->name->s.c_str(), name->s.c_str());
  else if (is_kind(o, K_INST) && static_cast<Inst*>(o.o)->type == t_module)
    raise_fmt(e_attr, "module has no attribute '%s'", name->s.c_str());
  else
    raise_fmt(e_attr, "'%s' object has no attribute '%s'", tname(o), name->s.c_str());
  return false;
}

bool StateImpl::setattr(Value o, Str* name, Value v) {
  if (o.t == T_OBJ) {
    switch (o.o->kind) {
      case K_INST: {
        Inst* x = static_cast<Inst*>(o.o);
        Value tv = lookup_type(x->type, name);
        if (is_kind(tv, K_WRAP) && static_cast<Wrap*>(tv.o)->wk == W_PROPERTY) {
          Wrap* w = static_cast<Wrap*>(tv.o);
          if (w->setter.is_null() || w->setter.is_none()) {
            raise_fmt(e_attr, "property '%s' of '%s' object has no setter", name->s.c_str(), x->type->name->s.c_str());
            return false;
          }
          Value r;
          return call_nested(w->setter, {o, v}, r);
        }
        if (x->type->is_exc && name == s_args) {
          if (!is_kind(v, K_TUPLE)) {
            Tuple* t = new_tuple();
            if (is_native_iterable(v)) {
              if (!to_vector(v, t->v)) return false;
            }
            v = vobj(t);
          }
          x->args = v;
          return true;
        }
        if (x->type->is_exc && name->s == "__cause__") {
          x->cause = v;
          x->suppress_context = true;
          return true;
        }
        if (x->type->is_exc && name->s == "__context__") {
          x->context = v;
          return true;
        }
        if (!x->dict) x->dict = new_dict();
        dict_set_str(x->dict, name, v);
        return true;
      }
      case K_TYPE: {
        Type* t = static_cast<Type*>(o.o);
        if (t->builtin) {
          raise_fmt(e_type, "cannot set '%s' attribute of immutable type '%s'", name->s.c_str(), t->name->s.c_str());
          return false;
        }
        dict_set_str(t->dict, name, v);
        return true;
      }
      case K_FUNC: {
        Func* f = static_cast<Func*>(o.o);
        if (name == s_name && is_kind(v, K_STR)) {
          f->name = as_str(v);
          return true;
        }
        if (name == s_qualname && is_kind(v, K_STR)) {
          f->qualname = as_str(v);
          return true;
        }
        if (!f->attrs) f->attrs = new_dict();
        dict_set_str(f->attrs, name, v);
        return true;
      }
      case K_HOST: {
        Host* h = static_cast<Host*>(o.o);
        Value before = exc;
        if (h->cls->setattr(*S, o, name->s, v)) return true;
        if (!exc.is_null() && !(before.t == T_OBJ && exc.t == T_OBJ && before.o == exc.o)) return false;
        break;
      }
      default:
        break;
    }
  }
  raise_fmt(e_attr, "'%s' object has no attribute '%s' and no __dict__ for setting new attributes", tname(o), name->s.c_str());
  return false;
}

bool StateImpl::delattr(Value o, Str* name) {
  if (is_kind(o, K_INST)) {
    Inst* x = static_cast<Inst*>(o.o);
    bool found = false;
    if (x->dict) dict_del(x->dict, vobj(name), found);
    if (found) return true;
  } else if (is_kind(o, K_TYPE) && !static_cast<Type*>(o.o)->builtin) {
    bool found = false;
    dict_del(static_cast<Type*>(o.o)->dict, vobj(name), found);
    if (found) return true;
  }
  raise_fmt(e_attr, "'%s' object has no attribute '%s'", tname(o), name->s.c_str());
  return false;
}

// ---- the evaluator ---------------------------------------------------------------------------------------------------------------
namespace {

struct VM {
  StateImpl* I;
  Task* t;
  Frame* f;

  // ---- frames ----
  Frame* new_frame(Code* c, Func* fn, Dict* globals) { return make_frame(I, c, fn, globals); }
  static Frame* make_frame(StateImpl* I, Code* c, Func* fn, Dict* globals) {
    Frame* nf = I->alloc<Frame>(K_FRAME);
    nf->code = c;
    nf->func = fn;
    nf->globals = globals;
    nf->locals = nullptr;
    nf->r.assign(c->varnames.size() + c->stacksize + 1, Value::null());
    nf->sp = static_cast<int>(c->varnames.size());
    nf->cells.assign(c->cellvars.size() + c->freevars.size(), nullptr);
    for (std::size_t k = 0; k < c->cellvars.size(); k++) {
      Cell* cell = I->alloc<Cell>(K_CELL);
      cell->v = Value::null();
      nf->cells[k] = cell;
    }
    if (fn)
      for (std::size_t k = 0; k < fn->closure.size() && k < c->freevars.size(); k++) nf->cells[c->cellvars.size() + k] = fn->closure[k];
    nf->pc = 0;
    nf->back = nullptr;
    nf->gen = nullptr;
    nf->ret = R_NORMAL;
    nf->send_mode = SM_SEND;
    nf->ret_aux = Value();
    nf->handled = Value::null();
    nf->send_exc = Value::null();
    nf->depth = 0;
    if (c->flags & CO_NAMES) nf->locals = I->new_dict();
    return nf;
  }

  const char* fname(Func* fn) { return fn->qualname->s.c_str(); }

  bool bind_args(Frame* nf, Func* fn, const Value* args, int n, const Value* kwn, const Value* kwv, int nkw) {
    Code* c = fn->code;
    int argc = c->argcount, kwc = c->kwonlycount;
    Value* L = nf->r.data();
    int nextra = (c->flags & CO_VARARGS) ? 1 : 0;
    int vararg_slot = argc + kwc, kwarg_slot = argc + kwc + nextra;
    int take = n < argc ? n : argc;
    for (int k = 0; k < take; k++) L[k] = args[k];
    if (n > argc) {
      if (!(c->flags & CO_VARARGS)) {
        int ndef = static_cast<int>(fn->defaults.size());
        if (ndef)
          I->raise_fmt(I->e_type, "%s() takes from %d to %d positional arguments but %d were given", fname(fn), argc - ndef, argc, n);
        else
          I->raise_fmt(I->e_type, "%s() takes %d positional argument%s but %d %s given", fname(fn), argc, argc == 1 ? "" : "s", n, n == 1 ? "was" : "were");
        return false;
      }
      Tuple* rest = I->new_tuple();
      rest->v.assign(args + argc, args + n);
      L[vararg_slot] = vobj(rest);
    } else if (c->flags & CO_VARARGS) {
      L[vararg_slot] = vobj(I->new_tuple());
    }
    Dict* kwd = nullptr;
    if (c->flags & CO_VARKW) {
      kwd = I->new_dict();
      L[kwarg_slot] = vobj(kwd);
    }
    for (int k = 0; k < nkw; k++) {
      Str* nm = as_str(kwn[k]);
      int slot = -1;
      for (int j = 0; j < argc + kwc; j++)
        if (c->varnames[j] == nm || c->varnames[j]->s == nm->s) {
          slot = j;
          break;
        }
      if (slot < 0) {
        if (!kwd) {
          I->raise_fmt(I->e_type, "%s() got an unexpected keyword argument '%s'", fname(fn), nm->s.c_str());
          return false;
        }
        I->dict_set(kwd, kwn[k], kwv[k]);
        continue;
      }
      if (!L[slot].is_null()) {
        I->raise_fmt(I->e_type, "%s() got multiple values for argument '%s'", fname(fn), nm->s.c_str());
        return false;
      }
      L[slot] = kwv[k];
    }
    int ndef = static_cast<int>(fn->defaults.size());
    std::vector<std::string> missing;
    for (int k = 0; k < argc; k++) {
      if (!L[k].is_null()) continue;
      int di = k - (argc - ndef);
      if (di >= 0)
        L[k] = fn->defaults[di];
      else
        missing.push_back(c->varnames[k]->s);
    }
    if (!missing.empty()) return missing_err(fn, missing, "positional");
    for (int k = argc; k < argc + kwc; k++) {
      if (!L[k].is_null()) continue;
      Value d = fn->kwdefaults ? I->dict_get_str(fn->kwdefaults, c->varnames[k]) : Value::null();
      if (d.is_null())
        missing.push_back(c->varnames[k]->s);
      else
        L[k] = d;
    }
    if (!missing.empty()) return missing_err(fn, missing, "keyword-only");
    for (std::size_t k = 0; k < c->cell2arg.size(); k++)
      if (c->cell2arg[k] >= 0) {
        nf->cells[k]->v = L[c->cell2arg[k]];
        L[c->cell2arg[k]] = Value::null();
      }
    return true;
  }
  bool missing_err(Func* fn, const std::vector<std::string>& m, const char* what) {
    std::string names;
    for (std::size_t k = 0; k < m.size(); k++) {
      if (k) names += m.size() == 2 ? " and " : (k + 1 == m.size() ? ", and " : ", ");
      names += "'" + m[k] + "'";
    }
    I->raise_fmt(I->e_type, "%s() missing %d required %s argument%s: %s", fname(fn), static_cast<int>(m.size()), what, m.size() == 1 ? "" : "s", names.c_str());
    return false;
  }

  void push(Value v) { f->r[f->sp++] = v; }
  Value pop() { return f->r[--f->sp]; }
  Value& top() { return f->r[f->sp - 1]; }

  // The value of a finished call, to the caller frame F through RK.
  St deliver(RetKind rk, Value aux, Value v) {
    switch (rk) {
      case R_NORMAL:
      case R_FOR_DUNDER:
        push(v);
        return ST_OK;
      case R_DISCARD:
        return ST_OK;
      case R_FINALIZE:
        I->fin_active--;
        I->interrupt = true;
        return ST_OK;
      case R_INIT:
        if (!v.is_none()) {
          I->raise_fmt(I->e_type, "__init__() should return None, not '%s'", I->tname(v));
          return ST_ERR;
        }
        push(aux);
        return ST_OK;
      case R_GEN_NEXT: {
        Inst* e = I->new_inst(I->e_stop);
        if (!v.is_none()) static_cast<Tuple*>(e->args.o)->v.push_back(v);
        I->exc = vobj(e);
        return ST_ERR;
      }
      case R_GEN_DEF:
        push(aux);
        return ST_OK;
      case R_FOR: {
        Value it = pop();
        f->pc = f->code->code[f->pc - 1].arg;
        drop(it);
        return ST_OK;
      }
      case R_SEND:
        pop();
        push(v);
        f->pc = f->code->code[f->pc - 1].arg;
        return ST_OK;
      case R_CLOSE:
        push(Value());
        return ST_OK;
    }
    return ST_OK;
  }

  void want_drop(int depth) {
    if (!I->drop_wanted || depth < I->drop_depth) I->drop_depth = depth;
    I->drop_wanted = I->interrupt = true;
  }
  // V may have been the last reference to a generator, or to an exception whose traceback holds frames
  void drop(Value v) {
    if (I->fin_gens.empty() || v.t != T_OBJ) return;
    if (v.o->kind == K_GEN || (v.o->kind == K_INST && !static_cast<Inst*>(v.o)->tb.empty())) want_drop(f->depth);
  }
  void drop_frame(Frame* x) {
    if (I->fin_gens.empty()) return;
    for (int k = 0; k < x->sp; k++)
      if (is_kind(x->r[k], K_GEN)) {
        want_drop(x->depth - 1);
        return;
      }
    for (Cell* c : x->cells)
      if (c && is_kind(c->v, K_GEN)) {
        want_drop(x->depth - 1);
        return;
      }
  }
  // a store over a container slot or an attribute: what it held is dropped
  void drop_slot(Value container, Value key) {
    if (I->fin_gens.empty()) return;
    Value old = Value::null();
    bool ok;
    if (is_kind(container, K_DICT)) {
      if (!I->dict_get(static_cast<Dict*>(container.o), key, old, ok)) I->exc = Value::null();
    } else if (is_kind(container, K_LIST) && key.is_int()) {
      auto& v = static_cast<List*>(container.o)->v;
      std::int64_t i = key.i < 0 ? key.i + static_cast<std::int64_t>(v.size()) : key.i;
      if (i >= 0 && i < static_cast<std::int64_t>(v.size())) old = v[i];
    } else if (is_kind(container, K_INST) && is_kind(key, K_STR) && static_cast<Inst*>(container.o)->dict) {
      old = I->dict_get_str(static_cast<Inst*>(container.o)->dict, as_str(key));
    }
    drop(old);
  }

  bool has_handler(Frame* x, int pc) {
    for (const ExcEntry& e : x->code->excs)
      if (pc >= e.start && pc < e.end) return true;
    return false;
  }

  // ---- calls ----
  St call(Value fn, const Value* args, int n, const Value* kwn, const Value* kwv, int nkw, RetKind rk, Value aux = Value()) {
    if (fn.t != T_OBJ) {
      I->raise_fmt(I->e_type, "'%s' object is not callable", I->tname(fn));
      return ST_ERR;
    }
    switch (fn.o->kind) {
      case K_FUNC: {
        Func* fu = static_cast<Func*>(fn.o);
        Frame* nf = new_frame(fu->code, fu, fu->globals);
        if (!bind_args(nf, fu, args, n, kwn, kwv, nkw)) return ST_ERR;
        if (fu->code->flags & CO_GENERATOR) {
          Gen* g = I->alloc<Gen>(K_GEN);
          g->frame = nf;
          g->name = fu->name;
          g->st = G_CREATED;
          g->listed = false;
          nf->gen = g;
          return deliver(rk, aux, vobj(g));
        }
        return enter(nf, rk, aux);
      }
      case K_NATIVE: {
        Native* nat = static_cast<Native*>(fn.o);
        CallArgs ca;
        ca.pos = args;
        ca.npos = n;
        ca.kwnames = kwn;
        ca.kwvals = kwv;
        ca.nkw = nkw;
        I->native_depth++;
        NRes r = nat->fn(*I->S, ca, nat->data);
        I->native_depth--;
        return native_result(r, rk, aux);
      }
      case K_BOUND: {
        Bound* b = static_cast<Bound*>(fn.o);
        std::vector<Value> a2;
        a2.reserve(n + 1);
        a2.push_back(b->self);
        a2.insert(a2.end(), args, args + n);
        if (nkw == 0) return call(b->fn, a2.data(), n + 1, nullptr, nullptr, 0, rk, aux);
        std::vector<Value> kn(kwn, kwn + nkw), kv(kwv, kwv + nkw);
        return call(b->fn, a2.data(), n + 1, kn.data(), kv.data(), nkw, rk, aux);
      }
      case K_TYPE:
        return call_type(static_cast<Type*>(fn.o), args, n, kwn, kwv, nkw, rk, aux);
      case K_HOST: {
        Host* h = static_cast<Host*>(fn.o);
        CallArgs ca;
        ca.pos = args;
        ca.npos = n;
        ca.kwnames = kwn;
        ca.kwvals = kwv;
        ca.nkw = nkw;
        I->native_depth++;
        NRes r = h->cls->call(*I->S, fn, ca);
        I->native_depth--;
        return native_result(r, rk, aux);
      }
      case K_INST: {
        Value m = I->lookup_type(I->type_of(fn), I->s_call);
        if (!m.is_null()) {
          std::vector<Value> a2;
          a2.push_back(fn);
          a2.insert(a2.end(), args, args + n);
          std::vector<Value> kn(kwn, kwn + nkw), kv(kwv, kwv + nkw);
          return call(m, a2.data(), n + 1, kn.data(), kv.data(), nkw, rk, aux);
        }
        break;
      }
      default:
        break;
    }
    I->raise_fmt(I->e_type, "'%s' object is not callable", I->tname(fn));
    return ST_ERR;
  }

  St enter(Frame* nf, RetKind rk, Value aux) {
    if (nf->code) {
      if (++nf->code->entries >= I->S->tier_warm && nf->code->tier == 0) {
        nf->code->tier = 1;
        I->S->stats.tier_promotions++;
      }
    }
    nf->back = f;
    nf->ret = rk;
    nf->ret_aux = aux;
    nf->depth = f->depth + 1;
    if (nf->depth > I->S->max_depth) {
      nf->back = nullptr;
      I->raise(I->e_recursion, "maximum recursion depth exceeded");
      return ST_ERR;
    }
    f = nf;
    return ST_OK;
  }

  St call_type(Type* ty, const Value* args, int n, const Value* kwn, const Value* kwv, int nkw, RetKind rk, Value aux) {
    if (ty->builtin && !ty->is_exc) {
      Value ctor = I->dict_get_str(ty->dict, I->intern("__new__"));
      if (!is_kind(ctor, K_NATIVE)) {
        I->raise_fmt(I->e_type, "cannot create '%s' instances", ty->name->s.c_str());
        return ST_ERR;
      }
      return call(ctor, args, n, kwn, kwv, nkw, rk, aux);
    }
    for (Type* b = ty; b; b = b->base)
      if (b->builtin && b != I->t_object && !b->is_exc) {
        I->raise_fmt(I->e_type, "subclasses of the built-in type '%s' are not supported yet", b->name->s.c_str());
        return ST_ERR;
      }
    Inst* x = I->new_inst(ty);
    Value self = vobj(x);
    if (ty->is_exc) {
      Tuple* a = static_cast<Tuple*>(x->args.o);
      a->v.assign(args, args + n);
    }
    Value init = I->lookup_type(ty, I->s_init);
    if (!init.is_null() && init.t == T_OBJ && init.o == I->dict_get_str(I->t_object->dict, I->s_init).o) init = Value::null();
    if (init.is_null()) {
      if (!ty->is_exc && (n || nkw)) {
        I->raise_fmt(I->e_type, "%s() takes no arguments", ty->name->s.c_str());
        return ST_ERR;
      }
      return deliver(rk, aux, self);
    }
    if (rk == R_NORMAL && nkw == 0 && is_kind(init, K_FUNC) && call_eligible(static_cast<Func*>(init.o), n + 1)) {
      // __init__ fast path: enter the frame directly, as the CALL fast paths do, instead of building
      // argument vectors and re-entering through call().
      Func* fu = static_cast<Func*>(init.o);
      Frame* nf = new_frame(fu->code, fu, fu->globals);
      nf->r[0] = self;
      for (int k = 0; k < n; k++) nf->r[static_cast<std::size_t>(1 + k)] = args[k];
      for (std::size_t k = 0; k < fu->code->cell2arg.size(); k++)
        if (fu->code->cell2arg[k] >= 0) {
          nf->cells[k]->v = nf->r[static_cast<std::size_t>(fu->code->cell2arg[k])];
          nf->r[static_cast<std::size_t>(fu->code->cell2arg[k])] = Value::null();
        }
      return enter(nf, R_INIT, self);
    }
    std::vector<Value> a2;
    a2.push_back(self);
    a2.insert(a2.end(), args, args + n);
    std::vector<Value> kn(kwn, kwn + nkw), kv(kwv, kwv + nkw);
    if (rk != R_NORMAL) {
      // an __init__ whose caller consumes the result in another way: run it nested
      Value r;
      if (!I->call_nested(init, a2, r)) return ST_ERR;
      return deliver(rk, aux, self);
    }
    return call(init, a2.data(), n + 1, kn.data(), kv.data(), nkw, R_INIT, self);
  }

  St native_result(NRes r, RetKind rk, Value aux) {
    switch (r.k) {
      case NRes::Ret:
        return deliver(rk, aux, r.v);
      case NRes::Err:
        if (I->exc.is_null()) I->raise(I->e_runtime, "native function failed without an exception");
        if (rk == R_FOR_DUNDER && I->is_subtype(static_cast<Inst*>(I->exc.o)->type, I->e_stop)) {
          I->exc = Value::null();
          Value it = pop();
          f->pc = f->code->code[f->pc - 1].arg;
          drop(it);
          return ST_OK;
        }
        return ST_ERR;
      case NRes::Suspend:
        if (t->nested || t->aborting) {
          I->raise(I->e_runtime, t->aborting ? "cannot suspend while a task is abandoned" : "cannot suspend inside a nested call (a native function calling Python)");
          return ST_ERR;
        }
        t->susp_ret = rk;
        t->susp_aux = aux;
        return ST_SUSPEND;
      case NRes::Internal:
        return request(rk, aux);
    }
    return ST_ERR;
  }

  St request(RetKind rk, Value aux) {
    StateImpl::Req q = I->req;
    I->req = StateImpl::RQ_NONE;
    if (q == StateImpl::RQ_TAILCALL) {
      Value fn = I->req_fn;
      std::vector<Value> args;
      args.swap(I->req_args);
      std::vector<Value> kn, kv;
      kn.swap(I->req_kwn);
      kv.swap(I->req_kwv);
      I->req_fn = Value();
      return call(fn, args.data(), static_cast<int>(args.size()), kn.data(), kv.data(), static_cast<int>(kn.size()), rk, aux);
    }
    if (q == StateImpl::RQ_GEN) {
      Gen* g = I->req_gen;
      I->req_gen = nullptr;
      Value v = I->req_val;
      I->req_val = Value();
      Value a2 = I->req_aux;
      I->req_aux = Value();
      // next()/send()/throw() deliver a yielded value as the call's value; close() through R_CLOSE
      RetKind how = I->req_ret;
      if (rk != R_NORMAL) {
        I->raise(I->e_runtime, "a generator resumed from this context is not supported");
        return ST_ERR;
      }
      return resume(g, v, I->req_mode, how, a2);
    }
    I->raise(I->e_runtime, "native returned an internal result without a request");
    return ST_ERR;
  }

  // Resumes generator G with V (sent value or exception) in MODE; the caller is f, which consumes the outcome through HOW.
  St resume(Gen* g, Value v, SendMode mode, RetKind how, Value aux = Value()) {
    if (g->st == G_RUNNING) {
      I->raise(I->e_value, "generator already executing");
      return ST_ERR;
    }
    if (g->st == G_DONE || (g->st == G_CREATED && mode == SM_CLOSE)) {
      if (g->st == G_CREATED) {
        g->st = G_DONE;
        g->frame = nullptr;
      }
      if (mode == SM_THROW) {
        I->exc = v;
        return ST_ERR;
      }
      if (mode == SM_CLOSE) return how == R_CLOSE ? deliver(R_CLOSE, aux, Value()) : (how == R_FINALIZE ? ST_OK : deliver(how, aux, Value()));
      return deliver(how, aux, Value());
    }
    if (g->st == G_CREATED && mode == SM_SEND && !v.is_none()) {
      I->raise(I->e_type, "can't send non-None value to a just-started generator");
      return ST_ERR;
    }
    Frame* gf = g->frame;
    bool started = g->st == G_SUSPENDED;
    gf->back = f;
    gf->ret = how;
    gf->ret_aux = aux;
    gf->depth = f->depth + 1;
    g->st = G_RUNNING;
    if (gf->depth > I->S->max_depth) {
      gf->back = nullptr;
      g->st = started ? G_SUSPENDED : G_CREATED;
      I->raise(I->e_recursion, "maximum recursion depth exceeded");
      return ST_ERR;
    }
    f = gf;
    if (mode == SM_SEND) {
      if (started) push(v);
      return ST_OK;
    }
    Value e = mode == SM_CLOSE ? vobj(I->new_inst(I->e_genexit)) : v;
    if (started && gf->pc >= 2 && gf->code->code[gf->pc - 1].op == YIELD_VALUE && gf->code->code[gf->pc - 1].arg == 1) {
      // paused inside yield from: SEND hands the throw or close to the subiterator first
      gf->pc -= 2;
      push(Value());
      gf->send_mode = mode;
      gf->send_exc = e;
      return ST_OK;
    }
    I->exc = e;
    return ST_ERR;
  }

  // ---- exceptions ----
  // Finds a handler for I->exc from frame f outwards. ST_OK: f is at a handler; ST_ERR: it left the task.
  St unwind(bool add_tb) {
    for (;;) {
      Value e = I->exc;
      Inst* x = static_cast<Inst*>(e.o);
      if (add_tb) x->tb.push_back(TbEntry{f->code, f->line(), f});
      add_tb = true;
      int pc = f->pc - 1;
      const ExcEntry* h = nullptr;
      for (const ExcEntry& en : f->code->excs)
        if (pc >= en.start && pc < en.end) {
          h = &en;
          break;
        }
      if (h) {
        for (int k = h->depth + static_cast<int>(f->code->varnames.size()); k < f->sp; k++) drop(f->r[k]);
        f->sp = static_cast<int>(f->code->varnames.size()) + h->depth;
        push(e);
        I->exc = Value::null();
        f->pc = h->handler;
        return ST_OK;
      }
      // the frame is left
      Frame* dead = f;
      drop_frame(dead);
      Gen* g = dead->gen;
      if (g) {
        g->st = G_DONE;
        g->frame = nullptr;
        if (I->is_subtype(x->type, I->e_stop)) {
          Value re = I->new_exc(I->e_runtime, "generator raised StopIteration");
          static_cast<Inst*>(re.o)->cause = e;
          static_cast<Inst*>(re.o)->context = e;
          static_cast<Inst*>(re.o)->suppress_context = true;
          static_cast<Inst*>(re.o)->tb = x->tb;
          I->exc = re;
          e = re;
          x = static_cast<Inst*>(re.o);
        }
      }
      Frame* caller = dead->back;
      RetKind rk = dead->ret;
      dead->back = nullptr;
      if (!caller) {
        t->top = dead;
        return ST_ERR;
      }
      f = caller;
      if (rk == R_CLOSE && (I->is_subtype(x->type, I->e_genexit) || I->is_subtype(x->type, I->e_stop))) {
        I->exc = Value::null();
        push(Value());
        return ST_OK;
      }
      if (rk == R_FINALIZE) {
        if (!I->is_subtype(x->type, I->e_genexit) && !I->is_subtype(x->type, I->e_stop)) report_ignored(g, e);
        I->exc = Value::null();
        I->fin_active--;
        I->interrupt = true;
        return ST_OK;
      }
      if (rk == R_FOR_DUNDER && I->is_subtype(x->type, I->e_stop)) {
        I->exc = Value::null();
        Value it = pop();
        f->pc = f->code->code[f->pc - 1].arg;
        drop(it);
        return ST_OK;
      }
    }
  }

  void report_ignored(Gen* g, Value e) {
    std::string msg = "Exception ignored in: <generator object ";
    msg += g ? g->name->s : std::string("?");
    msg += ">\n";
    Inst* x = static_cast<Inst*>(e.o);
    msg += "Traceback (most recent call last):\n";
    for (auto it = x->tb.rbegin(); it != x->tb.rend(); ++it) {
      char b[512];
      snprintf(b, sizeof b, "  File \"%s\", line %d, in %s\n", it->code->filename->s.c_str(), it->line, it->code->name->s.c_str());
      msg += b;
    }
    std::string s;
    I->str(e, s);
    I->exc = Value::null();
    msg += x->type->name->s + (s.empty() ? "" : ": " + s) + "\n";
    I->S->err(msg);
  }

  // Sets __context__ from the exception being handled, as a raise does.
  void set_context(Value e) {
    if (!is_kind(e, K_INST)) return;
    Value h = Value::null();
    for (Frame* x = f; x; x = x->back)
      if (!x->handled.is_null()) {
        h = x->handled;
        break;
      }
    Inst* xi = static_cast<Inst*>(e.o);
    if (!h.is_null() && !(h.t == T_OBJ && h.o == e.o) && xi->context.is_null()) xi->context = h;
  }

  Value current_handled() {
    for (Frame* x = f; x; x = x->back)
      if (!x->handled.is_null()) return x->handled;
    return Value::null();
  }

  // ---- dunder dispatch from instructions ----
  // Calls method NAME of instance SELF with ARGS, its value pushed (R_NORMAL). FOUND false: no such method.
  St call_dunder(Value self, Str* name, std::initializer_list<Value> args, bool& found) {
    Value m = I->lookup_type(I->type_of(self), name);
    found = !m.is_null();
    if (!found) return ST_OK;
    std::vector<Value> a;
    a.push_back(self);
    a.insert(a.end(), args.begin(), args.end());
    return call(m, a.data(), static_cast<int>(a.size()), nullptr, nullptr, 0, R_NORMAL);
  }

  St binary(int op, Value a, Value b, bool inplace) {
    Value out;
    int r = binop_builtin(I, op, a, b, out, inplace);
    if (r == 0) {
      push(out);
      return ST_OK;
    }
    if (r == 1) return ST_ERR;
    bool found = false;
    if (inplace && is_kind(a, K_INST)) {
      St s = call_dunder(a, I->s_ibinop[op], {b}, found);
      if (found) return s;
    }
    if (is_kind(a, K_INST)) {
      St s = call_dunder(a, I->s_binop[op], {b}, found);
      if (found) return s;
    }
    if (is_kind(b, K_INST)) {
      St s = call_dunder(b, I->s_rbinop[op], {a}, found);
      if (found) return s;
    }
    I->raise_fmt(I->e_type, "unsupported operand type(s) for %s%s: '%s' and '%s'", binop_sym(op), inplace ? "=" : "", I->tname(a), I->tname(b));
    return ST_ERR;
  }

  St compare(int op, Value a, Value b) {
    if (op >= C_LT && op <= C_GE) {  // bigints against ints: compare in arbitrary precision
      auto int_like = [](Value v) { return v.t == T_INT || v.t == T_BOOL || is_big(v); };
      if (int_like(a) && int_like(b) && (is_big(a) || is_big(b))) {
        int c = big_cmp(a, b);
        bool r = op == C_LT ? c < 0 : op == C_LE ? c <= 0 : op == C_EQ ? c == 0 :
                 op == C_NE ? c != 0 : op == C_GT ? c > 0 : c >= 0;
        push(Value::boolean(r));
        return ST_OK;
      }
    }
    switch (op) {
      case C_IS:
      case C_ISNOT: {
        bool same = a.t == b.t && (a.t == T_OBJ ? a.o == b.o : a.t == T_FLOAT ? a.d == b.d : a.i == b.i);
        if (a.t == T_OBJ && b.t == T_OBJ && a.o != b.o && a.o->kind == K_STR && b.o->kind == K_STR) same = false;
        push(Value::boolean(op == C_IS ? same : !same));
        return ST_OK;
      }
      case C_IN:
      case C_NOTIN: {
        if (is_kind(b, K_INST)) {
          Value m = I->lookup_type(I->type_of(b), I->s_contains);
          if (!m.is_null()) {
            Value r;
            if (!I->call_nested(m, {b, a}, r)) return ST_ERR;
            bool ok;
            bool tr = I->truthy(r, ok);
            if (!ok) return ST_ERR;
            push(Value::boolean(op == C_IN ? tr : !tr));
            return ST_OK;
          }
        }
        bool ok;
        bool in = I->contains(b, a, ok);
        if (!ok) {
          if (is_kind(I->exc, K_INST) && static_cast<Inst*>(I->exc.o)->type == I->e_type && b.t != T_OBJ)
            I->raise_fmt(I->e_type, "argument of type '%s' is not a container or iterable", I->tname(b));
          return ST_ERR;
        }
        push(Value::boolean(op == C_IN ? in : !in));
        return ST_OK;
      }
      case C_EQ:
      case C_NE: {
        if (is_kind(a, K_INST) || is_kind(b, K_INST)) {
          Value self = is_kind(a, K_INST) ? a : b, other = is_kind(a, K_INST) ? b : a;
          Str* nm = op == C_EQ ? I->s_eq : I->s_ne;
          Value m = I->lookup_type(I->type_of(self), nm);
          if (!m.is_null()) {
            Value r;
            if (!I->call_nested(m, {self, other}, r)) return ST_ERR;
            if (!(is_kind(r, K_INST) && static_cast<Inst*>(r.o)->type->name->s == "NotImplementedType")) {
              push(r);
              return ST_OK;
            }
          } else if (op == C_NE) {
            m = I->lookup_type(I->type_of(self), I->s_eq);
            if (!m.is_null()) {
              Value r;
              if (!I->call_nested(m, {self, other}, r)) return ST_ERR;
              bool ok;
              bool tr = I->truthy(r, ok);
              if (!ok) return ST_ERR;
              push(Value::boolean(!tr));
              return ST_OK;
            }
          }
          bool same = a.t == b.t && a.t == T_OBJ && a.o == b.o;
          push(Value::boolean(op == C_EQ ? same : !same));
          return ST_OK;
        }
        bool ok;
        bool e = I->eq(a, b, ok);
        if (!ok) return ST_ERR;
        push(Value::boolean(op == C_EQ ? e : !e));
        return ST_OK;
      }
      default: {
        bool out = false;
        int r = order_builtin(I, op, a, b, out);
        if (r == 0) {
          push(Value::boolean(out));
          return ST_OK;
        }
        if (r == 1) return ST_ERR;
        Str* fwd = op == C_LT ? I->s_lt : op == C_LE ? I->s_le : op == C_GT ? I->s_gt : I->s_ge;
        Str* rev = op == C_LT ? I->s_gt : op == C_LE ? I->s_ge : op == C_GT ? I->s_lt : I->s_le;
        bool found = false;
        if (is_kind(a, K_INST)) {
          St s = call_dunder(a, fwd, {b}, found);
          if (found) return s;
        }
        if (is_kind(b, K_INST)) {
          St s = call_dunder(b, rev, {a}, found);
          if (found) return s;
        }
        I->raise_fmt(I->e_type, "'%s' not supported between instances of '%s' and '%s'", cmp_sym(op), I->tname(a), I->tname(b));
        return ST_ERR;
      }
    }
  }

  St get_iter(Value v) {
    if (is_kind(v, K_GEN) || is_kind(v, K_ITER)) {
      push(v);
      return ST_OK;
    }
    Value it = I->get_iter_native(v);
    if (!it.is_null()) {
      push(it);
      return ST_OK;
    }
    if (is_kind(v, K_INST)) {
      bool found;
      St s = call_dunder(v, I->s_iter, {}, found);
      if (found) return s;
      Value gi = I->lookup_type(I->type_of(v), I->s_getitem);
      if (!gi.is_null()) {
        I->raise(I->e_type, "iteration through __getitem__ is not supported yet");
        return ST_ERR;
      }
    }
    if (is_kind(v, K_HOST)) {
      // a host object iterates through its __iter__ attribute
      Value m;
      bool found;
      if (!I->getattr_opt(v, I->s_iter, m, found)) return ST_ERR;
      if (found) return call(m, nullptr, 0, nullptr, nullptr, 0, R_NORMAL);
    }
    I->raise_fmt(I->e_type, "'%s' object is not iterable", I->tname(v));
    return ST_ERR;
  }

  St unpack(Value v, int n, int before, int after, bool ex) {
    std::vector<Value> items;
    if (is_kind(v, K_LIST) || is_kind(v, K_TUPLE)) {
      items = is_kind(v, K_LIST) ? static_cast<List*>(v.o)->v : static_cast<Tuple*>(v.o)->v;
    } else if (I->is_native_iterable(v)) {
      if (!I->to_vector(v, items)) return ST_ERR;
    } else if (is_kind(v, K_GEN) || is_kind(v, K_INST)) {
      // a generator or an iterator instance: collect it through Python, then unpack the list
      Value lf = I->prelude_fn("_unpack_list");
      if (lf.is_null()) {
        I->raise(I->e_type, "cannot unpack");
        return ST_ERR;
      }
      Value r;
      if (!I->call_nested(lf, {v}, r)) return ST_ERR;
      items = static_cast<List*>(r.o)->v;
    } else {
      I->raise_fmt(I->e_type, "cannot unpack non-iterable %s object", I->tname(v));
      return ST_ERR;
    }
    int got = static_cast<int>(items.size());
    if (!ex) {
      if (got != n) {
        if (got > n)
          I->raise_fmt(I->e_value, "too many values to unpack (expected %d, got %d)", n, got);
        else
          I->raise_fmt(I->e_value, "not enough values to unpack (expected %d, got %d)", n, got);
        return ST_ERR;
      }
      for (int k = n - 1; k >= 0; k--) push(items[k]);
      return ST_OK;
    }
    if (got < before + after) {
      I->raise_fmt(I->e_value, "not enough values to unpack (expected at least %d, got %d)", before + after, got);
      return ST_ERR;
    }
    for (int k = got - 1; k >= got - after; k--) push(items[k]);
    List* mid = I->new_list();
    mid->v.assign(items.begin() + before, items.begin() + (got - after));
    push(vobj(mid));
    for (int k = before - 1; k >= 0; k--) push(items[k]);
    return ST_OK;
  }

  bool name_error(Str* name) {
    I->raise_fmt(I->e_name, "name '%s' is not defined", name->s.c_str());
    return false;
  }

  bool load_global(Str* name, Value& out) {
    out = I->dict_get_str(f->globals, name);
    if (!out.is_null()) return true;
    out = I->dict_get_str(I->builtins, name);
    if (!out.is_null()) return true;
    return name_error(name);
  }

  // ---- feedback before speculation (docs/notes/ast.md, "Feedback") ----
  // Operand class for a binary op: 0 int (both ints/bools), 1 float (both numbers, a float among them),
  // 2 str (both strings: only concatenation specializes), 3 sequence repetition (a str/list/tuple and an int,
  // either order), -1 other.
  static bool is_intv(Value v) { return v.t == T_INT || v.t == T_BOOL; }
  static int fb_class(Value a, Value b) {
    if (both_int(a, b)) return 0;
    if (is_num(a) && is_num(b) && (a.t == T_FLOAT || b.t == T_FLOAT)) return 1;
    if (is_kind(a, K_STR) && is_kind(b, K_STR)) return 2;
    auto is_seq = [](Value v) { return is_kind(v, K_STR) || is_kind(v, K_LIST) || is_kind(v, K_TUPLE); };
    if ((is_seq(a) && is_intv(b)) || (is_intv(a) && is_seq(b))) return 3;
    return -1;
  }
  void fb_install(Instr& q) {
    q.aux = q.ver[0] == 0 ? Q_INT : q.ver[0] == 1 ? Q_FLOAT : q.ver[0] == 2 ? Q_STR : Q_REPEAT;
    I->S->stats.quickened++;
    I->S->stats.speculations_installed++;
  }
  // One observation at an unquickened or profiling instruction. Installs the specialized form once
  // feedback_warm observations agree; a non-numeric or disagreeing observation gives up (not a deopt).
  void fb_record(Instr& q, Value a, Value b, bool tier1) {
    int cls = fb_class(a, b);
    I->S->stats.feedback_records++;
    if (cls < 0) {
      q.aux = Q_GENERIC;
      I->S->stats.feedback_generic++;
      return;
    }
    if (q.aux == Q_NONE) {
      q.aux = Q_PROFILE;
      q.ver[0] = static_cast<std::uint64_t>(cls);
      q.ver[1] = 0;
      q.cache = 1;
    } else if (cls != static_cast<int>(q.ver[0])) {
      q.aux = Q_GENERIC;
      I->S->stats.feedback_generic++;
      return;
    } else {
      q.cache++;
    }
    if (tier1 && (I->S->feedback_warm <= 1 || q.cache >= static_cast<std::uint16_t>(I->S->feedback_warm))) fb_install(q);
  }
  // A guard failure at a specialized instruction: a deopt. Numeric operands of the other class send it back to
  // profiling (at most reprofile_max times); anything else (strings included, as in ast.md), or the bound,
  // leaves it generic for good.
  void fb_deopt(Instr& q, Value a, Value b) {
    I->S->stats.deopts++;
    int cls = fb_class(a, b);
    if (cls < 0 || cls == 2 || I->S->feedback_warm <= 1 || q.ver[1] >= static_cast<std::uint64_t>(I->S->reprofile_max)) {
      q.aux = Q_GENERIC;
      if (cls == 0 || cls == 1 || cls == 3) I->S->stats.feedback_generic++;
      return;
    }
    q.ver[1]++;
    q.aux = Q_PROFILE;
    q.ver[0] = static_cast<std::uint64_t>(cls);
    q.cache = 1;
    I->S->stats.reprofiles++;
    I->S->stats.feedback_records++;
  }
  // Specialized integer binary op; 0 handled (pushed), 1 not this form (overflow, unsupported op: generic),
  // -1 handled with an error already raised (POW). bool operands count as ints, as both_int does.
  int int_binop(int op, Value a, Value b) {
    std::int64_t x = a.i, y = b.i, r;
    switch (op) {
      case B_ADD: if (__builtin_add_overflow(x, y, &r)) return 1; push(Value::integer(r)); return 0;
      case B_SUB: if (__builtin_sub_overflow(x, y, &r)) return 1; push(Value::integer(r)); return 0;
      case B_MUL: if (__builtin_mul_overflow(x, y, &r)) return 1; push(Value::integer(r)); return 0;
      case B_FLOORDIV:
      case B_MOD: {
        if (y == 0 || (x == INT64_MIN && y == -1 && op == B_FLOORDIV)) return 1;
        std::int64_t q = x / y, m = x % y;
        if (m != 0 && ((m < 0) != (y < 0))) { q -= 1; m += y; }
        push(Value::integer(op == B_FLOORDIV ? q : m));
        return 0;
      }
      case B_POW: {
        Value out;
        int pr = int_pow(I, x, y, out);
        if (pr == 0) { push(out); return 0; }
        return pr == 2 ? 1 : -1;  // overflow: generic widens to a bigint
      }
      case B_LSHIFT:
        if (y < 0) return 1;  // generic raises ValueError
        if (x == 0) { push(Value::integer(0)); return 0; }
        if (y >= 63 || (x > 0 ? x > (INT64_MAX >> y) : x < (INT64_MIN >> y))) return 1;  // generic raises OverflowError
        push(Value::integer(static_cast<std::int64_t>(static_cast<std::uint64_t>(x) << y)));
        return 0;
      case B_RSHIFT:
        push(Value::integer(y >= 64 ? (x < 0 ? -1 : 0) : (y < 0 ? x : x >> y)));
        return 0;
      case B_AND: push(a.t == T_BOOL && b.t == T_BOOL ? Value::boolean(x & y) : Value::integer(x & y)); return 0;
      case B_OR: push(a.t == T_BOOL && b.t == T_BOOL ? Value::boolean(x | y) : Value::integer(x | y)); return 0;
      case B_XOR: push(a.t == T_BOOL && b.t == T_BOOL ? Value::boolean(x ^ y) : Value::integer(x ^ y)); return 0;
      default: return 1;
    }
  }
  // Specialized numeric binary op for ADD/SUB/MUL/TRUEDIV; 0 handled, 1 generic (other ops, division by zero).
  int float_binop(int op, Value a, Value b) {
    double x = as_dbl(a), y = as_dbl(b);
    switch (op) {
      case B_ADD: push(Value::number(x + y)); return 0;
      case B_SUB: push(Value::number(x - y)); return 0;
      case B_MUL: push(Value::number(x * y)); return 0;
      case B_TRUEDIV: if (y == 0) return 1; push(Value::number(x / y)); return 0;
      default: return 1;
    }
  }
  // Feedback for call sites, as fb_record is for arithmetic: profile the callee's kind (0 an eligible
  // Func, 1 an eligible Bound) for feedback_warm agreeing observations before taking a call cache, and
  // re-profile on a kind change at most reprofile_max times. kind < 0 (native, type, generator, ineligible
  // Func...) gives up to Q_GENERIC. cache_form says Q is already a taken cache form, so a generic call
  // reaching here is a guard failure: a deopt, not a first observation. Returns true when the caller
  // should take the cache now (re-taking after a collect-clear is silent, not a deopt).
  bool call_profile(Instr& q, int kind, bool cache_form, bool tier1) {
    if (kind < 0) {
      if (q.aux == Q_NONE || q.aux == Q_PROFILE) { q.aux = Q_GENERIC; I->S->stats.feedback_generic++; }
      else if (cache_form && q.cache_ok) { q.aux = Q_GENERIC; I->S->stats.deopts++; }
      return false;
    }
    if (cache_form) {
      if (!q.cache_ok) return true;  // collect cleared the cache: re-take it silently
      I->S->stats.deopts++;
      if (I->S->feedback_warm <= 1 || q.ver[1] >= static_cast<std::uint64_t>(I->S->reprofile_max)) {
        q.aux = Q_GENERIC;
        I->S->stats.feedback_generic++;
        return false;
      }
      q.ver[1]++;
      q.aux = Q_PROFILE;
      q.ver[0] = static_cast<std::uint64_t>(kind);
      q.cache = 1;
      I->S->stats.reprofiles++;
      I->S->stats.feedback_records++;
      return false;
    }
    I->S->stats.feedback_records++;
    if (q.aux == Q_NONE) {
      q.aux = Q_PROFILE;
      q.ver[0] = static_cast<std::uint64_t>(kind);
      q.ver[1] = 0;
      q.cache = 1;
    } else if (kind != static_cast<int>(q.ver[0])) {
      q.aux = Q_GENERIC;
      I->S->stats.feedback_generic++;
      return false;
    } else {
      q.cache++;
    }
    return tier1 && (I->S->feedback_warm <= 1 || q.cache >= static_cast<std::uint16_t>(I->S->feedback_warm));
  }
  // Feedback for LOAD_ATTR, as call_profile is for calls: profile cacheability (found in the immediate
  // type dict, no property, no instance-dict shadow) for feedback_warm agreeing observations before
  // taking the cache, and re-profile on a guard failure at most reprofile_max times. A non-cacheable
  // observation gives up to Q_GENERIC. Returns true when the caller should take the cache now.
  bool attr_profile(Instr& q, bool cacheable, bool cache_form, bool tier1) {
    if (!cacheable) {
      if (q.aux == Q_NONE || q.aux == Q_PROFILE) { q.aux = Q_GENERIC; I->S->stats.feedback_generic++; }
      else if (cache_form && q.cache_ok) { q.aux = Q_GENERIC; I->S->stats.deopts++; }
      return false;
    }
    if (cache_form) {
      if (!q.cache_ok) return true;  // collect cleared the cache: re-take it silently
      I->S->stats.deopts++;
      if (I->S->feedback_warm <= 1 || q.ver[1] >= static_cast<std::uint64_t>(I->S->reprofile_max)) {
        q.aux = Q_GENERIC;
        I->S->stats.feedback_generic++;
        return false;
      }
      q.ver[1]++;
      q.aux = Q_PROFILE;
      q.cache = 1;
      I->S->stats.reprofiles++;
      I->S->stats.feedback_records++;
      return false;
    }
    I->S->stats.feedback_records++;
    if (q.aux == Q_NONE) {
      q.aux = Q_PROFILE;
      q.ver[0] = 0;
      q.ver[1] = 0;
      q.cache = 1;
    } else {
      q.cache++;
    }
    return tier1 && (I->S->feedback_warm <= 1 || q.cache >= static_cast<std::uint16_t>(I->S->feedback_warm));
  }
  // A CALL cache is sound for a Func whose binding shape is fixed at MAKE_FUNCTION: no *args/**kwargs, no
  // keyword-only or defaults, exact arity, not a generator.
  static bool call_eligible(Func* fu, int argc) {
    return !(fu->code->flags & (CO_VARARGS | CO_VARKW | CO_GENERATOR)) && fu->code->kwonlycount == 0 &&
           fu->defaults.empty() && !fu->kwdefaults && fu->code->argcount == argc;
  }
  // Inline a[i] for a list/tuple/string at an int index: 0 handled (pushed), 1 not applicable (kind/index
  // type), -1 out of bounds (generic raises IndexError).
  int seq_subscr(Value o, Value k, Value& out) {
    if (k.t != T_INT) return 1;  // bool keys are T_BOOL, not T_INT: generic handles them
    if (is_kind(o, K_STR)) {
      Str* s = as_str(o);
      std::int64_t len = I->str_len(s);
      std::int64_t i = k.i < 0 ? k.i + len : k.i;
      if (i < 0 || i >= len) return -1;
      if (I->str_len(s) == static_cast<std::int64_t>(s->s.size()))
        out = vobj(I->intern(std::string_view(s->s).substr(static_cast<std::size_t>(i), 1)));
      else {
        std::size_t b = utf8_offset(s->s, static_cast<std::size_t>(i)), e = b;
        utf8_get(s->s, e);
        out = vobj(I->new_str(std::string_view(s->s).substr(b, e - b)));
      }
      return 0;
    }
    const std::vector<Value>* xs = nullptr;
    if (is_kind(o, K_LIST)) xs = &static_cast<List*>(o.o)->v;
    else if (is_kind(o, K_TUPLE)) xs = &static_cast<Tuple*>(o.o)->v;
    else return 1;
    std::int64_t i = k.i < 0 ? k.i + static_cast<std::int64_t>(xs->size()) : k.i;
    if (i < 0 || i >= static_cast<std::int64_t>(xs->size())) return -1;
    out = (*xs)[static_cast<std::size_t>(i)];
    return 0;
  }

  // ---- the loop ----
  St run();
};

#define ERR goto error
#define CHECK(st)                     \
  do {                                \
    St s_ = (st);                     \
    if (s_ == ST_ERR) ERR;            \
    if (s_ == ST_SUSPEND) goto suspend; \
  } while (0)

St VM::run() {
  bool add_tb = true;
  for (;;) {
    if (I->interrupt || I->S->gc_stress) {
      t->top = f;
      I->measure_young();
      bool drop_due = I->drop_wanted && f->depth <= I->drop_depth;
      if (I->nest == 0 && (I->gc_wanted || I->S->gc_stress || drop_due)) {
        I->collect(true);
        I->drop_wanted = false;
      } else if (I->nest == 0 && I->minor_wanted) {
        // A minor collection suffices while the major threshold is not due: it sweeps only the young
        // prefix and never finalizes, so gc_stress (which must finalize at every safe point) takes the
        // major path above instead.
        I->collect(false, true);
      }
      // Past the limit after a collection (or in a nested run, which cannot collect): the next instruction raises.
      if (I->S->heap_limit && I->bytes > I->mem_ceiling() && !t->aborting) {
        I->out_of_memory();
        f->pc++;
        goto error;
      }
      if (!I->close_queue.empty() && I->nest == 0 && I->fin_active == 0) {
        Gen* g = I->close_queue.front();
        I->close_queue.pop_front();
        I->S->stats.finalized_gens++;
        Frame* before = f;
        St s = resume(g, Value(), SM_CLOSE, R_FINALIZE);
        if (f != before) I->fin_active++;
        if (s == ST_ERR) {
          add_tb = true;
          goto error;
        }
        I->interrupt = true;
        continue;
      }
      I->interrupt = I->gc_wanted || I->drop_wanted;
    }
    {
      Code* code = f->code;
      Instr in = code->code[f->pc++];
      if (I->S->profile_counts) {
        if (code->counts.size() < code->code.size()) code->counts.assign(code->code.size(), 0);
        code->counts[f->pc - 1]++;
      }
      switch (in.op) {
        case NOP:
          break;
        case POP_TOP:
          drop(pop());
          break;
        case COPY: {
          Value v = f->r[f->sp - in.arg];
          push(v);
          break;
        }
        case SWAP:
          std::swap(f->r[f->sp - 1], f->r[f->sp - in.arg]);
          break;
        case LOAD_CONST:
          push(code->consts[in.arg]);
          break;
        case LOAD_FAST: {
          Value v = f->r[in.arg];
          if (v.is_null()) {
            I->raise_fmt(I->e_unbound, "cannot access local variable '%s' where it is not associated with a value", code->varnames[in.arg]->s.c_str());
            ERR;
          }
          push(v);
          break;
        }
        case STORE_FAST: {
          Value old = f->r[in.arg];
          f->r[in.arg] = pop();
          drop(old);
          break;
        }
        case DELETE_FAST:
          if (f->r[in.arg].is_null()) {
            I->raise_fmt(I->e_unbound, "cannot access local variable '%s' where it is not associated with a value", code->varnames[in.arg]->s.c_str());
            ERR;
          }
          drop(f->r[in.arg]);
          f->r[in.arg] = Value::null();
          break;
        case LOAD_DEREF: {
          Value v = f->cells[in.arg]->v;
          if (v.is_null()) {
            std::size_t nc = code->cellvars.size();
            Str* nm = in.arg < static_cast<int>(nc) ? code->cellvars[in.arg] : code->freevars[in.arg - nc];
            if (in.arg < static_cast<int>(nc))
              I->raise_fmt(I->e_unbound, "cannot access local variable '%s' where it is not associated with a value", nm->s.c_str());
            else
              I->raise_fmt(I->e_name, "cannot access free variable '%s' where it is not associated with a value in enclosing scope", nm->s.c_str());
            ERR;
          }
          push(v);
          break;
        }
        case STORE_DEREF: {
          Value old = f->cells[in.arg]->v;
          f->cells[in.arg]->v = pop();
          drop(old);
          break;
        }
        case DELETE_DEREF:
          f->cells[in.arg]->v = Value::null();
          break;
        case LOAD_CLOSURE:
          push(vobj(f->cells[in.arg]));
          break;
        case LOAD_CLASSDEREF: {
          Str* nm = code->names[in.arg >> 16];
          Value v = I->dict_get_str(f->locals, nm);
          if (v.is_null()) v = f->cells[in.arg & 0xffff]->v;
          if (v.is_null()) {
            name_error(nm);
            ERR;
          }
          push(v);
          break;
        }
        case LOAD_GLOBAL: {
          Instr& q = code->code[f->pc - 1];
          // Inline cache guarded by the globals and builtins dict versions: any store, delete or clear through the
          // dict API bumps them, so a hit cannot be a stale shadow. The Ren'Py store is read most, so this is the
          // first cache; it is the same guard CPython 3.11's LOAD_GLOBAL uses.
          if (q.aux == Q_GLOBAL && q.cache_ok && q.ver[0] == f->globals->version && q.ver[1] == I->builtins->version) {
            push(q.cached);
            break;
          }
          Value v;
          if (!load_global(code->names[in.arg], v)) ERR;
          if (code->tier >= 1) {  // tier 0: feedback only, no cache until promotion
            if (q.aux == Q_GLOBAL && q.cache_ok) I->S->stats.deopts++;  // a cache taken and invalidated (not a collect-clear)
            else if (q.aux == Q_NONE) I->S->stats.quickened++;
            q.aux = Q_GLOBAL;
            q.cache_ok = true;
            q.cached = v;
            q.ver[0] = f->globals->version;
            q.ver[1] = I->builtins->version;
          }
          push(v);
          break;
        }
        case STORE_GLOBAL: {
          Value v = pop();
          if (!I->fin_gens.empty()) drop(I->dict_get_str(f->globals, code->names[in.arg]));
          I->dict_set_str(f->globals, code->names[in.arg], v);
          break;
        }
        case DELETE_GLOBAL: {
          bool found;
          Value old = I->dict_get_str(f->globals, code->names[in.arg]);
          I->dict_del(f->globals, vobj(code->names[in.arg]), found);
          if (!found) {
            name_error(code->names[in.arg]);
            ERR;
          }
          drop(old);
          break;
        }
        case LOAD_NAME: {
          Str* nm = code->names[in.arg];
          Value v = f->locals ? I->dict_get_str(f->locals, nm) : Value::null();
          if (v.is_null()) {
            if (!load_global(nm, v)) ERR;
          }
          push(v);
          break;
        }
        case STORE_NAME: {
          Value v = pop();
          Dict* d = f->locals ? f->locals : f->globals;
          if (!I->fin_gens.empty()) drop(I->dict_get_str(d, code->names[in.arg]));
          I->dict_set_str(d, code->names[in.arg], v);
          break;
        }
        case DELETE_NAME: {
          Dict* d = f->locals ? f->locals : f->globals;
          bool found;
          Value old = I->dict_get_str(d, code->names[in.arg]);
          I->dict_del(d, vobj(code->names[in.arg]), found);
          if (!found) {
            name_error(code->names[in.arg]);
            ERR;
          }
          drop(old);
          break;
        }
        case BINARY_OP:
        case INPLACE_OP: {
          Value b = pop(), a = pop();
          Instr& q = code->code[f->pc - 1];
          if (q.aux == Q_INT) {
            if (fb_class(a, b) == 0) {
              int r = int_binop(in.arg, a, b);
              if (r == 0) break;
              if (r < 0) ERR;  // POW already raised
            } else {
              fb_deopt(q, a, b);
            }
          } else if (q.aux == Q_FLOAT) {
            if (fb_class(a, b) == 1) {
              if (float_binop(in.arg, a, b) == 0) break;
            } else {
              fb_deopt(q, a, b);
            }
          } else if (q.aux == Q_STR) {
            if (fb_class(a, b) == 2) {
              if (in.arg == B_ADD) {
                if (!I->reserve(std::uint64_t(as_str(a)->s.size()) + as_str(b)->s.size())) ERR;
                push(vobj(I->new_str(as_str(a)->s + as_str(b)->s)));
                break;
              }
              // other string ops (%, ...) stay generic, as they do at a numeric form
            } else {
              fb_deopt(q, a, b);
            }
          } else if (q.aux == Q_REPEAT) {
            if (fb_class(a, b) == 3 && in.arg == B_MUL) {
              bool a_is_seq = is_kind(a, K_STR) || is_kind(a, K_LIST) || is_kind(a, K_TUPLE);
              Value out;
              int r = seq_repeat(I, a_is_seq ? a : b, a_is_seq ? b.i : a.i, out);
              if (r == 0) { push(out); break; }
              if (r == 1) ERR;
            } else {
              fb_deopt(q, a, b);
            }
          } else if (q.aux == Q_NONE || q.aux == Q_PROFILE) {
            fb_record(q, a, b, code->tier >= 1);  // computed by the generic form this once, as the profile node would
          }
          CHECK(binary(in.arg, a, b, in.op == INPLACE_OP));
          break;
        }
        case UNARY_NEG: {
          Value a = pop();
          if (a.t == T_INT || a.t == T_BOOL) {
            if (a.i == INT64_MIN) {
              push(make_big(I, false, std::vector<std::uint32_t>{0, 0x80000000u}));
            } else {
              push(Value::integer(-a.i));
            }
          } else if (is_big(a)) {
            Big* bg = static_cast<Big*>(a.o);
            push(make_big(I, !bg->neg, bg->limbs));
          } else if (a.t == T_FLOAT) {
            push(Value::number(-a.d));
          } else {
            bool found = false;
            if (is_kind(a, K_INST)) {
              CHECK(call_dunder(a, I->s_neg, {}, found));
              if (found) break;
            }
            I->raise_fmt(I->e_type, "bad operand type for unary -: '%s'", I->tname(a));
            ERR;
          }
          break;
        }
        case UNARY_POS: {
          Value a = pop();
          if (a.t == T_INT || a.t == T_BOOL)
            push(Value::integer(a.i));
          else if (a.t == T_FLOAT)
            push(a);
          else {
            bool found = false;
            if (is_kind(a, K_INST)) {
              CHECK(call_dunder(a, I->s_pos, {}, found));
              if (found) break;
            }
            I->raise_fmt(I->e_type, "bad operand type for unary +: '%s'", I->tname(a));
            ERR;
          }
          break;
        }
        case UNARY_INVERT: {
          Value a = pop();
          if (a.t == T_INT || a.t == T_BOOL) {
            push(Value::integer(~a.i));
          } else {
            I->raise_fmt(I->e_type, "bad operand type for unary ~: '%s'", I->tname(a));
            ERR;
          }
          break;
        }
        case UNARY_NOT: {
          Value a = pop();
          bool ok;
          bool tr = I->truthy(a, ok);
          if (!ok) ERR;
          push(Value::boolean(!tr));
          break;
        }
        case COMPARE_OP: {
          Value b = pop(), a = pop();
          Instr& q = code->code[f->pc - 1];
          if (in.arg > C_GE) {
            if (q.aux == Q_NONE) q.aux = Q_GENERIC;  // in/is/...: no numeric form to specialize to
          } else if (q.aux == Q_INT) {
            if (fb_class(a, b) == 0) {
              bool r;
              switch (in.arg) {
                case C_LT: r = a.i < b.i; break;
                case C_LE: r = a.i <= b.i; break;
                case C_EQ: r = a.i == b.i; break;
                case C_NE: r = a.i != b.i; break;
                case C_GT: r = a.i > b.i; break;
                default: r = a.i >= b.i; break;
              }
              push(Value::boolean(r));
              break;
            }
            fb_deopt(q, a, b);
          } else if (q.aux == Q_FLOAT) {
            if (fb_class(a, b) == 1) {
              double x = as_dbl(a), y = as_dbl(b);
              bool r;
              switch (in.arg) {
                case C_LT: r = x < y; break;
                case C_LE: r = x <= y; break;
                case C_EQ: r = x == y; break;
                case C_NE: r = x != y; break;
                case C_GT: r = x > y; break;
                default: r = x >= y; break;
              }
              push(Value::boolean(r));
              break;
            }
            fb_deopt(q, a, b);
          } else if (q.aux == Q_NONE || q.aux == Q_PROFILE) {
            fb_record(q, a, b, code->tier >= 1);
          }
          CHECK(compare(in.arg, a, b));
          break;
        }
        case JUMP:
          f->pc = in.arg;
          break;
        case POP_JUMP_IF_FALSE:
        case POP_JUMP_IF_TRUE: {
          Value v = pop();
          bool tr;
          if (v.t == T_BOOL) {
            tr = v.i != 0;
          } else {
            bool ok;
            tr = I->truthy(v, ok);
            if (!ok) ERR;
          }
          if (tr == (in.op == POP_JUMP_IF_TRUE)) f->pc = in.arg;
          break;
        }
        case JUMP_IF_FALSE_OR_POP:
        case JUMP_IF_TRUE_OR_POP: {
          bool ok;
          bool tr = I->truthy(top(), ok);
          if (!ok) ERR;
          if (tr == (in.op == JUMP_IF_TRUE_OR_POP))
            f->pc = in.arg;
          else
            pop();
          break;
        }
        case GET_ITER:
          CHECK(get_iter(pop()));
          break;
        case FOR_ITER: {
          Value it = top();
          if (is_kind(it, K_ITER)) {
            Iter* itr = static_cast<Iter*>(it.o);
            Instr& q = code->code[f->pc - 1];
            // Inlined over a range (immutable) or a list (read live, as iter_native does): the guard is the
            // iterator's kind and source kind, which never change on an Iter. Other iterators go through
            // iter_native and may quicken to one of these forms.
            if (q.aux == Q_ITER_RANGE && itr->ik == I_RANGE && is_kind(itr->src, K_RANGE)) {
              if (itr->aux <= 0) {
                pop();
                f->pc = in.arg;
              } else {
                push(Value::integer(itr->i));
                itr->i += static_cast<Range*>(itr->src.o)->step;
                itr->aux--;
              }
              break;
            }
            if (q.aux == Q_ITER_LIST && itr->ik == I_SEQ && (is_kind(itr->src, K_LIST) || is_kind(itr->src, K_TUPLE))) {
              auto& xs = is_kind(itr->src, K_LIST) ? static_cast<List*>(itr->src.o)->v : static_cast<Tuple*>(itr->src.o)->v;
              if (itr->i >= static_cast<std::int64_t>(xs.size())) {
                pop();
                f->pc = in.arg;
              } else {
                push(xs[static_cast<std::size_t>(itr->i++)]);
              }
              break;
            }
            // Profile the iterator kind before inlining: 0 range, 1 list/tuple sequence, -1 other
            // (dict, str, zip, ... stay generic). This execution still goes through iter_native.
            int kind = itr->ik == I_RANGE && is_kind(itr->src, K_RANGE) ? 0
                       : itr->ik == I_SEQ && (is_kind(itr->src, K_LIST) || is_kind(itr->src, K_TUPLE)) ? 1 : -1;
            bool was_profile = q.aux == Q_NONE || q.aux == Q_PROFILE;
            if (call_profile(q, kind, q.aux == Q_ITER_RANGE || q.aux == Q_ITER_LIST, code->tier >= 1)) {
              if (was_profile) I->S->stats.quickened++;
              q.aux = kind == 0 ? Q_ITER_RANGE : Q_ITER_LIST;
            }
            Value out;
            bool done;
            if (!I->iter_native(it, out, done)) ERR;
            if (done) {
              pop();
              f->pc = in.arg;
            } else {
              push(out);
            }
            break;
          }
          if (is_kind(it, K_GEN)) {
            CHECK(resume(static_cast<Gen*>(it.o), Value(), SM_SEND, R_FOR));
            break;
          }
          Value m = Value::null();
          if (is_kind(it, K_INST)) m = I->lookup_type(I->type_of(it), I->s_next);
          if (!m.is_null()) {
            Value self = it;
            CHECK(call(m, &self, 1, nullptr, nullptr, 0, R_FOR_DUNDER));
            break;
          }
          if (is_kind(it, K_HOST)) {
            bool found;
            if (!I->getattr_opt(it, I->s_next, m, found)) ERR;
            if (found) {
              CHECK(call(m, nullptr, 0, nullptr, nullptr, 0, R_FOR_DUNDER));
              break;
            }
          }
          I->raise_fmt(I->e_type, "'%s' object is not an iterator", I->tname(it));
          ERR;
        }
        case BUILD_LIST:
        case BUILD_TUPLE: {
          std::vector<Value> v(f->r.begin() + (f->sp - in.arg), f->r.begin() + f->sp);
          f->sp -= in.arg;
          if (in.op == BUILD_LIST) {
            List* l = I->new_list();
            l->v.swap(v);
            push(vobj(l));
          } else {
            Tuple* tu = I->new_tuple();
            tu->v.swap(v);
            push(vobj(tu));
          }
          break;
        }
        case BUILD_SET: {
          Dict* d = I->new_dict(K_SET);
          for (int k = f->sp - in.arg; k < f->sp; k++)
            if (!I->dict_set(d, f->r[k], Value())) ERR;
          f->sp -= in.arg;
          push(vobj(d));
          break;
        }
        case BUILD_MAP: {
          Dict* d = I->new_dict();
          for (int k = f->sp - 2 * in.arg; k < f->sp; k += 2)
            if (!I->dict_set(d, f->r[k], f->r[k + 1])) ERR;
          f->sp -= 2 * in.arg;
          push(vobj(d));
          break;
        }
        case BUILD_SLICE: {
          Slice* s = I->alloc<Slice>(K_SLICE);
          s->step = pop();
          s->hi = pop();
          s->lo = pop();
          push(vobj(s));
          break;
        }
        case BUILD_STRING: {
          std::string s;
          for (int k = f->sp - in.arg; k < f->sp; k++) s += as_str(f->r[k])->s;
          f->sp -= in.arg;
          push(vobj(I->new_str(s)));
          break;
        }
        case LIST_APPEND: {
          Value v = pop();
          I->list_push(static_cast<List*>(f->r[f->sp - in.arg].o), v);
          break;
        }
        case SET_ADD: {
          Value v = pop();
          if (!I->dict_set(static_cast<Dict*>(f->r[f->sp - in.arg].o), v, Value())) ERR;
          break;
        }
        case MAP_ADD: {
          Value v = pop(), k = pop();
          if (!I->dict_set(static_cast<Dict*>(f->r[f->sp - in.arg].o), k, v)) ERR;
          break;
        }
        case LIST_EXTEND:
        case SET_UPDATE: {
          Value v = pop();
          std::vector<Value> items;
          if (!I->is_native_iterable(v)) {
            if (is_kind(v, K_GEN) || is_kind(v, K_INST)) {
              Value lf = I->prelude_fn("_unpack_list");
              Value r;
              if (!I->call_nested(lf, {v}, r)) ERR;
              items = static_cast<List*>(r.o)->v;
            } else {
              I->raise_fmt(I->e_type, "Value after * must be an iterable, not %s", I->tname(v));
              ERR;
            }
          } else if (!I->to_vector(v, items)) {
            ERR;
          }
          Value target = f->r[f->sp - in.arg];
          if (in.op == LIST_EXTEND) {
            auto& l = static_cast<List*>(target.o)->v;
            l.insert(l.end(), items.begin(), items.end());
          } else {
            for (Value& x : items)
              if (!I->dict_set(static_cast<Dict*>(target.o), x, Value())) ERR;
          }
          break;
        }
        case DICT_UPDATE:
        case DICT_MERGE: {
          Value v = pop();
          Dict* d = static_cast<Dict*>(f->r[f->sp - in.arg].o);
          if (!is_kind(v, K_DICT)) {
            if (in.op == DICT_MERGE)
              I->raise_fmt(I->e_type, "argument after ** must be a mapping, not %s", I->tname(v));
            else
              I->raise_fmt(I->e_type, "'%s' object is not a mapping", I->tname(v));
            ERR;
          }
          for (DEntry& e : static_cast<Dict*>(v.o)->e) {
            if (e.k.is_null()) continue;
            if (in.op == DICT_MERGE) {
              Value old;
              bool ok;
              if (I->dict_get(d, e.k, old, ok)) {
                I->raise_fmt(I->e_type, "got multiple values for keyword argument '%s'", is_kind(e.k, K_STR) ? as_str(e.k)->s.c_str() : "?");
                ERR;
              }
              if (!is_kind(e.k, K_STR)) {
                I->raise(I->e_type, "keywords must be strings");
                ERR;
              }
            }
            if (!I->dict_set(d, e.k, e.v)) ERR;
          }
          break;
        }
        case LIST_TO_TUPLE: {
          Value l = pop();
          Tuple* tu = I->new_tuple();
          tu->v = static_cast<List*>(l.o)->v;
          push(vobj(tu));
          break;
        }
        case FORMAT_VALUE: {
          Value spec = (in.arg & 0x100) ? pop() : Value::null();
          Value v = pop();
          int conv = in.arg & 0xff;
          std::string s;
          if (conv == 'r' || conv == 'a') {
            if (!I->repr(v, s)) ERR;
            v = vobj(I->new_str(s));
            s.clear();
          } else if (conv == 's') {
            if (!I->str(v, s)) ERR;
            v = vobj(I->new_str(s));
            s.clear();
          }
          if (spec.is_null() && is_kind(v, K_STR)) {
            push(v);
            break;
          }
          if (!format_spec(I, v, spec.is_null() ? std::string_view() : std::string_view(as_str(spec)->s), s)) ERR;
          push(vobj(I->new_str(s)));
          break;
        }
        case UNPACK_SEQUENCE: {
          Value v = pop();
          // A list/tuple of exactly the wanted length pushes straight out of its vector; unpack() copies
          // the whole sequence first, which is what the generic form does for every other iterable.
          if (is_kind(v, K_LIST) || is_kind(v, K_TUPLE)) {
            auto& xs = is_kind(v, K_LIST) ? static_cast<List*>(v.o)->v : static_cast<Tuple*>(v.o)->v;
            if (static_cast<int>(xs.size()) == in.arg) {
              for (int k = in.arg - 1; k >= 0; k--) push(xs[static_cast<std::size_t>(k)]);
              break;
            }
          }
          CHECK(unpack(v, in.arg, 0, 0, false));
          break;
        }
        case UNPACK_EX: {
          Value v = pop();
          int before = in.arg & 0xff, after = in.arg >> 8;
          if (is_kind(v, K_LIST) || is_kind(v, K_TUPLE)) {
            auto& xs = is_kind(v, K_LIST) ? static_cast<List*>(v.o)->v : static_cast<Tuple*>(v.o)->v;
            if (static_cast<int>(xs.size()) >= before + after) {
              for (int k = static_cast<int>(xs.size()) - 1; k >= static_cast<int>(xs.size()) - after; k--) push(xs[static_cast<std::size_t>(k)]);
              List* mid = I->new_list();
              mid->v.assign(xs.begin() + before, xs.end() - after);
              push(vobj(mid));
              for (int k = before - 1; k >= 0; k--) push(xs[static_cast<std::size_t>(k)]);
              break;
            }
          }
          CHECK(unpack(v, 0, before, after, true));
          break;
        }
        case BINARY_SUBSCR: {
          Value k = pop(), o = pop();
          Instr& q = code->code[f->pc - 1];
          Value out;
          if (q.aux == Q_SUBSCR_SEQ || q.aux == Q_NONE || q.aux == Q_PROFILE) {
            int r = seq_subscr(o, k, out);
            if (r == 0) {
              push(out);
              break;
            }
            if (q.aux != Q_SUBSCR_SEQ) {
              // r == -1 (out of bounds: still a sequence) profiles as cacheable; r == 1 gives up.
              bool was_profile = q.aux == Q_NONE || q.aux == Q_PROFILE;
              if (attr_profile(q, r != 1, false, code->tier >= 1)) {
                if (was_profile) I->S->stats.quickened++;
                q.aux = Q_SUBSCR_SEQ;
              }
            } else if (r == 1) {
              attr_profile(q, false, true, code->tier >= 1);  // wrong kind at a specialized site: deopt and re-profile
            }
            // misses fall through to the generic form
          }
          int r = getitem_builtin(I, o, k, out);
          if (r == 1) ERR;
          if (r == 0) {
            push(out);
            break;
          }
          bool found;
          CHECK(call_dunder(o, I->s_getitem, {k}, found));
          if (!found) {
            I->raise_fmt(I->e_type, "'%s' object is not subscriptable", I->tname(o));
            ERR;
          }
          break;
        }
        case STORE_SUBSCR: {
          Value k = pop(), o = pop(), v = pop();
          drop_slot(o, k);
          int r = setitem_builtin(I, o, k, v);
          if (r == 1) ERR;
          if (r == 2) {
            Value m = I->lookup_type(I->type_of(o), I->s_setitem);
            if (m.is_null()) {
              I->raise_fmt(I->e_type, "'%s' object does not support item assignment", I->tname(o));
              ERR;
            }
            Value a[3] = {o, k, v};
            CHECK(call(m, a, 3, nullptr, nullptr, 0, R_DISCARD));
          }
          break;
        }
        case DELETE_SUBSCR: {
          Value k = pop(), o = pop();
          drop_slot(o, k);
          int r = delitem_builtin(I, o, k);
          if (r == 1) ERR;
          if (r == 2) {
            Value m = I->lookup_type(I->type_of(o), I->s_delitem);
            if (m.is_null()) {
              I->raise_fmt(I->e_type, "'%s' object doesn't support item deletion", I->tname(o));
              ERR;
            }
            Value a[2] = {o, k};
            CHECK(call(m, a, 2, nullptr, nullptr, 0, R_DISCARD));
          }
          break;
        }
        case LOAD_ATTR: {
          Value o = pop();
          Str* nm = code->names[in.arg];
          Instr& q = code->code[f->pc - 1];
          if (is_kind(o, K_INST)) {
            Inst* x = static_cast<Inst*>(o.o);
            // Inline cache: the raw attribute as found in the instance's own type dict (not a base class, so one
            // version guards it), bound per use. Guarded by the type and by both dict versions, and by the
            // instance dict not having gained the name; properties, exception specials and __getattr__ fall
            // through to getattr, as before.
            if (q.aux == Q_ATTR && q.cache_ok && q.bound_self == o.o && !x->type->is_exc &&
                q.ver[0] == x->type->dict->version &&
                (x->dict ? (q.ver[1] == x->dict->version && I->dict_get_str(x->dict, nm).is_null())
                         : q.ver[1] == ~std::uint64_t{0})) {
              push(q.cached_bound);
              break;
            }
            if (q.aux == Q_ATTR && q.cache_ok && static_cast<Type*>(q.cache_key) == x->type && !x->type->is_exc &&
                q.ver[0] == x->type->dict->version &&
                (x->dict ? (q.ver[1] == x->dict->version && I->dict_get_str(x->dict, nm).is_null())
                         : q.ver[1] == ~std::uint64_t{0})) {
              push(I->bind(q.cached, o, x->type));
              break;
            }
            // a property getter runs as a frame (it may suspend)
            Value tv = I->lookup_type(x->type, nm);
            if (is_kind(tv, K_WRAP) && static_cast<Wrap*>(tv.o)->wk == W_PROPERTY) {
              CHECK(call(static_cast<Wrap*>(tv.o)->fn, &o, 1, nullptr, nullptr, 0, R_NORMAL));
              break;
            }
            Value out;
            if (!I->getattr(o, nm, out)) ERR;
            Value own = I->dict_get_str(x->type->dict, nm);
            bool cacheable = !own.is_null() && !x->type->is_exc &&
                             !(is_kind(own, K_WRAP) && static_cast<Wrap*>(own.o)->wk == W_PROPERTY) &&
                             (x->dict ? I->dict_get_str(x->dict, nm).is_null() : true);
            bool was_profile = q.aux == Q_NONE || q.aux == Q_PROFILE;
            if (attr_profile(q, cacheable, q.aux == Q_ATTR, code->tier >= 1)) {
              if (was_profile) I->S->stats.quickened++;
              q.aux = Q_ATTR;
              q.cache_ok = true;
              q.cached = own;
              q.cache_key = x->type;
              q.ver[0] = x->type->dict->version;
              q.ver[1] = x->dict ? x->dict->version : ~std::uint64_t{0};
              q.cached_bound = I->bind(own, o, x->type);
              q.bound_self = o.o;
            }
            push(out);
            break;
          }
          // Generic inline cache: kinds with no special case in getattr (str, list, dict, range, scalars,
          // ...) resolve through the final lookup_type + bind only, so a raw value from the immediate type
          // dict, guarded by that dict's version, reproduces it. __doc__ is answered without a lookup, so
          // it is never cached. Instances, types, functions, natives, bound methods, generators, host
          // objects, super and wraps keep the full getattr path.
          if (o.t != T_OBJ || (o.o->kind != K_INST && o.o->kind != K_TYPE && o.o->kind != K_FUNC && o.o->kind != K_NATIVE &&
                               o.o->kind != K_BOUND && o.o->kind != K_GEN && o.o->kind != K_HOST && o.o->kind != K_SUPER &&
                               o.o->kind != K_WRAP)) {
            Type* ty = I->type_of(o);
            if (q.aux == Q_ATTR_GENERIC && q.cache_ok && q.bound_self == o.o && q.ver[0] == ty->dict->version) {
              push(q.cached_bound);
              break;
            }
            if (q.aux == Q_ATTR_GENERIC && q.cache_ok && static_cast<Type*>(q.cache_key) == ty &&
                q.ver[0] == ty->dict->version) {
              push(I->bind(q.cached, o, ty));
              break;
            }
            Value out;
            if (!I->getattr(o, nm, out)) ERR;
            Value own = nm == I->s_doc ? Value::null() : I->dict_get_str(ty->dict, nm);
            bool was_profile = q.aux == Q_NONE || q.aux == Q_PROFILE;
            if (attr_profile(q, !own.is_null(), q.aux == Q_ATTR_GENERIC, code->tier >= 1)) {
              if (was_profile) I->S->stats.quickened++;
              q.aux = Q_ATTR_GENERIC;
              q.cache_ok = true;
              q.cached = own;
              q.cache_key = ty;
              q.ver[0] = ty->dict->version;
              q.ver[1] = ~std::uint64_t{0};
              q.cached_bound = I->bind(own, o, ty);
              q.bound_self = o.o;
            }
            push(out);
            break;
          }
          Value out;
          if (!I->getattr(o, nm, out)) ERR;
          push(out);
          break;
        }
        case STORE_ATTR: {
          Value o = pop(), v = pop();
          drop_slot(o, vobj(code->names[in.arg]));
          Instr& q = code->code[f->pc - 1];
          // Fast path: a plain instance whose type derives directly from object, with no property for the
          // name in either dict. Guarded by both dict versions, so a property added later deopts. The
          // store is then just the instance-dict write setattr would do after its chain walk.
          if (q.aux == Q_STORE_INST && q.cache_ok && is_kind(o, K_INST)) {
            Inst* x = static_cast<Inst*>(o.o);
            if (static_cast<Type*>(q.cache_key) == x->type && !x->type->is_exc && x->type->base == I->t_object &&
                q.ver[0] == x->type->dict->version && q.ver[1] == I->t_object->dict->version) {
              if (!x->dict) x->dict = I->new_dict();
              I->dict_set_str(x->dict, code->names[in.arg], v);
              break;
            }
          }
          if (!I->setattr(o, code->names[in.arg], v)) ERR;
          if (is_kind(o, K_INST)) {
            Inst* x = static_cast<Inst*>(o.o);
            bool cacheable = !x->type->is_exc && x->type->base == I->t_object;
            if (cacheable) {
              Value own = I->dict_get_str(x->type->dict, code->names[in.arg]);
              Value base = I->dict_get_str(I->t_object->dict, code->names[in.arg]);
              cacheable = !((is_kind(own, K_WRAP) && static_cast<Wrap*>(own.o)->wk == W_PROPERTY) ||
                            (is_kind(base, K_WRAP) && static_cast<Wrap*>(base.o)->wk == W_PROPERTY));
            }
            bool was_profile = q.aux == Q_NONE || q.aux == Q_PROFILE;
            if (attr_profile(q, cacheable, q.aux == Q_STORE_INST, code->tier >= 1)) {
              if (was_profile) I->S->stats.quickened++;
              q.aux = Q_STORE_INST;
              q.cache_ok = true;
              q.cache_key = x->type;
              q.ver[0] = x->type->dict->version;
              q.ver[1] = I->t_object->dict->version;
            }
          }
          break;
        }
        case DELETE_ATTR: {
          Value o = pop();
          drop_slot(o, vobj(code->names[in.arg]));
          if (!I->delattr(o, code->names[in.arg])) ERR;
          break;
        }
        case CALL: {
          int n = in.arg;
          int base = f->sp - n - 1;
          Value fn = f->r[base];
          f->sp = base;
          if (!I->fin_gens.empty())
            for (int k = 1; k <= n; k++) drop(f->r[base + k]);
          Instr& q = code->code[f->pc - 1];
          // Native/Host fast path: the same callee object, invoked directly from the frame stack.
          if (q.aux == Q_NATIVE && q.cache_ok && fn.t == T_OBJ && fn.o == q.cached.o) {
            CallArgs ca;
            ca.pos = f->r.data() + base + 1;
            ca.npos = n;
            ca.kwnames = nullptr;
            ca.kwvals = nullptr;
            ca.nkw = 0;
            I->native_depth++;
            NRes r = fn.o->kind == K_NATIVE
                         ? static_cast<Native*>(fn.o)->fn(*I->S, ca, static_cast<Native*>(fn.o)->data)
                         : static_cast<Host*>(fn.o)->cls->call(*I->S, fn, ca);
            I->native_depth--;
            CHECK(native_result(r, R_NORMAL, Value()));
            break;
          }
          // Bound-native fast path: the same Native behind a K_BOUND on the same self (e.g. str.upper),
          // with the receiver prepended onto a small stack buffer.
          if (q.aux == Q_BOUND_NATIVE && q.cache_ok && is_kind(fn, K_BOUND) &&
              static_cast<Bound*>(fn.o)->fn.o == q.cached.o && static_cast<Bound*>(fn.o)->self.t == T_OBJ &&
              static_cast<Bound*>(fn.o)->self.o == q.cache_key && n <= 8) {
            Value buf[9];
            buf[0] = static_cast<Bound*>(fn.o)->self;
            for (int k = 0; k < n; k++) buf[1 + k] = f->r[static_cast<std::size_t>(base + 1 + k)];
            Native* nat = static_cast<Native*>(q.cached.o);
            CallArgs ca;
            ca.pos = buf;
            ca.npos = n + 1;
            ca.kwnames = nullptr;
            ca.kwvals = nullptr;
            ca.nkw = 0;
            I->native_depth++;
            NRes r = nat->fn(*I->S, ca, nat->data);
            I->native_depth--;
            CHECK(native_result(r, R_NORMAL, Value()));
            break;
          }
          // Fast path: the same Func, exact arity, no defaults or *args/**kwargs/keyword-only. A Func's binding
          // shape is fixed at MAKE_FUNCTION, so a cache taken once stays sound; the generic call below re-checks
          // everything the first time.
          // Bound-method fast path: the same unbound Func behind a K_BOUND, with the receiver prepended.
          if (q.aux == Q_CALL_BOUND && q.cache_ok && is_kind(fn, K_BOUND) && is_kind(static_cast<Bound*>(fn.o)->fn, K_FUNC) &&
              static_cast<Bound*>(fn.o)->fn.o == q.cached.o) {
            Func* fu = static_cast<Func*>(q.cached.o);
            if (call_eligible(fu, n + 1)) {
              Bound* bd = static_cast<Bound*>(fn.o);
              Frame* nf = new_frame(fu->code, fu, fu->globals);
              nf->r[0] = bd->self;
              for (int k = 0; k < n; k++) nf->r[static_cast<std::size_t>(1 + k)] = f->r[static_cast<std::size_t>(base + 1 + k)];
              for (std::size_t k = 0; k < fu->code->cell2arg.size(); k++)
                if (fu->code->cell2arg[k] >= 0) {
                  nf->cells[k]->v = nf->r[static_cast<std::size_t>(fu->code->cell2arg[k])];
                  nf->r[static_cast<std::size_t>(fu->code->cell2arg[k])] = Value::null();
                }
              CHECK(enter(nf, R_NORMAL, Value()));
              break;
            }
          }
          if (q.aux == Q_CALL && q.cache_ok && q.cached.t == T_OBJ && q.cached.o->kind == K_FUNC && q.cached.o == fn.o) {
            Func* fu = static_cast<Func*>(fn.o);
            Frame* nf = new_frame(fu->code, fu, fu->globals);
            for (int k = 0; k < n; k++) nf->r[static_cast<std::size_t>(k)] = f->r[static_cast<std::size_t>(base + 1 + k)];
            for (std::size_t k = 0; k < fu->code->cell2arg.size(); k++)
              if (fu->code->cell2arg[k] >= 0) {
                nf->cells[k]->v = nf->r[static_cast<std::size_t>(fu->code->cell2arg[k])];
                nf->r[static_cast<std::size_t>(fu->code->cell2arg[k])] = Value::null();
              }
            CHECK(enter(nf, R_NORMAL, Value()));
            break;
          }
          St cs = call(fn, f->r.data() + base + 1, n, nullptr, nullptr, 0, R_NORMAL);
          if (cs == ST_OK) {
            int kind = -1;
            if (is_kind(fn, K_FUNC) && call_eligible(static_cast<Func*>(fn.o), n)) kind = 0;
            else if (is_kind(fn, K_BOUND) && is_kind(static_cast<Bound*>(fn.o)->fn, K_FUNC) &&
                     call_eligible(static_cast<Func*>(static_cast<Bound*>(fn.o)->fn.o), n + 1)) kind = 1;
            else if (is_kind(fn, K_NATIVE) || is_kind(fn, K_HOST)) kind = 2;
            else if (is_kind(fn, K_BOUND) && is_kind(static_cast<Bound*>(fn.o)->fn, K_NATIVE) &&
                     static_cast<Bound*>(fn.o)->self.t == T_OBJ) kind = 3;
            bool was_profile = q.aux == Q_NONE || q.aux == Q_PROFILE;
            if (call_profile(q, kind, q.aux == Q_CALL || q.aux == Q_CALL_BOUND || q.aux == Q_NATIVE || q.aux == Q_BOUND_NATIVE, code->tier >= 1)) {
              if (was_profile) I->S->stats.quickened++;
              if (kind == 0) { q.aux = Q_CALL; q.cached = fn; }
              else if (kind == 1) { q.aux = Q_CALL_BOUND; q.cached = static_cast<Bound*>(fn.o)->fn; }
              else if (kind == 2) { q.aux = Q_NATIVE; q.cached = fn; }
              else if (kind == 3) {
                q.aux = Q_BOUND_NATIVE;
                q.cached = static_cast<Bound*>(fn.o)->fn;
                q.cache_key = static_cast<Bound*>(fn.o)->self.o;
              }
              q.cache_ok = true;
            }
          }
          CHECK(cs);
          break;
        }
        case CALL_KW: {
          Value names = pop();
          auto& nv = static_cast<Tuple*>(names.o)->v;
          int nkw = static_cast<int>(nv.size());
          int n = in.arg;
          int npos = n - nkw;
          int base = f->sp - n - 1;
          Value fn = f->r[base];
          f->sp = base;
          Instr& q = code->code[f->pc - 1];
          // Fast path: the same Func and the same (LOAD_CONST, interned) names tuple. The keyword names are
          // resolved to slots by Str* pointer; any mismatch, duplicate or positional collision falls through
          // to the generic call, which raises the proper error.
          if (q.aux == Q_CALL_KW && q.cache_ok && is_kind(fn, K_FUNC) && fn.o == q.cached.o && names.o == q.cache_key) {
            Func* fu = static_cast<Func*>(fn.o);
            if (call_eligible(fu, n)) {
              std::vector<int> slots;
              slots.reserve(static_cast<std::size_t>(nkw));
              bool ok = true;
              for (int k = 0; k < nkw; k++) {
                Str* nm = as_str(nv[static_cast<std::size_t>(k)]);
                int slot = -1;
                for (int j = npos; j < fu->code->argcount; j++)
                  if (fu->code->varnames[static_cast<std::size_t>(j)] == nm) { slot = j; break; }
                if (slot < 0) { ok = false; break; }
                for (int s : slots) if (s == slot) { ok = false; break; }
                if (!ok) break;
                slots.push_back(slot);
              }
              if (ok) {
                Frame* nf = new_frame(fu->code, fu, fu->globals);
                for (int k = 0; k < npos; k++) nf->r[static_cast<std::size_t>(k)] = f->r[static_cast<std::size_t>(base + 1 + k)];
                for (int k = 0; k < nkw; k++)
                  nf->r[static_cast<std::size_t>(slots[static_cast<std::size_t>(k)])] = f->r[static_cast<std::size_t>(base + 1 + npos + k)];
                for (std::size_t k = 0; k < fu->code->cell2arg.size(); k++)
                  if (fu->code->cell2arg[k] >= 0) {
                    nf->cells[k]->v = nf->r[static_cast<std::size_t>(fu->code->cell2arg[k])];
                    nf->r[static_cast<std::size_t>(fu->code->cell2arg[k])] = Value::null();
                  }
                CHECK(enter(nf, R_NORMAL, Value()));
                break;
              }
            }
          }
          St cs = call(fn, f->r.data() + base + 1, npos, nv.data(), f->r.data() + base + 1 + npos, nkw, R_NORMAL);
          if (cs == ST_OK) {
            int kind = (is_kind(fn, K_FUNC) && call_eligible(static_cast<Func*>(fn.o), n)) ? 0 : -1;
            bool was_profile = q.aux == Q_NONE || q.aux == Q_PROFILE;
            if (call_profile(q, kind, q.aux == Q_CALL_KW, code->tier >= 1)) {
              if (was_profile) I->S->stats.quickened++;
              q.aux = Q_CALL_KW;
              q.cache_ok = true;
              q.cached = fn;
              q.cache_key = names.o;
            }
          }
          CHECK(cs);
          break;
        }
        case CALL_EX: {
          Value kw = (in.arg & 1) ? pop() : Value::null();
          Value args = pop();
          Value fn = pop();
          std::vector<Value> pos = static_cast<Tuple*>(args.o)->v;
          int npos = static_cast<int>(pos.size());
          int nkw = 0;
          if (!kw.is_null()) for (DEntry& e : static_cast<Dict*>(kw.o)->e) if (!e.k.is_null()) nkw++;
          Instr& q = code->code[f->pc - 1];
          // Fast path: the same eligible Func, with keyword keys (from the freshly built ** dict) validated
          // against the remaining parameter slots. The args tuple and kwargs dict are rebuilt on every
          // execution, so the cache is keyed on the Func alone; any mismatch falls through to the generic call.
          if (q.aux == Q_CALL_EX && q.cache_ok && is_kind(fn, K_FUNC) && fn.o == q.cached.o &&
              call_eligible(static_cast<Func*>(fn.o), npos + nkw)) {
            Func* fu = static_cast<Func*>(fn.o);
            std::vector<int> slots;
            slots.reserve(static_cast<std::size_t>(nkw));
            bool ok = true;
            if (!kw.is_null()) {
              for (DEntry& e : static_cast<Dict*>(kw.o)->e) {
                if (e.k.is_null()) continue;
                if (!is_kind(e.k, K_STR)) { ok = false; break; }
                Str* nm = as_str(e.k);
                int slot = -1;
                for (int j = npos; j < fu->code->argcount; j++)
                  if (fu->code->varnames[static_cast<std::size_t>(j)] == nm ||
                      fu->code->varnames[static_cast<std::size_t>(j)]->s == nm->s) { slot = j; break; }
                if (slot < 0) { ok = false; break; }
                for (int s : slots) if (s == slot) { ok = false; break; }
                if (!ok) break;
                slots.push_back(slot);
              }
            }
            if (ok) {
              Frame* nf = new_frame(fu->code, fu, fu->globals);
              for (int k = 0; k < npos; k++) nf->r[static_cast<std::size_t>(k)] = pos[static_cast<std::size_t>(k)];
              int ki = 0;
              if (!kw.is_null())
                for (DEntry& e : static_cast<Dict*>(kw.o)->e)
                  if (!e.k.is_null()) nf->r[static_cast<std::size_t>(slots[static_cast<std::size_t>(ki++)])] = e.v;
              for (std::size_t k = 0; k < fu->code->cell2arg.size(); k++)
                if (fu->code->cell2arg[k] >= 0) {
                  nf->cells[k]->v = nf->r[static_cast<std::size_t>(fu->code->cell2arg[k])];
                  nf->r[static_cast<std::size_t>(fu->code->cell2arg[k])] = Value::null();
                }
              CHECK(enter(nf, R_NORMAL, Value()));
              break;
            }
          }
          std::vector<Value> kn, kv;
          if (!kw.is_null()) {
            for (DEntry& e : static_cast<Dict*>(kw.o)->e)
              if (!e.k.is_null()) {
                kn.push_back(e.k);
                kv.push_back(e.v);
              }
          }
          St cs = call(fn, pos.data(), npos, kn.data(), kv.data(), static_cast<int>(kn.size()), R_NORMAL);
          if (cs == ST_OK) {
            int kind = (is_kind(fn, K_FUNC) && call_eligible(static_cast<Func*>(fn.o), npos + static_cast<int>(kn.size())))
                           ? 0 : -1;
            bool was_profile = q.aux == Q_NONE || q.aux == Q_PROFILE;
            if (call_profile(q, kind, q.aux == Q_CALL_EX, code->tier >= 1)) {
              if (was_profile) I->S->stats.quickened++;
              q.aux = Q_CALL_EX;
              q.cache_ok = true;
              q.cached = fn;
            }
          }
          CHECK(cs);
          break;
        }
        case MAKE_FUNCTION: {
          Value qn = pop();
          Code* c = static_cast<Code*>(pop().o);
          Func* fu = I->alloc<Func>(K_FUNC);
          fu->code = c;
          fu->globals = f->globals;
          fu->kwdefaults = nullptr;
          fu->name = c->name;
          fu->qualname = as_str(qn);
          fu->attrs = nullptr;
          if (in.arg & 4) {
            Value cl = pop();
            for (Value& v : static_cast<Tuple*>(cl.o)->v) fu->closure.push_back(static_cast<Cell*>(v.o));
          }
          if (in.arg & 2) fu->kwdefaults = static_cast<Dict*>(pop().o);
          if (in.arg & 1) fu->defaults = static_cast<Tuple*>(pop().o)->v;
          push(vobj(fu));
          break;
        }
        case MAKE_CLASS: {
          Value ns = pop(), bases = pop(), name = pop();
          auto& bv = static_cast<Tuple*>(bases.o)->v;
          if (bv.size() > 1) {
            I->raise(I->e_type, "multiple inheritance is not supported yet");
            ERR;
          }
          Type* base = I->t_object;
          if (bv.size() == 1) {
            if (!is_kind(bv[0], K_TYPE)) {
              I->raise(I->e_type, "bases must be types");
              ERR;
            }
            base = static_cast<Type*>(bv[0].o);
          }
          Type* ty = I->new_type(as_str(name)->s, base, false);
          Dict* d = static_cast<Dict*>(ns.o);
          Value cell = I->dict_get_str(d, I->intern("__classcell__"));
          for (DEntry& e : d->e)
            if (!e.k.is_null() && !(is_kind(e.k, K_STR) && as_str(e.k)->s == "__classcell__")) I->dict_set(ty->dict, e.k, e.v);
          if (is_kind(cell, K_CELL)) static_cast<Cell*>(cell.o)->v = vobj(ty);
          push(vobj(ty));
          break;
        }
        case LOAD_LOCALS:
          push(vobj(f->locals));
          break;
        case RETURN_VALUE: {
          Value v = pop();
          Frame* dead = f;
          drop_frame(dead);
          if (dead->gen) {
            dead->gen->st = G_DONE;
            dead->gen->frame = nullptr;
          }
          Frame* caller = dead->back;
          RetKind rk = dead->ret;
          Value aux = dead->ret_aux;
          dead->back = nullptr;
          if (!caller) {
            t->result = v;
            t->top = nullptr;
            return ST_OK;
          }
          f = caller;
          CHECK(deliver(rk, aux, v));
          break;
        }
        case YIELD_VALUE: {
          Value v = pop();
          Gen* g = f->gen;
          Frame* gf = f;
          g->st = G_SUSPENDED;
          if (!g->listed && has_handler(gf, gf->pc - 1)) {
            g->listed = true;
            I->fin_gens.push_back(g);
            // its caller may already have dropped it (next(gen()) pops the argument before the generator runs)
            if (gf->back) want_drop(gf->back->depth);
          }
          Frame* caller = gf->back;
          RetKind rk = gf->ret;
          Value aux = gf->ret_aux;
          gf->back = nullptr;
          f = caller;
          if (rk == R_CLOSE || rk == R_FINALIZE) {
            Value e = I->new_exc(I->e_runtime, "generator ignored GeneratorExit");
            if (rk == R_FINALIZE) {
              report_ignored(g, e);
              I->fin_active--;
              I->interrupt = true;
              break;
            }
            I->exc = e;
            ERR;
          }
          if (rk == R_INIT || rk == R_DISCARD) break;
          push(v);
          (void)aux;
          break;
        }
        case GET_YIELD_FROM_ITER: {
          Value v = pop();
          CHECK(get_iter(v));
          break;
        }
        case SEND: {
          Value v = pop();
          Value recv = top();
          SendMode mode = f->send_mode;
          Value se = f->send_exc;
          f->send_mode = SM_SEND;
          f->send_exc = Value::null();
          if (is_kind(recv, K_GEN)) {
            Gen* g = static_cast<Gen*>(recv.o);
            if (mode == SM_CLOSE) {
              // close the subgenerator, then GeneratorExit here (PEP 380)
              Value r;
              Value cl = I->builtin_gen_close(g, r);
              if (cl.is_null()) ERR;
              I->exc = se;
              ERR;
            }
            CHECK(resume(g, mode == SM_SEND ? v : se, mode, R_SEND));
            break;
          }
          if (mode != SM_SEND) {
            I->exc = se;
            ERR;
          }
          if (is_kind(recv, K_ITER)) {
            if (!v.is_none()) {
              I->raise_fmt(I->e_attr, "'%s' object has no attribute 'send'", I->tname(recv));
              ERR;
            }
            Value out;
            bool done;
            if (!I->iter_native(recv, out, done)) ERR;
            if (done) {
              pop();
              push(Value());
              f->pc = in.arg;
            } else {
              push(out);
            }
            break;
          }
          I->raise_fmt(I->e_type, "yield from over '%s' is not supported yet", I->tname(recv));
          ERR;
        }
        case RAISE_VARARGS: {
          if (in.arg == 0) {
            Value h = current_handled();
            if (h.is_null()) {
              I->raise(I->e_runtime, "No active exception to reraise");
              ERR;
            }
            I->exc = h;
            add_tb = true;
            goto error;
          }
          Value cause = in.arg == 2 ? pop() : Value::null();
          Value e = pop();
          if (I->raise_value(e).k != NRes::Err || I->exc.is_null()) ERR;
          if (!(is_kind(e, K_INST) || is_kind(e, K_TYPE))) ERR;
          e = I->exc;
          if (!is_kind(e, K_INST) || !static_cast<Inst*>(e.o)->type->is_exc) ERR;
          if (in.arg == 2) {
            Inst* x = static_cast<Inst*>(e.o);
            if (cause.is_none()) {
              x->cause = Value();
            } else {
              if (is_kind(cause, K_TYPE)) cause = vobj(I->new_inst(static_cast<Type*>(cause.o)));
              if (!is_kind(cause, K_INST) || !static_cast<Inst*>(cause.o)->type->is_exc) {
                I->raise(I->e_type, "exception causes must derive from BaseException");
                ERR;
              }
              x->cause = cause;
            }
            x->suppress_context = true;
          }
          set_context(e);
          ERR;
        }
        case RERAISE:
          I->exc = pop();
          add_tb = false;
          goto error_notb;
        case PUSH_EXC_INFO: {
          Value e = pop();
          push(f->handled.is_null() ? Value() : f->handled);
          push(e);
          f->handled = e;
          break;
        }
        case POP_EXCEPT: {
          Value prev = pop();
          Value done = f->handled;
          f->handled = prev.is_none() ? Value::null() : prev;
          drop(done);
          break;
        }
        case CHECK_EXC_MATCH: {
          Value ty = pop();
          Value e = top();
          Inst* x = static_cast<Inst*>(e.o);
          bool m = false;
          auto one = [&](Value tv) -> bool {
            if (!is_kind(tv, K_TYPE) || !static_cast<Type*>(tv.o)->is_exc) {
              I->raise(I->e_type, "catching classes that do not inherit from BaseException is not allowed");
              return false;
            }
            if (I->is_subtype(x->type, static_cast<Type*>(tv.o))) m = true;
            return true;
          };
          if (is_kind(ty, K_TUPLE)) {
            for (Value& tv : static_cast<Tuple*>(ty.o)->v)
              if (!one(tv)) ERR;
          } else if (!one(ty)) {
            ERR;
          }
          if (x->type == I->e_abort) m = false;  // an abandon unwinds past every except clause
          push(Value::boolean(m));
          break;
        }
        case TYPE_OF:
          top() = vobj(I->type_of(top()));
          break;
        case EXIT_SUPPRESS: {
          Value r = pop();
          bool ok;
          bool tr = I->truthy(r, ok);
          if (!ok) ERR;
          Value e = top();
          if (is_kind(e, K_INST) && static_cast<Inst*>(e.o)->type == I->e_abort) tr = false;
          push(Value::boolean(tr));
          break;
        }
        case IMPORT_NAME: {
          Str* nm = code->names[in.arg];
          Value m = I->dict_get_str(I->modules, nm);
          if (m.is_null()) {
            I->raise_fmt(I->exc_type_named("ModuleNotFoundError"), "No module named '%s'", nm->s.c_str());
            ERR;
          }
          push(m);
          break;
        }
        case IMPORT_STAR: {
          Value m = pop();
          Dict* src = nullptr;
          if (is_kind(m, K_INST)) src = static_cast<Inst*>(m.o)->dict;
          if (is_kind(m, K_DICT)) src = static_cast<Dict*>(m.o);
          if (!src) {
            I->raise(I->e_import, "import * from this module is not supported");
            ERR;
          }
          Dict* d = f->locals ? f->locals : f->globals;
          for (DEntry& e : src->e)
            if (!e.k.is_null() && is_kind(e.k, K_STR) && as_str(e.k)->s[0] != '_') I->dict_set(d, e.k, e.v);
          break;
        }
        default:
          I->raise_fmt(I->e_runtime, "bad opcode %d", in.op);
          ERR;
      }
      continue;
    }
  suspend:
    t->top = f;
    return ST_SUSPEND;
  error:
    add_tb = true;
  error_notb:
    if (unwind(add_tb) == ST_ERR) {
      return ST_ERR;
    }
    add_tb = true;
  }
}

}  // namespace

// ---- tasks ---------------------------------------------------------------------------------------------------------------------
Task* StateImpl::new_task(Frame* bottom, bool nested) {
  Task* t = alloc<Task>(K_TASK);
  t->top = bottom;
  t->st = TS_READY;
  t->nested = nested;
  t->aborting = false;
  t->listed = true;
  t->result = Value();
  t->susp_ret = R_NORMAL;
  t->susp_aux = Value();
  tasks.push_back(t);
  return t;
}

static void unlist(StateImpl* I, Task* t) {
  for (std::size_t k = 0; k < I->tasks.size(); k++)
    if (I->tasks[k] == t) {
      I->tasks.erase(I->tasks.begin() + k);
      break;
    }
  t->listed = false;
}

Result StateImpl::finish(Task* t) {
  Result r;
  if (t->st == TS_SUSPENDED) {
    r.status = Result::Suspended;
    r.task = t;
    return r;
  }
  unlist(this, t);
  if (t->st == TS_DONE) {
    r.status = Result::Done;
    r.value = t->result;
    return r;
  }
  r.status = Result::Error;
  Value e = exc;
  if (is_kind(e, K_INST)) {
    Inst* x = static_cast<Inst*>(e.o);
    r.exc_type = x->type->name->s;
    std::string s;
    Value save = exc;
    exc = Value::null();
    if (!str(e, s)) {
      s = "<exception str() failed>";
      exc = Value::null();
    }
    exc = save;
    r.message = s;
    for (auto it = x->tb.rbegin(); it != x->tb.rend(); ++it) {
      char b[512];
      snprintf(b, sizeof b, "File \"%s\", line %d, in %s", it->code->filename->s.c_str(), it->line, it->code->name->s.c_str());
      r.traceback.push_back(b);
    }
  }
  return r;
}

Result StateImpl::run_task(Task* t) {
  VM vm{this, t, t->top};
  t->st = TS_RUNNING;
  St s = vm.run();
  if (s == ST_OK) {
    t->st = TS_DONE;
  } else if (s == ST_SUSPEND) {
    t->st = TS_SUSPENDED;
  } else {
    t->st = TS_READY;  // error
    t->top = nullptr;
  }
  return finish(t);
}

// Resumes a suspended task: deliver the value of the suspended call, then run.
Result StateImpl::resume_task(Task* t, Value v, bool is_exc) {
  VM vm{this, t, t->top};
  t->st = TS_RUNNING;
  St s;
  if (is_exc) {
    exc = v;
    if (is_kind(v, K_INST)) vm.set_context(v);
    s = vm.unwind(true);
    if (s == ST_OK) s = vm.run();
  } else {
    s = vm.deliver(t->susp_ret, t->susp_aux, v);
    if (s == ST_ERR) {
      s = vm.unwind(true);
      if (s == ST_OK) s = vm.run();
    } else {
      s = vm.run();
    }
  }
  if (s == ST_OK)
    t->st = TS_DONE;
  else if (s == ST_SUSPEND)
    t->st = TS_SUSPENDED;
  else {
    t->st = TS_READY;
    t->top = nullptr;
  }
  return finish(t);
}

// gen.close() from C (the SEND of a closed yield from): closes G in a nested run. Returns null on error.
Value StateImpl::builtin_gen_close(Gen* g, Value& out) {
  if (g->st == G_DONE || g->st == G_CREATED) {
    g->st = G_DONE;
    g->frame = nullptr;
    out = Value();
    return Value();
  }
  Value closer = prelude_fn("_close");
  if (!call_nested(closer, {vobj(g)}, out)) return Value::null();
  return Value();
}

// A trampoline frame: CALL_EX of [fn, args, kwargs]; the bottom of a call task.
Frame* StateImpl::call_frame(Value fn, const std::vector<Value>& args) {
  Frame* nf = alloc<Frame>(K_FRAME);
  nf->code = tramp_call;
  nf->func = nullptr;
  nf->globals = globals;
  nf->locals = nullptr;
  nf->r.assign(tramp_call->stacksize + 1, Value::null());
  nf->sp = 0;
  nf->r[nf->sp++] = fn;
  Tuple* a = new_tuple();
  a->v = args;
  nf->r[nf->sp++] = vobj(a);
  nf->r[nf->sp++] = vobj(new_dict());
  nf->pc = 0;
  nf->back = nullptr;
  nf->gen = nullptr;
  nf->ret = R_NORMAL;
  nf->send_mode = SM_SEND;
  nf->ret_aux = Value();
  nf->handled = Value::null();
  nf->send_exc = Value::null();
  nf->depth = 0;
  return nf;
}

bool StateImpl::call_nested(Value fn, const std::vector<Value>& args, Value& out) {
  nest++;
  Task* t = new_task(call_frame(fn, args), true);
  Result r = run_task(t);
  nest--;
  if (r.status == Result::Done) {
    out = r.value;
    return true;
  }
  return false;  // exc holds the exception
}

bool StateImpl::call_method_nested(Value self, Str* name, const std::vector<Value>& args, Value& out, bool& found) {
  Value m = lookup_type(type_of(self), name);
  found = !m.is_null();
  if (!found) return true;
  std::vector<Value> a;
  a.push_back(self);
  a.insert(a.end(), args.begin(), args.end());
  return call_nested(m, a, out);
}

Frame* StateImpl::code_frame(Code* c) { return VM::make_frame(this, c, nullptr, globals); }

Frame* StateImpl::call_frame(Func* fn, const std::vector<Value>& args) {
  Frame* nf = VM::make_frame(this, fn->code, fn, globals);
  VM vm{this, nullptr, nf};
  vm.bind_args(nf, fn, args.data(), static_cast<int>(args.size()), nullptr, nullptr, 0);
  return nf;
}

// ---- the Lowered codegen API (generated C++ for hot code objects) ----
void Lowered::push(Frame* f, Value v) { f->r[f->sp++] = v; }
Value Lowered::pop(Frame* f) { return f->r[--f->sp]; }
bool Lowered::binop(StateImpl* I, Frame* f, int op, Value a, Value b, bool inplace) {
  VM vm{I, nullptr, f};
  return vm.binary(op, a, b, inplace) == ST_OK;
}
bool Lowered::compare(StateImpl* I, Frame* f, int op, Value a, Value b) {
  VM vm{I, nullptr, f};
  return vm.compare(op, a, b) == ST_OK;
}
bool Lowered::unary(StateImpl* I, Frame* f, int op, Value a) {
  switch (op) {
    case UNARY_NEG:
      if (a.t == T_INT || a.t == T_BOOL) {
        push(f, a.i == INT64_MIN ? make_big(I, false, std::vector<std::uint32_t>{0, 0x80000000u}) : Value::integer(-a.i));
        return true;
      }
      if (is_big(a)) {
        Big* bg = static_cast<Big*>(a.o);
        push(f, make_big(I, !bg->neg, bg->limbs));
        return true;
      }
      if (a.t == T_FLOAT) { push(f, Value::number(-a.d)); return true; }
      break;
    case UNARY_POS:
      if (a.t == T_INT || a.t == T_BOOL) { push(f, Value::integer(a.i)); return true; }
      if (a.t == T_FLOAT) { push(f, a); return true; }
      break;
    case UNARY_NOT: {
      bool ok, tr = I->truthy(a, ok);
      if (!ok) return false;
      push(f, Value::boolean(!tr));
      return true;
    }
    case UNARY_INVERT:
      if (a.t == T_INT || a.t == T_BOOL) { push(f, Value::integer(~a.i)); return true; }
      break;
  }
  if (is_kind(a, K_INST) && op != UNARY_INVERT) {  // __neg__/__pos__ through the VM's dunder dispatch
    VM vm{I, nullptr, f};
    bool found = false;
    if (vm.call_dunder(a, op == UNARY_NEG ? I->s_neg : I->s_pos, {}, found) == ST_OK && found) return true;
  }
  I->raise_fmt(I->e_type, "bad operand type for unary %s: '%s'", op == UNARY_NEG ? "-" : op == UNARY_POS ? "+" : "~", I->tname(a));
  return false;
}
bool Lowered::truthy(StateImpl* I, Value v, bool& out) {
  bool ok;
  out = I->truthy(v, ok);
  return ok;
}
bool Lowered::get_iter(StateImpl* I, Frame* f, Value v) {
  VM vm{I, nullptr, f};
  return vm.get_iter(v) == ST_OK;
}
bool Lowered::range_iter(StateImpl* I, Frame* f, int n) {
  std::int64_t args[3] = {0, 0, 1};
  for (int k = n - 1; k >= 0; k--) {
    Value v = pop(f);
    if (!v.is_int()) {
      I->raise_fmt(I->e_type, "'%s' object cannot be interpreted as an integer", I->tname(v));
      return false;
    }
    args[k] = v.i;
  }
  std::int64_t start = n == 1 ? 0 : args[0], stop = n == 1 ? args[0] : args[1], step = n == 3 ? args[2] : 1;
  if (step == 0) {
    I->raise(I->e_value, "range() arg 3 must not be zero");
    return false;
  }
  Range* r = I->alloc<Range>(K_RANGE);
  r->start = start;
  r->stop = stop;
  r->step = step;
  Iter* it = I->alloc<Iter>(K_ITER);
  it->ik = I_RANGE;
  it->src = vobj(r);
  it->i = start;
  it->aux = r->len();
  it->snap = 0;
  push(f, vobj(it));
  return true;
}
bool Lowered::for_iter(StateImpl* I, Frame* f, Value& out) {
  Value it = f->r[f->sp - 1];
  if (is_kind(it, K_ITER)) {
    Iter* itr = static_cast<Iter*>(it.o);
    if (itr->ik == I_RANGE && is_kind(itr->src, K_RANGE)) {
      if (itr->aux <= 0) { f->sp--; return false; }
      out = Value::integer(itr->i);
      itr->i += static_cast<Range*>(itr->src.o)->step;
      itr->aux--;
      return true;
    }
    if (itr->ik == I_SEQ && (is_kind(itr->src, K_LIST) || is_kind(itr->src, K_TUPLE))) {
      auto& xs = is_kind(itr->src, K_LIST) ? static_cast<List*>(itr->src.o)->v : static_cast<Tuple*>(itr->src.o)->v;
      if (itr->i >= static_cast<std::int64_t>(xs.size())) { f->sp--; return false; }
      out = xs[static_cast<std::size_t>(itr->i++)];
      return true;
    }
  }
  Value nxt;
  bool done;
  if (!I->iter_native(it, nxt, done)) return false;
  if (done) { f->sp--; return false; }
  out = nxt;
  return true;
}
bool Lowered::build_list(StateImpl* I, Frame* f, int n) {
  List* l = I->new_list();
  l->v.assign(f->r.begin() + f->sp - n, f->r.begin() + f->sp);
  f->sp -= n;
  push(f, vobj(l));
  return true;
}
bool Lowered::build_tuple(StateImpl* I, Frame* f, int n) {
  Tuple* t = I->new_tuple();
  t->v.assign(f->r.begin() + f->sp - n, f->r.begin() + f->sp);
  f->sp -= n;
  push(f, vobj(t));
  return true;
}
St Lowered::finish(StateImpl* I, Frame* f, Value v) {
  Frame* caller = f->back;
  RetKind rk = f->ret;
  Value aux = f->ret_aux;
  f->back = nullptr;
  if (!caller) {
    I->lowered_result = v;
    return ST_OK;
  }
  VM vm{I, nullptr, caller};
  vm.drop_frame(f);
  return vm.deliver(rk, aux, v);
}

void StateImpl::run_finalizers() {
  if (close_queue.empty() || nest > 0) return;
  Frame* fr = VM::make_frame(this, tramp_fin, nullptr, globals);
  Task* t = new_task(fr, true);
  interrupt = true;
  Result r = run_task(t);
  if (r.status == Result::Error) exc = Value::null();
}

// Runs C as a task (exec / eval); nested when a native is running (no suspension, no collection).
Result StateImpl::run_code(Code* c) {
  bool nested = native_depth > 0 || nest > 0;
  if (nested) nest++;
  Task* t = new_task(code_frame(c), nested);
  Result r = run_task(t);
  if (nested) nest--;
  if (r.status == Result::Error) exc = Value::null();
  return r;
}

static Result syntax_error(const std::string& msg, int line, std::string_view filename) {
  Result r;
  r.status = Result::Error;
  r.exc_type = "SyntaxError";
  r.message = msg;
  char b[512];
  snprintf(b, sizeof b, "File \"%.*s\", line %d", static_cast<int>(filename.size()), filename.data(), line);
  r.traceback.push_back(b);
  return r;
}

Result State::exec(std::string_view src, std::string_view filename) {
  std::string err;
  int line = 0;
  Code* c = I->compile(src, filename, M_EXEC, err, line);
  if (!c) return syntax_error(err, line, filename);
  return I->run_code(c);
}

Result State::eval(std::string_view src, std::string_view filename) {
  std::string err;
  int line = 0;
  Code* c = I->compile(src, filename, M_EVAL, err, line);
  if (!c) return syntax_error(err, line, filename);
  return I->run_code(c);
}

std::vector<std::uint64_t> State::instruction_counts(Value fn) {
  if (!is_kind(fn, K_FUNC)) return {};
  Code* c = static_cast<Func*>(fn.o)->code;
  if (c->counts.size() < c->code.size()) c->counts.assign(c->code.size(), 0);
  return c->counts;
}

Result State::call(Value fn, const std::vector<Value>& args) {
  bool nested = I->native_depth > 0 || I->nest > 0;
  if (nested) I->nest++;
  Task* t = I->new_task(I->call_frame(fn, args), nested);
  Result r = I->run_task(t);
  if (nested) I->nest--;
  if (r.status == Result::Error) I->exc = Value::null();
  return r;
}

// A token is a listed task: a finished one may have been freed already, so it is looked up, not dereferenced.
static bool suspended_task(StateImpl* I, Task* t) {
  for (Task* x : I->tasks)
    if (x == t) return t->st == TS_SUSPENDED;
  return false;
}

static Result not_suspended() {
  Result r;
  r.status = Result::Error;
  r.exc_type = "RuntimeError";
  r.message = "the task is not suspended";
  return r;
}

Result State::resume(Task* t, Value v) {
  if (!suspended_task(I, t)) return not_suspended();
  Result r = I->resume_task(t, v, false);
  if (r.status == Result::Error) I->exc = Value::null();
  return r;
}

Result State::throw_into(Task* t, std::string_view type, std::string_view message) {
  if (!suspended_task(I, t)) return not_suspended();
  Type* ty = I->exc_type_named(type);
  if (!ty) ty = I->e_runtime;
  Value e = I->new_exc(ty, message);
  Result r = I->resume_task(t, e, true);
  if (r.status == Result::Error) I->exc = Value::null();
  return r;
}

void State::abandon(Task* t) {
  if (!suspended_task(I, t)) return;
  t->aborting = true;
  Value e = I->new_exc(I->e_abort, "task abandoned");
  Result r = I->resume_task(t, e, true);
  if (r.status == Result::Error) I->exc = Value::null();
  if (r.status == Result::Suspended) {
    // cannot happen: suspension is refused while aborting; drop it anyway
    unlist(I, t);
  }
  collect();
}

void State::collect() {
  if (I->nest > 0) return;
  I->collect(true);
  I->run_finalizers();
}

}  // namespace py
}  // namespace nfcast
