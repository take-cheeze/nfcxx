// nfcast-js: BigInt. A value is a sign and a magnitude in 32-bit limbs, least significant first, without leading zero
// limbs (zero has none and is never negative). The operators come here from the evaluator's slow paths.
#include <algorithm>
#include <cmath>

#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

namespace {

typedef std::vector<std::uint32_t> Mag;
struct Big {
  bool neg = false;
  Mag d;
};

const std::size_t kMaxLimbs = 1u << 16;  // about two million bits: past it an operation is a RangeError

void trim(Mag& a) {
  while (!a.empty() && a.back() == 0) a.pop_back();
}
void norm(Big& x) {
  trim(x.d);
  if (x.d.empty()) x.neg = false;
}
int cmp_mag(const Mag& a, const Mag& b) {
  if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
  for (std::size_t i = a.size(); i-- > 0;)
    if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
  return 0;
}
Mag add_mag(const Mag& a, const Mag& b) {
  Mag r;
  std::uint64_t carry = 0;
  for (std::size_t i = 0; i < std::max(a.size(), b.size()) || carry; i++) {
    std::uint64_t s = carry + (i < a.size() ? a[i] : 0) + (i < b.size() ? b[i] : 0);
    r.push_back(static_cast<std::uint32_t>(s));
    carry = s >> 32;
  }
  return r;
}
// a - b, where a >= b.
Mag sub_mag(const Mag& a, const Mag& b) {
  Mag r;
  std::int64_t borrow = 0;
  for (std::size_t i = 0; i < a.size(); i++) {
    std::int64_t s = static_cast<std::int64_t>(a[i]) - (i < b.size() ? b[i] : 0) - borrow;
    borrow = s < 0;
    r.push_back(static_cast<std::uint32_t>(s + (borrow ? (std::int64_t(1) << 32) : 0)));
  }
  trim(r);
  return r;
}
Mag mul_mag(const Mag& a, const Mag& b) {
  if (a.empty() || b.empty()) return Mag();
  Mag r(a.size() + b.size(), 0);
  for (std::size_t i = 0; i < a.size(); i++) {
    std::uint64_t carry = 0;
    for (std::size_t j = 0; j < b.size() || carry; j++) {
      std::uint64_t s = r[i + j] + carry + (j < b.size() ? static_cast<std::uint64_t>(a[i]) * b[j] : 0);
      r[i + j] = static_cast<std::uint32_t>(s);
      carry = s >> 32;
    }
  }
  trim(r);
  return r;
}
std::size_t bit_length(const Mag& a) {
  if (a.empty()) return 0;
  std::size_t n = (a.size() - 1) * 32;
  for (std::uint32_t top = a.back(); top; top >>= 1) n++;
  return n;
}
bool bit_at(const Mag& a, std::size_t i) { return i / 32 < a.size() && ((a[i / 32] >> (i % 32)) & 1); }
Mag shl_mag(const Mag& a, std::size_t n) {
  if (a.empty()) return a;
  Mag r(n / 32, 0);
  unsigned s = n % 32;
  std::uint32_t carry = 0;
  for (std::uint32_t limb : a) {
    r.push_back(s ? (limb << s) | carry : limb);
    carry = s ? limb >> (32 - s) : 0;
  }
  if (carry) r.push_back(carry);
  return r;
}
Mag shr_mag(const Mag& a, std::size_t n) {
  Mag r;
  unsigned s = n % 32;
  for (std::size_t i = n / 32; i < a.size(); i++) {
    std::uint32_t hi = i + 1 < a.size() && s ? a[i + 1] << (32 - s) : 0;
    r.push_back(s ? (a[i] >> s) | hi : a[i]);
  }
  trim(r);
  return r;
}
// Quotient and remainder of magnitudes, one bit at a time (operands here are small).
Mag divmod_mag(const Mag& a, const Mag& b, Mag& rem) {
  Mag q(a.size(), 0);
  rem.clear();
  for (std::size_t i = bit_length(a); i-- > 0;) {
    rem = shl_mag(rem, 1);
    if (bit_at(a, i)) {
      if (rem.empty()) rem.push_back(1);
      else rem[0] |= 1;
    }
    if (cmp_mag(rem, b) >= 0) {
      rem = sub_mag(rem, b);
      q[i / 32] |= 1u << (i % 32);
    }
  }
  trim(q);
  return q;
}
std::uint32_t divmod_small(Mag& a, std::uint32_t by) {
  std::uint64_t rem = 0;
  for (std::size_t i = a.size(); i-- > 0;) {
    std::uint64_t cur = (rem << 32) | a[i];
    a[i] = static_cast<std::uint32_t>(cur / by);
    rem = cur % by;
  }
  trim(a);
  return static_cast<std::uint32_t>(rem);
}
void muladd_small(Mag& a, std::uint32_t by, std::uint32_t add) {
  std::uint64_t carry = add;
  for (std::uint32_t& limb : a) {
    std::uint64_t s = static_cast<std::uint64_t>(limb) * by + carry;
    limb = static_cast<std::uint32_t>(s);
    carry = s >> 32;
  }
  if (carry) a.push_back(static_cast<std::uint32_t>(carry));
}

Big add(const Big& a, const Big& b) {
  Big r;
  if (a.neg == b.neg) {
    r.neg = a.neg;
    r.d = add_mag(a.d, b.d);
  } else {
    int c = cmp_mag(a.d, b.d);
    if (c >= 0) r.neg = a.neg, r.d = sub_mag(a.d, b.d);
    else r.neg = b.neg, r.d = sub_mag(b.d, a.d);
  }
  norm(r);
  return r;
}
Big negate(Big a) {
  a.neg = !a.neg;
  norm(a);
  return a;
}
Big from_u64(std::uint64_t v, bool neg = false) {
  Big r;
  if (v) r.d.push_back(static_cast<std::uint32_t>(v));
  if (v >> 32) r.d.push_back(static_cast<std::uint32_t>(v >> 32));
  r.neg = neg && v;
  return r;
}
// Two's complement limbs of X, N of them (N covers the magnitude and a sign limb).
Mag twos(const Big& x, std::size_t n) {
  Mag r = x.d;
  r.resize(n, 0);
  if (x.neg) {
    std::uint64_t carry = 1;
    for (std::uint32_t& limb : r) {
      std::uint64_t s = static_cast<std::uint64_t>(~limb) + carry;
      limb = static_cast<std::uint32_t>(s);
      carry = s >> 32;
    }
  }
  return r;
}
Big from_twos(Mag r) {
  Big x;
  if (!r.empty() && (r.back() >> 31)) {
    std::uint64_t carry = 1;
    for (std::uint32_t& limb : r) {
      std::uint64_t s = static_cast<std::uint64_t>(~limb) + carry;
      limb = static_cast<std::uint32_t>(s);
      carry = s >> 32;
    }
    x.neg = true;
  }
  x.d = r;
  norm(x);
  return x;
}
Big bitwise(const Big& a, const Big& b, int op) {
  std::size_t n = std::max(a.d.size(), b.d.size()) + 1;
  Mag x = twos(a, n), y = twos(b, n);
  for (std::size_t i = 0; i < n; i++) x[i] = op == OP_BAND ? x[i] & y[i] : op == OP_BOR ? x[i] | y[i] : x[i] ^ y[i];
  return from_twos(x);
}
// x * 2^n for n >= 0, floor(x / 2^n) for n < 0.
Big shift(const Big& x, bool left, std::size_t n) {
  Big r;
  r.neg = x.neg;
  if (left) {
    r.d = shl_mag(x.d, n);
  } else if (!x.neg) {
    r.d = shr_mag(x.d, n);
  } else {
    Mag one(1, 1);
    r.d = add_mag(shr_mag(sub_mag(x.d, one), n), one);
  }
  norm(r);
  return r;
}
// X modulo 2^bits, as an unsigned (SIGNED false) or a signed two's complement number.
Big wrap(const Big& x, double bits, bool is_signed) {
  if (bits == 0) return Big();
  if (bits > kMaxLimbs * 32.0) return x;
  std::size_t n = static_cast<std::size_t>(bits), limbs = (n + 31) / 32;
  Mag t = twos(x, std::max(limbs, x.d.size() + 1));
  t.resize(limbs);
  if (n % 32) t.back() &= (1u << (n % 32)) - 1;
  Big r;
  r.d = t;
  norm(r);
  if (is_signed && bit_at(r.d, n - 1)) {
    Mag top = shl_mag(Mag(1, 1), n);
    r.d = sub_mag(top, r.d);
    r.neg = true;
    norm(r);
  }
  return r;
}
double to_double(const Big& x) {
  std::size_t bits = bit_length(x.d);
  double r;
  if (bits <= 64) {
    std::uint64_t v = 0;
    for (std::size_t i = x.d.size(); i-- > 0;) v = (v << 32) | x.d[i];
    r = static_cast<double>(v);
  } else {
    Mag top = shr_mag(x.d, bits - 64);
    std::uint64_t v = (static_cast<std::uint64_t>(top[1]) << 32) | top[0];
    bool sticky = false;
    for (std::size_t i = 0; i < bits - 64 && !sticky; i++) sticky = bit_at(x.d, i);
    if (sticky) v |= 1;
    r = bits - 64 > 2000 ? INFINITY : std::ldexp(static_cast<double>(v), static_cast<int>(bits - 64));
  }
  return x.neg ? -r : r;
}
// D is finite and integral.
Big from_double(double d) {
  Big r;
  r.neg = d < 0;
  d = std::fabs(d);
  if (d == 0) return Big();
  int e;
  double m = std::frexp(d, &e);  // d = m * 2^e, 0.5 <= m < 1
  std::uint64_t mant = static_cast<std::uint64_t>(std::ldexp(m, 53));
  Big v = from_u64(mant);
  r.d = e >= 53 ? shl_mag(v.d, static_cast<std::size_t>(e - 53)) : shr_mag(v.d, static_cast<std::size_t>(53 - e));
  norm(r);
  return r;
}
int cmp(const Big& a, const Big& b) {
  if (a.neg != b.neg) return a.neg ? -1 : 1;
  int c = cmp_mag(a.d, b.d);
  return a.neg ? -c : c;
}
// -1, 0, 1, or 2 when D is NaN.
int cmp_double(const Big& a, double d) {
  if (d != d) return 2;
  if (std::isinf(d)) return d > 0 ? -1 : 1;
  double f = std::floor(d);
  int c = cmp(a, from_double(f));
  return c == 0 && f != d ? -1 : c;
}
std::u16string to_text(const Big& x, int radix) {
  if (x.d.empty()) return u"0";
  std::string out;
  Mag m = x.d;
  while (!m.empty()) {
    std::uint32_t digit = divmod_small(m, static_cast<std::uint32_t>(radix));
    out.push_back("0123456789abcdefghijklmnopqrstuvwxyz"[digit]);
  }
  if (x.neg) out.push_back('-');
  return std::u16string(out.rbegin(), out.rend());
}
bool parse_digits(const std::u16string& s, std::size_t from, int radix, Big& out) {
  if (from >= s.size()) return false;
  out = Big();
  for (std::size_t i = from; i < s.size(); i++) {
    char16_t c = s[i];
    int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;
    if (v >= radix) return false;
    muladd_small(out.d, static_cast<std::uint32_t>(radix), static_cast<std::uint32_t>(v));
  }
  trim(out.d);
  return true;
}
bool is_space(char16_t c) {
  return c == ' ' || (c >= 9 && c <= 13) || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000 ||
         c == 0xFEFF;
}
// StringToBigInt: white space around, an optional sign before decimal digits, or a 0x / 0o / 0b form; empty is 0.
bool parse_text(const std::u16string& text, Big& out) {
  std::size_t b = 0, e = text.size();
  while (b < e && is_space(text[b])) b++;
  while (e > b && is_space(text[e - 1])) e--;
  std::u16string s = text.substr(b, e - b);
  out = Big();
  if (s.empty()) return true;
  if (s.size() > 2 && s[0] == '0') {
    int radix = s[1] == 'x' || s[1] == 'X' ? 16 : s[1] == 'o' || s[1] == 'O' ? 8 : s[1] == 'b' || s[1] == 'B' ? 2 : 0;
    if (radix) return parse_digits(s, 2, radix, out);
  }
  bool neg = s[0] == '-';
  if (!parse_digits(s, s[0] == '-' || s[0] == '+' ? 1 : 0, 10, out)) return false;
  out.neg = neg;
  norm(out);
  return true;
}

Big big(Value v) {
  BigIntObj* o = static_cast<BigIntObj*>(v.p);
  Big b;
  b.neg = o->neg;
  b.d = o->d;
  return b;
}
bool make(StateImpl& I, Big b, Value& out) {
  norm(b);
  if (b.d.size() > kMaxLimbs) return I.throw_error("RangeError", "Maximum BigInt size exceeded");
  BigIntObj* o = new BigIntObj;
  o->neg = b.neg;
  o->d.swap(b.d);
  I.link(o, G_BIGINT);
  out.t = T_BIGINT;
  out.p = o;
  return true;
}

}  // namespace

