// The IL's text: its definitions one after another, each function as instructions over numbered temporaries. What QBE's parser (its parse.c)
// does not take is an error here as well, with its place.
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

#include "ir.h"

namespace cg {

struct IdChars {
  bool is[256] = {};
  constexpr IdChars() {
    for (int c = 0; c < 256; c++) is[c] = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$' || c >= 0x80;
  }
};
constexpr IdChars idchars;
static bool idc(unsigned char c) { return idchars.is[c]; }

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
  return -1;
}

namespace {

struct Lexer {
  const char *p, *e;
  explicit Lexer(std::string_view s) : p(s.data()), e(s.data() + s.size()) {}

  void blanks() {
    if (p < e && (unsigned char)*p > ' ' && *p != '#') return;   // (most often)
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
    fail(std::move(s), p);
  }
  [[noreturn]] static void fail(std::string s, const char *at) { throw Error{std::move(s), at}; }
  [[noreturn]] void unknown(std::string_view w) {
    fail("unknown keyword " + std::string(w), w.data());
  }
  char peek() {
    blanks();
    return p < e ? *p : '\0';
  }
  std::string_view word() {
    blanks();
    const char *b = p, *q = p;
    while (q < e && idc((unsigned char)*q)) q++;
    p = q;
    if (b == q) fail("a word expected");
    return {b, (size_t)(q - b)};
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
    if (p >= e) fail("unterminated string", b);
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
  bool digit() {
    char c = peek();
    return c == '-' || (c >= '0' && c <= '9');
  }
  // s_1.5 or d_-2e3: its bits, when there is one here
  bool floating(int64_t &v) {
    blanks();
    if (e - p < 2 || (*p != 's' && *p != 'd') || p[1] != '_') return false;
    const char k = *p, *at = p;
    p += 2;
    blanks();
    std::string t;
    while (p < e && (isalnum((unsigned char)*p) || *p == '.' || ((*p == '+' || *p == '-') && (t.empty() || strchr("eEpP", t.back()))))) t += *p++;
    char *z = nullptr;
    v = 0;
    if (k == 's') {
      float x = strtof(t.c_str(), &z);
      memcpy(&v, &x, 4);
    } else {
      double x = strtod(t.c_str(), &z);
      memcpy(&v, &x, 8);
    }
    if (t.empty() || *z) fail("invalid floating point constant " + t, at);
    return true;
  }
  // behind an item of a list in parentheses: the comma, or the end
  bool more() {
    if (eat(')')) return false;
    need(',');
    return !eat(')');
  }
};

struct Link {   // the words before a definition
  bool exported = false, thread = false, common = false;
  std::string_view sec, flags;
};

constexpr uint32_t key(const char *s, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
  return h;
}
constexpr uint32_t operator""_k(const char *s, size_t n) { return key(s, n); }

struct Names {   // the temporaries' or blocks' names of a function
  std::vector<std::pair<std::string_view, int32_t>> h{64};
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

uint32_t up(uint32_t n, uint32_t a) { return (n + a - 1) & ~(a - 1); }

constexpr uint32_t maxsize = UINT32_MAX / 2;   // of a type

int32_t type(const Module &m, Lexer &lx, bool value = true) {   // the name of one that is defined
  std::string_view w = lx.word();
  int32_t i = m.findtype(w);
  if (i < 0) lx.fail("undefined type :" + std::string(w), w.data());
  if (value && m.types[i].huge) lx.fail("a value of 2 GB or more", w.data());
  return i;
}

struct Parser {
  Module &m;
  Lexer lx;
  Fn f;
  Names tmps, blks;
  int cur = -1;
  Parser(Module &mod, const Lexer &l) : m(mod), lx(l) {}

