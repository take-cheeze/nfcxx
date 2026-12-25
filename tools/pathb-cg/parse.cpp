// The IL's text: its split into functions and the rest, the aggregate types, and a function in SSA form.
#include <cstdlib>
#include <cstring>

#include "ir.h"

namespace cg {

static bool idc(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$' || c >= 0x80;
}

static uint32_t hashof(std::string_view s) {
  uint32_t h = 2166136261u;
  for (unsigned char c : s) h = (h ^ c) * 16777619u;
  return h ^ (h >> 15);
}

void Module::grow() {
  size_t n = hash_.empty() ? 1024 : hash_.size() * 2;
  hash_.assign(n, -1);
  for (size_t i = 0; i < syms.size(); i++) {
    size_t k = hashof(syms[i]) & (n - 1);
    while (hash_[k] >= 0) k = (k + 1) & (n - 1);
    hash_[k] = (int32_t)i;
  }
}

int32_t Module::sym(std::string_view s) {
  if (hash_.size() < 2 * (syms.size() + 1)) grow();
  size_t k = hashof(s) & (hash_.size() - 1);
  while (hash_[k] >= 0) {
    if (syms[hash_[k]] == s) return hash_[k];
    k = (k + 1) & (hash_.size() - 1);
  }
  hash_[k] = (int32_t)syms.size();
  syms.emplace_back(s);
  return hash_[k];
}

int32_t Module::findtype(std::string_view s) const {
  for (size_t i = types.size(); i-- > 0;)
    if (types[i].name == s) return (int32_t)i;
  throw Error{"unknown type :" + std::string(s)};
}

// The definitions are line by line: each starts at the first column, and a function ends at a line "}".
std::vector<Piece> split(std::string_view t) {
  std::vector<Piece> out;
  size_t i = 0, start = 0;
  while (i < t.size()) {
    size_t e = t.find('\n', i);
    if (e == t.npos) e = t.size();
    std::string_view line = t.substr(i, e - i);
    size_t f = t.npos;
    // (a "function" at the start of the line or behind linkage words, which are on its line or on lines before it)
    if (!line.empty() && (line[0] == 'f' || line[0] == 'e' || line[0] == 's')) {
      if (line.substr(0, 9) == "function ") f = 0;
      else if (line.substr(0, 7) == "export " || line.substr(0, 8) == "section ") {
        f = line.find(" function ");
        size_t q = line.find('$');
        if (f != t.npos && q != t.npos && f > q) f = t.npos;
      }
    }
    if (f == t.npos) {
      i = e + 1;
      continue;
    }
    size_t b = i;
    // linkage on lines of its own ("export\n", "section ...\n") belongs to the function
    while (b > start) {
      size_t p = b >= 2 ? t.rfind('\n', b - 2) : t.npos;
      p = p == t.npos ? 0 : p + 1;
      std::string_view prev = t.substr(p, b - 1 - p);
      if (p < start || !(prev == "export" || (prev.substr(0, 8) == "section " && prev.find('{') == prev.npos && prev.find(" data ") == prev.npos))) break;
      b = p;
    }
    size_t z = t.find("\n}", e == t.size() ? e : e - 1);
    if (z == t.npos) throw Error{"a function without an end"};
    z = t.find('\n', z + 1);
    z = z == t.npos ? t.size() : z + 1;
    if (b > start) out.push_back({t.substr(start, b - start), false, {}});
    size_t d = t.find('$', i);
    size_t n = d + 1;
    if (n < z && t[n] == '"') n = t.find('"', n + 1) + 1;
    else while (n < z && idc(t[n])) n++;
    out.push_back({t.substr(b, z - b), true, t.substr(d + 1, n - d - 1)});
    start = i = z;
  }
  if (start < t.size()) out.push_back({t.substr(start), false, {}});
  return out;
}

namespace {

struct Lexer {
  const char *p, *e;
  explicit Lexer(std::string_view s) : p(s.data()), e(s.data() + s.size()) {}

  void blanks() {
    while (p < e && (*p == ' ' || *p == '\t')) p++;
    if (p < e && *p == '#')
      while (p < e && *p != '\n') p++;
  }
  void lines() {
    for (;;) {
      blanks();
      if (p < e && *p == '\n') p++;
      else return;
    }
  }
  bool eat(char c) {
    blanks();
    if (p < e && *p == c) {
      p++;
      return true;
    }
    return false;
  }
  void need(char c) {
    if (!eat(c)) fail(std::string("'") + c + "' expected");
  }
  [[noreturn]] void fail(std::string s) {
    const char *z = p;
    while (z < e && *z != '\n' && z - p < 60) z++;
    throw Error{s + " at: " + std::string(p, z)};
  }
  char peek() {
    blanks();
    return p < e ? *p : '\0';
  }
  std::string_view word() {
    blanks();
    const char *b = p;
    while (p < e && idc((unsigned char)*p)) p++;
    if (b == p) fail("a word expected");
    return {b, (size_t)(p - b)};
  }
  std::string_view name() {   // after a sigil: "quoted" with its quotes, or a word
    if (p < e && *p == '"') return quoted();
    return word();
  }
  std::string_view quoted() {
    blanks();
    const char *b = p;
    if (p >= e || *p != '"') fail("a string expected");
    for (p++; p < e && *p != '"'; p++)
      if (*p == '\\') p++;
    if (p >= e) fail("unterminated string");
    p++;
    return {b, (size_t)(p - b)};
  }
  int64_t number() {
    blanks();
    bool neg = p < e && *p == '-';
    if (neg) p++;
    if (p >= e || *p < '0' || *p > '9') fail("a number expected");
    uint64_t v = 0;
    while (p < e && *p >= '0' && *p <= '9') v = v * 10 + (uint64_t)(*p++ - '0');
    return (int64_t)(neg ? 0 - v : v);
  }
};

constexpr uint32_t key(const char *s, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
  return h;
}
constexpr uint32_t operator""_k(const char *s, size_t n) { return key(s, n); }

struct Names {   // the temporaries' or blocks' names of a function
  std::vector<std::pair<std::string_view, int32_t>> h{256};
  size_t n = 0;
  int32_t *find(std::string_view s) {
    if (n * 2 >= h.size()) {
      std::vector<std::pair<std::string_view, int32_t>> o(h.size() * 4);
      o.swap(h);
      for (auto &x : o)
        if (!x.first.empty()) *slot(x.first) = x;
    }
    auto *x = slot(s);
    if (x->first.empty()) {
      *x = {s, 0};
      n++;
    }
    return &x->second;
  }
  std::pair<std::string_view, int32_t> *slot(std::string_view s) {
    size_t k = hashof(s) & (h.size() - 1);
    while (!h[k].first.empty() && h[k].first != s) k = (k + 1) & (h.size() - 1);
    return &h[k];
  }
};

struct Parser {
  Module &m;
  Lexer lx;
  Fn f;
  Names tmps, blks;
  int cur = -1;
  Parser(Module &mod, std::string_view s) : m(mod), lx(s) {}