bool StateImpl::bigint_from_text(const std::u16string& text, Value& out) {
  Big b;
  if (!parse_text(text, b)) return false;
  BigIntObj* o = new BigIntObj;
  o->neg = b.neg;
  o->d.swap(b.d);
  link(o, G_BIGINT);
  out.t = T_BIGINT;
  out.p = o;
  return true;
}

Str* StateImpl::bigint_to_str(Value v, int radix) { return new_str(to_text(big(v), radix)); }
double StateImpl::bigint_to_double(Value v) { return to_double(big(v)); }
bool StateImpl::bigint_truthy(Value v) { return !static_cast<BigIntObj*>(v.p)->d.empty(); }
bool StateImpl::bigint_from_double(double d, Value& out) { return make(*this, from_double(d), out); }
bool StateImpl::bigint_from_i64(std::int64_t v, bool is_signed, Value& out) {
  bool neg = is_signed && v < 0;
  std::uint64_t m = neg ? ~static_cast<std::uint64_t>(v) + 1 : static_cast<std::uint64_t>(v);
  return make(*this, from_u64(m, neg), out);
}
std::uint64_t StateImpl::bigint_to_u64(Value v) {
  Big w = wrap(big(v), 64, false);
  return (w.d.size() > 1 ? static_cast<std::uint64_t>(w.d[1]) << 32 : 0) | (w.d.empty() ? 0 : w.d[0]);
}