  Ref tmpref(std::string_view s) {
    int32_t *x = tmps.find(s);
    if (*x == 0) *x = f.newtmp(None);
    return *x;
  }
  std::string name(Names &of, int32_t v) {
    for (auto &x : of.h)
      if (!x.first.empty() && x.second == v) return std::string(x.first);
    return "?";
  }
  std::string tmpname(Ref r) { return "%" + name(tmps, r); }
  std::string blkname(int32_t b) { return "@" + name(blks, b + 1); }
  std::vector<const char *> first;   // where each block is named first
  int32_t lp = -1;                   // the block @eh.lp
  int32_t block() {
    lx.need('@');
    std::string_view w = lx.word();
    int32_t *x = blks.find(w);
    if (*x == 0) {
      f.blk.emplace_back();
      *x = (int32_t)f.blk.size();
      first.resize(*x, nullptr);
      first.back() = w.data();
      if (w == "eh.lp") lp = *x - 1;
    }
    return *x - 1;
  }
  int32_t dest() {   // of a jump
    const char *at = lx.p;
    int32_t b = block();
    if (b == 0) lx.fail("a jump to the first block", at);
    return b;
  }
  // What is read of a temporary has the class of its definitions, or is the low half (w) of one of class l. That is known at the end.
  struct Use {
    Ref r;
    uint8_t cls;
    const char *at;
  };
  std::vector<Use> uses;
  uint8_t ptr() const { return m.opt.ptr(); }
  Ref ref(uint8_t cls) {   // an operand that is read as one of class CLS
    if (isfp(cls) && m.opt.ia32 && !m.opt.csky) lx.fail("floating point is not supported on i386");
    char c = lx.peek();
    if (c == '%') {
      lx.p++;
      std::string_view w = lx.word();
      Ref r = tmpref(w);
      uses.push_back({r, cls, w.data()});
      return r;
    }
    Con k;
    if (lx.digit()) {
      k.v = lx.number();
      return f.addcon(k);
    }
    if (lx.floating(k.v)) return f.addcon(k);
    const char *at = lx.p;
    while (c != '$') {
      std::string_view w = lx.word();
      if (w == "extern") k.ext = true;
      else if (w == "thread") k.thread = true;
      else lx.fail("an operand expected", at);
      c = lx.peek();
    }
    lx.p++;
    k.sym = m.sym(lx.name());
    if (m.opt.words()) {
      if (k.thread && m.opt.ia32 && !m.opt.csky) lx.fail("thread-local symbols are not supported on i386", at);
      k.ext = false;   // (the linker has it)
    }
    if (k.thread && m.opt.pic) k.ext = true;
    Ref r = k.thread && m.opt.apple && !m.opt.plain ? tlv(k.sym) : f.addcon(k);
    if (!isfp(cls)) return r;
    // (the bits of an address)
    if (cls == S) return op(Cast, S, op(Copy, W, r, 0), 0, 0, W);
    if (m.opt.words()) r = op(Ext, L, r, 0, 0, W), f.blk[cur].ins.back().size = 4;
    return op(Cast, D, op(Copy, L, r, 0), 0, 0, L);
  }
  Ref tlv(int32_t sym) {   // (a call; the optimizer leaves one of those that another dominates)
    f.leaf = false;
    Ref r = op(Tlv, L, 0, 0);
    f.blk[cur].ins.back().aux = sym;
    return r;
  }
  // a class, or an aggregate type (*type)
  int8_t narrow = 0;   // of the last one (Arg::narrow)
  uint8_t cls(int32_t *ty) {
    *ty = -1;
    narrow = 0;
    if (lx.peek() == ':') {
      lx.p++;
      *ty = type(m, lx);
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
    lx.fail("a class expected", w.data());
  }
  Ref widen(Ref r, int8_t n) {   // Apple's, i386's and csky's callers and callees extend what they pass and return
    if (!n || !(m.opt.apple || m.opt.words())) return r;
    r = op(Ext, W, r, 0);
    f.blk[cur].ins.back().size = (uint8_t)(n < 0 ? -n : n);
    f.blk[cur].ins.back().sign = n < 0;
    return r;
  }
  int8_t retnarrow = 0;
  std::vector<Param> exts;   // the parameters that the function itself extends, from the temporary `type`
  void define(Ref r, uint8_t c, int32_t b, int32_t i) {
    Tmp &t = f.tmp[r];
    if (t.cls != None) {
      if (t.cls != c) {   // (of w and l: a w, which has the low half of the others)
        if (isfp(c) || isfp(t.cls)) lx.fail("definitions of several classes for " + tmpname(r));
        two.push_back(r);
        c = W;
      }
      f.again.push_back(r);
    }
    t.cls = c;
    t.blk = b;
    t.ins = i;
  }
  std::vector<Ref> two;   // temporaries with definitions of class w and of class l
  bool moved = false;     // the numbers in Tmp are not those of the instructions any more
  void both() {
    if (two.empty()) return;
    moved = true;
    auto low = [&](Ref &r, uint8_t c, std::vector<Ins> &v, int32_t l) {   // a definition: another temporary, and its low half in this one
      if (c != L || std::find(two.begin(), two.end(), r) == two.end()) return;
      Ins i;
      i.op = Copy;
      i.cls = i.acls = W;
      i.to = r;
      i.a = r = f.newtmp(L);
      i.loc = l;
      v.push_back(i);
    };
    for (size_t b = 0; b < f.blk.size(); b++) {
      std::vector<Ins> v, o;
      o.swap(f.blk[b].ins);
      if (b == 0)
        for (Param &p : f.params) low(p.r, p.cls, v, 0), f.tmp[p.r].blk = 0;
      for (Phi &p : f.blk[b].phi) low(p.to, p.cls, v, 0), f.tmp[p.to].blk = (int32_t)b;
      for (const Ins &i : o) {
        v.push_back(i);
        Ref to = i.to;
        if (!to) continue;
        size_t k = v.size() - 1;
        low(to, i.cls, v, i.loc);
        v[k].to = to;
      }
      f.blk[b].ins = std::move(v);
    }
  }
  void header(const Link &k) {
    f.exported = k.exported;
    f.sec = k.sec, f.secflags = k.flags;
    if (k.thread) lx.fail("only data may be thread-local");
    if (lx.peek() != '$') f.ret = cls(&f.rettype), retnarrow = narrow;
    lx.need('$');
    f.name = lx.name();
    lx.need('(');
    bool env = false;
    for (bool on = !lx.eat(')'); on; on = lx.more()) {
      if (f.variadic) lx.fail("no parameters allowed after '...'");
      if (dots()) {
        f.variadic = true;
        continue;
      }
      Param q{ptr(), -1, 0, false, 0};
      if (environment(env)) q.env = true;
      else q.cls = cls(&q.type), q.narrow = narrow;
      lx.need('%');
      q.r = tmpref(lx.word());
      if (q.narrow && m.opt.arch == A64 && !m.opt.apple) {   // AAPCS64: the bits above it are anything
        exts.push_back(q);
        q.r = f.newtmp(None);
        exts.back().type = q.r;
      }
      define(q.r, q.cls, 0, -1);
      f.params.push_back(q);
    }
    if (env && f.variadic && m.opt.arch == X64) lx.fail("a variadic function with an environment");
    lx.lines();
    lx.need('{');
  }
  bool dots() {
    if (lx.peek() != '.') return false;
    if (lx.e - lx.p < 3 || strncmp(lx.p, "...", 3)) lx.fail("... expected");
    lx.p += 3;
    return true;
  }
  bool environment(bool &had) {
    if (lx.peek() != 'e') return false;
    const char *at = lx.p;
    if (std::string_view w = lx.word(); w != "env") lx.unknown(w);
    if (had) lx.fail("only one environment allowed", at);
    if (m.opt.ia32) lx.fail("environment arguments are not supported on i386", at);
    return had = true;
  }
  // Ends the block cur with a jump on R (to the first when it is not 0) to two new blocks, or without R to one: their numbers
  // follow each other. The place of the block in the phis of others goes to what `cur` is at the end of the IL's block.
  std::vector<int32_t> seen, tail, parts;   // parts: all of the current one's
  int origin = -1;
  int32_t fresh() {
    int32_t b = (int32_t)f.blk.size();
    f.blk.emplace_back();
    seen.resize(b + 1);
    seen[b] = 1;
    auto from = mode(cur);
    mode(b) = from;
    parts.push_back(b);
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
    Ref ap = ref(ptr());
    if (m.opt.words()) {
      int n = c == L || c == D ? 8 : 4;
      Ref p = read(W, ap, 4);
      if ((m.opt.mips || m.opt.rv32) && n == 8) p = op(And, W, op(Add, W, p, f.number(7)), f.number(-8));   // (the EABI aligns them)
      write(op(Add, W, p, f.number(n)), ap, 4);
      read(c, p, n, to);
      return;
    }
    if (m.opt.arch == R64 || (m.opt.apple && m.opt.arch == A64) || m.opt.win) {   // (all in one place: rv64's has the registers' area right below the stack's)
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
    Ref x = ref(k);
    Ref t = op(Ftosi, L, x, 0, 0, k), over = op(Sar, L, t, f.number(63));
    Ref less = op(Add, k, x, f.number(k == S ? 0xdf000000ll : (int64_t)0xc3e0000000000000ull));
    Ref u = op(Ftosi, L, less, 0, 0, k);
    op(Or, L, op(And, L, u, over), t, to);
  }
  // An unsigned long as a float: a large one is halved (its last bit stays, for the rounding), and the exponent goes up by 1.
  void fromulong(uint8_t c, Ref to) {
    Ref x = ref(L);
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
    Ref a = ref(acls);
    Ins &i = add(op, c, to);
    i.a = a;
    i.acls = acls;
  }
  void binary(uint8_t op, uint8_t c, Ref to) { binary(op, c, to, c, c); }
  void binary(uint8_t op, uint8_t c, Ref to, uint8_t ka, uint8_t kb) {
    Ref a = ref(ka);
    lx.need(',');
    Ref b = ref(kb);
    Ins &i = add(op, c, to);
    i.a = a;
    i.b = b;
    i.acls = c;
  }
  void load(uint8_t c, Ref to, uint8_t size, bool sign, uint8_t op = Load) {
    Ref a = ref(ptr());
    Ins &i = add(op, c, to);
    i.a = a;
    i.size = size;
    i.sign = sign;
  }
  void store(uint8_t size, uint8_t c) {
    Ref a = ref(c);
    lx.need(',');
    Ref b = ref(ptr());
    Ins &i = add(Store, c, 0);
    i.a = a;
    i.b = b;
    i.size = size;
  }
  // An atomic load of SIZE bytes at p, or a store of a value to it (arm64 and rv64; x86's own are that already): an Xadd to the optimizer
  void atomic(uint8_t size, uint8_t c, Ref to, const char *at) {
    if (m.opt.arch != A64 && m.opt.arch != R64) lx.fail("atomic loads and stores are for arm64 and rv64", at);
    Ref v = 0;
    if (!to) v = ref(c), lx.need(',');
    Ref p = ref(ptr());
    Ins &i = add(Xadd, c, to);
    i.a = p;
    i.b = v;
    i.size = size;
    i.aux = to ? 1 : 2;
  }
  void ext(uint8_t c, Ref to, uint8_t size, bool sign) {
    Ref a = ref(W);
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
      default: lx.unknown(w);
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
      else lx.unknown(w);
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
      else lx.unknown(w);
    }
    binary(Cmp, rescls, to, ac, ac);
    f.blk[cur].ins.back().cc = cc;
    f.blk[cur].ins.back().acls = ac;
  }
  uint8_t rescls = W;

  void call(uint8_t c, int32_t type, Ref to) {
    CallInfo ci;
    ci.rettype = type;
    Ref callee = ref(ptr());
    lx.need('(');
    bool env = false;
    for (bool on = !lx.eat(')'); on; on = lx.more()) {
      if (dots()) {
        if (ci.variadic) lx.fail("only one '...' allowed");
        ci.variadic = true;
        ci.named = (int32_t)ci.args.size();
      } else if (environment(env)) ci.env = ref(ptr());
      else {
        Arg a;
        a.cls = cls(&a.type);
        a.narrow = narrow;
        a.r = widen(ref(a.cls), a.narrow);
        ci.args.push_back(a);
      }
    }
    if (env && ci.variadic && m.opt.arch == X64) lx.fail("a variadic call with an environment");
    f.leaf = false;
    f.calls.push_back(std::move(ci));
    Ins &i = add(Call, c, to);
    i.a = callee;
    i.aux = (int32_t)f.calls.size() - 1;
  }

  // The classes that the result of W may have, as bits.
  static unsigned allowed(std::string_view w, uint8_t p) {
    constexpr unsigned any = 15, ints = 1 << W | 1 << L, fp = 1 << S | 1 << D;
    switch (key(w.data(), w.size())) {
      case "add"_k: case "sub"_k: case "neg"_k: case "div"_k: case "mul"_k: case "load"_k: case "loadl"_k: case "loads"_k: case "loadd"_k:
      case "vload"_k: case "cast"_k: case "copy"_k: case "call"_k: case "vaarg"_k: case "phi"_k: return any;
      case "extsw"_k: case "extuw"_k: case "aloadl"_k: return 1 << L;
      case "xbsf"_k: return ints;
      case "aloadub"_k: case "aloaduh"_k: case "aloadw"_k: return 1 << W;
      case "exts"_k: return 1 << D;
      case "truncd"_k: return 1 << S;
      case "swtof"_k: case "uwtof"_k: case "sltof"_k: case "ultof"_k: return fp;
      case "alloc1"_k: case "alloc2"_k: case "alloc4"_k: case "alloc8"_k: case "alloc16"_k: case "ehptr"_k: case "ehsel"_k: return 1u << p;
    }
    return ints;
  }
  void instruction(std::string_view w, uint8_t c, int32_t type, Ref to) {
    rescls = c;
    if (w.substr(0, 5) == "alloc" && c != ptr()) lx.fail(std::string("alloc result must be of class ") + "wl"[ptr()], w.data());
    if (!(allowed(w, ptr()) >> c & 1)) lx.fail(std::string(w) + " has no result of class " + "wlsd"[c], w.data());
    switch (key(w.data(), w.size())) {
      case "add"_k: return binary(Add, c, to);
      case "sub"_k: return binary(Sub, c, to);
      case "neg"_k: return unary(Neg, c, to, c);
      case "xbsf"_k:
        if (m.opt.arch != X64 || m.opt.ia32) lx.fail("xbsf is for x86-64", w.data());
        return unary(Bsf, c, to, c);
      case "div"_k: return binary(Div, c, to);
      case "rem"_k: return binary(Rem, c, to);
      case "udiv"_k: return binary(Udiv, c, to);
      case "urem"_k: return binary(Urem, c, to);
      case "mul"_k: return binary(Mul, c, to);
      case "and"_k: return binary(And, c, to);
      case "or"_k: return binary(Or, c, to);
      case "xor"_k: return binary(Xor, c, to);
      case "sar"_k: return binary(Sar, c, to, c, W);
      case "shr"_k: return binary(Shr, c, to, c, W);
      case "shl"_k: return binary(Shl, c, to, c, W);
      case "xadd"_k: return binary(Xadd, c, to, ptr(), c);
      case "cmpxchg0"_k: return binary(Cmpxchg0, c, to, ptr(), c);
      case "cmpxchg1"_k: return binary(Cmpxchg1, c, to);
      case "aloadub"_k: return atomic(1, c, to, w.data());
      case "aloaduh"_k: return atomic(2, c, to, w.data());
      case "aloadw"_k: return atomic(4, c, to, w.data());
      case "aloadl"_k: return atomic(8, c, to, w.data());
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
        entered.push_back({origin, 0, w.data()});
        Ref a = 0;
        bool behind = cur != origin;
        for (const Ins &i : f.blk[origin].ins) {
          if (i.op == op) a = i.to;
          behind = behind || i.op == Call;
        }
        if (!a && behind) {
          Ins i;
          i.op = op;
          i.cls = i.acls = ptr();
          i.to = a = f.newtmp(ptr());
          f.blk[origin].ins.insert(f.blk[origin].ins.begin(), i);
          moved = true;
        }
        if (a) add(Copy, ptr(), to).a = a;
        else add(op, ptr(), to);
        return;
      }
    }
    if (w[0] == 'c' && w.size() >= 3) return compare(w, to);
    lx.unknown(w);
  }
  void alloc(Ref to, uint8_t align) {
    unary(Alloc, m.opt.ptr(), to, m.opt.ptr());
    f.blk[cur].ins.back().size = align;
  }