  Ref tmpref(std::string_view s) {
    int32_t *x = tmps.find(s);
    if (*x == 0) *x = f.newtmp(None);
    return *x;
  }
  int32_t block() {
    lx.need('@');
    int32_t *x = blks.find(lx.word());
    if (*x == 0) {
      f.blk.emplace_back();
      *x = (int32_t)f.blk.size();
    }
    return *x - 1;
  }
  Ref ref() {
    char c = lx.peek();
    if (c == '%') {
      lx.p++;
      return tmpref(lx.word());
    }
    Con k;
    if (c == '-' || (c >= '0' && c <= '9')) {
      k.v = lx.number();
      return f.addcon(k);
    }
    if ((c == 's' || c == 'd') && lx.p + 1 < lx.e && lx.p[1] == '_') {
      std::string t;
      const char *q = lx.p + 2;
      while (q < lx.e && *q != ' ' && *q != ',' && *q != '\n' && *q != ')' && *q != '\t') t += *q++;
      lx.p = q;
      if (c == 's') {
        float x = strtof(t.c_str(), nullptr);
        uint32_t u;
        memcpy(&u, &x, 4);
        k.v = u;
      } else {
        double x = strtod(t.c_str(), nullptr);
        memcpy(&k.v, &x, 8);
      }
      return f.addcon(k);
    }
    while (c != '$') {
      std::string_view w = lx.word();
      if (w == "extern") k.ext = true;
      else if (w == "thread") k.thread = true;
      else lx.fail("an operand expected");
      c = lx.peek();
    }
    lx.p++;
    k.sym = m.sym(lx.name());
    if (m.opt.words()) {
      if (k.thread && !m.opt.emutls()) throw Refuse{"thread-local symbols"};
      k.ext = false;   // (the linker has it)
    }
    if (k.thread && m.opt.apple) return tlv(k.sym);
    if (k.thread && m.opt.pic) k.ext = true;
    return f.addcon(k);
  }
  Ref tlv(int32_t sym) {   // (a call; the optimizer leaves one of those that another dominates)
    f.leaf = false;
    Ref r = op(Tlv, L, 0, 0);
    f.blk[cur].ins.back().aux = sym;
    return r;
  }
  // a class, or an aggregate type (*type)
  int8_t narrow = 0;   // of the last one (Arg::narrow)
  uint8_t cls(int32_t *type) {
    *type = -1;
    narrow = 0;
    if (lx.peek() == ':') {
      lx.p++;
      *type = m.findtype(lx.word());
      return m.opt.ptr();
    }
    std::string_view w = lx.word();
    if (w == "w") return W;
    if (w == "sb" || w == "ub" || w == "sh" || w == "uh") {
      narrow = (int8_t)((w[1] == 'b' ? 1 : 2) * (w[0] == 's' ? -1 : 1));
      return W;
    }
    if (w == "l") return L;
    if (w == "s") return S;
    if (w == "d") return D;
    lx.fail("a class expected");
  }
  Ref widen(Ref r, int8_t n) {   // Apple's, i386's and csky's callers and callees extend what they pass and return
    if (!n || !(m.opt.apple || m.opt.words())) return r;
    r = op(Ext, W, r, 0);
    f.blk[cur].ins.back().size = (uint8_t)(n < 0 ? -n : n);
    f.blk[cur].ins.back().sign = n < 0;
    return r;
  }
  int8_t retnarrow = 0;
  void define(Ref r, uint8_t c, int32_t b, int32_t i) {
    Tmp &t = f.tmp[r];
    if (t.cls != None) {
      if (t.cls != c) throw Refuse{"a temporary of two classes"};
      f.again.push_back(r);
    }
    t.cls = c;
    t.blk = b;
    t.ins = i;
  }
  void header() {
    for (;;) {
      lx.lines();
      std::string_view w = lx.word();
      if (w == "export") f.exported = true;
      else if (w == "section") {
        f.sec = lx.quoted();
        if (lx.peek() == '"') f.secflags = lx.quoted();
      } else if (w == "function") break;
      else lx.fail("function expected");
    }
    if (lx.peek() != '$') f.ret = cls(&f.rettype), retnarrow = narrow;
    lx.need('$');
    f.name = lx.name();
    lx.need('(');
    while (!lx.eat(')')) {
      if (lx.peek() == '.') {
        f.variadic = true;
        lx.p += 3;
      } else {
        Param q{m.opt.ptr(), -1, 0, false, 0};
        if (lx.peek() == 'e') {
          if (m.opt.ia32) throw Refuse{"an environment"};
          lx.word();
          q.env = true;
        } else
          q.cls = cls(&q.type), q.narrow = narrow;
        lx.need('%');
        q.r = tmpref(lx.word());
        define(q.r, q.cls, 0, -1);
        f.params.push_back(q);
      }
      lx.eat(',');
    }
    lx.lines();
    lx.need('{');
  }
  // Ends the block cur with a jump on R (to the first when it is not 0) to two new blocks, or without R to one: their numbers
  // follow each other. The place of the block in the phis of others goes to what `cur` is at the end of the IL's block.
  std::vector<int32_t> seen, tail;
  int origin = -1;
  int32_t fresh() {
    int32_t b = (int32_t)f.blk.size();
    f.blk.emplace_back();
    seen.resize(b + 1);
    seen[b] = 1;
    auto from = mode(cur);
    mode(b) = from;
    return b;
  }
  void go(int32_t to) {
    f.blk[cur].jt = Jjmp;
    f.blk[cur].s1 = to;
    f.blk[cur].loc = loc;
  }
  void enter(int32_t b) {
    cur = b;
    if ((int32_t)tail.size() <= origin) tail.resize(origin + 1, -1);
    tail[origin] = b;
  }
  Ref op(uint8_t o, uint8_t c, Ref a, Ref b, Ref to = 0, uint8_t acls = None) {
    if (!to) to = f.newtmp(None);
    Ins &i = add(o, c, to);
    i.a = a;
    i.b = b;
    i.acls = acls == None ? c : acls;
    return to;
  }
  Ref read(uint8_t c, Ref at, uint8_t size, Ref to = 0) {
    to = op(Load, c, at, 0, to);
    f.blk[cur].ins.back().size = size;
    return to;
  }
  void write(Ref v, Ref at, uint8_t size) {
    Ins &i = add(Store, size == 8 ? L : W, 0);
    i.a = v;
    i.b = at;
    i.size = size;
  }
  // The next variadic argument: from the registers' save area while the offset is in it, else from the caller's stack.
  void vaarg(uint8_t c, Ref to) {
    Ref ap = ref();
    if (m.opt.words()) {
      int n = c == L || c == D ? 8 : 4;
      Ref p = read(W, ap, 4);
      if (m.opt.mips && n == 8) p = op(And, W, op(Add, W, p, f.number(7)), f.number(-8));   // (the EABI aligns them)
      write(op(Add, W, p, f.number(n)), ap, 4);
      read(c, p, n, to);
      return;
    }
    if (m.opt.arch == R64 || m.opt.apple || m.opt.win) {   // (all in one place: rv64's has the registers' area right below the stack's)
      Ref p = read(L, ap, 8);
      write(op(Add, L, p, f.number(8)), ap, 8);
      read(c, p, c == L || c == D ? 8 : 4, to);
      return;
    }
    bool fp = isfp(c), arm = m.opt.arch == A64;   // (its offsets go up to 0 from below, and are of the end of the area)
    Ref at = op(Add, L, ap, f.number((arm ? 24 : 0) + (fp ? 4 : 0)));
    Ref off = read(L, at, 4);
    f.blk[cur].ins.back().sign = arm;
    Ref in = op(Cmp, W, off, f.number(arm ? 0 : fp ? 176 : 48), 0, L);
    f.blk[cur].ins.back().cc = arm ? CcL : CcB;
    int32_t reg = fresh(), stk = fresh(), join = fresh();
    Blk &b = f.blk[cur];
    b.jt = Jnz, b.jarg = in, b.s1 = reg, b.s2 = stk, b.loc = loc;
    cur = reg;
    Ref r = op(Add, L, read(L, op(Add, L, ap, f.number(arm && !fp ? 8 : 16)), 8), off);
    write(op(Add, L, off, f.number(fp ? 16 : 8)), at, 4);
    go(join);
    cur = stk;
    Ref over = arm ? ap : op(Add, L, ap, f.number(8)), s = read(L, over, 8);
    write(op(Add, L, s, f.number(8)), over, 8);
    go(join);
    enter(join);
    Ref p = f.newtmp(None);
    define(p, L, cur, -1);
    f.blk[cur].phi.push_back({p, L, {reg, stk}, {r, s}});
    read(c, p, c == L || c == D ? 8 : 4, to);
  }
  // A float of class k as an unsigned long: what is 2^63 or more does not fit a signed one, whose conversion is then
  // negative, and has its low bits from that of the difference.
  void toulong(uint8_t k, Ref to) {
    Ref x = ref();
    Ref t = op(Ftosi, L, x, 0, 0, k), over = op(Sar, L, t, f.number(63));
    Ref less = op(Add, k, x, f.number(k == S ? 0xdf000000ll : (int64_t)0xc3e0000000000000ull));
    Ref u = op(Ftosi, L, less, 0, 0, k);
    op(Or, L, op(And, L, u, over), t, to);
  }
  // An unsigned long as a float: a large one is halved (its last bit stays, for the rounding), and the exponent goes up by 1.
  void fromulong(uint8_t c, Ref to) {
    Ref x = ref();
    uint8_t k = c == S ? W : L;
    Ref big = op(Shr, L, x, f.number(63));
    Ref h = op(Or, L, op(Shr, L, x, big), op(And, L, x, f.number(1)));
    Ref v = op(Cast, k, op(Sitof, c, h, 0, 0, L), 0, 0, c);
    op(Cast, c, op(Add, k, v, op(Shl, k, big, f.number(c == S ? 23 : 52))), 0, to, k);
  }