// -1, 0, 1, or 2 when B is NaN. A is a BigInt, B a BigInt or a Number.
int StateImpl::bigint_compare(Value a, Value b) { return b.t == T_BIGINT ? cmp(big(a), big(b)) : cmp_double(big(a), b.n); }

// ToNumeric: a Number or a BigInt.
bool StateImpl::to_numeric(Value v, Value& out) {
  if (v.t == T_OBJ && !to_primitive(v, 1, v)) return false;
  if (v.t == T_BIGINT) {
    out = v;
    return true;
  }
  double d;
  if (!to_number(v, d)) return false;
  out = Value::number(d);
  return true;
}

bool StateImpl::to_bigint(Value v, Value& out) {
  if (v.t == T_OBJ && !to_primitive(v, 1, v)) return false;
  switch (v.t) {
    case T_BIGINT: out = v; return true;
    case T_BOOL: return make(*this, from_u64(v.b ? 1 : 0), out);
    case T_STR:
      if (bigint_from_text(as_str(v)->s, out)) return true;
      return throw_error("SyntaxError", "Cannot convert %s to a BigInt", utf16_to_utf8(as_str(v)->s).c_str());
    default: return throw_type("Cannot convert %s to a BigInt", inspect(v, 1).c_str());
  }
}

// A binary operator (the evaluator's opcode) on two BigInts.
bool StateImpl::bigint_binary(int op, Value av, Value bv, Value& out) {
  Big a = big(av), b = big(bv), r;
  switch (op) {
    case OP_ADD: r = add(a, b); break;
    case OP_SUB: r = add(a, negate(b)); break;
    case OP_MUL:
      if (a.d.size() + b.d.size() > kMaxLimbs + 1) return throw_error("RangeError", "Maximum BigInt size exceeded");
      r.d = mul_mag(a.d, b.d);
      r.neg = a.neg != b.neg;
      break;
    case OP_DIV:
    case OP_MOD: {
      if (b.d.empty()) return throw_error("RangeError", "Division by zero");
      Mag rem, q = divmod_mag(a.d, b.d, rem);
      if (op == OP_DIV) r.d = q, r.neg = a.neg != b.neg;
      else r.d = rem, r.neg = a.neg;
      break;
    }
    case OP_POW: {
      if (b.neg) return throw_error("RangeError", "Exponent must be non-negative");
      if (b.d.size() > 1 && !(a.d.empty() || (a.d.size() == 1 && a.d[0] == 1))) return throw_error("RangeError", "Maximum BigInt size exceeded");
      std::uint32_t e = b.d.empty() ? 0 : b.d[0];
      if (bit_length(a.d) > 1 && static_cast<double>(bit_length(a.d)) * e > kMaxLimbs * 32.0) return throw_error("RangeError", "Maximum BigInt size exceeded");
      Big base = a;
      r = from_u64(1);
      bool odd = e & 1;
      if (a.d.size() == 1 && a.d[0] == 1) {
        e = 0;  // 1 or -1: the sign alone
      }
      for (std::uint32_t k = e; k; k >>= 1) {
        if (k & 1) r.d = mul_mag(r.d, base.d);
        if (k > 1) base.d = mul_mag(base.d, base.d);
      }
      r.neg = a.neg && odd;
      break;
    }
    case OP_BAND:
    case OP_BOR:
    case OP_BXOR: r = bitwise(a, b, op); break;
    case OP_SHL:
    case OP_SHR: {
      bool left = (op == OP_SHL) != b.neg;
      if (b.d.size() > 1 || (!b.d.empty() && b.d[0] > kMaxLimbs * 32)) {
        if (left && !a.d.empty()) return throw_error("RangeError", "Maximum BigInt size exceeded");
        r = left || !a.neg ? Big() : from_u64(1, true);
      } else {
        r = shift(a, left, b.d.empty() ? 0 : b.d[0]);
      }
      break;
    }
    default: return throw_type("BigInts have no unsigned right shift, use >> instead");
  }
  return make(*this, r, out);
}