  struct At {   // the K-th phi of a block, or an ehptr or ehsel in it
    int32_t blk, k;
    const char *at;
  };
  std::vector<At> phis, entered;
  bool dirs = false;   // the block has a directive
  void line() {
    char c = lx.peek();
    if (c == '%') {
      lx.p++;
      Ref to = tmpref(lx.word());
      lx.need('=');
      int32_t type;
      uint8_t k = cls(&type);
      bool plain = type < 0 && !narrow;
      std::string_view w = lx.word();
      if (!plain && w != "call") lx.fail("the class of a result must be w, l, s or d", w.data());
      if (w == "phi") {
        if (cur == 0 || !f.blk[cur].ins.empty() || dirs) lx.fail("a phi that is not at the start of its block", w.data());
        phis.push_back({cur, (int32_t)f.blk[cur].phi.size(), w.data()});
        Phi ph{to, k, {}, {}};
        while (lx.peek() != '\n') {   // (without operands in a block that no jump leads to)
          if (!ph.blk.empty()) lx.need(',');
          ph.blk.push_back(block());
          int at = cur;
          cur = 0;   // (what makes the operand, if anything does, goes to the entry, before its calls)
          std::vector<Ins> &v = f.blk[0].ins;
          size_t n = v.size();
          Ref r = ref(k);
          if (v.size() > n) std::rotate(v.begin(), v.begin() + (long)n, v.end()), moved = true;
          cur = at;
          ph.arg.push_back(r);
        }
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
      case "astoreb"_k: return atomic(1, W, 0, w.data());
      case "astoreh"_k: return atomic(2, W, 0, w.data());
      case "astorew"_k: return atomic(4, W, 0, w.data());
      case "astorel"_k: return atomic(8, L, 0, w.data());
      case "call"_k: return call(W, -1, 0);
      case "blit"_k: {
        Ref a = ref(ptr());
        lx.need(',');
        Ref d = ref(ptr());
        lx.need(',');
        int64_t n = lx.number();
        if (n < 0 || n > INT32_MAX) lx.fail("invalid blit size");
        Ins &i = add(Blit, L, 0);
        i.a = a;
        i.b = d;
        i.aux = (int32_t)n;
        return;
      }
      case "ret"_k:
        b->jt = Jret;
        if (lx.peek() != '\n' && f.ret != None) {
          Ref r = widen(ref(f.ret), retnarrow);
          f.blk[cur].jarg = r;
        }
        return;
      case "hlt"_k: b->jt = Jhlt; return;
      case "jmp"_k: {
        int32_t s = dest();
        f.blk[cur].jt = Jjmp;
        f.blk[cur].s1 = s;
        return;
      }
      case "jnz"_k: {
        Ref r = ref(W);
        lx.need(',');
        int32_t s = dest();
        lx.need(',');
        int32_t t = dest();
        Blk &q = f.blk[cur];
        q.jt = Jnz;
        q.jarg = r;
        q.s1 = s;
        q.s2 = t;
        return;
      }
      case "jtab"_k: {
        Ref r = ref(W);
        lx.need(',');
        int32_t s = dest();
        std::vector<int32_t> t;
        while (lx.eat(',')) t.push_back(dest());
        if (t.empty()) lx.fail("jtab without a table");
        Blk &q = f.blk[cur];
        q.jt = Jtab;
        q.jarg = r;
        q.s1 = s;
        q.tab = std::move(t);
        return;
      }
      case "rare"_k:   // the block is run rarely: cold (build_cfg)
        f.blk[cur].rare = true;
        return;
      case "own"_k: {   // the alloc's memory is the function's own between two calls (Opt::delay)
        Ref r = ref(ptr());
        if (r <= 0) lx.fail("own of what is not a temporary");
        f.own.push_back(r);
        return;
      }
      case "dead"_k: {   // N bytes at an address are dead until they are stored again: a store of V that Opt::delay may drop
        Ref p = ref(ptr());
        lx.need(',');
        int64_t n = lx.number(), v = 0;
        if (n != 1 && n != 2 && n != 4 && n != 8) lx.fail("dead of a size that is not 1, 2, 4 or 8");
        if (lx.eat(',')) v = lx.number();
        Ins &i = add(Store, n == 8 ? L : W, 0);
        i.a = f.number(v);
        i.b = p;
        i.size = (uint8_t)n;
        i.sign = true;
        return;
      }
      case "dbgloc"_k: {
        dirs = true;
        auto place = [&]() {
          int64_t n = lx.number();
          if (n != (int32_t)n) lx.fail("a line or column number that is too big");
          return (int32_t)n;
        };
        std::pair<int32_t, int32_t> l{place(), 0};
        if (lx.eat(',')) l.second = place();
        if (f.locs.back() != l) f.locs.push_back(l);
        loc = (int32_t)f.locs.size() - 1;
        return;
      }
      case "vastart"_k: {
        if (!f.variadic) lx.fail("vastart outside of a variadic function");
        f.leaf = false;   // (its frame has the registers' save area)
        Ref a = ref(ptr());
        add(Vastart, L, 0).a = a;
        return;
      }
    }
    if (w.substr(0, 2) == "eh") return dirs = true, tables(w);
    lx.unknown(w);
  }

  // The directives of the exception tables (docs/notes/pathb-zero-cost-eh.md).
  std::vector<int32_t> nothrow;                       // callees that throw nothing
  std::vector<std::pair<uint8_t, int32_t>> unwind;    // by block: where the exceptions of its calls go, and the pad
  std::pair<uint8_t, int32_t> &mode(int32_t b) {
    if ((int32_t)unwind.size() <= b) unwind.resize(b + 1, {EhThrough, -1});
    return unwind[b];
  }
  void calls(uint8_t how, int32_t to) {   // (of the block, also those before the directive)
    for (int32_t b : parts) mode(b) = {how, to};
  }
  Pad &pad(int32_t b) {
    if (f.blk[b].pad < 0) {
      f.blk[b].pad = (int32_t)f.pads.size();
      f.pads.emplace_back();
    }
    return f.pads[f.blk[b].pad];
  }
  int32_t id(int64_t from = 1) {   // (from -10000: also -K, a list of ehspecpad's)
    const char *at = lx.p;
    int64_t n = lx.number();
    if (n == 0 || n < from || n > 1000000) lx.fail("a type id expected", at);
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
      if ((int32_t)f.ehty.size() <= i) f.ehty.resize(i + 1);
      if (lx.peek() == '$') {
        lx.p++;
        f.ehty[i] = lx.name();
      } else if (lx.number() != 0) lx.fail("a typeinfo or 0 expected");
    } else if (w == "ehspec") {
      do f.ehspec.push_back(id());
      while (lx.digit());
    } else if (w == "ehspecpad") {
      const char *at = lx.p;
      int32_t b = block(), k = id();
      auto &s = pad(b).specs;
      if ((int32_t)s.size() < k) s.resize(k), pad(b).given.resize(k);
      if (pad(b).given[k - 1]) lx.fail("a list of a landing pad given twice", at);
      pad(b).given[k - 1] = 1;
      while (lx.digit()) s[k - 1].push_back(id());
    } else if (w == "ehnoexcept") {
      f.ehnoexc = true;
    } else if (w == "ehpad") {
      if (cur == 0) lx.fail("the entry block is no landing pad", w.data());
      Pad &p = pad(origin);
      p.on = true;
      int64_t c = lx.number();
      if (c != 0 && c != 1) lx.fail("0 or 1 expected");
      p.clean = c;
      p.act.clear();
      while (lx.digit()) p.act.push_back(id(-10000));
      calls(EhTerm, -1);
    } else if (w == "ehunwind") {
      if (lx.peek() == '@') {
        int32_t b = block();
        calls(EhPad, b);
      } else {
        if (lx.number() != 0) lx.fail("a landing pad or 0 expected");
        calls(EhTerm, -1);
      }
    } else
      lx.unknown(w);
  }
  // What the directives say of each other.
  void check_tables() {
    auto type = [&](int32_t i) { if ((size_t)i >= f.ehty.size()) lx.fail("unknown type id " + std::to_string(i)); };
    for (int32_t i : f.ehspec) type(i);
    for (size_t b = 0; b < f.blk.size(); b++) {
      if (f.blk[b].pad >= 0) {
        const Pad &p = f.pads[f.blk[b].pad];
        if (!p.on) lx.fail(blkname((int32_t)b) + " has lists of types, but is no landing pad", first[b]);
        for (size_t k = 0; k < p.specs.size(); k++) {
          if (!p.given[k]) lx.fail("no list " + std::to_string(k + 1) + " of the landing pad " + blkname((int32_t)b), first[b]);
          for (int32_t i : p.specs[k]) type(i);
        }
        for (int32_t i : p.act)
          if (i > 0) type(i);
          else if ((size_t)-i > p.specs.size()) lx.fail("no list " + std::to_string(-i) + " of the landing pad " + blkname((int32_t)b), first[b]);
      }
      if ((size_t)b < unwind.size() && unwind[b].first == EhPad)
        if (int32_t to = unwind[b].second; f.blk[to].pad < 0) lx.fail("an unwind to " + blkname(to) + ", which is no landing pad", first[to]);
      f.blk[b].succs([&](int32_t s) { if (f.blk[s].pad >= 0) lx.fail("a jump to the landing pad " + blkname(s), first[s]); });
    }
  }
  // cproc's older form: the block @eh.lp is entered by what any call outside of it throws. It is a cleanup, for libgcc's personality.
  void one_pad() {
    if (lp < 0) return;
    if (f.ehtab) lx.fail("@eh.lp together with the directives of exception tables", first[lp]);
    if (m.opt.apple || (m.opt.words() && !m.opt.rv32)) lx.fail("@eh.lp is not supported on this target", first[lp]);
    bool jump = false;
    for (const Blk &b : f.blk) b.succs([&](int32_t s) { jump = jump || s == lp; });
    int32_t to = lp;
    if (jump) {   // (the pad is then a block of its own, which goes on to that one)
      if (!f.blk[lp].phi.empty()) lx.fail("a phi in @eh.lp", first[lp]);
      to = (int32_t)f.blk.size();
      f.blk.emplace_back();
      f.blk[to].jt = Jjmp;
      f.blk[to].s1 = lp;
    }
    f.ehtab = f.ehc = true;
    Pad &p = pad(to);
    p.on = p.clean = true;
    mode((int32_t)f.blk.size() - 1);
    for (int32_t b = 0; b < (int32_t)f.blk.size(); b++)
      if (b != to && unwind[b].first == EhThrough) unwind[b] = {EhPad, to};
      else unwind[b] = {EhTerm, -1};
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
      for (size_t k = 0; k < f.blk[b].ins.size(); k++) {
        const Ins &i = f.blk[b].ins[k];
        if (i.op != Call) continue;
        CallInfo &c = f.calls[i.aux];
        c.eh = unwind[b].first == EhThrough && f.ehnoexc ? (uint8_t)EhTerm : unwind[b].first;
        if (i.a < 0 && f.con[~i.a].sym >= 0 && f.con[~i.a].v == 0) {
          for (int32_t s : nothrow)
            if (s == f.con[~i.a].sym) c.eh = EhNever;
          if (vector_helper(m.syms[f.con[~i.a].sym])) c.eh = EhNever;   // (an operation on vectors: vval.cpp)
        }
        any = any || c.eh == EhPad;
      }
    }
    if (!any) return;
    for (size_t b = 0; b < n; b++) {
      int32_t to = unwind[b].second;
      if (unwind[b].first != EhPad) continue;
      std::vector<Ins> v = std::move(f.blk[b].ins);
      int32_t q = (int32_t)b;
      f.blk[q].ins.clear();
      for (size_t k = 0; k < v.size(); k++) {
        f.blk[q].ins.push_back(v[k]);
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
    moved = true;
  }

  void check_uses() {
    for (const Use &u : uses) {
      uint8_t c = f.tmp[u.r].cls;
      if (c == u.cls || (c == L && u.cls == W)) continue;
      lx.fail(tmpname(u.r) + (c == None ? " has no definition" : std::string(" of class ") + "wlsd"[c] + " is used as one of class " + "wlsd"[u.cls]), u.at);
    }
  }
  // The operands of a phi are of the blocks that jump to its own, one of each.
  void check_phis() {
    if (phis.empty()) return;
    std::vector<int32_t> pred(f.blk.size()), last(f.blk.size(), -1), seen(f.blk.size(), -1);
    for (int32_t b = 0; b < (int32_t)f.blk.size(); b++) f.blk[b].succs([&](int32_t s) { if (last[s] != b) pred[s]++, last[s] = b; });
    for (int32_t k = (int32_t)phis.size(); k-- > 0;) {
      const At &q = phis[k];
      Phi &p = f.blk[q.blk].phi[q.k];
      for (int32_t x : p.blk) {
        const Blk &b = f.blk[x];
        if (seen[x] == k) lx.fail("two operands of a phi for one block", q.at);
        seen[x] = k;
        if (b.s1 != q.blk && b.s2 != q.blk && std::find(b.tab.begin(), b.tab.end(), q.blk) == b.tab.end()) lx.fail("a phi with an operand for a block that does not jump to it", q.at);
      }
      if ((int32_t)p.blk.size() != pred[q.blk]) lx.fail("a phi without an operand for each block that jumps to it", q.at);
      if (!p.blk.empty()) continue;
      Ins i;   // (nothing jumps to it: any value)
      i.op = Copy;
      i.cls = i.acls = p.cls;
      i.to = p.to;
      i.a = f.number(0);
      f.blk[q.blk].ins.insert(f.blk[q.blk].ins.begin(), i);
      f.blk[q.blk].phi.erase(f.blk[q.blk].phi.begin() + q.k);
      moved = true;
    }
  }

  void body(const Link &link) {
    f.tmp.emplace_back();   // (no temporary has the number 0)
    header(link);
    for (;;) {
      lx.lines();
      if (lx.p >= lx.e) lx.fail("} expected");
      if (*lx.p == '}') break;
      if (*lx.p == '@') {
        const char *at = lx.p;
        int32_t b = block();
        if ((int32_t)seen.size() <= b) seen.resize(b + 1);
        if (seen[b]) lx.fail("a block defined twice", at);
        seen[b] = 1;
        if (cur >= 0 && f.blk[cur].jt == Jnone) {
          f.blk[cur].jt = Jjmp;
          f.blk[cur].s1 = b;
        }
        cur = origin = b;
        parts.assign(1, b);
        if (b == lp) mode(b) = {EhTerm, -1};
        loc = 0;
        dirs = false;
        for (Param &q : exts) {   // (at the function's first label)
          op(Ext, W, q.type, 0, q.r);
          f.blk[cur].ins.back().size = (uint8_t)std::abs(q.narrow);
          f.blk[cur].ins.back().sign = q.narrow < 0;
        }
        exts.clear();
      } else {
        if (cur < 0 || f.blk[cur].jt != Jnone) lx.fail("a label expected");
        line();
        if (f.blk[cur].jt != Jnone) f.blk[cur].loc = loc;
      }
      lx.blanks();
      if (lx.p < lx.e && *lx.p != '\n') lx.fail("the end of the line expected");
    }
    if (cur < 0) lx.fail("a function without a block");
    if (f.blk[cur].jt == Jnone) lx.fail("the last block has no jump");
    lx.p++;
    seen.resize(f.blk.size());
    first.resize(f.blk.size(), nullptr);
    for (size_t i = 0; i < f.blk.size(); i++)
      if (!seen[i]) lx.fail(blkname((int32_t)i) + " is not defined", first[i]);
    check_uses();
    tail.resize(f.blk.size(), -1);
    for (Blk &b : f.blk)
      for (Phi &p : b.phi)
        for (int32_t &x : p.blk)
          if (tail[x] >= 0) x = tail[x];
    check_phis();
    if (f.ehtab) check_tables();
    // (i386 has no tables, so no end at a noexcept either)
    if (m.opt.ia32 && !m.opt.csky && std::none_of(f.blk.begin(), f.blk.end(), [](const Blk &b) { return b.pad >= 0; })) f.ehtab = f.ehnoexc = false, f.ehspec.clear();
    one_pad();
    for (const At &q : entered)
      if (f.blk[q.blk].pad < 0) lx.fail(blkname(q.blk) + " is no landing pad", q.at);
    both();
    split_calls();
    if (moved)
      for (size_t b = 0; b < f.blk.size(); b++)
        for (size_t k = 0; k < f.blk[b].ins.size(); k++)
          if (Ref r = f.blk[b].ins[k].to) f.tmp[r].blk = (int32_t)b, f.tmp[r].ins = (int32_t)k;
  }
};

void fields(Module &m, Lexer &lx, Type &t, uint64_t &size, uint32_t &align) {
  uint64_t off = 0;
  lx.lines();
  while (!lx.eat('}')) {
    uint32_t s, a;
    int32_t sub = -1;
    bool fp = false;
    if (lx.peek() == ':') {
      lx.p++;
      sub = type(m, lx, false);
      s = m.types[sub].size;
      a = m.types[sub].align;
      if (m.types[sub].dark) t.dark = true;
      if (m.types[sub].uni) t.uni = true;
      if (m.types[sub].huge) t.huge = true;
    } else {
      std::string_view w = lx.word();
      s = w == "d" || w == "l" ? 8 : w == "s" || w == "w" ? 4 : w == "h" ? 2 : w == "b" ? 1 : 0;
      if (!s) lx.fail("a field expected", w.data());
      fp = w == "d" || w == "s";
      a = s;
    }
    if (m.opt.csky && a > 4) a = 4;
    if (a > align) align = a;
    off = (off + a - 1) & ~(uint64_t)(a - 1);
    lx.lines();
    int64_t n = lx.digit() ? lx.number() : 1;
    if (n < 0 || n > maxsize) t.huge = t.huge || s, n = 0;
    for (int64_t i = 0; i < n && off + i * s < 40; i++) {   // (the classes matter to 16 bytes, on arm64 whether all are up to 4 floats)
      uint32_t at = (uint32_t)(off + i * s);
      if (sub >= 0)
        for (auto &l : m.types[sub].leaves) t.leaves.push_back({at + l.off, l.size, l.fp});
      else t.leaves.push_back({at, s, fp});
      if (!s) break;
    }
    off += n * s;
    if (off > maxsize) t.huge = true, off = 0;
    lx.lines();
    if (lx.eat('}')) break;
    lx.need(',');
    lx.lines();
  }
  if (off > size) size = off;
}

// The data, as QBE writes it (emit.c emitdat).
// NAME and SIZE: of the variable, and its bytes (-1: not counted)
void data(Lexer &lx, const Link &link, std::string &o, const Options &opt, std::string_view &object, int64_t &size) {
  const bool apple = opt.apple, elf = !apple && !opt.win, thread = link.thread && !opt.emutls(), common = link.common && !(link.thread && opt.emutls());
  auto num = [&](int64_t v) { o += std::to_string(v); };
  std::string_view sec = link.sec, flags = link.flags;
  lx.lines();
  if (link.thread && opt.win) lx.fail("a thread-local variable");   // (the emitter has them in its own way)
  lx.need('$');
  std::string_view name = lx.name();
  object = name, size = 0;
  // csky: emulated thread-local storage: the variable is its first value, __emutls_t.NAME, and what says so, __emutls_v.NAME
  const bool emulated = link.thread && opt.emutls(), exported = link.exported && !emulated;
  std::string own(name), first, control;
  if (emulated) {
    auto with = [&](const char *s) { return own[0] == '"' ? "\"" + (s + own.substr(1)) : s + own; };
    first = with("__emutls_t."), control = with("__emutls_v.");
    name = first;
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
    if (apple && thread && !opt.plain) {   // the variable is a descriptor; its first value has a name of its own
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
      o += thread && apple ? ".section __DATA,__thread_data,thread_local_regular" : thread ? bss ? ".section .tbss,\"awT\"" : ".section .tdata,\"awT\"" : bss ? ".bss" : ".data";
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
    if (k.size() != 1 || !strchr("lwhbsdz", k[0])) lx.fail("invalid size specifier " + std::string(k), k.data());
    char c = k[0] == 's' ? 'w' : k[0] == 'd' ? 'l' : k[0];
    lx.lines();
    do {
      if (c == 'z') {
        int64_t n = lx.number();
        if (n < 0) lx.fail("invalid number of zeros");
        if (size >= 0) size += n;
        if (zero != -1) zero += n;
        else fill(n);
        lx.lines();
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
        size = -1;
        lx.lines();
        continue;
      }
      if (size >= 0) size += c == 'b' ? 1 : c == 'h' ? 2 : c == 'w' ? 4 : 8;
      o += c == 'b' ? "\t.byte " : c == 'h' ? "\t.short " : c == 'w' ? "\t.int " : "\t.quad ";
      if (q == '$') {
        lx.p++;
        sym(lx.name());
        int64_t off = lx.eat('+') ? lx.number() : 0;
        if (off >= 0) o += '+';
        num(off);
      } else {
        int64_t v;
        if (!lx.floating(v)) v = lx.number();
        num(c == 'b' ? v & 0xff : c == 'h' ? v & 0xffff : c == 'w' ? v & 0xffffffff : v);
      }
      o += '\n';
      lx.lines();
    } while (lx.peek() != ',' && lx.peek() != '}');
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
    if (link.exported) o += "\t.globl " + control + '\n';
    o += control + ":\n\t.int " + end + " - " + first + "\n\t.int " + std::to_string(align) + "\n\t.int 0\n\t.int " + first + "\n.type " + control + ", @object\n.size " + control + ", 16\n";
  }
  o += "/* end data */\n\n";
}

void type_def(Module &m, Lexer &lx) {
  Type t;
  lx.lines();
  lx.need(':');
  t.name = lx.word();
  lx.lines();
  lx.need('=');
  lx.lines();
  uint64_t size = 0;
  uint32_t align = 1;
  bool aligned = false;
  if (lx.peek() == 'a') {
    if (std::string_view w = lx.word(); w != "align") lx.unknown(w);
    lx.lines();
    int64_t n = lx.number();
    if (n < 0 || n > 1 << 29) lx.fail("invalid alignment");
    while (align <= n / 2) align *= 2;
    aligned = true;
    lx.lines();
  }
  lx.need('{');
  lx.lines();
  if (lx.digit()) {
    t.dark = true;
    int64_t n = lx.number();
    if (n < 0 || n > maxsize) t.huge = true, n = 0;
    if (!aligned) lx.fail("dark types need alignment");
    size = (uint64_t)n;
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
  t.size = up((uint32_t)size, align);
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
}

}  // namespace

bool next_function(Module &m, Input &in, std::string &out, Fn &f) {
  Lexer lx(in.text.substr(in.at));
  for (;;) {
    lx.lines();
    if (lx.p >= lx.e) return false;
    const char *at = lx.p;
    Link k;
    std::string_view w;
    for (bool links = false;; links = true) {
      lx.lines();
      w = lx.word();
      if (w == "export") k.exported = true;
      else if (w == "thread") k.thread = true;
      else if (w == "common") k.common = true;
      else if (w == "section") {
        if (!k.sec.empty()) lx.fail("only one section allowed", w.data());
        k.sec = lx.quoted();
        if (m.opt.apple) k.sec = k.sec.substr(1, k.sec.size() - 2);   // (its assembler has SEGMENT,SECTION there and no quotes)
        if (lx.peek() == '"') k.flags = lx.quoted();
      } else {
        if (links && w != "data" && w != "function") lx.fail("only data and functions have linkage", at);
        break;
      }
    }
    if (w == "data") {
      lx.lines();
      std::string_view object;
      int64_t size;
      data(lx, k, out, m.opt, object, size);
      // (what no other file can have a variable of its own in place of)
      if (size > 0 && !k.exported && !k.common && !k.thread && k.sec.empty()) m.symsize.emplace(std::string(object), std::make_pair(size, m.symsize.size()));
    } else if (w == "type") type_def(m, lx);
    else if (w == "dbgfile") {   // the source files, numbered as QBE does: in the order in which they come, each once
      std::string_view s = lx.quoted();
      size_t n = 0;
      while (n < in.files.size() && in.files[n] != s) n++;
      if (n == in.files.size()) in.files.emplace_back(s);
      in.file = (int)n + 1;
    } else if (w == "function") {
      Parser p(m, lx);
      p.f.file = in.file;
      p.body(k);
      in.fn = at;
      in.at = (size_t)(p.lx.p - in.text.data());
      f = std::move(p.f);
      return true;
    } else
      lx.fail("data, type or function expected", w.data());
  }
}

}  // namespace cg