  // (an instruction in block cur)
  int32_t loc = 0;   // of the instructions that follow, up to the end of the block
  Ins &add(uint8_t op, uint8_t c, Ref to) {
    auto &v = f.blk[cur].ins;
    v.emplace_back();
    Ins &i = v.back();
    i.op = op;
    i.cls = c;
    i.to = to;
    i.loc = loc;
    if (to) define(to, c, cur, (int32_t)v.size() - 1);
    return i;
  }
  void unary(uint8_t op, uint8_t c, Ref to, uint8_t acls) {
    Ref a = ref();
    Ins &i = add(op, c, to);
    i.a = a;
    i.acls = acls;
  }
  void binary(uint8_t op, uint8_t c, Ref to) {
    Ref a = ref();
    lx.need(',');
    Ref b = ref();
    Ins &i = add(op, c, to);
    i.a = a;
    i.b = b;
    i.acls = c;
  }
  void load(uint8_t c, Ref to, uint8_t size, bool sign, uint8_t op = Load) {
    Ref a = ref();
    Ins &i = add(op, c, to);
    i.a = a;
    i.size = size;
    i.sign = sign;
  }
  void store(uint8_t size, uint8_t c) {
    Ref a = ref();
    lx.need(',');
    Ref b = ref();
    Ins &i = add(Store, c, 0);
    i.a = a;
    i.b = b;
    i.size = size;
  }
  void ext(uint8_t c, Ref to, uint8_t size, bool sign) {
    Ref a = ref();
    Ins &i = add(Ext, c, to);
    i.a = a;
    i.size = size;
    i.sign = sign;
  }
  void compare(std::string_view w, Ref to) {
    // c eq|ne|sge|...|uo then the arguments' class
    uint8_t ac;
    switch (w.back()) {
      case 'w': ac = W; break;
      case 'l': ac = L; break;
      case 's': ac = S; break;
      case 'd': ac = D; break;
      default: lx.fail("unknown instruction");
    }
    std::string_view k = w.substr(1, w.size() - 2);
    uint8_t cc;
    if (isfp(ac)) {
      if (k == "eq") cc = CcFE;
      else if (k == "ne") cc = CcFNE;
      else if (k == "ge") cc = CcAE;
      else if (k == "gt") cc = CcA;
      else if (k == "le") cc = CcBE;   // (the selection exchanges the arguments: an unordered pair sets the carry)
      else if (k == "lt") cc = CcB;
      else if (k == "o") cc = CcNP;
      else if (k == "uo") cc = CcP;
      else lx.fail("unknown comparison");
    } else {
      if (k == "eq") cc = CcE;
      else if (k == "ne") cc = CcNE;
      else if (k == "sge") cc = CcGE;
      else if (k == "sgt") cc = CcG;
      else if (k == "sle") cc = CcLE;
      else if (k == "slt") cc = CcL;
      else if (k == "uge") cc = CcAE;
      else if (k == "ugt") cc = CcA;
      else if (k == "ule") cc = CcBE;
      else if (k == "ult") cc = CcB;
      else lx.fail("unknown comparison");
    }
    binary(Cmp, rescls, to);
    f.blk[cur].ins.back().cc = cc;
    f.blk[cur].ins.back().acls = ac;
  }
  uint8_t rescls = W;

