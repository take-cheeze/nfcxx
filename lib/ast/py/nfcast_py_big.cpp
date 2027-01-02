// Bigints (docs/notes/nfcast-py-faster-cpython.md, "Bigints"): arbitrary-precision integers behind the
// int64 overflow paths of binop_builtin / int_binop. A Big is sign + magnitude, little-endian base 2^32,
// normalized (no trailing zero limbs; zero is empty and never negative). make_big shrinks back to a tagged
// int64 whenever the value fits, so bigs only ever exist past the int64 range.
#include "nfcast_py_impl.hpp"

#include <cmath>
#include <limits>

namespace nfcast {
namespace py {

bool is_big(Value v) { return is_kind(v, K_BIG); }

static void trim(std::vector<std::uint32_t>& a) {
  while (!a.empty() && a.back() == 0) a.pop_back();
}

static int cmp_mag(const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b) {
  if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
  for (std::size_t i = a.size(); i-- > 0;)
    if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
  return 0;
}

static std::vector<std::uint32_t> add_mag(const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b) {
  std::vector<std::uint32_t> r;
  r.reserve(std::max(a.size(), b.size()) + 1);
  std::uint64_t carry = 0;
  for (std::size_t i = 0; i < std::max(a.size(), b.size()) || carry; i++) {
    std::uint64_t s = carry + (i < a.size() ? a[i] : 0) + (i < b.size() ? b[i] : 0);
    r.push_back(static_cast<std::uint32_t>(s));
    carry = s >> 32;
  }
  return r;
}

// Requires a >= b (magnitudes).
static std::vector<std::uint32_t> sub_mag(const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b) {
  std::vector<std::uint32_t> r(a.size());
  std::int64_t borrow = 0;
  for (std::size_t i = 0; i < a.size(); i++) {
    std::int64_t d = static_cast<std::int64_t>(a[i]) - (i < b.size() ? b[i] : 0) - borrow;
    if (d < 0) {
      d += std::uint64_t{1} << 32;
      borrow = 1;
    } else {
      borrow = 0;
    }
    r[i] = static_cast<std::uint32_t>(d);
  }
  trim(r);
  return r;
}

static std::vector<std::uint32_t> mul_mag(const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b) {
  if (a.empty() || b.empty()) return {};
  std::vector<std::uint32_t> r(a.size() + b.size(), 0);
  for (std::size_t i = 0; i < a.size(); i++) {
    std::uint64_t carry = 0;
    for (std::size_t j = 0; j < b.size() || carry; j++) {
      std::uint64_t cur = r[i + j] + static_cast<std::uint64_t>(a[i]) * (j < b.size() ? b[j] : 0) + carry;
      r[i + j] = static_cast<std::uint32_t>(cur);
      carry = cur >> 32;
    }
  }
  trim(r);
  return r;
}

// Magnitude division by binary shifting: q = a / b, r = a % b (b non-empty).
static void divmod_mag(const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b,
                       std::vector<std::uint32_t>& q, std::vector<std::uint32_t>& r) {
  q.assign(a.size(), 0);
  r.clear();
  for (std::size_t i = a.size(); i-- > 0;) {
    for (int bit = 31; bit >= 0; bit--) {
      // r = (r << 1) | dividend bit: the incoming bit enters at the low end, a carry out of the top
      // limb becomes a new most-significant limb.
      std::uint32_t carry = (a[i] >> bit) & 1;
      for (std::size_t k = r.size(); k-- > 0;) {
        std::uint32_t nc = r[k] >> 31;
        r[k] = (r[k] << 1) | carry;
        carry = nc;
      }
      if (carry) r.push_back(1);
      if (cmp_mag(r, b) >= 0) {
        r = sub_mag(r, b);
        q[i] |= (std::uint32_t{1} << bit);
      }
    }
  }
  trim(q);
  trim(r);
}

// Parse a digit string (any base 2..36, underscores already stripped) into a bigint.
Value parse_big_digits(StateImpl* I, std::string_view digits, int base) {
  std::vector<std::uint32_t> limbs;
  for (char ch : digits) {
    int d = ch >= '0' && ch <= '9' ? ch - '0' : (ch | 32) - 'a' + 10;
    std::uint64_t carry = static_cast<std::uint64_t>(d);
    for (std::size_t i = 0; i < limbs.size(); i++) {
      std::uint64_t cur = static_cast<std::uint64_t>(limbs[i]) * static_cast<std::uint64_t>(base) + carry;
      limbs[i] = static_cast<std::uint32_t>(cur);
      carry = cur >> 32;
    }
    if (carry) limbs.push_back(static_cast<std::uint32_t>(carry));
  }
  return make_big(I, false, std::move(limbs));
}

// Like parse_big_digits, but for a Python int() string: whitespace, sign, underscores, and a 0x/0o/0b
// prefix when base is 0. Returns false on a malformed literal.
bool parse_big_str(StateImpl* I, std::string_view s, int base, Value& out) {
  std::size_t b = 0, e = s.size();
  while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\n' || s[b] == '\r')) b++;
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\n' || s[e - 1] == '\r')) e--;
  bool neg = false;
  if (b < e && (s[b] == '+' || s[b] == '-')) { neg = s[b] == '-'; b++; }
  if (base == 0) {
    base = 10;
    if (e - b >= 2 && s[b] == '0' && (s[b + 1] == 'x' || s[b + 1] == 'X')) { base = 16; b += 2; }
    else if (e - b >= 2 && s[b] == '0' && (s[b + 1] == 'o' || s[b + 1] == 'O')) { base = 8; b += 2; }
    else if (e - b >= 2 && s[b] == '0' && (s[b + 1] == 'b' || s[b + 1] == 'B')) { base = 2; b += 2; }
  }
  std::string digits;
  for (std::size_t i = b; i < e; i++) {
    if (s[i] == '_') continue;
    int d = s[i] >= '0' && s[i] <= '9' ? s[i] - '0' : (s[i] | 32) - 'a' + 10;
    if (d < 0 || d >= base) return false;
    digits += s[i];
  }
  if (digits.empty() || (digits.size() > 1 && digits[0] == '0' && base == 10)) return false;
  Value v = parse_big_digits(I, digits, base);
  if (neg) {
    if (is_big(v)) {
      Big* bg = static_cast<Big*>(v.o);
      v = make_big(I, true, bg->limbs);
    } else if (v.t == T_INT && v.i != 0) {
      v = Value::integer(-v.i);
    }
  }
  out = v;
  return true;
}

Value make_big(StateImpl* I, bool neg, std::vector<std::uint32_t> limbs) {
  trim(limbs);
  if (limbs.empty()) return Value::integer(0);
  if (limbs.size() == 1) {
    std::uint64_t v = limbs[0];
    if (!neg && v <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
      return Value::integer(static_cast<std::int64_t>(v));
    if (neg && v <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1)
      return Value::integer(-static_cast<std::int64_t>(v));
  }
  if (limbs.size() == 2) {
    std::uint64_t v = limbs[0] | (static_cast<std::uint64_t>(limbs[1]) << 32);
    if (!neg && v <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
      return Value::integer(static_cast<std::int64_t>(v));
    if (neg && v <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1)
      return Value::integer(-static_cast<std::int64_t>(v));
  }
  Big* bg = I->alloc<Big>(K_BIG);
  bg->neg = neg;
  bg->limbs = std::move(limbs);
  return vobj(bg);
}

static std::vector<std::uint32_t> from_i64(std::int64_t i, bool& neg) {
  neg = i < 0;
  std::uint64_t u = neg ? (std::uint64_t{0} - static_cast<std::uint64_t>(i)) : static_cast<std::uint64_t>(i);
  std::vector<std::uint32_t> limbs;
  while (u) {
    limbs.push_back(static_cast<std::uint32_t>(u));
    u >>= 32;
  }
  return limbs;
}

// Split a tagged int/bool or a Big into sign and magnitude limbs.
static void to_mag(Value v, bool& neg, std::vector<std::uint32_t>& limbs) {
  if (is_big(v)) {
    neg = static_cast<Big*>(v.o)->neg;
    limbs = static_cast<Big*>(v.o)->limbs;
  } else {
    limbs = from_i64(v.i, neg);
  }
}

int big_cmp(Value a, Value b) {
  bool na, nb;
  std::vector<std::uint32_t> ma, mb;
  to_mag(a, na, ma);
  to_mag(b, nb, mb);
  if (na != nb) return na ? -1 : 1;
  int c = cmp_mag(ma, mb);
  return na ? -c : c;
}

bool big_as_i64(Value v, std::int64_t& out) {
  if (v.t == T_INT || v.t == T_BOOL) {
    out = v.i;
    return true;
  }
  if (!is_big(v)) return false;
  Big* bg = static_cast<Big*>(v.o);
  if (bg->limbs.size() > 2) return false;
  std::uint64_t u = bg->limbs.empty() ? 0 : bg->limbs[0] | (bg->limbs.size() > 1 ? (static_cast<std::uint64_t>(bg->limbs[1]) << 32) : 0);
  if (!bg->neg) {
    if (u > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return false;
    out = static_cast<std::int64_t>(u);
  } else {
    if (u > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1) return false;
    out = u == (static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1)
              ? std::numeric_limits<std::int64_t>::min()
              : -static_cast<std::int64_t>(u);
  }
  return true;
}

double big_to_double(Value v) {
  bool neg;
  std::vector<std::uint32_t> limbs;
  to_mag(v, neg, limbs);
  long double r = 0;
  for (std::size_t i = limbs.size(); i-- > 0;) r = r * 4294967296.0L + limbs[i];
  return static_cast<double>(neg ? -r : r);
}

std::uint64_t big_hash(Value v) {
  // Python's int hash: n mod (2^61 - 1), with -1 mapped to -2. Returned through the same mix as hash_int.
  bool neg;
  std::vector<std::uint32_t> limbs;
  to_mag(v, neg, limbs);
  const std::uint64_t M = (std::uint64_t{1} << 61) - 1;
  std::uint64_t h = 0;
  for (std::size_t i = limbs.size(); i-- > 0;) {
    h = ((h << 32) + limbs[i]) % M;
  }
  std::int64_t s = neg ? -static_cast<std::int64_t>(h) : static_cast<std::int64_t>(h);
  if (s == -1) s = -2;
  std::uint64_t u = static_cast<std::uint64_t>(s);
  u ^= u >> 33;
  u *= 0xff51afd7ed558ccdull;
  u ^= u >> 33;
  return u;
}

std::string big_repr(Value v) {
  bool neg;
  std::vector<std::uint32_t> limbs;
  to_mag(v, neg, limbs);
  if (limbs.empty()) return "0";
  std::vector<std::uint32_t> work = limbs;
  std::vector<std::uint32_t> chunks;  // base 1e9, least significant first
  while (!work.empty()) {
    std::uint64_t rem = 0;
    for (std::size_t i = work.size(); i-- > 0;) {
      std::uint64_t cur = (rem << 32) | work[i];
      work[i] = static_cast<std::uint32_t>(cur / 1000000000ULL);
      rem = cur % 1000000000ULL;
    }
    trim(work);
    chunks.push_back(static_cast<std::uint32_t>(rem));
  }
  std::string out;
  if (neg) out += '-';
  out += std::to_string(chunks.back());
  char buf[16];
  for (std::size_t i = chunks.size() - 1; i-- > 0;) {
    std::snprintf(buf, sizeof buf, "%09" PRIu32, chunks[i]);
    out += buf;
  }
  return out;
}

static std::vector<std::uint32_t> shift_left(const std::vector<std::uint32_t>& a, int shift) {
  if (a.empty() || shift < 0) return {};
  std::vector<std::uint32_t> r(static_cast<std::size_t>(shift / 32), 0);
  int bits = shift % 32;
  std::uint32_t carry = 0;
  for (std::uint32_t limb : a) {
    std::uint32_t nc = bits ? limb >> (32 - bits) : 0;
    r.push_back((limb << bits) | carry);
    carry = nc;
  }
  if (carry) r.push_back(carry);
  trim(r);
  return r;
}

// Arithmetic shift right of a sign+magnitude value by shift bits (shift >= 0).
static std::vector<std::uint32_t> shift_right(const std::vector<std::uint32_t>& a, int shift) {
  if (shift >= static_cast<int>(a.size() * 32)) return {};
  std::vector<std::uint32_t> r;
  int limb_shift = shift / 32, bits = shift % 32;
  for (std::size_t i = static_cast<std::size_t>(limb_shift); i < a.size(); i++) {
    std::uint32_t v = a[i] >> bits;
    if (bits && i + 1 < a.size()) v |= a[i + 1] << (32 - bits);
    r.push_back(v);
  }
  trim(r);
  return r;
}

static int bit_length(const std::vector<std::uint32_t>& a) {
  if (a.empty()) return 0;
  int n = static_cast<int>(a.size() * 32 - 1);
  while (n > 0 && !(a[static_cast<std::size_t>(n / 32)] & (std::uint32_t{1} << (n % 32)))) n--;
  return n + 1;
}

// Two's-complement bitwise op on sign+magnitude values: work in a fixed-width two's-complement
// representation wide enough to hold both operands plus a sign bit.
static Value bitop(StateImpl* I, int op, Value a, Value b) {
  bool na, nb;
  std::vector<std::uint32_t> ma, mb;
  to_mag(a, na, ma);
  to_mag(b, nb, mb);
  int width = std::max(bit_length(ma), bit_length(mb)) + 1;
  int limbs_n = (width + 31) / 32;
  auto to_tc = [&](bool neg, const std::vector<std::uint32_t>& mag) {
    std::vector<std::uint32_t> tc(static_cast<std::size_t>(limbs_n), 0);
    for (std::size_t i = 0; i < mag.size(); i++) tc[i] = mag[i];
    if (!neg) return tc;
    // negate: invert and add 1
    std::uint64_t carry = 1;
    for (std::size_t i = 0; i < tc.size(); i++) {
      std::uint64_t s = static_cast<std::uint64_t>(~tc[i]) + carry;
      tc[i] = static_cast<std::uint32_t>(s);
      carry = s >> 32;
    }
    return tc;
  };
  std::vector<std::uint32_t> ta = to_tc(na, ma), tb = to_tc(nb, mb), tr(ta.size());
  for (std::size_t i = 0; i < tr.size(); i++)
    tr[i] = op == B_AND ? ta[i] & tb[i] : op == B_OR ? ta[i] | tb[i] : ta[i] ^ tb[i];
  bool neg = (tr.back() >> 31) & 1;
  if (!neg) {
    trim(tr);
    return make_big(I, false, tr);
  }
  // negative: negate the two's-complement value back to magnitude
  std::vector<std::uint32_t> mag(tr.size());
  std::uint64_t carry = 1;
  for (std::size_t i = 0; i < mag.size(); i++) {
    std::uint64_t s = static_cast<std::uint64_t>(~tr[i]) + carry;
    mag[i] = static_cast<std::uint32_t>(s);
    carry = s >> 32;
  }
  trim(mag);
  return make_big(I, true, mag);
}

int big_binop(StateImpl* I, int op, Value a, Value b, Value& out) {
  bool na, nb;
  std::vector<std::uint32_t> ma, mb;
  to_mag(a, na, ma);
  to_mag(b, nb, mb);
  switch (op) {
    case B_ADD: {
      if (na == nb) return out = make_big(I, na, add_mag(ma, mb)), 0;
      int c = cmp_mag(ma, mb);
      if (c >= 0) return out = make_big(I, na, sub_mag(ma, mb)), 0;
      return out = make_big(I, nb, sub_mag(mb, ma)), 0;
    }
    case B_SUB: {
      if (na != nb) return out = make_big(I, na, add_mag(ma, mb)), 0;
      int c = cmp_mag(ma, mb);
      if (c >= 0) return out = make_big(I, na, sub_mag(ma, mb)), 0;
      return out = make_big(I, !na, sub_mag(mb, ma)), 0;
    }
    case B_MUL: return out = make_big(I, na != nb, mul_mag(ma, mb)), 0;
    case B_TRUEDIV:
      out = Value::number(big_to_double(a) / big_to_double(b));
      return 0;
    case B_FLOORDIV:
    case B_MOD: {
      if (mb.empty()) {
        I->raise(I->e_zero, "division by zero");
        return 1;
      }
      std::vector<std::uint32_t> q, r;
      divmod_mag(ma, mb, q, r);  // truncated toward zero
      bool qneg = na != nb && !q.empty();
      bool rneg = na && !r.empty();
      // Python floor division: when the remainder is nonzero and its sign differs from the divisor's,
      // the quotient rounds down (magnitude +1, sign negative) and the remainder takes the divisor's sign.
      if (!r.empty() && rneg != nb) {
        q = add_mag(q, std::vector<std::uint32_t>{1});
        qneg = true;
        r = sub_mag(mb, r);
        rneg = nb;
      }
      return out = make_big(I, op == B_FLOORDIV ? qneg : rneg, op == B_FLOORDIV ? q : r), 0;
    }
    case B_POW: {
      std::int64_t e;
      if (!big_as_i64(b, e)) {
        I->raise_fmt(I->e_value, "pow() exponent too large");
        return 1;
      }
      if (e < 0) {
        if (ma.empty()) {
          I->raise(I->e_zero, "zero to a negative power");
          return 1;
        }
        out = Value::number(std::pow(big_to_double(a), static_cast<double>(e)));
        return 0;
      }
      std::vector<std::uint32_t> result{1}, base = ma;
      std::uint64_t ee = static_cast<std::uint64_t>(e);
      while (ee) {
        if (ee & 1) result = mul_mag(result, base);
        ee >>= 1;
        if (ee) base = mul_mag(base, base);
      }
      return out = make_big(I, na && (e & 1), result), 0;
    }
    case B_LSHIFT: {
      std::int64_t y;
      if (!big_as_i64(b, y)) {
        I->raise_fmt(I->e_value, "shift count too large");
        return 1;
      }
      if (y < 0) {
        I->raise(I->e_value, "negative shift count");
        return 1;
      }
      return out = make_big(I, na, shift_left(ma, static_cast<int>(y))), 0;
    }
    case B_RSHIFT: {
      std::int64_t y;
      if (!big_as_i64(b, y)) {
        I->raise_fmt(I->e_value, "shift count too large");
        return 1;
      }
      if (y < 0) {
        I->raise(I->e_value, "negative shift count");
        return 1;
      }
      if (y >= static_cast<std::int64_t>(ma.size() * 32) + 1) return out = Value::integer(na ? -1 : 0), 0;
      return out = make_big(I, na, shift_right(ma, static_cast<int>(y))), 0;
    }
    case B_AND:
    case B_OR:
    case B_XOR:
      return out = bitop(I, op, a, b), 0;
    default:
      I->raise(I->e_type, "unsupported operand type(s) for int and int");
      return 1;
  }
}

}  // namespace py
}  // namespace nfcast