// OP_NEG, OP_INC, OP_DEC or OP_BNOT.
bool StateImpl::bigint_unary(int op, Value v, Value& out) {
  Big a = big(v);
  switch (op) {
    case OP_NEG: return make(*this, negate(a), out);
    case OP_INC: return make(*this, add(a, from_u64(1)), out);
    case OP_DEC: return make(*this, add(a, from_u64(1, true)), out);
    default: return make(*this, add(negate(a), from_u64(1, true)), out);  // ~x is -x - 1
  }
}

bool StateImpl::bigint_wrap(Value v, double bits, bool is_signed, Value& out) { return make(*this, wrap(big(v), bits, is_signed), out); }

// ---- the BigInt function and its prototype ----

#define FN(name) static NRes name(State& S, const CallArgs& a, void* data)
#define TRY(x) \
  do {         \
    if (!(x)) return NRes::err(); \
  } while (0)

FN(bigint_ctor) {
  StateImpl& I = *S.I;
  (void)data;
  if (a.is_construct()) return S.error("TypeError", "BigInt is not a constructor");
  Value p = a[0], r;
  if (p.t == T_OBJ) TRY(I.to_primitive(p, 1, p));
  if (p.t == T_NUM) {
    if (p.n != p.n || std::isinf(p.n) || p.n != std::trunc(p.n)) return S.error("RangeError", "The number cannot be converted to a BigInt because it is not an integer");
    TRY(I.bigint_from_double(p.n, r));
    return NRes::ret(r);
  }
  TRY(I.to_bigint(p, r));
  return NRes::ret(r);
}

