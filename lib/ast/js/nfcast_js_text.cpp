// nfcast-js: String, Number, Boolean, Symbol, Math and JSON (docs/notes/nfcast-js.md).
#include <algorithm>

#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

#define FN(name) static NRes name(State& S, const CallArgs& a, void* data)
#define TRY(x) \
  do {         \
    if (!(x)) return NRes::err(); \
  } while (0)

static void* num(std::intptr_t n) { return reinterpret_cast<void*>(n); }
static int which(void* data) { return static_cast<int>(reinterpret_cast<std::intptr_t>(data)); }
static Value str_of(StateImpl& I, std::u16string&& s) { return sv(I.new_str(std::move(s))); }
static Value str_of(StateImpl& I, std::u16string_view s) { return sv(I.new_str(s)); }

// ---- String ----

// The string a String.prototype method works on.
static bool this_str(StateImpl& I, const CallArgs& a, Str*& s) {
  if (a.this_val.t == T_STR) {
    s = as_str(a.this_val);
    return true;
  }
  if (a.this_val.is_nullish()) return I.throw_type("String.prototype method called on null or undefined");
  if (a.this_val.t == T_OBJ && as_obj(a.this_val)->cls == C_STRING) {
    s = as_str(static_cast<Wrapper*>(as_obj(a.this_val))->prim);
    return true;
  }
  return I.to_str(a.this_val, s);
}

#define STR_THIS      \
  StateImpl& I = *S.I; \
  Str* self;           \
  TRY(this_str(I, a, self)); \
  std::u16string_view s = self->s

static bool int_arg(StateImpl& I, Value v, double dflt, double& out) {
  if (v.is_undefined()) {
    out = dflt;
    return true;
  }
  return I.to_integer(v, out);
}

FN(string_ctor) {
  StateImpl& I = *S.I;
  Str* s = I.a_empty;
  if (a.argc > 0) {
    if (a.argv[0].t == T_SYM && !a.is_construct()) {
      Symbol* y = static_cast<Symbol*>(a.argv[0].p);
      s = I.new_str(u"Symbol(" + (y->desc ? y->desc->s.str() : std::u16string()) + u")");
    } else {
      TRY(I.to_str(a.argv[0], s));
    }
  }
  if (!a.is_construct()) return NRes::ret(sv(s));
  Object* proto = proto_for(I, a, I.string_proto);
  if (!proto) return NRes::err();
  return NRes::ret(ov(I.new_wrapper(C_STRING, proto, sv(s))));
}

FN(string_fromCharCode) {
  StateImpl& I = *S.I;
  std::u16string r;
  for (int i = 0; i < a.argc; i++) {
    double d;
    TRY(I.to_number(a.argv[i], d));
    if (data) {
      if (!(d >= 0 && d <= 0x10ffff) || d != std::floor(d)) return S.error("RangeError", "Invalid code point");
      std::uint32_t cp = static_cast<std::uint32_t>(d);
      if (cp >= 0x10000) {
        cp -= 0x10000;
        r.push_back(static_cast<char16_t>(0xd800 + (cp >> 10)));
        r.push_back(static_cast<char16_t>(0xdc00 + (cp & 0x3ff)));
      } else {
        r.push_back(static_cast<char16_t>(cp));
      }
    } else {
      std::int32_t n;
      TRY(I.to_int32(a.argv[i], n));
      r.push_back(static_cast<char16_t>(n & 0xffff));
    }
  }
  return NRes::ret(str_of(I, std::move(r)));
}

FN(string_toString);

// charAt (0), charCodeAt (1), codePointAt (2), at (3).
FN(string_charAt) {
  STR_THIS;
  double i;
  TRY(int_arg(I, a[0], 0, i));
  int what = which(data);
  if (what == 3 && i < 0) i += static_cast<double>(s.size());
  if (i < 0 || i >= static_cast<double>(s.size())) return NRes::ret(what == 0 ? sv(I.a_empty) : what == 1 ? Value::number(NAN) : Value());
  std::size_t k = static_cast<std::size_t>(i);
  if (what == 0 || what == 3) return NRes::ret(sv(I.char_str(s[k])));
  std::uint32_t c = s[k];
  if (what == 2 && c >= 0xd800 && c < 0xdc00 && k + 1 < s.size() && s[k + 1] >= 0xdc00 && s[k + 1] < 0xe000) c = 0x10000 + ((c - 0xd800) << 10) + (s[k + 1] - 0xdc00);
  return NRes::ret(Value::number(c));
}

// indexOf (0), lastIndexOf (1), includes (2), startsWith (3), endsWith (4).
FN(string_indexOf) {
  STR_THIS;
  Str* needle;
  if (which(data) >= 2 && a[0].t == T_OBJ) {  // includes, startsWith and endsWith take no regular expression
    Value m;
    TRY(I.get(a[0], I.sym_match, m));
    if (m.is_undefined() ? as_obj(a[0])->cls == C_REGEXP : I.truthy(m)) return S.error("TypeError", "First argument must not be a regular expression");
  }
  TRY(I.to_str(a[0], needle));
  std::u16string_view n = needle->s;
  int what = which(data);
  double len = static_cast<double>(s.size()), pos;
  if (what == 1) {
    double d;
    TRY(I.to_number(a[1], d));
    pos = d != d ? len : std::max(0.0, std::min(std::trunc(d), len));
    std::size_t r = s.rfind(n, static_cast<std::size_t>(pos));
    return NRes::ret(Value::number(r == std::u16string::npos ? -1 : static_cast<double>(r)));
  }
  TRY(int_arg(I, a[1], what == 4 ? len : 0, pos));
  pos = std::max(0.0, std::min(pos, len));
  std::size_t p = static_cast<std::size_t>(pos);
  if (what == 3) return NRes::ret(Value::boolean(s.compare(p, n.size(), n) == 0 && p + n.size() <= s.size()));
  if (what == 4) return NRes::ret(Value::boolean(p >= n.size() && s.compare(p - n.size(), n.size(), n) == 0));
  std::size_t r = s.find(n, p);
  if (what == 2) return NRes::ret(Value::boolean(r != std::u16string::npos));
  return NRes::ret(Value::number(r == std::u16string::npos ? -1 : static_cast<double>(r)));
}

// slice (0), substring (1), substr (2).
FN(string_slice) {
  STR_THIS;
  double len = static_cast<double>(s.size()), b, e;
  TRY(int_arg(I, a[0], 0, b));
  int what = which(data);
  if (what == 2) {
    double n;
    TRY(int_arg(I, a[1], len, n));
    b = b < 0 ? std::max(len + b, 0.0) : std::min(b, len);
    e = std::min(b + std::max(n, 0.0), len);
  } else {
    TRY(int_arg(I, a[1], len, e));
    if (what == 0) {
      b = b < 0 ? std::max(len + b, 0.0) : std::min(b, len);
      e = e < 0 ? std::max(len + e, 0.0) : std::min(e, len);
    } else {
      b = std::max(0.0, std::min(b, len));
      e = std::max(0.0, std::min(e, len));
      if (b > e) std::swap(b, e);
    }
  }
  if (b >= e) return NRes::ret(sv(I.a_empty));
  return NRes::ret(str_of(I, s.substr(static_cast<std::size_t>(b), static_cast<std::size_t>(e - b))));
}