  void call(uint8_t c, int32_t type, Ref to) {
    CallInfo ci;
    ci.rettype = type;
    Ref callee = ref();
    lx.need('(');
    while (!lx.eat(')')) {
      if (lx.peek() == '.') {
        lx.p += 3;
        ci.variadic = true;
        ci.named = (int32_t)ci.args.size();
      } else if (lx.peek() == 'e' && lx.e - lx.p > 4 && !strncmp(lx.p, "env ", 4)) {
        if (m.opt.ia32) throw Refuse{"an environment"};
        lx.word();
        ci.env = ref();
      } else {
        Arg a;
        a.cls = cls(&a.type);
        a.narrow = narrow;
        a.r = widen(ref(), a.narrow);
        ci.args.push_back(a);
      }
      lx.eat(',');
    }
    f.leaf = false;
    f.calls.push_back(std::move(ci));
    Ins &i = add(Call, c, to);
    i.a = callee;
    i.aux = (int32_t)f.calls.size() - 1;
  }

  void instruction(std::string_view w, uint8_t c, int32_t type, Ref to) {
    rescls = c;
    if (m.opt.words() && c == L && w.substr(0, 5) == "alloc") throw Refuse{"the class of an address"};
    switch (key(w.data(), w.size())) {
      case "add"_k: return binary(Add, c, to);
      case "sub"_k: return binary(Sub, c, to);
      case "neg"_k: return unary(Neg, c, to, c);
      case "div"_k: return binary(Div, c, to);
      case "rem"_k: return binary(Rem, c, to);
      case "udiv"_k: return binary(Udiv, c, to);
      case "urem"_k: return binary(Urem, c, to);
      case "mul"_k: return binary(Mul, c, to);
      case "and"_k: return binary(And, c, to);
      case "or"_k: return binary(Or, c, to);
      case "xor"_k: return binary(Xor, c, to);
      case "sar"_k: return binary(Sar, c, to);
      case "shr"_k: return binary(Shr, c, to);
      case "shl"_k: return binary(Shl, c, to);
      case "xadd"_k: return binary(Xadd, c, to);
      case "cmpxchg0"_k: return binary(Cmpxchg0, c, to);
      case "cmpxchg1"_k: return binary(Cmpxchg1, c, to);
      case "vloadsb"_k: return load(c, to, 1, true, Vload);
      case "vloadub"_k: return load(c, to, 1, false, Vload);
      case "vloadsh"_k: return load(c, to, 2, true, Vload);
      case "vloaduh"_k: return load(c, to, 2, false, Vload);
      case "vloadsw"_k: return load(c, to, 4, true, Vload);
      case "vloaduw"_k: return load(c, to, 4, false, Vload);
      case "vload"_k: return load(c, to, c == L || c == D ? 8 : 4, false, Vload);
      case "loadsb"_k: return load(c, to, 1, true);
      case "loadub"_k: return load(c, to, 1, false);
      case "loadsh"_k: return load(c, to, 2, true);
      case "loaduh"_k: return load(c, to, 2, false);
      case "loadsw"_k: case "loadw"_k: return load(c, to, 4, true);
      case "loaduw"_k: return load(c, to, 4, false);
      case "loadl"_k: case "loads"_k: case "loadd"_k: case "load"_k: return load(c, to, c == L || c == D ? 8 : 4, false);
      case "extsb"_k: return ext(c, to, 1, true);
      case "extub"_k: return ext(c, to, 1, false);
      case "extsh"_k: return ext(c, to, 2, true);
      case "extuh"_k: return ext(c, to, 2, false);
      case "extsw"_k: return ext(c, to, 4, true);
      case "extuw"_k: return ext(c, to, 4, false);
      case "exts"_k: return unary(Exts, c, to, S);
      case "truncd"_k: return unary(Truncd, c, to, D);
      case "stosi"_k: return unary(Ftosi, c, to, S);
      case "dtosi"_k: return unary(Ftosi, c, to, D);
      case "stoui"_k: return c == L && m.opt.arch == X64 ? toulong(S, to) : unary(Ftoui, c, to, S);
      case "dtoui"_k: return c == L && m.opt.arch == X64 ? toulong(D, to) : unary(Ftoui, c, to, D);
      case "swtof"_k: return unary(Sitof, c, to, W);
      case "sltof"_k: return unary(Sitof, c, to, L);
      case "uwtof"_k: return unary(Uitof, c, to, W);
      case "ultof"_k: return m.opt.arch == X64 ? fromulong(c, to) : unary(Uitof, c, to, L);
      case "cast"_k: return unary(Cast, c, to, c == W ? S : c == L ? D : c == S ? W : L);
      case "copy"_k: return unary(Copy, c, to, c);
      case "alloc1"_k: case "alloc2"_k: case "alloc4"_k: return alloc(to, 4);
      case "alloc8"_k: return alloc(to, 8);
      case "alloc16"_k: return alloc(to, 16);
      case "call"_k: return call(c, type, to);
      case "vaarg"_k: return vaarg(c, to);
      case "ehptr"_k: case "ehsel"_k: {
        // (once in a pad: the registers are read at its start)
        uint8_t op = w == "ehptr" ? Ehptr : Ehsel;
        for (const Ins &i : f.blk[cur].ins)
          if (i.op == op) {
            Ref a = i.to;
            add(Copy, m.opt.ptr(), to).a = a;
            return;
          }
        add(op, m.opt.ptr(), to);
        return;
      }
    }
    if (w[0] == 'c' && w.size() >= 3) return compare(w, to);
    throw Refuse{"instruction " + std::string(w)};
  }
  void alloc(Ref to, uint8_t align) {
    unary(Alloc, m.opt.ptr(), to, m.opt.ptr());
    f.blk[cur].ins.back().size = align;
  }