// asUintN (data 0), asIntN (1).
FN(bigint_asN) {
  StateImpl& I = *S.I;
  double bits = 0;
  Value v, r;
  if (!a[0].is_undefined()) TRY(I.to_integer(a[0], bits));
  if (bits < 0 || bits > 9007199254740991.0) return S.error("RangeError", "Invalid value: not (convertible to) a safe integer");
  TRY(I.to_bigint(a[1], v));
  TRY(I.bigint_wrap(v, bits, data != nullptr, r));
  return NRes::ret(r);
}

static bool this_bigint(StateImpl& I, Value v, Value& out) {
  if (v.t == T_BIGINT) out = v;
  else if (v.t == T_OBJ && as_obj(v)->cls == C_BIGINT) out = static_cast<Wrapper*>(as_obj(v))->prim;
  else return I.throw_type("BigInt.prototype method called on a value that is not a BigInt");
  return true;
}

// toString (data 0), toLocaleString (1), valueOf (2).
FN(bigint_proto_fn) {
  StateImpl& I = *S.I;
  Value v;
  TRY(this_bigint(I, a.this_val, v));
  int what = static_cast<int>(reinterpret_cast<std::intptr_t>(data));
  if (what == 2) return NRes::ret(v);
  double radix = 10;
  if (what == 0 && !a[0].is_undefined()) TRY(I.to_integer(a[0], radix));
  if (radix < 2 || radix > 36) return S.error("RangeError", "toString() radix must be between 2 and 36");
  return NRes::ret(sv(I.bigint_to_str(v, static_cast<int>(radix))));
}