FN(string_case) {
  STR_THIS;
  return NRes::ret(str_of(I, string_to_case(s, data != nullptr)));
}

FN(string_normalize) {
  STR_THIS;
  std::u16string form = u"NFC", r;
  if (!a[0].is_undefined()) {
    Str* f;
    TRY(I.to_str(a[0], f));
    form = f->s;
  }
  bool compat = form == u"NFKC" || form == u"NFKD";
  if (!compat && form != u"NFC" && form != u"NFD") return S.error("RangeError", "The normalization form should be one of NFC, NFD, NFKC, NFKD.");
  unicode_normalize(s, compat, form.back() == 'C', r);
  return NRes::ret(str_of(I, std::move(r)));
}

static bool is_space(char16_t c) {
  return c == ' ' || (c >= 9 && c <= 13) || c == 0xa0 || c == 0xfeff || c == 0x2028 || c == 0x2029 || c == 0x1680 ||
         (c >= 0x2000 && c <= 0x200a) || c == 0x202f || c == 0x205f || c == 0x3000;
}

// trim (3), trimStart (1), trimEnd (2).
FN(string_trim) {
  STR_THIS;
  std::size_t b = 0, e = s.size();
  if (which(data) & 1)
    while (b < e && is_space(s[b])) b++;
  if (which(data) & 2)
    while (e > b && is_space(s[e - 1])) e--;
  return NRes::ret(str_of(I, s.substr(b, e - b)));
}

FN(string_split) {
  STR_THIS;
  Array* r = I.new_array();
  double limit = 4294967295.0;
  if (!a[1].is_undefined()) {
    TRY(I.to_number(a[1], limit));
    limit = limit != limit || limit < 0 ? 4294967295.0 : std::trunc(limit);
  }
  if (a[0].is_undefined()) {
    if (limit > 0) r->elems.push_back(sv(self));
    return NRes::ret(ov(r));
  }
  Str* sep;
  TRY(I.to_str(a[0], sep));
  std::u16string_view d = sep->s;
  if (d.empty()) {
    for (std::size_t i = 0; i < s.size() && static_cast<double>(r->elems.size()) < limit; i++) r->elems.push_back(sv(I.char_str(s[i])));
    return NRes::ret(ov(r));
  }
  std::size_t at = 0;
  while (static_cast<double>(r->elems.size()) < limit) {
    std::size_t f = s.find(d, at);
    if (f == std::u16string::npos) {
      r->elems.push_back(str_of(I, s.substr(at)));
      break;
    }
    r->elems.push_back(str_of(I, s.substr(at, f - at)));
    at = f + d.size();
  }
  return NRes::ret(ov(r));
}

FN(string_repeat) {
  STR_THIS;
  double n;
  TRY(int_arg(I, a[0], 0, n));
  if (n < 0 || std::isinf(n) || n * static_cast<double>(s.size()) > 268435456.0) return S.error("RangeError", "Invalid count value: " + S.I->inspect(a[0], 1));
  std::u16string r;
  if (s.empty()) n = 0;
  r.reserve(s.size() * static_cast<std::size_t>(n));
  for (double i = 0; i < n; i++) r += s;
  return NRes::ret(str_of(I, std::move(r)));
}

FN(string_pad) {
  STR_THIS;
  double n;
  TRY(int_arg(I, a[0], 0, n));
  std::u16string fill = u" ";
  if (!a[1].is_undefined()) {
    Str* f;
    TRY(I.to_str(a[1], f));
    fill = f->s;
  }
  if (n <= static_cast<double>(s.size()) || fill.empty()) return NRes::ret(sv(self));
  if (n > static_cast<double>(kMaxStr)) return S.error("RangeError", "Invalid string length");
  std::size_t need = static_cast<std::size_t>(n) - s.size();
  std::u16string pad;
  while (pad.size() < need) pad += fill;
  pad.resize(need);
  return NRes::ret(str_of(I, data ? std::u16string(s) + pad : pad.append(s)));
}

FN(string_concat) {
  STR_THIS;
  std::u16string r(s);
  for (int i = 0; i < a.argc; i++) {
    Str* x;
    TRY(I.to_str(a.argv[i], x));
    r += x->s;
    if (r.size() > kMaxStr) return S.error("RangeError", "Invalid string length");
  }
  return NRes::ret(str_of(I, std::move(r)));
}

// replace (data null) and replaceAll with a string pattern; the replacement is a string ($$ and $& are expanded) or a
// function of (match, position, string).
FN(string_replace) {
  STR_THIS;
  Str *pat, *rep = nullptr;
  TRY(I.to_str(a[0], pat));
  bool fn = I.is_callable(a[1]);
  if (!fn) TRY(I.to_str(a[1], rep));
  std::u16string_view p = pat->s;
  std::u16string r;
  std::size_t at = 0;
  for (;;) {
    std::size_t f = s.find(p, at);
    if (f == std::u16string::npos) break;
    r += s.substr(at, f - at);
    if (fn) {
      Value args[3] = {sv(pat), Value::number(static_cast<double>(f)), sv(self)}, out;
      Str* o;
      TRY(I.call(a[1], Value(), args, 3, out));
      TRY(I.to_str(out, o));
      r += o->s;
    } else {
      std::u16string_view t = rep->s;
      for (std::size_t i = 0; i < t.size() && r.size() <= kMaxStr; i++) {
        if (t[i] == '$' && i + 1 < t.size() && t[i + 1] == '$') r.push_back('$'), i++;
        else if (t[i] == '$' && i + 1 < t.size() && t[i + 1] == '&') r += p, i++;
        else if (t[i] == '$' && i + 1 < t.size() && t[i + 1] == '`') r.append(s, 0, f), i++;
        else if (t[i] == '$' && i + 1 < t.size() && t[i + 1] == '\'') r.append(s, f + p.size(), std::u16string::npos), i++;
        else r.push_back(t[i]);
      }
    }
    if (r.size() > kMaxStr) return S.error("RangeError", "Invalid string length");
    at = f + p.size();
    if (!data) break;
    if (p.empty()) {
      if (at >= s.size()) break;
      r.push_back(s[at++]);
    }
  }
  if (at <= s.size()) r += s.substr(at);
  if (r.size() > kMaxStr) return S.error("RangeError", "Invalid string length");
  return NRes::ret(str_of(I, std::move(r)));
}