  void line() {
    char c = lx.peek();
    if (c == '%') {
      lx.p++;
      Ref to = tmpref(lx.word());
      lx.need('=');
      int32_t type;
      uint8_t k = cls(&type);
      std::string_view w = lx.word();
      if (w == "phi") {
        Phi ph{to, k, {}, {}};
        do {
          ph.blk.push_back(block());
          int at = cur;
          cur = 0;   // (what makes the operand, if anything does, goes to the entry)
          Ref r = ref();
          cur = at;
          ph.arg.push_back(r);
        } while (lx.eat(','));
        define(to, k, cur, -1);
        f.blk[cur].phi.push_back(std::move(ph));
      } else
        instruction(w, k, type, to);
      return;
    }
    std::string_view w = lx.word();
    Blk *b = &f.blk[cur];
    switch (key(w.data(), w.size())) {
      case "storeb"_k: return store(1, W);
      case "storeh"_k: return store(2, W);
      case "storew"_k: return store(4, W);
      case "storel"_k: return store(8, L);
      case "stores"_k: return store(4, S);
      case "stored"_k: return store(8, D);
      case "call"_k: return call(W, -1, 0);
      case "blit"_k: {
        Ref a = ref();
        lx.need(',');
        Ref d = ref();
        lx.need(',');
        int64_t n = lx.number();
        Ins &i = add(Blit, L, 0);
        i.a = a;
        i.b = d;
        i.aux = (int32_t)n;
        return;
      }
      case "ret"_k:
        b->jt = Jret;
        if (lx.peek() != '\n') {
          Ref r = widen(ref(), retnarrow);
          f.blk[cur].jarg = r;
        }
        return;
      case "hlt"_k: b->jt = Jhlt; return;
      case "jmp"_k: {
        int32_t s = block();
        f.blk[cur].jt = Jjmp;
        f.blk[cur].s1 = s;
        return;
      }
      case "jnz"_k: {
        Ref r = ref();
        lx.need(',');
        int32_t s = block();
        lx.need(',');
        int32_t t = block();
        Blk &q = f.blk[cur];
        q.jt = Jnz;
        q.jarg = r;
        q.s1 = s;
        q.s2 = t;
        return;
      }
      case "jtab"_k: {
        Ref r = ref();
        lx.need(',');
        int32_t s = block();
        std::vector<int32_t> t;
        while (lx.eat(',')) t.push_back(block());
        Blk &q = f.blk[cur];
        q.jt = Jtab;
        q.jarg = r;
        q.s1 = s;
        q.tab = std::move(t);
        return;
      }
      case "dbgloc"_k: {
        std::pair<int32_t, int32_t> l{(int32_t)lx.number(), 0};
        if (lx.eat(',')) l.second = (int32_t)lx.number();
        if (f.locs.back() != l) f.locs.push_back(l);
        loc = (int32_t)f.locs.size() - 1;
        return;
      }
      case "vastart"_k: {
        if (!f.variadic) lx.fail("vastart outside of a variadic function");
        f.leaf = false;   // (its frame has the registers' save area)
        Ref a = ref();
        add(Vastart, L, 0).a = a;
        return;
      }
    }
    if (w.substr(0, 2) == "eh") return tables(w);
    throw Refuse{"instruction " + std::string(w)};
  }