FN(bigint_convert) {
  Value r;
  (void)data;
  TRY(S.I->to_bigint(a[0], r));
  return NRes::ret(r);
}

void init_lib_bigint(StateImpl& I) {
  I.set_data(I.generics, "toBigInt", ov(I.new_native("toBigInt", bigint_convert, 1)));
  I.bigint_proto = I.new_object();
  Function* ctor = I.new_native("BigInt", bigint_ctor, 1);
  ctor->ctor = true;  // `new BigInt` reaches the function, which refuses
  I.set_data(ctor, I.a_prototype, ov(I.bigint_proto), 0);
  I.set_data(I.bigint_proto, "constructor", ov(ctor));
  I.set_data(ctor, "asUintN", ov(I.new_native("asUintN", bigint_asN, 2)));
  I.set_data(ctor, "asIntN", ov(I.new_native("asIntN", bigint_asN, 2, reinterpret_cast<void*>(1))));
  I.set_data(I.bigint_proto, "toString", ov(I.new_native("toString", bigint_proto_fn, 0)));
  I.set_data(I.bigint_proto, "toLocaleString", ov(I.new_native("toLocaleString", bigint_proto_fn, 0, reinterpret_cast<void*>(1))));
  I.set_data(I.bigint_proto, "valueOf", ov(I.new_native("valueOf", bigint_proto_fn, 0, reinterpret_cast<void*>(2))));
  I.add_prop(I.bigint_proto, I.sym_toStringTag, sv(I.intern_ascii("BigInt")), P_CONFIG);
  I.set_data(I.global, "BigInt", ov(ctor));
}

}  // namespace js
}  // namespace nfcast