FN(string_localeCompare) {
  STR_THIS;
  Str* o;
  TRY(I.to_str(a[0], o));
  auto ascii = [](std::u16string_view t) { return std::all_of(t.begin(), t.end(), [](char16_t u) { return u < 128; }); };
  int c;
  if (ascii(s) && ascii(o->s)) {
    c = s.compare(o->s);
  } else {  // canonically equivalent strings compare equal
    std::u16string x, y;
    unicode_normalize(s, false, true, x);
    unicode_normalize(o->s, false, true, y);
    c = x.compare(y);
  }
  return NRes::ret(Value::number(c < 0 ? -1 : c > 0 ? 1 : 0));
}

FN(string_iter) {
  STR_THIS;
  (void)s;
  return NRes::ret(ov(I.new_iter(IT_STRING, IW_VALUES, sv(self))));
}

// ---- Number and Boolean ----

static bool this_prim(StateImpl& I, const CallArgs& a, Tag t, Class c, Value& out, const char* what) {
  if (a.this_val.t == t) {
    out = a.this_val;
    return true;
  }
  if (a.this_val.t == T_OBJ && as_obj(a.this_val)->cls == c) {
    out = static_cast<Wrapper*>(as_obj(a.this_val))->prim;
    return true;
  }
  return I.throw_type("%s.prototype method called on an incompatible receiver", what);
}

FN(number_ctor) {
  StateImpl& I = *S.I;
  double d = 0;
  if (a.argc > 0) {
    Value nv;
    TRY(I.to_numeric(a.argv[0], nv));
    d = nv.t == T_BIGINT ? I.bigint_to_double(nv) : nv.n;
  }
  if (!a.is_construct()) return NRes::ret(Value::number(d));
  Object* proto = proto_for(I, a, I.number_proto);
  if (!proto) return NRes::err();
  return NRes::ret(ov(I.new_wrapper(C_NUMBER, proto, Value::number(d))));
}

FN(boolean_ctor) {
  StateImpl& I = *S.I;
  Value b = Value::boolean(I.truthy(a[0]));
  if (!a.is_construct()) return NRes::ret(b);
  Object* proto = proto_for(I, a, I.boolean_proto);
  if (!proto) return NRes::err();
  return NRes::ret(ov(I.new_wrapper(C_BOOLEAN, proto, b)));
}

FN(boolean_toString) {
  StateImpl& I = *S.I;
  Value v;
  TRY(this_prim(I, a, T_BOOL, C_BOOLEAN, v, "Boolean"));
  return NRes::ret(data ? v : sv(v.b ? I.a_true : I.a_false));
}

FN(number_valueOf) {
  Value v;
  TRY(this_prim(*S.I, a, T_NUM, C_NUMBER, v, "Number"));
  return NRes::ret(v);
}

static std::string radix_str(double d, int radix) {
  static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
  if (d != d) return "NaN";
  if (std::isinf(d)) return d < 0 ? "-Infinity" : "Infinity";
  bool neg = d < 0;
  d = std::fabs(d);
  double ip = std::floor(d), fp = d - ip;
  std::string r;
  if (ip == 0) r = "0";
  while (ip > 0) {
    r.push_back(digits[static_cast<int>(std::fmod(ip, radix))]);
    ip = std::floor(ip / radix);
  }
  std::reverse(r.begin(), r.end());
  if (fp > 0) {
    r.push_back('.');
    for (int i = 0; i < 52 && fp > 0; i++) {
      fp *= radix;
      int dg = static_cast<int>(fp);
      r.push_back(digits[dg]);
      fp -= dg;
    }
  }
  return neg ? "-" + r : r;
}

FN(number_toString) {
  StateImpl& I = *S.I;
  Value v;
  TRY(this_prim(I, a, T_NUM, C_NUMBER, v, "Number"));
  double radix = 10;
  if (!a[0].is_undefined()) TRY(I.to_integer(a[0], radix));
  if (radix < 2 || radix > 36) return S.error("RangeError", "toString() radix argument must be between 2 and 36");
  if (radix == 10) return NRes::ret(sv(I.num_to_str(v.n)));
  return NRes::ret(sv(I.new_str_utf8(radix_str(v.n, static_cast<int>(radix)))));
}

// D with DIGITS fraction digits, a tie rounded away from zero as Number.prototype.toFixed does (printf rounds it to even).
static std::string fixed(double d, int digits) {
  char buf[512];
  snprintf(buf, sizeof buf, "%.*f", digits + 30, std::fabs(d));
  std::string s = buf;
  std::size_t dot = s.find('.');
  std::string head = s.substr(0, dot + 1 + digits), tail = s.substr(dot + 1 + digits);
  if (!tail.empty() && tail[0] >= '5') {
    int i = static_cast<int>(head.size()) - 1;
    for (; i >= 0; i--) {
      if (head[i] == '.') continue;
      if (head[i] == '9') {
        head[i] = '0';
      } else {
        head[i]++;
        break;
      }
    }
    if (i < 0) head = "1" + head;
  }
  if (digits == 0) head.pop_back();
  return d < 0 ? "-" + head : head;
}

FN(number_toFixed) {
  StateImpl& I = *S.I;
  Value v;
  TRY(this_prim(I, a, T_NUM, C_NUMBER, v, "Number"));
  double digits;
  TRY(int_arg(I, a[0], 0, digits));
  if (digits < 0 || digits > 100) return S.error("RangeError", "toFixed() digits argument must be between 0 and 100");
  if (v.n != v.n || std::fabs(v.n) >= 1e21) return NRes::ret(sv(I.num_to_str(v.n)));
  return NRes::ret(sv(I.new_str_utf8(fixed(v.n, static_cast<int>(digits)))));
}

FN(string_toString) {
  Value v;
  TRY(this_prim(*S.I, a, T_STR, C_STRING, v, "String"));
  return NRes::ret(v);
}

FN(number_toPrecision) {
  StateImpl& I = *S.I;
  Value v;
  TRY(this_prim(I, a, T_NUM, C_NUMBER, v, "Number"));
  double pd = 0;
  if (!a[0].is_undefined()) TRY(I.to_integer(a[0], pd));
  if (a[0].is_undefined() || v.n != v.n || std::isinf(v.n)) return NRes::ret(sv(I.num_to_str(v.n)));
  if (v.n == 0) v.n = 0.0;  // no sign for -0
  if (pd < 1 || pd > 100) return S.error("RangeError", "toPrecision() argument must be between 1 and 100");
  int p = static_cast<int>(pd);
  char buf[160];
  snprintf(buf, sizeof buf, "%.*e", p - 1, v.n);
  std::string m = buf;
  std::size_t epos = m.find('e');
  int e = atoi(m.c_str() + epos + 1);
  if (e < -6 || e >= p) {
    std::string mant = m.substr(0, epos);
    snprintf(buf, sizeof buf, "e%c%d", e < 0 ? '-' : '+', std::abs(e));
    return NRes::ret(sv(I.new_str_utf8(mant + buf)));
  }
  snprintf(buf, sizeof buf, "%.*f", std::max(0, p - 1 - e), v.n);
  return NRes::ret(sv(I.new_str_utf8(buf)));
}