  // The directives of the exception tables (3rd/qbe/parse.c describes them).
  std::vector<int32_t> nothrow;                       // callees that throw nothing
  std::vector<std::pair<uint8_t, int32_t>> unwind;    // by block: where the exceptions of its calls go, and the pad
  std::pair<uint8_t, int32_t> &mode(int32_t b) {
    if ((int32_t)unwind.size() <= b) unwind.resize(b + 1, {EhThrough, -1});
    return unwind[b];
  }
  Pad &pad(int32_t b) {
    if (f.blk[b].pad < 0) {
      f.blk[b].pad = (int32_t)f.pads.size();
      f.pads.emplace_back();
    }
    return f.pads[f.blk[b].pad];
  }
  bool digit() { return (lx.peek() >= '0' && lx.peek() <= '9') || lx.peek() == '-'; }
  int32_t id() {
    int64_t n = lx.number();
    if (n == 0 || n < -10000 || n > 1000000) lx.fail("a type id expected");
    return (int32_t)n;
  }
  void tables(std::string_view w) {
    if (w == "ehnothrow") {
      while (lx.peek() == '$') {
        lx.p++;
        nothrow.push_back(m.sym(lx.name()));
      }
      return;
    }
    f.ehtab = true;
    if (w == "ehtype") {
      int32_t i = id();
      if (i < 1) lx.fail("a type id expected");
      if ((int32_t)f.ehty.size() <= i) f.ehty.resize(i + 1);
      if (lx.peek() == '$') {
        lx.p++;
        f.ehty[i] = lx.name();
        if (f.ehty[i][0] == '"') throw Refuse{"a quoted typeinfo"};
      } else
        lx.number();
    } else if (w == "ehspec") {
      while (digit()) f.ehspec.push_back(id());
    } else if (w == "ehspecpad") {
      int32_t b = block(), k = id();
      auto &s = pad(b).specs;
      if (k < 1) lx.fail("the number of a list expected");
      if ((int32_t)s.size() < k) s.resize(k);
      while (digit()) s[k - 1].push_back(id());
    } else if (w == "ehnoexcept") {
      f.ehnoexc = true;
    } else if (w == "ehpad") {
      if (cur == 0) lx.fail("the entry block is no landing pad");
      Pad &p = pad(cur);
      p.on = true;
      p.clean = lx.number() != 0;
      while (digit()) p.act.push_back(id());
      mode(cur) = {EhTerm, -1};
    } else if (w == "ehunwind") {
      if (lx.peek() == '@') {
        int32_t b = block();
        mode(cur) = {EhPad, b};
      } else {
        lx.number();
        mode(cur) = {EhTerm, -1};
      }
    } else
      throw Refuse{"instruction " + std::string(w)};
  }
  // A call that a landing pad may follow ends its block, which has an edge to the pad: what the pad reads is then
  // live at the end of the call, and a value that is made behind the call is not one that the pad can have.
  void split_calls() {
    if (!f.ehtab) return;
    size_t n = f.blk.size();
    mode((int32_t)n - 1);
    std::vector<int32_t> last(n);
    bool any = false;
    for (size_t b = 0; b < n; b++) {
      last[b] = (int32_t)b;
      if (f.blk[b].pad >= 0 && !f.blk[b].phi.empty()) throw Refuse{"a phi in a landing pad"};
      f.blk[b].succs([&](int32_t s) { if (f.blk[s].pad >= 0) throw Refuse{"a jump to a landing pad"}; });
      for (size_t k = 0; k < f.blk[b].ins.size(); k++) {
        const Ins &i = f.blk[b].ins[k];
        if ((i.op == Ehptr || i.op == Ehsel) && f.blk[b].pad < 0) throw Refuse{"ehptr outside of the start of a landing pad"};
        if (i.op != Call) continue;
        CallInfo &c = f.calls[i.aux];
        c.eh = unwind[b].first == EhThrough && f.ehnoexc ? (uint8_t)EhTerm : unwind[b].first;
        if (i.a < 0 && f.con[~i.a].sym >= 0 && f.con[~i.a].v == 0)
          for (int32_t s : nothrow)
            if (s == f.con[~i.a].sym) c.eh = EhNever;
        any = any || c.eh == EhPad;
      }
    }
    if (!any) return;
    for (size_t b = 0; b < n; b++) {
      int32_t to = unwind[b].second;
      if (unwind[b].first != EhPad) continue;
      if (f.blk[to].pad < 0 || !f.pads[f.blk[to].pad].on) throw Error{"an unwind to a block that is no landing pad"};
      std::vector<Ins> v = std::move(f.blk[b].ins);
      int32_t q = (int32_t)b;
      f.blk[q].ins.clear();
      for (size_t k = 0; k < v.size(); k++) {
        f.blk[q].ins.push_back(v[k]);
        if (v[k].op == Ehptr || v[k].op == Ehsel) {
          if (q != (int32_t)b) throw Refuse{"ehptr behind a call"};
        }
        if (v[k].op != Call || f.calls[v[k].aux].eh != EhPad) continue;
        if (k + 1 == v.size() && f.blk[q].jt == Jhlt) {   // (it does not return)
          f.blk[q].eh = to;
          break;
        }
        int32_t x = (int32_t)f.blk.size();
        f.blk.emplace_back();
        Blk &p = f.blk[q], &r = f.blk[x];
        r.jt = p.jt, r.jarg = p.jarg, r.loc = p.loc, r.s1 = p.s1, r.s2 = p.s2, r.tab = std::move(p.tab);
        p.jt = Jjmp, p.jarg = 0, p.loc = v[k].loc, p.s1 = x, p.s2 = -1, p.tab.clear();
        p.eh = to;
        q = x;
      }
      last[b] = q;
    }
    for (Blk &b : f.blk)
      for (Phi &p : b.phi)
        for (int32_t &x : p.blk) x = last[x];
    for (size_t b = 0; b < f.blk.size(); b++)
      for (size_t k = 0; k < f.blk[b].ins.size(); k++)
        if (Ref r = f.blk[b].ins[k].to) f.tmp[r].blk = (int32_t)b, f.tmp[r].ins = (int32_t)k;
  }