FN(number_toExponential) {
  StateImpl& I = *S.I;
  Value v;
  TRY(this_prim(I, a, T_NUM, C_NUMBER, v, "Number"));
  double fd = 0;
  TRY(I.to_integer(a[0], fd));
  if (v.n != v.n || std::isinf(v.n)) return NRes::ret(sv(I.num_to_str(v.n)));
  if (fd < 0 || fd > 100) return S.error("RangeError", "toExponential() argument must be between 0 and 100");
  double x = std::fabs(v.n);
  int f = static_cast<int>(fd);
  char buf[400];
  if (a[0].is_undefined()) {  // as many digits as tell the number apart
    for (f = 0; f < 17; f++) {
      snprintf(buf, sizeof buf, "%.*e", f, x);
      if (strtod(buf, nullptr) == x) break;
    }
  }
  // The digits beyond the ones asked for decide the rounding, a half going up (printf rounds a half to even).
  snprintf(buf, sizeof buf, "%.*e", f + 40, x);
  std::string m = buf;
  std::size_t epos = m.find('e');
  int e = atoi(m.c_str() + epos + 1);
  std::string digits;
  for (std::size_t i = 0; i < epos; i++)
    if (m[i] != '.') digits += m[i];
  bool up = digits[f + 1] >= '5';
  digits.resize(f + 1);
  if (up) {
    int i = f;
    while (i >= 0 && digits[i] == '9') digits[i--] = '0';
    if (i >= 0) {
      digits[i]++;
    } else {
      digits.insert(digits.begin(), '1');
      digits.pop_back();
      e++;
    }
  }
  std::string out = v.n < 0 ? "-" : "";
  out += digits[0];
  if (f > 0) out += "." + digits.substr(1);
  snprintf(buf, sizeof buf, "e%c%d", e < 0 ? '-' : '+', std::abs(e));
  return NRes::ret(sv(I.new_str_utf8(out + buf)));
}

// isInteger (0), isSafeInteger (1), isFinite (2), isNaN (3): no conversion of the argument.
FN(number_is) {
  if (a[0].t != T_NUM) return NRes::ret(Value::boolean(false));
  double d = a[0].n;
  switch (which(data)) {
    case 0: return NRes::ret(Value::boolean(std::isfinite(d) && d == std::trunc(d)));
    case 1: return NRes::ret(Value::boolean(std::isfinite(d) && d == std::trunc(d) && std::fabs(d) <= 9007199254740991.0));
    case 2: return NRes::ret(Value::boolean(std::isfinite(d)));
    default: return NRes::ret(Value::boolean(d != d));
  }
}

FN(global_isNaN) {
  double d;
  TRY(S.I->to_number(a[0], d));
  return NRes::ret(Value::boolean(data ? std::isfinite(d) : d != d));
}

FN(global_parseFloat) {
  StateImpl& I = *S.I;
  Str* s;
  TRY(I.to_str(a[0], s));
  std::string t;
  std::size_t i = 0;
  while (i < s->s.size() && is_space(s->s[i])) i++;
  for (; i < s->s.size() && s->s[i] < 0x80; i++) t.push_back(static_cast<char>(s->s[i]));
  std::size_t k = 0;
  if (k < t.size() && (t[k] == '+' || t[k] == '-')) k++;
  if (t.compare(k, 8, "Infinity") == 0) return NRes::ret(Value::number(t[0] == '-' ? -INFINITY : INFINITY));
  std::size_t digits = 0;
  while (k < t.size() && t[k] >= '0' && t[k] <= '9') k++, digits++;
  if (k < t.size() && t[k] == '.') {
    k++;
    while (k < t.size() && t[k] >= '0' && t[k] <= '9') k++, digits++;
  }
  if (!digits) return NRes::ret(Value::number(NAN));
  if (k < t.size() && (t[k] == 'e' || t[k] == 'E')) {
    std::size_t e = k + 1;
    if (e < t.size() && (t[e] == '+' || t[e] == '-')) e++;
    if (e < t.size() && t[e] >= '0' && t[e] <= '9') {
      while (e < t.size() && t[e] >= '0' && t[e] <= '9') e++;
      k = e;
    }
  }
  return NRes::ret(Value::number(strtod(t.substr(0, k).c_str(), nullptr)));
}

FN(global_parseInt) {
  StateImpl& I = *S.I;
  Str* s;
  TRY(I.to_str(a[0], s));
  std::int32_t radix = 0;
  if (!a[1].is_undefined()) TRY(I.to_int32(a[1], radix));
  std::u16string_view w = s->s;
  std::size_t i = 0;
  while (i < w.size() && is_space(w[i])) i++;
  bool neg = false;
  if (i < w.size() && (w[i] == '+' || w[i] == '-')) neg = w[i++] == '-';
  if ((radix == 0 || radix == 16) && i + 1 < w.size() && w[i] == '0' && (w[i + 1] == 'x' || w[i + 1] == 'X')) {
    radix = 16;
    i += 2;
  }
  if (radix == 0) radix = 10;
  if (radix < 2 || radix > 36) return NRes::ret(Value::number(NAN));
  double r = 0;
  std::size_t digits = 0;
  for (; i < w.size(); i++, digits++) {
    char16_t c = w[i];
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : c >= 'A' && c <= 'Z' ? c - 'A' + 10 : 99;
    if (d >= radix) break;
    r = r * radix + d;
  }
  if (!digits) return NRes::ret(Value::number(NAN));
  return NRes::ret(Value::number(neg ? -r : r));
}

// ---- Symbol ----

FN(symbol_toString) {
  StateImpl& I = *S.I;
  Value v;
  TRY(this_prim(I, a, T_SYM, C_SYMBOL, v, "Symbol"));
  Symbol* y = static_cast<Symbol*>(v.p);
  if (which(data) == 1) return NRes::ret(y->desc ? sv(y->desc) : Value());
  if (which(data) == 2) return NRes::ret(v);
  return NRes::ret(str_of(I, u"Symbol(" + (y->desc ? y->desc->s.str() : std::u16string()) + u")"));
}

// ---- Math ----

enum MathFn { M_ABS, M_FLOOR, M_CEIL, M_ROUND, M_TRUNC, M_SIGN, M_SQRT, M_CBRT, M_SIN, M_COS, M_TAN, M_ASIN, M_ACOS, M_ATAN,
              M_EXP, M_LOG, M_LOG2, M_LOG10, M_FROUND, M_CLZ32, M_EXPM1, M_LOG1P, M_SINH, M_COSH, M_TANH, M_ASINH, M_ACOSH, M_ATANH };

FN(math_unary) {
  StateImpl& I = *S.I;
  double x;
  TRY(I.to_number(a[0], x));
  double r;
  switch (which(data)) {
    case M_ABS: r = std::fabs(x); break;
    case M_FLOOR: r = std::floor(x); break;
    case M_CEIL: r = std::ceil(x); break;
    case M_ROUND: {
      r = std::floor(x);
      if (x - r >= 0.5) r += 1;
      if (r == 0 && (x < 0 || (x == 0 && std::signbit(x)))) r = -0.0;
      break;
    }
    case M_TRUNC: r = std::trunc(x); break;
    case M_SIGN: r = x > 0 ? 1 : x < 0 ? -1 : x; break;
    case M_SQRT: r = std::sqrt(x); break;
    case M_CBRT:
      r = std::cbrt(x);
      if (std::isfinite(r) && r != 0) r -= (r * r * r - x) / (3 * r * r);  // one Newton step: libm's cbrt can be an ulp off
      break;
    case M_SIN: r = std::sin(x); break;
    case M_COS: r = std::cos(x); break;
    case M_TAN: r = std::tan(x); break;
    case M_ASIN: r = std::asin(x); break;
    case M_ACOS: r = std::acos(x); break;
    case M_ATAN: r = std::atan(x); break;
    case M_EXP: r = std::exp(x); break;
    case M_LOG: r = std::log(x); break;
    case M_LOG2: r = std::log2(x); break;
    case M_LOG10: r = std::log10(x); break;
    case M_FROUND: r = static_cast<float>(x); break;
    case M_EXPM1: r = std::expm1(x); break;
    case M_LOG1P: r = std::log1p(x); break;
    case M_SINH: r = std::sinh(x); break;
    case M_COSH: r = std::cosh(x); break;
    case M_TANH: r = std::tanh(x); break;
    case M_ASINH: r = std::asinh(x); break;
    case M_ACOSH: r = std::acosh(x); break;
    case M_ATANH: r = std::atanh(x); break;
    default: {
      std::int32_t n;
      TRY(I.to_int32(a[0], n));
      std::uint32_t u = static_cast<std::uint32_t>(n);
      int c = 0;
      while (c < 32 && !(u & 0x80000000u)) u <<= 1, c++;
      r = c;
    }
  }
  return NRes::ret(Value::number(r));
}

// max (data null) and min.
FN(math_minmax) {
  StateImpl& I = *S.I;
  bool is_min = data != nullptr;
  double r = is_min ? INFINITY : -INFINITY;
  bool nan = false;
  for (int i = 0; i < a.argc; i++) {
    double x;
    TRY(I.to_number(a.argv[i], x));
    if (x != x) nan = true;
    else if (is_min ? (x < r || (x == 0 && r == 0 && std::signbit(x))) : (x > r || (x == 0 && r == 0 && !std::signbit(x)))) r = x;
  }
  return NRes::ret(Value::number(nan ? NAN : r));
}

FN(math_binary) {
  StateImpl& I = *S.I;
  double x, y;
  TRY(I.to_number(a[0], x));
  TRY(I.to_number(a[1], y));
  switch (which(data)) {
    case 0: {
      if (y != y) return NRes::ret(Value::number(NAN));
      if (y == 0) return NRes::ret(Value::number(1));
      if ((x == 1 || x == -1) && std::isinf(y)) return NRes::ret(Value::number(NAN));
      return NRes::ret(Value::number(std::pow(x, y)));
    }
    case 1: return NRes::ret(Value::number(std::atan2(x, y)));
    default: {
      std::int32_t p, q;
      TRY(I.to_int32(a[0], p));
      TRY(I.to_int32(a[1], q));
      return NRes::ret(Value::number(static_cast<std::int32_t>(static_cast<std::uint32_t>(p) * static_cast<std::uint32_t>(q))));
    }
  }
}

FN(math_hypot) {
  StateImpl& I = *S.I;
  double r = 0;
  bool inf = false;
  for (int i = 0; i < a.argc; i++) {
    double x;
    TRY(I.to_number(a.argv[i], x));
    inf |= std::isinf(x);
    r = std::hypot(r, x);
  }
  return NRes::ret(Value::number(inf ? HUGE_VAL : r));
}

FN(math_random) {
  std::uint64_t& x = S.I->rng;  // xorshift64*
  x ^= x >> 12;
  x ^= x << 25;
  x ^= x >> 27;
  return NRes::ret(Value::number(static_cast<double>((x * 0x2545f4914f6cdd1dull) >> 11) / 9007199254740992.0));
}

// ---- JSON ----

namespace {

struct JsonOut {
  StateImpl& I;
  std::u16string out, gap;
  std::vector<Object*> stack;

  void quote(std::u16string_view s) {
    out.push_back('"');
    for (std::size_t i = 0; i < s.size(); i++) {
      std::size_t run = i;
      while (run < s.size() && s[run] >= 0x20 && s[run] != '"' && s[run] != '\\' && (s[run] < 0xd800 || s[run] >= 0xe000)) run++;
      out.append(s, i, run - i);
      i = run;
      if (i == s.size()) break;
      char16_t c = s[i];
      switch (c) {
        case '"': out += u"\\\""; break;
        case '\\': out += u"\\\\"; break;
        case '\b': out += u"\\b"; break;
        case '\f': out += u"\\f"; break;
        case '\n': out += u"\\n"; break;
        case '\r': out += u"\\r"; break;
        case '\t': out += u"\\t"; break;
        default: {
          bool lone = (c >= 0xdc00 && c < 0xe000) || (c >= 0xd800 && c < 0xdc00 && !(i + 1 < s.size() && s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000));
          if (c >= 0xd800 && c < 0xdc00 && !lone) {
            out.push_back(c);
            out.push_back(s[++i]);
          } else if (c < 0x20 || lone) {
            char buf[8];
            snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
            for (char* p = buf; *p; p++) out.push_back(*p);
          } else {
            out.push_back(c);
          }
        }
      }
    }
    out.push_back('"');
  }

  void newline(std::size_t depth) {
    if (gap.empty()) return;
    out.push_back('\n');
    for (std::size_t i = 0; i < depth; i++) out += gap;
  }