  void body() {
    f.tmp.emplace_back();   // (no temporary has the number 0)
    header();
    for (;;) {
      lx.lines();
      if (lx.p >= lx.e) lx.fail("} expected");
      if (*lx.p == '}') break;
      if (*lx.p == '@') {
        int32_t b = block();
        if ((int32_t)seen.size() <= b) seen.resize(b + 1);
        if (seen[b]) lx.fail("a block defined twice");
        seen[b] = 1;
        if (cur < 0 && b != 0) throw Refuse{"the entry block"};
        if (cur >= 0 && f.blk[cur].jt == Jnone) {
          f.blk[cur].jt = Jjmp;
          f.blk[cur].s1 = b;
        }
        cur = origin = b;
        loc = 0;
      } else {
        if (cur < 0 || f.blk[cur].jt != Jnone) lx.fail("a label expected");
        line();
        if (f.blk[cur].jt != Jnone) f.blk[cur].loc = loc;
      }
      lx.blanks();
      if (lx.p < lx.e && *lx.p != '\n') lx.fail("the end of the line expected");
    }
    seen.resize(f.blk.size());
    for (size_t i = 0; i < f.blk.size(); i++)
      if (!seen[i] || f.blk[i].jt == Jnone) throw Error{"a block without a definition or an end in " + f.name};
    tail.resize(f.blk.size(), -1);
    for (Blk &b : f.blk)
      for (Phi &p : b.phi)
        for (int32_t &x : p.blk)
          if (tail[x] >= 0) x = tail[x];
    split_calls();
  }
};

uint32_t up(uint32_t n, uint32_t a) { return (n + a - 1) & ~(a - 1); }

void fields(Module &m, Lexer &lx, Type &t, uint32_t &size, uint32_t &align) {
  uint32_t off = 0;
  lx.lines();
  while (!lx.eat('}')) {
    uint32_t s, a;
    int32_t sub = -1;
    bool fp = false;
    if (lx.peek() == ':') {
      lx.p++;
      sub = m.findtype(lx.word());
      s = m.types[sub].size;
      a = m.types[sub].align;
      if (m.types[sub].dark) t.dark = true;
      if (m.types[sub].uni) t.uni = true;
    } else {
      std::string_view w = lx.word();
      s = w == "d" || w == "l" ? 8 : w == "s" || w == "w" ? 4 : w == "h" ? 2 : w == "b" ? 1 : 0;
      if (!s) lx.fail("a field expected");
      fp = w == "d" || w == "s";
      a = s;
    }
    if (m.opt.csky && a > 4) a = 4;
    if (a > align) align = a;
    off = up(off, a);
    lx.lines();
    int64_t n = lx.peek() >= '0' && lx.peek() <= '9' ? lx.number() : 1;
    for (int64_t i = 0; i < n; i++, off += s) {
      if (off >= 40) continue;   // (the classes matter to 16 bytes, on arm64 whether all are up to 4 floats)
      if (sub >= 0)
        for (auto &l : m.types[sub].leaves) t.leaves.push_back({off + l.off, l.size, l.fp});
      else t.leaves.push_back({off, s, fp});
    }
    lx.lines();
    lx.eat(',');
    lx.lines();
  }
  if (off > size) size = off;
}

}  // namespace

// The "type" definitions of a piece of text that is not a function (the rest of it is QBE's).
// The data, as QBE writes it (emit.c emitdat).
void emit_data(std::string_view text, std::string &o, const Options &opt) {
  const bool apple = opt.apple, elf = !apple && !opt.win;
  Lexer lx(text);
  auto num = [&](int64_t v) { o += std::to_string(v); };
  for (;;) {
    lx.lines();
    if (lx.p >= lx.e) return;
    bool exported = false, thread = false, common = false;
    std::string_view sec, flags, w;
    for (;; lx.lines()) {
      w = lx.word();
      if (w == "export") exported = true;
      else if (w == "thread") thread = true;
      else if (w == "common") common = true;
      else if (w == "section") {
        sec = lx.quoted();
        if (lx.peek() == '"') flags = lx.quoted();
      } else break;
    }
    if (w == "dbgfile") {
      lx.quoted();
      continue;
    }
    if (w == "type") {   // (parse_type has read it)
      while (lx.p < lx.e && *lx.p != '{') lx.p++;
      for (int depth = 0; lx.p < lx.e;) {
        char c = *lx.p++;
        if (c == '{') depth++;
        if (c == '}' && --depth == 0) break;
      }
      continue;
    }
    if (w != "data") lx.fail("data, type or function expected");
    if (thread && opt.win) lx.fail("a thread-local variable");   // (the emitter has them in its own way)
    lx.lines();
    lx.need('$');
    std::string_view name = lx.name();
    // csky: emulated thread-local storage: the variable is its first value, __emutls_t.NAME, and what says so, __emutls_v.NAME
    const bool emulated = thread && opt.emutls(), shown = exported;
    std::string own(name), first, control;
    if (emulated) {
      auto with = [&](const char *s) { return own[0] == '"' ? "\"" + (s + own.substr(1)) : s + own; };
      first = with("__emutls_t."), control = with("__emutls_v.");
      name = first;
      exported = thread = common = false;
      sec = flags = {};
    }
    lx.lines();
    lx.need('=');
    lx.lines();
    int64_t align = 8;
    if (lx.peek() == 'a') {
      if (lx.word() != "align") lx.fail("align expected");
      lx.lines();
      align = lx.number();
      if (align <= 0 || align > 1 << 29 || (align & (align - 1))) lx.fail("invalid alignment");
      lx.lines();
    }
    lx.need('{');
    int64_t zero = 0;   // so many zeros so far and nothing else, or -1
    auto sym = [&](std::string_view s) {
      if (apple && s[0] != '"') o += '_';
      o += s;
    };
    auto head = [&](bool bss) {
      if (apple && thread) {   // the variable is a descriptor; its first value has a name of its own
        if (name[0] == '"') lx.fail("a thread-local variable with a quoted name");
        o += ".section __DATA,__thread_vars,thread_local_variables\n.p2align 3\n";
        if (exported) o += ".globl ", sym(name), o += '\n';
        sym(name), o += ":\n\t.quad __tlv_bootstrap\n\t.quad 0\n\t.quad ", sym(name), o += "$tlv$init\n";
        o += ".section __DATA,__thread_data,thread_local_regular\n.balign ";
        num(align);
        o += '\n';
        sym(name), o += "$tlv$init:\n";
        return;
      }
      if (!sec.empty()) {
        o += ".section ";
        o += sec;
        if (!flags.empty()) o += ',', o += flags;
        else if (opt.csky && sec.find(".rodata.str1.1") != sec.npos) o += ",\"aMS\",@progbits,1";
      } else if (opt.csky) {   // (linked with --gc-sections)
        o += bss ? ".section .bss." : ".section .data.";
        o += name[0] == '"' ? name.substr(1, name.size() - 2) : name;
        o += bss ? ",\"aw\",@nobits" : ",\"aw\",@progbits";
      } else
        o += thread ? bss ? ".section .tbss,\"awT\"" : ".section .tdata,\"awT\"" : bss ? ".bss" : ".data";
      o += "\n.balign ";
      num(align);
      o += '\n';
      if (exported) o += ".globl ", sym(name), o += '\n';
      sym(name);
      o += ":\n";
    };
    auto fill = [&](int64_t n) { o += "\t.fill ", num(n), o += ",1,0\n"; };
    for (lx.lines(); !lx.eat('}'); lx.lines()) {
      std::string_view k = lx.word();
      if (k.size() != 1 || !strchr("lwhbsdz", k[0])) lx.fail("invalid size specifier");
      char c = k[0] == 's' ? 'w' : k[0] == 'd' ? 'l' : k[0];
      for (lx.lines(); lx.peek() != ',' && lx.peek() != '}'; lx.lines()) {
        if (c == 'z') {
          int64_t n = lx.number();
          if (zero != -1) zero += n;
          else fill(n);
          continue;
        }
        if (zero != -1) {
          head(false);
          if (zero > 0) fill(zero);
          zero = -1;
        }
        char q = lx.peek();
        if (q == '"') {
          if (c != 'b') lx.fail("strings only supported for 'b'");
          o += "\t.ascii ", o += lx.quoted(), o += '\n';
          continue;
        }
        o += c == 'b' ? "\t.byte " : c == 'h' ? "\t.short " : c == 'w' ? "\t.int " : "\t.quad ";
        if (q == '$') {
          lx.p++;
          sym(lx.name());
          int64_t off = lx.eat('+') ? lx.number() : 0;
          if (off >= 0) o += '+';
          num(off);
        } else {
          int64_t v = 0;
          if (q == 's' || q == 'd') {
            lx.p++;
            if (lx.p >= lx.e || *lx.p++ != '_') lx.fail("a number expected");
            std::string t;
            while (lx.p < lx.e && !strchr(" \t\n,}#", *lx.p)) t += *lx.p++;
            if (q == 's') {
              float x = strtof(t.c_str(), nullptr);
              memcpy(&v, &x, 4);
            } else {
              double x = strtod(t.c_str(), nullptr);
              memcpy(&v, &x, 8);
            }
          } else
            v = lx.number();
          num(c == 'b' ? v & 0xff : c == 'h' ? v & 0xffff : c == 'w' ? v & 0xffffffff : v);
        }
        o += '\n';
      }
      if (!lx.eat(',')) {
        lx.need('}');
        break;
      }
    }
    if (common) {
      if (zero == -1) lx.fail("invalid common data definition");
      o += ".comm ", sym(name), o += ',', num(zero), o += ',', num(!elf ? __builtin_ctzll((uint64_t)align) : align), o += '\n';
    } else {
      if (zero != -1) head(true), fill(zero);
      if (elf) o += ".type ", o += name, o += ", @object\n.size ", o += name, o += ", ";
      if (!elf) ;
      else if (zero != -1) num(zero);
      else o += ".-", o += name;
      o += '\n';
    }
    if (emulated) {   // its size and alignment, the runtime's word, the first value
      static int n = 0;
      const std::string end = ".Lxtls" + std::to_string(n++);
      o += end + ":\n\t.data\n\t.balign 4\n";
      if (shown) o += "\t.globl " + control + '\n';
      o += control + ":\n\t.int " + end + " - " + first + "\n\t.int " + std::to_string(align) + "\n\t.int 0\n\t.int " + first + "\n.type " + control + ", @object\n.size " + control + ", 16\n";
    }
    o += "/* end data */\n\n";
  }
}

void parse_type(Module &m, std::string_view text) {
  size_t i = 0;
  while (i < text.size()) {
    size_t e = text.find('\n', i);
    if (e == text.npos) e = text.size();
    if (text.substr(i, 5) != "type ") {
      i = e + 1;
      continue;
    }
    Lexer lx(text.substr(i + 5));
    Type t;
    lx.need(':');
    t.name = lx.word();
    lx.lines();
    lx.need('=');
    lx.lines();
    uint32_t size = 0, align = 1;
    if (lx.peek() == 'a') {
      lx.word();
      align = (uint32_t)lx.number();
      lx.lines();
    }
    lx.need('{');
    lx.lines();
    if (lx.peek() >= '0' && lx.peek() <= '9') {
      t.dark = true;
      size = (uint32_t)lx.number();
      lx.lines();
      lx.need('}');
    } else if (lx.peek() == '{') {
      t.uni = true;
      while (lx.eat('{')) {
        fields(m, lx, t, size, align);
        lx.lines();
      }
      lx.need('}');
    } else
      fields(m, lx, t, size, align);
    t.size = up(size, align);
    t.align = align;
    uint32_t sz = up(t.size, align < 8 ? 8 : align);
    t.inmem = t.dark || sz > 16 || sz == 0;
    if (!t.inmem) {
      for (uint32_t k = 0; k * 8 < sz; k++) t.cls[k] = D;
      for (auto &l : t.leaves) {
        if (l.off % l.size) t.inmem = true;
        if (!l.fp && l.off < 16) t.cls[l.off / 8] = L;
      }
    }
    m.types.push_back(std::move(t));
    i = (size_t)(lx.p - text.data());
    e = text.find('\n', i);
    if (e == text.npos) break;
    i = e + 1;
  }
}

Fn parse_function(Module &m, std::string_view text) {
  Parser p(m, text);
  p.body();
  return std::move(p.f);
}

}  // namespace cg