  // Writes V; WROTE is false when V has no JSON form (undefined, a function, a symbol).
  bool value(Value v, bool& wrote, Value key) {
    wrote = true;
    if (v.t == T_OBJ || v.t == T_BIGINT) {
      Value f;
      if (!I.get(v, I.a_toJSON, f)) return false;
      if (I.is_callable(f)) {
        Str* ks;
        if (!I.to_str(key, ks)) return false;
        Value karg = sv(ks);
        if (!I.call(f, v, &karg, 1, v)) return false;
      }
    }
    if (v.t == T_OBJ) {
      Object* w = as_obj(v);
      if (w->cls == C_NUMBER) {
        double d;
        if (!I.to_number(v, d)) return false;
        v = Value::number(d);
      } else if (w->cls == C_STRING) {
        Str* t;
        if (!I.to_str(v, t)) return false;
        v = sv(t);
      } else if (w->cls == C_BOOLEAN || w->cls == C_BIGINT) {
        v = static_cast<Wrapper*>(w)->prim;
      }
    }
    switch (v.t) {
      case T_NULL: out += u"null"; return true;
      case T_BOOL: out += v.b ? u"true" : u"false"; return true;
      case T_NUM:
        if (!std::isfinite(v.n)) out += u"null";
        else if (!append_int(out, v.n)) out += I.num_to_str(v.n)->s.get();
        return true;
      case T_BIGINT: return I.throw_type("Do not know how to serialize a BigInt");
      case T_STR: quote(as_str(v)->s); return true;
      case T_OBJ: break;
      default: wrote = false; return true;
    }
    Object* o = as_obj(v);
    if (o->cls == C_FUNCTION) {
      wrote = false;
      return true;
    }
    if (!o->is_proxy && I.find_own(o, I.sym_rawjson)) {  // JSON.rawJSON's object: its text, as given
      out += as_str(I.get_data(o, I.intern_ascii("rawJSON")))->s.get();
      return true;
    }
    for (Object* s : stack)
      if (s == o) return I.throw_type("Converting circular structure to JSON");
    if (stack.size() > 400) return I.throw_error("RangeError", "JSON.stringify: the value nests too deeply");
    stack.push_back(o);
    std::size_t depth = stack.size();
    bool is_arr = o->cls == C_ARRAY;
    if (o->is_proxy && !I.is_array_deep(v, is_arr)) return false;
    if (is_arr) {
      Value lv;
      double len;
      if (!I.get(v, I.a_length, lv) || !I.to_integer(lv, len)) return false;
      out.push_back('[');
      for (std::size_t i = 0; i < static_cast<std::size_t>(len); i++) {
        if (i) out.push_back(',');
        newline(depth);
        bool w;
        Value e;
        const Array* a = o->cls == C_ARRAY && !o->is_proxy ? static_cast<Array*>(o) : nullptr;  // looked at each time: a toJSON can change it
        if (a && i < a->elems.size() && !a->elems[i].is_uninit()) e = a->elems[i];
        else if (I.get_prop(v, I.key_index(static_cast<std::uint32_t>(i)), e) < 0) return false;
        if (!value(e, w, Value::number(static_cast<double>(i)))) return false;
        if (!w) out += u"null";
      }
      if (len > 0) newline(depth - 1);
      out.push_back(']');
    } else {
      Values keys;
      if (!I.own_keys(o, keys, true, true, false)) return false;
      out.push_back('{');
      bool any = false;
      std::size_t at = 0;  // the keys come in the order of the properties, but for indices and what a toJSON changes
      for (Value k : keys) {
        Value e;
        if (!o->is_proxy && at < o->props.size() && o->props[at].key == k.p && !(o->props[at].flags & P_ACCESSOR)) e = o->props[at].v;
        else if (I.get_prop(v, I.key_of(as_str(k)), e) < 0) return false;
        at++;
        std::size_t mark = out.size();
        if (any) out.push_back(',');
        newline(depth);
        quote(as_str(k)->s);
        out.push_back(':');
        if (!gap.empty()) out.push_back(' ');
        bool w;
        if (!value(e, w, k)) return false;
        if (w) any = true;
        else out.resize(mark);
      }
      if (any) newline(depth - 1);
      out.push_back('}');
    }
    stack.pop_back();
    return true;
  }
};

struct JsonIn {
  StateImpl& I;
  std::u16string_view s;
  std::size_t i = 0;
  int depth = 0;
  bool records = false;  // value() also describes what it read: see json_records

  bool fail() {
    if (i >= s.size()) return I.throw_error("SyntaxError", "Unexpected end of JSON input");
    return I.throw_error("SyntaxError", "Unexpected token '%s' in JSON at position %u", utf16_to_utf8(s.substr(i, 1)).c_str(), static_cast<unsigned>(i));
  }
  void ws() {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
  }
  bool lit(const char16_t* w) {
    std::size_t n = std::char_traits<char16_t>::length(w);
    if (s.compare(i, n, w) != 0) return false;
    i += n;
    return true;
  }
  // Where the characters of a string from I on that stand for themselves end.
  std::size_t plain_end() const {
    std::size_t e = i;
    while (e < s.size() && s[e] != '"' && s[e] != '\\' && s[e] >= 0x20) e++;
    return e;
  }
  bool string(std::u16string& r) {
    i++;
    for (;;) {
      if (i >= s.size() || s[i] < 0x20) return fail();
      std::size_t from = i;
      i = plain_end();
      r.append(s, from, i - from);
      if (i >= s.size() || s[i] < 0x20) return fail();
      char16_t c = s[i++];
      if (c == '"') return true;
      if (i >= s.size()) return fail();
      c = s[i++];
      switch (c) {
        case '"': case '\\': case '/': r.push_back(c); break;
        case 'b': r.push_back('\b'); break;
        case 'f': r.push_back('\f'); break;
        case 'n': r.push_back('\n'); break;
        case 'r': r.push_back('\r'); break;
        case 't': r.push_back('\t'); break;
        case 'u': {
          unsigned cp = 0;
          for (int k = 0; k < 4; k++, i++) {
            char16_t h = i < s.size() ? s[i] : 0;
            int d = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
            if (d < 0) return fail();
            cp = cp * 16 + d;
          }
          r.push_back(static_cast<char16_t>(cp));
          break;
        }
        default: i--; return fail();
      }
    }
  }
  bool value(Value& out, Value* rec = nullptr) {
    ws();
    std::size_t begin = i;
    Value inner, *sub = records ? &inner : nullptr, kids;
    if (i >= s.size()) return fail();
    if (++depth > 400) return I.throw_error("RangeError", "JSON.parse: the text nests too deeply");
    char16_t c = s[i];
    bool ok = true;
    if (c == '{') {
      Object* o = I.new_object();
      out = ov(o);
      if (sub) kids = ov(I.new_object(nullptr));
      i++;
      ws();
      if (i < s.size() && s[i] == '}') {
        i++;
      } else {
        for (;;) {
          ws();
          if (i >= s.size() || s[i] != '"') return fail();
          Str* k;
          Value v;
          i++;
          std::size_t end = plain_end();
          if (end < s.size() && s[end] == '"') {
            k = I.intern(std::u16string_view(s).substr(i, end - i));
            i = end + 1;
          } else {
            i--;
            std::u16string text;
            if (!string(text)) return false;
            k = I.intern(text);
          }
          ws();
          if (i >= s.size() || s[i] != ':') return fail();
          i++;
          if (!value(v, sub)) return false;
          Key key = I.key_of(k);
          if (!I.add_known(o, k, v) && !I.define_own(o, key, v, P_DATA)) return false;
          if (sub && !I.define_own(as_obj(kids), key, inner, P_DATA)) return false;
          ws();
          if (i < s.size() && s[i] == ',') {
            i++;
            continue;
          }
          if (i < s.size() && s[i] == '}') {
            i++;
            break;
          }
          return fail();
        }
      }
    } else if (c == '[') {
      Array* arr = I.new_array();
      out = ov(arr);
      if (sub) kids = ov(I.new_array());
      i++;
      ws();
      if (i < s.size() && s[i] == ']') {
        i++;
      } else {
        for (;;) {
          Value v;
          if (!value(v, sub)) return false;
          arr->elems.push_back(v);
          if (sub) static_cast<Array*>(as_obj(kids))->elems.push_back(inner);
          ws();
          if (i < s.size() && s[i] == ',') {
            i++;
            continue;
          }
          if (i < s.size() && s[i] == ']') {
            i++;
            break;
          }
          return fail();
        }
      }
    } else if (c == '"') {
      std::u16string r;
      ok = string(r);
      if (ok) out = sv(I.new_str(std::move(r)));
    } else if (lit(u"true")) {
      out = Value::boolean(true);
    } else if (lit(u"false")) {
      out = Value::boolean(false);
    } else if (lit(u"null")) {
      out = Value::null();
    } else {
      std::size_t b = i;
      std::size_t e = i + (s[i] == '-');
      std::uint64_t whole = 0;
      while (e < s.size() && s[e] >= '0' && s[e] <= '9' && e - i < 16) whole = whole * 10 + (s[e++] - '0');
      bool plain = e > i + (s[i] == '-') && e - i < 16 && (s[i + (s[i] == '-')] != '0' || e == i + (s[i] == '-') + 1) &&
                   (e == s.size() || (s[e] != '.' && s[e] != 'e' && s[e] != 'E' && !(s[e] >= '0' && s[e] <= '9')));
      if (plain) {  // an integer that a double holds
        out = Value::number(s[i] == '-' ? -static_cast<double>(whole) : static_cast<double>(whole));
        i = e;
      } else {
        std::string t;
        if (i < s.size() && s[i] == '-') t.push_back('-'), i++;
        std::size_t d0 = i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') t.push_back(static_cast<char>(s[i++]));
        if (i == d0 || (i - d0 > 1 && s[d0] == '0')) {
          i = i == d0 ? i : d0 + 1;
          if (i == b && i < s.size()) return fail();
          return fail();
        }
        if (i < s.size() && s[i] == '.') {
          t.push_back('.'), i++;
          std::size_t f0 = i;
          while (i < s.size() && s[i] >= '0' && s[i] <= '9') t.push_back(static_cast<char>(s[i++]));
          if (i == f0) return fail();
        }
        if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
          t.push_back('e'), i++;
          if (i < s.size() && (s[i] == '+' || s[i] == '-')) t.push_back(static_cast<char>(s[i++]));
          std::size_t e0 = i;
          while (i < s.size() && s[i] >= '0' && s[i] <= '9') t.push_back(static_cast<char>(s[i++]));
          if (i == e0) return fail();
        }
        out = Value::number(strtod(t.c_str(), nullptr));
      }
    }
    depth--;
    if (rec && ok) {
      Array* r = I.new_array(3);
      r->elems[0] = out;
      r->elems[1] = out.t == T_OBJ ? Value() : sv(I.new_str(s.substr(begin, i - begin)));
      r->elems[2] = kids;
      *rec = ov(r);
    }
    return ok;
  }
};

}  // namespace

bool StateImpl::json_stringify(Value v, Value indent, Value& out) {
  JsonOut J{*this, {}, {}, {}};
  if (indent.t == T_NUM) J.gap.assign(static_cast<std::size_t>(std::max(0.0, std::min(10.0, std::trunc(indent.n)))), ' ');
  else if (indent.t == T_STR) J.gap = as_str(indent)->s.substr(0, 10);
  bool wrote;
  if (!J.value(v, wrote, sv(intern_ascii("")))) return false;
  out = wrote ? sv(new_str(std::move(J.out))) : Value();
  return true;
}

bool StateImpl::json_parse(Str* text, Value& out) {
  JsonIn J{*this, text->s};
  if (!J.value(out)) return false;
  J.ws();
  if (J.i < text->s.size()) return J.fail();
  return true;
}

// The prelude's jsonRecords(text): [the value, its source text when it is a primitive, the records of its parts].
FN(json_records) {
  StateImpl& I = *S.I;
  Str* s;
  TRY(I.to_str(a[0], s));
  JsonIn J{I, s->s};
  J.records = true;
  Value v, rec;
  TRY(J.value(v, &rec));
  J.ws();
  if (J.i < s->s.size()) {
    J.fail();
    return NRes::err();
  }
  return NRes::ret(rec);
}

FN(json_stringify_fn) {
  Value r;
  TRY(S.I->json_stringify(a[0], a[2], r));
  return NRes::ret(r);
}

// JSON.rawJSON(text): a frozen object that stands for TEXT (a primitive's JSON) when serialized.
FN(json_raw) {
  StateImpl& I = *S.I;
  Str* s;
  TRY(I.to_str(a[0], s));
  std::u16string_view t = s->s;
  auto space = [](char16_t c) { return c == 9 || c == 10 || c == 13 || c == 32; };
  if (t.empty() || space(t.front()) || space(t.back())) return S.error("SyntaxError", "JSON.rawJSON: the text is empty or has white space at an end");
  Value v;
  TRY(I.json_parse(s, v));
  if (v.t == T_OBJ) return S.error("SyntaxError", "JSON.rawJSON: the text is an object or an array");
  Object* o = I.new_object(nullptr);
  I.add_prop(o, I.intern_ascii("rawJSON"), sv(s), P_ENUM);
  I.add_prop(o, I.sym_rawjson, Value::boolean(true), 0);
  o->extensible = false;
  return NRes::ret(ov(o));
}

FN(json_is_raw) {
  StateImpl& I = *S.I;
  return NRes::ret(Value::boolean(a[0].t == T_OBJ && !as_obj(a[0])->is_proxy && I.find_own(as_obj(a[0]), I.sym_rawjson)));
}

FN(json_parse_fn) {
  StateImpl& I = *S.I;
  Str* s;
  Value r;
  TRY(I.to_str(a[0], s));
  TRY(I.json_parse(s, r));
  return NRes::ret(r);
}

void init_lib_text(StateImpl& I) {
  auto def = [&](Object* o, const char* name, NativeFn fn, int length, void* data = nullptr) {
    I.set_data(o, name, ov(I.new_native(name, fn, length, data)), P_WRITABLE | P_CONFIG);
  };
  I.string_proto = I.new_wrapper(C_STRING, I.object_proto, sv(I.a_empty));
  I.number_proto = I.new_wrapper(C_NUMBER, I.object_proto, Value::number(0));
  I.boolean_proto = I.new_wrapper(C_BOOLEAN, I.object_proto, Value::boolean(false));
  I.symbol_proto = I.new_object();

  Function* string = def_ctor(I, "String", string_ctor, 1, I.string_proto);
  def(string, "fromCharCode", string_fromCharCode, 1);
  def(string, "fromCodePoint", string_fromCharCode, 1, num(1));
  Object* sp = I.string_proto;
  def(sp, "toString", string_toString, 0);
  def(sp, "valueOf", string_toString, 0);
  def(sp, "charAt", string_charAt, 1, num(0));
  def(sp, "charCodeAt", string_charAt, 1, num(1));
  def(sp, "codePointAt", string_charAt, 1, num(2));
  def(sp, "at", string_charAt, 1, num(3));
  def(sp, "indexOf", string_indexOf, 1, num(0));
  def(sp, "lastIndexOf", string_indexOf, 1, num(1));
  def(sp, "includes", string_indexOf, 1, num(2));
  def(sp, "startsWith", string_indexOf, 1, num(3));
  def(sp, "endsWith", string_indexOf, 1, num(4));
  def(sp, "slice", string_slice, 2, num(0));
  def(sp, "substring", string_slice, 2, num(1));
  def(sp, "substr", string_slice, 2, num(2));
  def(sp, "toLowerCase", string_case, 0);
  def(sp, "toUpperCase", string_case, 0, num(1));
  def(sp, "toLocaleLowerCase", string_case, 0);
  def(sp, "toLocaleUpperCase", string_case, 0, num(1));
  if (unicode_tables()) def(sp, "normalize", string_normalize, 0);
  def(sp, "trim", string_trim, 0, num(3));
  def(sp, "trimStart", string_trim, 0, num(1));
  def(sp, "trimEnd", string_trim, 0, num(2));
  I.set_data(sp, "trimLeft", I.get_data(sp, I.intern_ascii("trimStart")));  // Annex B: the same functions
  I.set_data(sp, "trimRight", I.get_data(sp, I.intern_ascii("trimEnd")));
  def(sp, "split", string_split, 2);
  def(sp, "repeat", string_repeat, 1);
  def(sp, "padStart", string_pad, 1);
  def(sp, "padEnd", string_pad, 1, num(1));
  def(sp, "concat", string_concat, 1);
  def(sp, "replace", string_replace, 2);
  def(sp, "replaceAll", string_replace, 2, num(1));
  def(sp, "localeCompare", string_localeCompare, 1);
  I.string_values = ov(I.new_native("[Symbol.iterator]", string_iter, 0));
  I.perm.push_back(I.string_values.p);
  I.add_prop(sp, I.sym_iterator, I.string_values, P_WRITABLE | P_CONFIG);

  Function* number = def_ctor(I, "Number", number_ctor, 1, I.number_proto);
  def(number, "isInteger", number_is, 1, num(0));
  def(number, "isSafeInteger", number_is, 1, num(1));
  def(number, "isFinite", number_is, 1, num(2));
  def(number, "isNaN", number_is, 1, num(3));
  struct {
    const char* name;
    double v;
  } consts[] = {{"MAX_SAFE_INTEGER", 9007199254740991.0}, {"MIN_SAFE_INTEGER", -9007199254740991.0}, {"MAX_VALUE", 1.7976931348623157e308},
                {"MIN_VALUE", 5e-324},                    {"EPSILON", 2.220446049250313e-16},        {"POSITIVE_INFINITY", INFINITY},
                {"NEGATIVE_INFINITY", -INFINITY},         {"NaN", NAN}};
  for (auto& c : consts) I.set_data(number, c.name, Value::number(c.v), 0);
  def(I.number_proto, "toString", number_toString, 1);
  def(I.number_proto, "toLocaleString", number_toString, 0);
  def(I.number_proto, "toFixed", number_toFixed, 1);
  def(I.number_proto, "toPrecision", number_toPrecision, 1);
  def(I.number_proto, "toExponential", number_toExponential, 1);
  def(I.number_proto, "valueOf", number_valueOf, 0);
  Value parse_float = ov(I.new_native("parseFloat", global_parseFloat, 1)), parse_int = ov(I.new_native("parseInt", global_parseInt, 2));
  I.set_data(number, "parseFloat", parse_float);
  I.set_data(number, "parseInt", parse_int);
  I.set_data(I.global, "parseFloat", parse_float);
  I.set_data(I.global, "parseInt", parse_int);
  def(I.global, "isNaN", global_isNaN, 1);
  def(I.global, "isFinite", global_isNaN, 1, num(1));

  def_ctor(I, "Boolean", boolean_ctor, 1, I.boolean_proto);
  def(I.boolean_proto, "toString", boolean_toString, 0);
  def(I.boolean_proto, "valueOf", boolean_toString, 0, num(1));

  def(I.symbol_proto, "toString", symbol_toString, 0);
  def(I.symbol_proto, "valueOf", symbol_toString, 0, num(2));
  I.def_getter(I.symbol_proto, "description", symbol_toString);
  static_cast<Function*>(as_obj(static_cast<Accessor*>(I.find_own(I.symbol_proto, I.intern_ascii("description"))->v.p)->get))->data = num(1);

  Object* math = I.new_object();
  I.set_data(I.global, "Math", ov(math));
  struct {
    const char* name;
    double v;
  } mconsts[] = {{"PI", 3.141592653589793}, {"E", 2.718281828459045},      {"LN2", 0.6931471805599453},   {"LN10", 2.302585092994046},
                 {"LOG2E", 1.4426950408889634}, {"LOG10E", 0.4342944819032518}, {"SQRT2", 1.4142135623730951}, {"SQRT1_2", 0.7071067811865476}};
  for (auto& c : mconsts) I.set_data(math, c.name, Value::number(c.v), 0);
  struct {
    const char* name;
    MathFn f;
  } unary[] = {{"abs", M_ABS},     {"floor", M_FLOOR}, {"ceil", M_CEIL},   {"round", M_ROUND},   {"trunc", M_TRUNC},   {"sign", M_SIGN},
               {"sqrt", M_SQRT},   {"cbrt", M_CBRT},   {"sin", M_SIN},     {"cos", M_COS},       {"tan", M_TAN},       {"asin", M_ASIN},
               {"acos", M_ACOS},   {"atan", M_ATAN},   {"exp", M_EXP},     {"log", M_LOG},       {"log2", M_LOG2},     {"log10", M_LOG10},
               {"fround", M_FROUND}, {"clz32", M_CLZ32}, {"expm1", M_EXPM1}, {"log1p", M_LOG1P},   {"sinh", M_SINH},     {"cosh", M_COSH},
               {"tanh", M_TANH},   {"asinh", M_ASINH}, {"acosh", M_ACOSH}, {"atanh", M_ATANH}};
  for (auto& u : unary) def(math, u.name, math_unary, 1, num(u.f));
  def(math, "max", math_minmax, 2);
  def(math, "min", math_minmax, 2, num(1));
  def(math, "pow", math_binary, 2, num(0));
  def(math, "atan2", math_binary, 2, num(1));
  def(math, "imul", math_binary, 2, num(2));
  def(math, "hypot", math_hypot, 2);
  def(math, "random", math_random, 0);

  Object* json = I.new_object();
  I.set_data(I.global, "JSON", ov(json));
  def(json, "stringify", json_stringify_fn, 3);
  def(json, "parse", json_parse_fn, 2);
  I.set_data(I.generics, "jsonRecords", ov(I.new_native("jsonRecords", json_records, 1)));
  def(json, "rawJSON", json_raw, 1);
  def(json, "isRawJSON", json_is_raw, 1);
}

}  // namespace js
}  // namespace nfcast
