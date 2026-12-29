// LCNF dump reader + LCNF-to-Path-B lowering (see docs/notes/lean-pathb.md).
// Frame/IR idioms mirror tools/cpython/cpy_lower.cpp: the IR holds control flow,
// frame and calls; Lean semantics live in tests/lean-pathb/runtime/leanrt.c.
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

#include "lean_lower.hpp"

namespace lean {

namespace {

[[noreturn]] void fail(const std::string &what) { throw std::runtime_error(what); }

// Minimal S-expr tokenizer: '(' ')' atoms, '...' strings with \000 octal escapes kept raw.
struct Tok {
  enum K { LPar, RPar, Atom, Str } k;
  std::string v;
};

std::vector<Tok> tokenize(const std::string &s) {
  std::vector<Tok> out;
  std::size_t i = 0;
  while (i < s.size()) {
    char c = s[i];
    if (c == ';') {
      while (i < s.size() && s[i] != '\n') i++;
      continue;
    }
    if (std::isspace((unsigned char)c)) {
      i++;
      continue;
    }
    if (c == '(') {
      out.push_back({Tok::LPar, "("});
      i++;
      continue;
    }
    if (c == ')') {
      out.push_back({Tok::RPar, ")"});
      i++;
      continue;
    }
    if (c == '"') {
      std::string v;
      i++;
      while (i < s.size() && s[i] != '"') {
        if (s[i] == '\\' && i + 1 < s.size()) {
          v += s[i];
          v += s[i + 1];
          i += 2;
        } else {
          v += s[i++];
        }
      }
      if (i >= s.size()) fail("lcnf: unterminated string");
      i++;
      out.push_back({Tok::Str, v});
      continue;
    }
    std::size_t j = i;
    while (j < s.size() && !std::isspace((unsigned char)s[j]) && s[j] != '(' && s[j] != ')') j++;
    out.push_back({Tok::Atom, s.substr(i, j - i)});
    i = j;
  }
  return out;
}

struct Parser {
  const std::vector<Tok> &t;
  std::size_t p = 0;
  bool eof() const { return p >= t.size(); }
  const Tok &peek() {
    if (eof()) fail("lcnf: unexpected end of dump");
    return t[p];
  }
  void expect_lpar() {
    if (eof() || t[p].k != Tok::LPar) fail("lcnf: expected '('");
    p++;
  }
  void expect_rpar() {
    if (eof() || t[p].k != Tok::RPar) fail("lcnf: expected ')'");
    p++;
  }
  std::string atom() {
    if (eof() || t[p].k != Tok::Atom) fail("lcnf: expected an atom");
    return t[p++].v;
  }
  std::string str() {
    if (eof() || t[p].k != Tok::Str) fail("lcnf: expected a string");
    return t[p++].v;
  }
};

long parse_long(const std::string &s) {
  try {
    size_t n = 0;
    long v = std::stol(s, &n, 0);
    if (n != s.size()) fail("lcnf: bad integer '" + s + "'");
    return v;
  } catch (...) {
    fail("lcnf: bad integer '" + s + "'");
  }
}

// Decode the `(str ...)` escape form the exporter writes: printable ASCII
// passthrough, \" and \\, plus 3-digit octal \OOO for everything else.
std::string decode_str(const std::string &s) {
  std::string out;
  for (std::size_t i = 0; i < s.size();) {
    if (s[i] != '\\') {
      out += s[i++];
      continue;
    }
    if (i + 1 >= s.size()) fail("lcnf: bad string escape");
    char e = s[i + 1];
    if (e == '"' || e == '\\') {
      out += e;
      i += 2;
    } else if (e >= '0' && e <= '7') {
      // Need exactly 3 octal digits.
      if (i + 4 > s.size()) fail("lcnf: bad octal escape");
      int v = 0;
      for (int k = 1; k <= 3; k++) {
        char d = s[i + k];
        if (d < '0' || d > '7') fail("lcnf: bad octal escape");
        v = v * 8 + (d - '0');
      }
      out += (char)v;
      i += 4;
    } else {
      fail("lcnf: bad string escape");
    }
  }
  return out;
}

std::string ir_escape(const std::string &s) {
  std::string out;
  char buf[8];
  for (unsigned char ch : s) {
    if (ch == '"' || ch == '\\') {
      out += '\\';
      out += (char)ch;
    } else if (ch >= 0x20 && ch < 0x7f) {
      out += (char)ch;
    } else {
      std::snprintf(buf, sizeof buf, "\\%03o", ch);
      out += buf;
    }
  }
  return out;
}

constexpr int kLoBytes = 8;  // one word per value (leanrt.h): scalar (n << 1) | 1, pointer otherwise, 0 unbound

// Word helpers. The IR sees a slot as one long; a scalar holds (n << 1) | 1.
// emit_box returns a register holding the word for the Nat v; emit_unbox the payload (63 bits, non-negative);
// emit_is_scalar a bool register: the word is a scalar.
using RegFn = std::function<std::string()>;
static std::string emit_box(std::ostream &out, const RegFn &reg, const std::string &v) {
  std::string m = reg(), w = reg();
  out << "  (let " << m << " long (wmul long " << v << " (const long 2)))\n";
  out << "  (let " << w << " long (or long " << m << " (const long 1)))\n";
  return w;
}
static std::string emit_unbox(std::ostream &out, const RegFn &reg, const std::string &w) {
  std::string sh = reg(), n = reg();
  out << "  (let " << sh << " long (cshr long " << w << " (const long 1)))\n";
  out << "  (let " << n << " long (and long " << sh << " (const long 9223372036854775807)))\n";
  return n;
}
static std::string emit_is_scalar(std::ostream &out, const RegFn &reg, const std::string &w) {
  std::string t = reg(), b = reg();
  out << "  (let " << t << " long (and long " << w << " (const long 1)))\n";
  out << "  (let " << b << " bool (ne long " << t << " (const long 0)))\n";
  return b;
}
constexpr int kTagSmallNat = 1;
constexpr int kLeanrtCtorKind = 4;
constexpr int kLeanrtStringKind = 7;  // LEANRT_STRING in leanrt.h  // LEANRT_CTOR in leanrt.h (heap kind word of a constructor)
// A constructor cell (Ctor in leanrt.c): the count at 0, then one word at 8 holding the kind (bits 0-15), the field
// count (bits 16-31) and the tag (bits 32-63), then the fields from 16.
constexpr int kCtorFields = 16;

}  // namespace

[[noreturn]] void refuse(const std::string &what) { throw std::runtime_error("refused: " + what); }

namespace {
// Frame scratch sizing + call validation, recursive over nested arms (a call in
// any if/switch/loop arm needs argv/uargv space too).
void max_call_args(const std::vector<Op> &ops, const std::vector<Fun> &all, std::size_t &max_args,
                   std::size_t &max_uargs, bool &any_ub_callee) {
  auto need_argv = [&](std::size_t n) { max_args = std::max(max_args, n); };
  for (const Op &o : ops) {
    if (o.kind == Op::Kind::Call) {
      if ((std::size_t)o.a >= all.size())
        refuse("call of leanf_" + std::to_string(o.a) + " not lowered yet (only module functions)");
      const Fun &callee = all[(std::size_t)o.a];
      if (o.args.size() != callee.params.size())
        refuse("call of " + callee.name + " with " + std::to_string(o.args.size()) + " arguments, but it has " +
               std::to_string(callee.params.size()) + " parameter(s)");
      max_args = std::max(max_args, o.args.size());
      if (callee.unboxed) {
        any_ub_callee = true;
        max_uargs = std::max(max_uargs, std::max<std::size_t>(o.args.size(), 1));
      }
    } else if (o.kind == Op::Kind::Apply || o.kind == Op::Kind::Extern) {
      // Unknown-function application and extern calls also stage args in argv.
      need_argv(o.args.size() > 0 ? o.args.size() : 1);
    } else if (o.kind == Op::Kind::If) {
      max_call_args(o.then_ops, all, max_args, max_uargs, any_ub_callee);
      max_call_args(o.else_ops, all, max_args, max_uargs, any_ub_callee);
    } else if (o.kind == Op::Kind::Switch) {
      for (const auto &c : o.cases) max_call_args(c.second, all, max_args, max_uargs, any_ub_callee);
      max_call_args(o.default_ops, all, max_args, max_uargs, any_ub_callee);
    } else if (o.kind == Op::Kind::Loop) {
      max_call_args(o.body_ops, all, max_args, max_uargs, any_ub_callee);
      max_call_args(o.step_ops, all, max_args, max_uargs, any_ub_callee);
    }
  }
}

struct UbVal {
  std::string reg;
  bool is_const = false;
  long cval = 0;
};

static constexpr long kSmallMax = 0x7fffffffffffffffLL;

bool can_inline_ub(const Fun &callee, bool noinline) {
  if (!callee.unboxed || noinline || callee.ops.size() > 32 || callee.ops.empty()) return false;
  if (callee.ops.back().kind != Op::Kind::Return) return false;
  for (std::size_t i = 0; i + 1 < callee.ops.size(); ++i) {
    const Op &c = callee.ops[i];
    switch (c.kind) {
      case Op::Kind::Const:
        if (c.value_kind != 1) return false;
        break;
      case Op::Kind::Add:
      case Op::Kind::Sub:
      case Op::Kind::Mul:
      case Op::Kind::Div:
      case Op::Kind::Mod:
      case Op::Kind::Eq:
      case Op::Kind::Lt:
      case Op::Kind::Copy:
      case Op::Kind::Inc:
      case Op::Kind::Dec: break;
      default: return false;
    }
  }
  return true;
}

// Track which scratch slots a leanf_K_ub body actually requires (inlined calls need none).
void ub_scratch_needs(const std::vector<Op> &ops, const std::vector<Fun> &all, bool noinline, std::size_t &ub_boxed_args,
                      std::size_t &ub_uargs, bool &need_boxed_tmp, bool &need_ubret) {
  for (const Op &o : ops) {
    if (o.kind == Op::Kind::Call) {
      const Fun &callee = all[(std::size_t)o.a];
      if (callee.unboxed) {
        if (!can_inline_ub(callee, noinline)) {
          need_ubret = true;
          ub_uargs = std::max(ub_uargs, std::max<std::size_t>(o.args.size(), 1));
        }
      } else {
        need_boxed_tmp = true;
        ub_boxed_args = std::max(ub_boxed_args, o.args.size());
      }
    } else if (o.kind == Op::Kind::If) {
      ub_scratch_needs(o.then_ops, all, noinline, ub_boxed_args, ub_uargs, need_boxed_tmp, need_ubret);
      ub_scratch_needs(o.else_ops, all, noinline, ub_boxed_args, ub_uargs, need_boxed_tmp, need_ubret);
    } else if (o.kind == Op::Kind::Switch) {
      for (const auto &c : o.cases)
        ub_scratch_needs(c.second, all, noinline, ub_boxed_args, ub_uargs, need_boxed_tmp, need_ubret);
      ub_scratch_needs(o.default_ops, all, noinline, ub_boxed_args, ub_uargs, need_boxed_tmp, need_ubret);
    } else if (o.kind == Op::Kind::Loop) {
      ub_scratch_needs(o.body_ops, all, noinline, ub_boxed_args, ub_uargs, need_boxed_tmp, need_ubret);
      ub_scratch_needs(o.step_ops, all, noinline, ub_boxed_args, ub_uargs, need_boxed_tmp, need_ubret);
    }
  }
}

// Emit raw-long Nat arithmetic/comparison with constant folding, algebraic
// identities, and fast overflow checks (avoiding hardware div on mul).
template <typename RegFnT>
UbVal emit_ub_arith(std::ostringstream &out, RegFnT &&reg, Op::Kind kind, const UbVal &a, const UbVal &b,
                    const std::string &bail_label, const std::string &pad) {
  auto cnst = [](long v) -> UbVal { return {"(const long " + std::to_string(v) + ")", true, v}; };
  if (a.is_const && b.is_const) {
    if (kind == Op::Kind::Add) {
      __int128 s = (__int128)a.cval + b.cval;
      if (s <= kSmallMax) return cnst((long)s);
      out << pad << "(goto \"" << bail_label << "\")";
      return cnst(0);
    }
    if (kind == Op::Kind::Sub) return cnst(a.cval >= b.cval ? a.cval - b.cval : 0);
    if (kind == Op::Kind::Mul) {
      __int128 p = (__int128)a.cval * b.cval;
      if (p <= kSmallMax) return cnst((long)p);
      out << pad << "(goto \"" << bail_label << "\")";
      return cnst(0);
    }
    if (kind == Op::Kind::Div || kind == Op::Kind::Mod) {
      if (b.cval == 0) {
        out << pad << "(goto \"" << bail_label << "\")";
        return cnst(0);
      }
      return cnst(kind == Op::Kind::Div ? a.cval / b.cval : a.cval % b.cval);
    }
    if (kind == Op::Kind::Eq) return cnst(a.cval == b.cval ? 1 : 0);
    return cnst(a.cval < b.cval ? 1 : 0);
  }
  if (kind == Op::Kind::Add) {
    if (b.is_const && b.cval == 0) return a;
    if (a.is_const && a.cval == 0) return b;
    std::string r = reg(), neg = reg();
    out << pad << "(let " << r << " long (wadd long " << a.reg << " " << b.reg << "))";
    out << pad << "(let " << neg << " bool (lt.s long " << r << " (const long 0)))";
    out << pad << "(if " << neg << " (then (goto \"" << bail_label << "\")))";
    return {r, false, 0};
  }
  if (kind == Op::Kind::Sub) {
    if (b.is_const && b.cval == 0) return a;
    std::string r = reg(), neg = reg();
    out << pad << "(let " << r << " long (wsub long " << a.reg << " " << b.reg << "))";
    out << pad << "(let " << neg << " bool (lt.s long " << r << " (const long 0)))";
    out << pad << "(if " << neg << " (then (set " << r << " (const long 0))))";
    return {r, false, 0};
  }
  if (kind == Op::Kind::Mul) {
    if ((a.is_const && a.cval == 0) || (b.is_const && b.cval == 0)) return cnst(0);
    if (b.is_const && b.cval == 1) return a;
    if (a.is_const && a.cval == 1) return b;
    if (a.is_const || b.is_const) {
      long c = a.is_const ? a.cval : b.cval;
      const std::string &x = a.is_const ? b.reg : a.reg;
      long limit = kSmallMax / c;
      std::string over = reg(), r = reg();
      out << pad << "(let " << over << " bool (lt.s long (const long " << limit << ") " << x << "))";
      out << pad << "(if " << over << " (then (goto \"" << bail_label << "\")))";
      out << pad << "(let " << r << " long (wmul long " << x << " (const long " << c << ")))";
      return {r, false, 0};
    }
    // General mul: fast 31-bit bound check skips hardware idiv on the common path.
    std::string r = reg(), orb = reg(), fast = reg();
    out << pad << "(let " << r << " long (wmul long " << a.reg << " " << b.reg << "))";
    out << pad << "(let " << orb << " long (or long " << a.reg << " " << b.reg << "))";
    out << pad << "(let " << fast << " bool (lt.u long " << orb << " (const long 2147483648)))";
    out << pad << "(if " << fast << " (then) (else";
    std::string zb = reg();
    out << " (let " << zb << " bool (eq long " << b.reg << " (const long 0)))";
    out << " (if " << zb << " (then) (else";
    std::string q = reg(), ok = reg();
    out << " (let " << q << " long (cdiv long " << r << " " << b.reg << "))";
    out << " (let " << ok << " bool (eq long " << q << " " << a.reg << "))";
    out << " (if " << ok << " (then) (else (goto \"" << bail_label << "\")))";
    out << "))))";
    return {r, false, 0};
  }
  if (kind == Op::Kind::Div || kind == Op::Kind::Mod) {
    if (!b.is_const) {
      std::string zb = reg();
      out << pad << "(let " << zb << " bool (eq long " << b.reg << " (const long 0)))";
      out << pad << "(if " << zb << " (then (goto \"" << bail_label << "\")))";
    } else if (b.cval == 0) {
      out << pad << "(goto \"" << bail_label << "\")";
      return cnst(0);
    } else if (b.cval == 1) {
      return kind == Op::Kind::Div ? a : cnst(0);
    }
    std::string r = reg();
    const char *op = kind == Op::Kind::Div ? "cdiv" : "crem";
    out << pad << "(let " << r << " long (" << op << " long " << a.reg << " " << b.reg << "))";
    return {r, false, 0};
  }
  const char *cmp = kind == Op::Kind::Eq ? "eq" : "lt.s";
  std::string c = reg(), r = reg();
  out << pad << "(let " << c << " bool (" << cmp << " long " << a.reg << " " << b.reg << "))";
  out << pad << "(let " << r << " long (iconv long " << c << "))";
  return {r, false, 0};
}

// Inline a straight-line unboxed callee using pre-evaluated raw-long arguments.
template <typename RegFnT>
UbVal emit_ub_inline(std::ostringstream &out, RegFnT &&reg, const Fun &callee, const std::vector<UbVal> &argvals,
                     const std::string &bail_label, const std::string &pad) {
  std::map<long, UbVal> imap;
  for (std::size_t i = 0; i < callee.params.size() && i < argvals.size(); ++i) {
    imap[(long)i] = argvals[i];
  }
  auto iuse = [&](long slot) -> UbVal {
    auto it = imap.find(slot);
    if (it != imap.end()) return it->second;
    return {"(const long 0)", true, 0};
  };
  UbVal uresult{"(const long 0)", true, 0};
  for (const Op &c : callee.ops) {
    if (c.kind == Op::Kind::Const) {
      imap[c.dst] = {"(const long " + std::to_string(c.value) + ")", true, c.value};
    } else if (c.kind == Op::Kind::Copy) {
      imap[c.dst] = iuse(c.a);
    } else if (c.kind == Op::Kind::Inc || c.kind == Op::Kind::Dec) {
      // Unboxed values are raw small-Nats: RC ops are no-ops.
    } else if (c.kind == Op::Kind::Add || c.kind == Op::Kind::Sub || c.kind == Op::Kind::Mul ||
               c.kind == Op::Kind::Div || c.kind == Op::Kind::Mod || c.kind == Op::Kind::Eq ||
               c.kind == Op::Kind::Lt) {
      imap[c.dst] = emit_ub_arith(out, reg, c.kind, iuse(c.a), iuse(c.b), bail_label, pad);
    } else if (c.kind == Op::Kind::Return) {
      uresult = iuse(c.dst);
    }
  }
  return uresult;
}
}  // namespace

Lcnf load_lcnf(const std::vector<std::uint8_t> &bytes) {
  std::string text(bytes.begin(), bytes.end());
  std::vector<Tok> toks = tokenize(text);
  if (toks.empty() || toks[0].k != Tok::LPar) refuse("not a lean_pathb LCNF dump (missing (lcnf header))");
  Parser ps{toks, 0};
  ps.expect_lpar();
  if (ps.atom() != "lcnf") refuse("not a lean_pathb LCNF dump (missing (lcnf header))");
  std::string toolchain = ps.atom();
  Lcnf mod;
  mod.producer = "lean-lcnf-" + toolchain;
  ps.expect_rpar();
  while (!ps.eof()) {
    ps.expect_lpar();
    std::string head = ps.atom();
    if (head != "fun") refuse("top-level form '" + head + "' not lowered yet (want (fun ...))");
    Fun f;
    f.name = ps.atom();
    // (params P...)
    ps.expect_lpar();
    if (ps.atom() != "params") fail("lcnf: fun without (params ...)");
    while (ps.peek().k == Tok::Atom) f.params.push_back(ps.atom());
    ps.expect_rpar();
    // (locals N) [(unboxed)]
    ps.expect_lpar();
    if (ps.atom() != "locals") fail("lcnf: fun without (locals N)");
    f.nlocals = parse_long(ps.atom());
    ps.expect_rpar();
    if (ps.peek().k == Tok::LPar) {
      // Peek: (unboxed) or the first op. Only (unboxed) is a bare single-atom form.
      std::size_t save = ps.p;
      ps.expect_lpar();
      if (ps.peek().k == Tok::Atom && ps.peek().v == "unboxed") {
        ps.atom();
        ps.expect_rpar();
        f.unboxed = true;
      } else {
        ps.p = save;  // an op: rewind
      }
    }
    if (f.nlocals < (long)f.params.size()) fail("lcnf: fewer locals than params in fun " + f.name);
    if (f.nlocals > 4096) refuse("fun " + f.name + " has too many locals (spilling not lowered yet)");
    std::function<Op()> parse_op;
    std::function<std::vector<Op>()> parse_ops = [&]() {
      std::vector<Op> out;
      while (ps.peek().k == Tok::LPar) out.push_back(parse_op());
      return out;
    };
    auto check_slot = [&](long v) {
      if (v < 0 || v >= f.nlocals) fail("lcnf: slot out of range in fun " + f.name);
    };
    // A call argument is either a slot or -1 (an erased position, skipped when copying).
    auto check_arg = [&](long v) {
      if (v != -1) check_slot(v);
    };
    parse_op = [&]() -> Op {
      ps.expect_lpar();
      std::string op = ps.atom();
      Op o;
      if (op == "const") {
        o.kind = Op::Kind::Const;
        o.dst = parse_long(ps.atom());
        o.value = parse_long(ps.atom());
        o.value_kind = kTagSmallNat;
        if (ps.peek().k == Tok::Atom) {
          std::string k = ps.atom();
          if (k == "bool") o.value_kind = 2;
          else if (k == "unit") o.value_kind = 3;
          else refuse("const kind '" + k + "' not lowered yet (want small-Nat, bool or unit)");
        }
        check_slot(o.dst);
        if (o.value < 0 || o.value >= (1L << 62))
          refuse("integer constant wider than 62 bits not lowered yet (bignum const)");
      } else if (op == "add" || op == "sub" || op == "mul" || op == "div" || op == "mod" || op == "eq" ||
                 op == "lt") {
        o.kind = op == "add"   ? Op::Kind::Add
                 : op == "sub" ? Op::Kind::Sub
                 : op == "mul" ? Op::Kind::Mul
                 : op == "div" ? Op::Kind::Div
                 : op == "mod" ? Op::Kind::Mod
                 : op == "eq"  ? Op::Kind::Eq
                               : Op::Kind::Lt;
        o.dst = parse_long(ps.atom());
        o.a = parse_long(ps.atom());
        o.b = parse_long(ps.atom());
        check_slot(o.dst);
        check_slot(o.a);
        check_slot(o.b);
      } else if (op == "call") {
        o.kind = Op::Kind::Call;
        o.dst = parse_long(ps.atom());
        o.a = parse_long(ps.atom());
        while (ps.peek().k == Tok::Atom) o.args.push_back(parse_long(ps.atom()));
        check_slot(o.dst);
        for (const long v : o.args) check_arg(v);
        if (o.a < 0) fail("lcnf: negative callee in fun " + f.name);
      } else if (op == "pap") {
        o.kind = Op::Kind::Pap;
        o.dst = parse_long(ps.atom());
        o.a = parse_long(ps.atom());
        o.b = parse_long(ps.atom());  // arity of F
        while (ps.peek().k == Tok::Atom) o.args.push_back(parse_long(ps.atom()));
        check_slot(o.dst);
        for (const long v : o.args) check_arg(v);
        if (o.a < 0) fail("lcnf: negative pap target in fun " + f.name);
      } else if (op == "apply") {
        o.kind = Op::Kind::Apply;
        o.dst = parse_long(ps.atom());
        o.a = parse_long(ps.atom());  // closure slot
        while (ps.peek().k == Tok::Atom) o.args.push_back(parse_long(ps.atom()));
        check_slot(o.dst);
        check_slot(o.a);
        for (const long v : o.args) check_arg(v);
      } else if (op == "extern") {
        o.kind = Op::Kind::Extern;
        o.dst = parse_long(ps.atom());
        // NAME is a quoted string, not an atom.
        o.ext = ps.str();
        for (const char c : o.ext) {
          if (!(c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            fail("lcnf: bad extern name in fun " + f.name);
        }
        while (ps.peek().k == Tok::Atom) o.args.push_back(parse_long(ps.atom()));
        check_slot(o.dst);
        for (const long v : o.args) check_arg(v);
      } else if (op == "world") {
        o.kind = Op::Kind::World;
        o.dst = parse_long(ps.atom());
        check_slot(o.dst);
      } else if (op == "ctor") {
        o.kind = Op::Kind::Ctor;
        o.dst = parse_long(ps.atom());
        o.a = parse_long(ps.atom());  // ctor tag
        while (ps.peek().k == Tok::Atom) o.args.push_back(parse_long(ps.atom()));
        check_slot(o.dst);
        for (const long v : o.args) check_arg(v);
      } else if (op == "proj") {
        o.kind = Op::Kind::Proj;
        o.dst = parse_long(ps.atom());
        o.a = parse_long(ps.atom());
        o.b = parse_long(ps.atom());  // field index
        check_slot(o.dst);
        check_slot(o.a);
      } else if (op == "ctag") {
        o.kind = Op::Kind::Ctag;
        o.dst = parse_long(ps.atom());
        o.a = parse_long(ps.atom());
        check_slot(o.dst);
        check_slot(o.a);
      } else if (op == "str") {
        o.kind = Op::Kind::Str;
        o.dst = parse_long(ps.atom());
        o.str = decode_str(ps.str());
        check_slot(o.dst);
      } else if (op == "copy") {
        o.kind = Op::Kind::Copy;
        o.dst = parse_long(ps.atom());
        o.a = parse_long(ps.atom());
        check_slot(o.dst);
        check_slot(o.a);
      } else if (op == "inc") {
        o.kind = Op::Kind::Inc;
        o.dst = parse_long(ps.atom());
        check_slot(o.dst);
      } else if (op == "dec") {
        o.kind = Op::Kind::Dec;
        o.dst = parse_long(ps.atom());
        check_slot(o.dst);
      } else if (op == "tagof") {
        o.kind = Op::Kind::Tagof;
        o.dst = parse_long(ps.atom());
        o.a = parse_long(ps.atom());
        check_slot(o.dst);
        check_slot(o.a);
      } else if (op == "return") {
        o.kind = Op::Kind::Return;
        o.dst = parse_long(ps.atom());
        check_slot(o.dst);
      } else if (op == "if") {
        o.kind = Op::Kind::If;
        o.a = parse_long(ps.atom());
        check_slot(o.a);
        while (ps.peek().k == Tok::LPar) {
          ps.expect_lpar();
          std::string arm = ps.atom();
          if (arm == "then") o.then_ops = parse_ops();
          else if (arm == "else") o.else_ops = parse_ops();
          else refuse("if arm '" + arm + "' not lowered yet (want then/else)");
          ps.expect_rpar();
        }
      } else if (op == "switch") {
        o.kind = Op::Kind::Switch;
        o.a = parse_long(ps.atom());
        check_slot(o.a);
        // Arms live in a (body ...) wrapper, mirroring the IR text form; the
        // wrapper may be omitted (hand-written dumps).
        bool wrapped = false;
        std::size_t save = 0;
        if (ps.peek().k == Tok::LPar) {
          save = ps.p;
          ps.expect_lpar();
          if (ps.peek().k == Tok::Atom && ps.peek().v == "body") {
            ps.atom();
            wrapped = true;
          } else {
            ps.p = save;
          }
        }
        // Arms nest their bodies: (case VAL OPS...) / (default OPS...),
        // mirroring the IR text form.
        while (ps.peek().k == Tok::LPar) {
          ps.expect_lpar();
          std::string arm = ps.atom();
          if (arm == "case") {
            // Case value: a bare integer or a (const TYPE V) form.
            long kv = 0;
            if (ps.peek().k == Tok::LPar) {
              ps.expect_lpar();
              if (ps.atom() != "const") fail("lcnf: bad case value in fun " + f.name);
              ps.atom();  // type; the value must fit long
              kv = parse_long(ps.atom());
              ps.expect_rpar();
            } else {
              kv = parse_long(ps.atom());
            }
            o.cases.push_back({kv, parse_ops()});
          } else if (arm == "default") {
            if (!o.default_ops.empty()) fail("lcnf: two defaults in fun " + f.name);
            o.default_ops = parse_ops();
          } else {
            refuse("switch arm '" + arm + "' not lowered yet (want case/default)");
          }
          ps.expect_rpar();
        }
        if (wrapped) ps.expect_rpar();
        if (o.cases.empty() && o.default_ops.empty()) refuse("switch without arms not lowered yet");
      } else if (op == "loop") {
        o.kind = Op::Kind::Loop;
        while (ps.peek().k == Tok::LPar) {
          ps.expect_lpar();
          std::string part = ps.atom();
          if (part == "body") o.body_ops = parse_ops();
          else if (part == "step") o.step_ops = parse_ops();
          else refuse("loop part '" + part + "' not lowered yet (want body/step)");
          ps.expect_rpar();
        }
        if (o.body_ops.empty()) refuse("loop without body not lowered yet");
        // An empty step emits `(step)` with no statements: the emitter accepts it
        // (only a missing body/step form is BadIR).
      } else if (op == "goto" || op == "label") {
        o.kind = op == "goto" ? Op::Kind::Goto : Op::Kind::Label;
        o.a = parse_long(ps.atom());
      } else if (op == "break") {
        o.kind = Op::Kind::Break;
      } else if (op == "continue") {
        o.kind = Op::Kind::Continue;
      } else if (op == "unreachable") {
        o.kind = Op::Kind::Unreachable;
      } else {
        refuse("LCNF op '" + op + "' not lowered yet");
      }
      ps.expect_rpar();
      return o;
    };
    f.ops = parse_ops();
    ps.expect_rpar();
    // The function must not fall off its end: every control path ends in
    // return/unreachable/goto, an if/switch with terminal arms, or a loop that
    // cannot exit (no break bound to it).
    std::function<bool(const std::vector<Op> &, int)> armFalls;
    std::function<bool(const Op &, int)> opFalls = [&](const Op &o, int sw) -> bool {
      switch (o.kind) {
        case Op::Kind::Return: return false;
        case Op::Kind::Goto: return false;
        case Op::Kind::Unreachable: return false;
        case Op::Kind::If: return armFalls(o.then_ops, sw) || armFalls(o.else_ops, sw);
        case Op::Kind::Switch: {
          bool falls = o.default_ops.empty() || armFalls(o.default_ops, sw + 1);
          for (const auto &c : o.cases) falls = falls || armFalls(c.second, sw + 1);
          return falls;
        }
        case Op::Kind::Loop: {
          // A break bound to this loop (not to a nested switch/loop) exits it.
          std::function<bool(const std::vector<Op> &, int)> hasBreak = [&](const std::vector<Op> &ops,
                                                                           int d) -> bool {
            for (const Op &x : ops) {
              if (x.kind == Op::Kind::Break && d == 0) return true;
              if (x.kind == Op::Kind::If) {
                if (hasBreak(x.then_ops, d) || hasBreak(x.else_ops, d)) return true;
              } else if (x.kind == Op::Kind::Switch) {
                for (const auto &c : x.cases)
                  if (hasBreak(c.second, d + 1)) return true;
                if (hasBreak(x.default_ops, d + 1)) return true;
              } else if (x.kind == Op::Kind::Loop) {
                if (hasBreak(x.body_ops, d + 1) || hasBreak(x.step_ops, d + 1)) return true;
              }
            }
            return false;
          };
          return hasBreak(o.body_ops, 0) || hasBreak(o.step_ops, 0);
        }
        default: return true;  // straight-line ops, break/continue/label fall through
      }
    };
    armFalls = [&](const std::vector<Op> &ops, int sw) -> bool {
      for (const Op &o : ops) {
        bool last = &o == &ops.back();
        if (o.kind == Op::Kind::Return || o.kind == Op::Kind::Goto || o.kind == Op::Kind::Unreachable) return false;
        if ((o.kind == Op::Kind::If || o.kind == Op::Kind::Switch || o.kind == Op::Kind::Loop)) {
          if (last) return opFalls(o, sw);
          // A non-terminal control op mid-list: conservative, keep walking.
        }
      }
      return true;
    };
    if (armFalls(f.ops, 0))
      refuse("fun " + f.name + " may fall off its end (want trailing return) not lowered yet");
    mod.fns.push_back(std::move(f));
  }
  if (mod.fns.empty()) refuse("empty LCNF module (no monomorphized FunDecls)");
  return mod;
}

// The unboxed version leanf_K_ub(ret ptr long, args ptr long) -> int: the same ops
// on raw longs, no LO boxing. Overflow bails (returns 0) and the caller runs the
// boxed version, so it never miscompiles. Calls to unboxed callees go directly to
// their ub twins (no LO roundtrip; a nested bail propagates); other calls use the
// boxed path (box args, direct leanf_F call, unbox-or-bail). div/mod by zero bails
// too: the boxed path raises the identical panic.
static std::string lower_fun_ub(const Fun &f, int k, const std::vector<Fun> &all, bool noinline) {
  std::size_t max_args = 0, max_uargs = 0;
  bool need_boxed_tmp = false, need_ubret = false;
  ub_scratch_needs(f.ops, all, noinline, max_args, max_uargs, need_boxed_tmp, need_ubret);
  std::ostringstream out;
  long nloc = f.nlocals;
  out << "(function \"leanf_" << k << "_ub\" (ret int) (params (param %0 \"ret\" (ptr long)) (param %1 \"args\" (ptr long)))\n";
  if (max_args > 0)
    out << "  (slot \"argv\" (struct \"LO\") " << max_args * kLoBytes << " 8)\n";
  if (max_uargs > 0)
    out << "  (slot \"uargv\" long " << max_uargs * 8 << " 8)\n";
  if (need_boxed_tmp)
    out << "  (slot \"tmp\" (struct \"LO\") " << kLoBytes << " 8)\n";
  if (need_ubret)
    out << "  (slot \"ubret\" long 8 8)\n";
  // Scalar IR registers %2..(2 + nloc - 1) hold slots: QBE promotes these to
  // CPU registers across branches and loops (unlike an addressed stack array).
  long nslot = std::max<long>(nloc, 1);
  int next_reg = 2 + (int)nslot;
  auto reg = [&]() { return "%" + std::to_string(next_reg++); };
  auto sreg = [&](long slot) { return "%" + std::to_string(2 + slot); };
  for (long i = 0; i < nslot; ++i) {
    if ((std::size_t)i < f.params.size()) {
      std::string p = reg();
      out << "  (let " << p << " (ptr long) (offset %1 " << i * 8 << "))\n";
      out << "  (let " << sreg(i) << " long (load long " << p << "))\n";
    } else {
      out << "  (let " << sreg(i) << " long (const long 0))\n";
    }
  }
  std::vector<char> has_cval((std::size_t)nslot, 0);
  std::vector<long> cval((std::size_t)nslot, 0);
  auto clear_consts = [&]() { std::fill(has_cval.begin(), has_cval.end(), 0); };
  auto sload = [&](long slot) -> UbVal {
    if (slot >= 0 && slot < nslot && has_cval[(std::size_t)slot]) {
      return {"(const long " + std::to_string(cval[(std::size_t)slot]) + ")", true, cval[(std::size_t)slot]};
    }
    return {sreg(slot), false, 0};
  };
  auto sstore = [&](long slot, const UbVal &v) {
    if (slot < 0 || slot >= nloc) return;
    out << "  (set " << sreg(slot) << " " << v.reg << ")\n";
    has_cval[(std::size_t)slot] = v.is_const ? 1 : 0;
    cval[(std::size_t)slot] = v.cval;
  };
  // Self tail calls jump here (after the parameter loads above), see the Call case below.
  out << "  (label \"ltail\")\n";
  std::function<void(const std::vector<Op> &)> ub_ops;
  ub_ops = [&](const std::vector<Op> &ops) {
  for (const Op &o : ops) {
    if (o.kind == Op::Kind::Call && o.a == k && o.args.size() == f.params.size() &&
        std::all_of(o.args.begin(), o.args.end(), [](long a) { return a >= 0; }) &&
        static_cast<std::size_t>(&o - ops.data()) + 1 < ops.size() &&
        ops[static_cast<std::size_t>(&o - ops.data()) + 1].kind == Op::Kind::Return &&
        ops[static_cast<std::size_t>(&o - ops.data()) + 1].dst == o.dst) {
      // Self tail call on raw longs: read every argument before storing any (a parallel assignment),
      // store them into the parameter slots, jump back to ltail. No RC: the ub body holds small values.
      std::vector<UbVal> vals;
      for (long a : o.args) vals.push_back(sload(a));
      for (std::size_t i = 0; i < vals.size(); ++i) sstore((long)i, vals[i]);
      out << "  (goto \"ltail\")\n";
      clear_consts();
      continue;
    }
    if (o.kind == Op::Kind::Const) {
      if (o.value_kind != 1) refuse("unboxed fun " + f.name + " with a non-Nat constant");
      sstore(o.dst, {"(const long " + std::to_string(o.value) + ")", true, o.value});
    } else if (o.kind == Op::Kind::Add || o.kind == Op::Kind::Sub || o.kind == Op::Kind::Mul ||
               o.kind == Op::Kind::Div || o.kind == Op::Kind::Mod || o.kind == Op::Kind::Eq ||
               o.kind == Op::Kind::Lt) {
      UbVal a = sload(o.a), b = sload(o.b);
      UbVal res = emit_ub_arith(out, reg, o.kind, a, b, "bail", "  ");
      out << "\n";
      sstore(o.dst, res);
    } else if (o.kind == Op::Kind::Call) {
      const Fun &callee = all[(std::size_t)o.a];  // validated by the pre-pass
      if (callee.unboxed) {
        if (can_inline_ub(callee, noinline)) {
          std::vector<UbVal> argvals;
          argvals.reserve(o.args.size());
          for (long a : o.args) {
            if (a < 0) argvals.push_back({"(const long 0)", true, 0});
            else argvals.push_back(sload(a));
          }
          UbVal res = emit_ub_inline(out, reg, callee, argvals, "bail", "  ");
          out << "\n";
          sstore(o.dst, res);
        } else {
          std::string argp = reg();
          out << "  (let " << argp << " (ptr long) $\"uargv\")\n";
          for (std::size_t i = 0; i < o.args.size(); ++i) {
            std::string di = reg();
            out << "  (let " << di << " (ptr long) (offset " << argp << " " << i * 8 << "))\n";
            if (o.args[i] < 0) {
              out << "  (store long " << di << " (const long 0))\n";
              continue;
            }
            UbVal v = sload(o.args[i]);
            out << "  (store long " << di << " " << v.reg << ")\n";
          }
          std::string rp = reg(), ok = reg(), okb = reg(), uv = reg();
          out << "  (let " << rp << " (ptr long) $\"ubret\")\n";
          out << "  (let " << ok << " int (call int &\"leanf_" << o.a << "_ub\" " << rp << " " << argp << "))\n";
          out << "  (let " << okb << " bool (ne int " << ok << " (const int 0)))\n";
          out << "  (if " << okb << " (then) (else (goto \"bail\")))\n";
          out << "  (let " << uv << " long (load long " << rp << "))\n";
          sstore(o.dst, {uv, false, 0});
        }
      } else {
        // Boxed path: box the long args, direct call, unbox-or-bail the result.
        std::string argp = reg();
        if (o.args.empty()) {
          out << "  (let " << argp << " (ptr long) (offset $\"tmp\" 0))\n";
        } else {
          out << "  (let " << argp << " (ptr (struct \"LO\")) $\"argv\")\n";
          for (std::size_t i = 0; i < o.args.size(); ++i) {
            std::string di = reg();
            out << "  (let " << di << " (ptr (struct \"LO\")) (offset " << argp << " " << i * kLoBytes << "))\n";
            if (o.args[i] < 0) {
              out << "  (store long " << di << " (const long 1))\n";  // the scalar 0 dummy
              continue;
            }
            UbVal v = sload(o.args[i]);
            std::string w = emit_box(out, reg, v.reg);
            out << "  (store long " << di << " " << w << ")\n";
          }
        }
        std::string dlo = reg();
        out << "  (let " << dlo << " (ptr (struct \"LO\")) $\"tmp\")\n";
        out << "  (eval (call void &\"leanf_" << o.a << "\" " << dlo << " " << argp << "))\n";
        std::string wr = reg();
        out << "  (let " << wr << " long (load long " << dlo << "))\n";
        std::string okb = emit_is_scalar(out, reg, wr);
        // A heap result is owned by dlo and is dropped on the bail: release it (a scalar is a no-op).
        out << "  (if " << okb << " (then) (else (eval (call void &\"leanrt_dec\" " << dlo << ")) (goto \"bail\")))\n";
        std::string av = emit_unbox(out, reg, wr);
        sstore(o.dst, {av, false, 0});
      }
    } else if (o.kind == Op::Kind::Return) {
      UbVal v = sload(o.dst);
      out << "  (store long %0 " << v.reg << ")\n";
      out << "  (return (const int 1))\n";
    } else if (o.kind == Op::Kind::Unreachable) {
      out << "  (unreachable)\n";
    } else if (o.kind == Op::Kind::Pap || o.kind == Op::Kind::Apply || o.kind == Op::Kind::Extern ||
               o.kind == Op::Kind::World || o.kind == Op::Kind::Tagof || o.kind == Op::Kind::Ctor ||
               o.kind == Op::Kind::Proj || o.kind == Op::Kind::Ctag || o.kind == Op::Kind::Str) {
      // Heap/runtime shapes have no unboxed form: bail to the boxed path,
      // which handles them with the runtime helpers.
      out << "  (goto \"bail\")\n";
    } else if (o.kind == Op::Kind::Copy || o.kind == Op::Kind::Inc || o.kind == Op::Kind::Dec) {
      // RC bookkeeping on raw longs: ub bodies only ever hold small values
      // (heap ops bail above), so inc/dec are no-ops and copy is a plain move.
      if (o.kind == Op::Kind::Copy && o.dst != o.a) {
        sstore(o.dst, sload(o.a));
      }
    } else if (o.kind == Op::Kind::If) {
      UbVal c = sload(o.a);
      std::string cb = reg();
      out << "  (let " << cb << " bool (ne long " << c.reg << " (const long 0)))\n";
      auto saved_has = has_cval;
      auto saved_val = cval;
      out << "  (if " << cb << " (then";
      ub_ops(o.then_ops);
      out << ") (else";
      has_cval = saved_has;
      cval = saved_val;
      ub_ops(o.else_ops);
      out << "))\n";
      clear_consts();
    } else if (o.kind == Op::Kind::Switch) {
      UbVal v = sload(o.a);
      clear_consts();
      out << "  (switch " << v.reg << " (body";
      for (const auto &c : o.cases) {
        clear_consts();
        out << " (case (const long " << c.first << "))";
        ub_ops(c.second);
      }
      if (!o.default_ops.empty()) {
        clear_consts();
        out << " (default)";
        ub_ops(o.default_ops);
      }
      out << "))\n";
      clear_consts();
    } else if (o.kind == Op::Kind::Loop) {
      clear_consts();
      out << "  (loop (body";
      ub_ops(o.body_ops);
      out << ") (step";
      clear_consts();
      ub_ops(o.step_ops);
      out << "))\n";
      clear_consts();
    } else if (o.kind == Op::Kind::Goto) {
      out << "  (goto \"l" << o.a << "\")\n";
      clear_consts();
    } else if (o.kind == Op::Kind::Label) {
      out << "  (label \"l" << o.a << "\")\n";
      clear_consts();
    } else if (o.kind == Op::Kind::Break) {
      out << "  (break)\n";
    } else if (o.kind == Op::Kind::Continue) {
      out << "  (continue)\n";
    }
  }
  };  // ub_ops
  ub_ops(f.ops);
  out << "  (label \"bail\")\n";
  out << "  (return (const int 0))\n";
  out << ")\n";
  return out.str();
}

// Boxed-call dispatch with the tier counter inline (leanrt.c: leanrt_tier_calls, leanrt_tier_hot_at). The count is
// taken here, so a cold call is one load, one add, one store, one compare and the direct call to leanf_K. At or
// past the threshold the runtime decides (leanrt_hot_try: no second count); a miss runs leanf_K.
// LEAN_PATHB_PORTABLE: leave out what reads the runtime's own data with this machine's word size, so that the IR can be
// emitted as C (scripts/lean-pathb-c-emit.rb) for a target where a pointer or a C long is not 8 bytes (wasm32, Windows):
// no tier counters (the tier needs a C compiler at run time anyway), and no inline pop from the constructor free lists,
// whose links are pointers. Everything else the lowered code touches directly has fixed-width fields.
static const bool g_portable = std::getenv("LEAN_PATHB_PORTABLE") != nullptr;

static bool ops_tier_eligible(const std::vector<Op> &ops) {
  for (const Op &o : ops) {
    switch (o.kind) {
      case Op::Kind::Pap: case Op::Kind::Apply: case Op::Kind::Extern: case Op::Kind::World:
      case Op::Kind::Tagof: case Op::Kind::Ctor: case Op::Kind::Proj: case Op::Kind::Ctag: case Op::Kind::Str:
        return false;
      default:
        break;
    }
    if (!ops_tier_eligible(o.then_ops) || !ops_tier_eligible(o.else_ops) || !ops_tier_eligible(o.default_ops) ||
        !ops_tier_eligible(o.body_ops) || !ops_tier_eligible(o.step_ops))
      return false;
    for (const auto &c : o.cases)
      if (!ops_tier_eligible(c.second)) return false;
  }
  return true;
}

static void emit_tier_dispatch(std::ostream &b, const std::string &pad, long k, const std::string &dst,
                               const std::string &argp, const std::function<std::string()> &reg, bool tier_ok) {
  // The runtime's counters have LEAN_TIER_MAXFNS (256) entries: a function past them is never counted, so it takes
  // the direct call. (Counting it here wrote past the arrays.)
  if (!tier_ok || g_portable || k < 0 || k >= 256) {
    b << pad << "(eval (call void &\"leanf_" << k << "\" " << dst << " " << argp << "))\n";
    return;
  }
  const std::string cp = reg(), c0 = reg(), c = reg(), hp = reg(), hat = reg(), cold = reg();
  b << pad << "(let " << cp << " (ptr long) (offset @\"leanrt_tier_calls\" " << k * 8 << "))\n";
  b << pad << "(let " << c0 << " long (load long " << cp << "))\n";
  b << pad << "(let " << c << " long (wadd long " << c0 << " (const long 1)))\n";
  b << pad << "(store long " << cp << " " << c << ")\n";
  b << pad << "(let " << hp << " (ptr long) (offset @\"leanrt_tier_hot_at\" " << k * 8 << "))\n";
  b << pad << "(let " << hat << " long (load long " << hp << "))\n";
  b << pad << "(let " << cold << " bool (lt.s long " << c << " " << hat << "))\n";
  const std::string h = reg(), hb = reg();
  b << pad << "(if " << cold << " (then (eval (call void &\"leanf_" << k << "\" " << dst << " " << argp << ")))\n";
  b << pad << " (else (let " << h << " int (call int &\"leanrt_hot_try\" (const long " << k << ") " << dst << " "
    << argp << "))\n";
  b << pad << " (let " << hb << " bool (ne int " << h << " (const int 0)))\n";
  b << pad << " (if " << hb << " (then) (else (eval (call void &\"leanf_" << k << "\" " << dst << " " << argp
    << "))))))\n";
}

// One lowered function: leanf_K(ret ptr LO, args ptr LO) with a loc frame plus an
// argv scratch slot for call arguments (the callee reads args[0..P) contiguously).
// all validates (call ...) against the module; refuse() on mismatch.
//
// Unboxed slots: when the fun or a callee is (unboxed), slots holding small-Nats are
// tracked (params of an unboxed fun, small consts, unboxed call results in lloc) and
// call sites with all-small args take the leanf_F_ub fast path first, materializing
// the LO result on success and falling back to the boxed call otherwise.
// Liveness over the structured body (boxed path). A slot is live when a later op reads it before it is
// written. Ops are walked backwards; an If/Switch takes the union of its arms (each ends in a terminator,
// so nothing follows it in its block but a label). Join points are forward jumps: a (goto L) inside an op of a
// block whose later top-level op is (label L), the shape the exporter writes (continuation first, then the label
// and the join point's body). The backward walk meets the label before any goto to it, so a goto's live set is the
// one recorded at its label (g_label_live). Loop/break/continue/inc/dec are not analysed: a fun with any of them
// keeps the plain release-at-return scheme.
using SlotSet = std::set<long>;
static std::map<long, SlotSet> g_label_live;

static void op_uses(const Op &o, SlotSet &u) {
  auto add = [&](long s) {
    if (s >= 0) u.insert(s);
  };
  switch (o.kind) {
    case Op::Kind::Call: case Op::Kind::Pap: case Op::Kind::Extern: case Op::Kind::Ctor:
      for (long a : o.args) add(a);
      break;
    case Op::Kind::Apply:
      add(o.a);
      for (long a : o.args) add(a);
      break;
    case Op::Kind::Add: case Op::Kind::Sub: case Op::Kind::Mul: case Op::Kind::Div: case Op::Kind::Mod:
    case Op::Kind::Eq: case Op::Kind::Lt:
      add(o.a);
      add(o.b);
      break;
    case Op::Kind::Proj: case Op::Kind::Ctag: case Op::Kind::Tagof: case Op::Kind::Copy:
    case Op::Kind::If: case Op::Kind::Switch:
      add(o.a);
      break;
    case Op::Kind::Return:
      add(o.dst);
      break;
    default:
      break;
  }
}

static void op_defs(const Op &o, SlotSet &d) {
  switch (o.kind) {
    case Op::Kind::Const: case Op::Kind::Add: case Op::Kind::Sub: case Op::Kind::Mul: case Op::Kind::Div:
    case Op::Kind::Mod: case Op::Kind::Eq: case Op::Kind::Lt: case Op::Kind::Call: case Op::Kind::Pap:
    case Op::Kind::Apply: case Op::Kind::Extern: case Op::Kind::World: case Op::Kind::Tagof:
    case Op::Kind::Ctor: case Op::Kind::Proj: case Op::Kind::Ctag: case Op::Kind::Copy: case Op::Kind::Str:
      if (o.dst >= 0) d.insert(o.dst);
      break;
    default:
      break;
  }
}

static bool terminal_block(const std::vector<Op> &ops);

// Live-in of one op given the live-out set of its block position.
static SlotSet live_op(const Op &o, const SlotSet &out);

static SlotSet live_block(const std::vector<Op> &ops, const SlotSet &out) {
  SlotSet s = out;
  for (std::size_t i = ops.size(); i-- > 0;) s = live_op(ops[i], s);
  return s;
}


static SlotSet live_op(const Op &o, const SlotSet &out) {
  SlotSet in;
  if (o.kind == Op::Kind::Return) {
    op_uses(o, in);
    return in;
  }
  if (o.kind == Op::Kind::Unreachable) return in;
  if (o.kind == Op::Kind::Goto) {
    auto it = g_label_live.find(o.a);
    if (it != g_label_live.end()) in = it->second;
    return in;
  }
  if (o.kind == Op::Kind::Label) {
    g_label_live[o.a] = out;  // what the join point's body needs, for the gotos before it
    return out;
  }
  if (o.kind == Op::Kind::If) {
    op_uses(o, in);
    for (long s : live_block(o.then_ops, out)) in.insert(s);
    for (long s : live_block(o.else_ops, out)) in.insert(s);
    return in;
  }
  if (o.kind == Op::Kind::Switch) {
    op_uses(o, in);
    for (const auto &c : o.cases)
      for (long s : live_block(c.second, out)) in.insert(s);
    for (long s : live_block(o.default_ops, out)) in.insert(s);
    return in;
  }
  SlotSet defs;
  op_defs(o, defs);
  in = out;
  for (long d : defs) in.erase(d);
  op_uses(o, in);
  return in;
}

// Every op kind the liveness pass covers, arms that end in a terminator, an If/Switch last in its block or
// followed by a label, and every goto a forward jump to a label at the top level of an enclosing block, after the op
// that holds the goto (`targets`: the labels a goto here may name).
static bool rc_structured_in(const std::vector<Op> &ops, const std::set<long> &targets) {
  std::vector<std::set<long>> later(ops.size() + 1, targets);  // targets plus the labels after position i
  for (std::size_t i = ops.size(); i-- > 0;) {
    later[i] = later[i + 1];
    if (ops[i].kind == Op::Kind::Label) later[i].insert(ops[i].a);
  }
  for (std::size_t i = 0; i < ops.size(); ++i) {
    const Op &o = ops[i];
    const std::set<long> &here = later[i + 1];
    const bool last_or_join = i + 1 == ops.size() || ops[i + 1].kind == Op::Kind::Label;
    switch (o.kind) {
      case Op::Kind::Loop: case Op::Kind::Break: case Op::Kind::Continue: case Op::Kind::Inc: case Op::Kind::Dec:
        return false;
      case Op::Kind::Goto:
        if (!here.count(o.a) || !last_or_join) return false;
        break;
      case Op::Kind::If:
        if (!last_or_join || !terminal_block(o.then_ops) || !terminal_block(o.else_ops)) return false;
        if (!rc_structured_in(o.then_ops, here) || !rc_structured_in(o.else_ops, here)) return false;
        break;
      case Op::Kind::Switch:
        if (!last_or_join || o.default_ops.empty() || !terminal_block(o.default_ops)) return false;
        for (const auto &c : o.cases) {
          if (!terminal_block(c.second) || !rc_structured_in(c.second, here)) return false;
        }
        if (!rc_structured_in(o.default_ops, here)) return false;
        break;
      default:
        break;
    }
  }
  return true;
}

static bool rc_structured(const std::vector<Op> &ops) { return rc_structured_in(ops, {}); }

static bool terminal_op(const Op &o);
static bool terminal_block(const std::vector<Op> &ops) {
  if (ops.empty()) return false;
  return terminal_op(ops.back());
}
static bool terminal_op(const Op &o) {
  if (o.kind == Op::Kind::Return || o.kind == Op::Kind::Unreachable || o.kind == Op::Kind::Goto) return true;
  if (o.kind == Op::Kind::If) return terminal_block(o.then_ops) && terminal_block(o.else_ops);
  if (o.kind == Op::Kind::Switch) {
    if (o.default_ops.empty() || !terminal_block(o.default_ops)) return false;
    for (const auto &c : o.cases)
      if (!terminal_block(c.second)) return false;
    return true;
  }
  return false;
}

// Inline reference counting: the tag test runs in the emitted code, and the runtime is called only for a
// heap value (tags CTOR..STRING, 4..7) with a non-null pointer. Scalars, unit, bool, world, result and
// UNBOUND cost one unsigned range check. The layout is the 24-byte LO: tag at offset 0, pointer at 8.
static bool g_outline_rc = false;

static void emit_rc_val(std::ostringstream &o, const std::string &t, bool inc, const std::function<std::string()> &reg,
                        bool known_bound = false) {
  if (g_outline_rc) {
    o << "  (eval (call void &\"" << (inc ? "leanrt_inc_v" : "leanrt_dec_v") << "\" " << t << "))\n";
    return;
  }
  // Nested branches, not a materialized conjunction: a scalar costs one test and one branch.
  // The count is updated inline (the word is the header pointer, rc is its first field); the runtime is
  // called only to free an object whose count reached zero.
  std::string low = reg(), odd = reg(), tp = reg(), rc = reg(), nrc = reg(), z = reg();
  o << "  (let " << low << " long (and long " << t << " (const long 1)))\n";
  o << "  (let " << odd << " bool (ne long " << low << " (const long 0)))\n";
  o << "  (if " << odd << " (then) (else\n";
  if (!known_bound) {
    std::string nz = reg();
    o << "    (let " << nz << " bool (ne long " << t << " (const long 0)))\n";
    o << "    (if " << nz << " (then\n";
  }
  o << "      (let " << tp << " (ptr long) (i2p (ptr long) " << t << "))\n";
  o << "      (let " << rc << " long (load long " << tp << "))\n";
  if (inc) {
    o << "      (let " << nrc << " long (wadd long " << rc << " (const long 1)))\n";
    o << "      (store long " << tp << " " << nrc << ")\n";
  } else {
    o << "      (let " << nrc << " long (wsub long " << rc << " (const long 1)))\n";
    o << "      (store long " << tp << " " << nrc << ")\n";
    o << "      (let " << z << " bool (eq long " << nrc << " (const long 0)))\n";
    o << "      (if " << z << " (then (eval (call void &\"leanrt_free_heap_v\" " << t << "))))\n";
  }
  if (!known_bound) o << "    ))\n";
  o << "  ))\n";
}

static void emit_rc(std::ostringstream &o, const std::string &p, bool inc, const std::function<std::string()> &reg,
                    bool known_bound = false) {
  if (g_outline_rc) {
    o << "  (eval (call void &\"" << (inc ? "leanrt_inc" : "leanrt_dec") << "\" " << p << "))\n";
    return;
  }
  std::string t = reg();
  o << "  (let " << t << " long (load long " << p << "))\n";
  emit_rc_val(o, t, inc, reg, known_bound);
}

// Frame slot reuse. A structured function's locals get colors so that locals with disjoint live ranges share a
// frame slot. Interference comes from the same live sets the release scheme uses: two locals conflict when both
// are live at a point, and a def conflicts with everything live after it and with the operands it reads (sharing
// with an operand that dies at the def would overwrite it before its release). Params keep colors 0..P-1, since
// the prologue copies args[i] into slot i; params are all live at entry, so they conflict pairwise. The
// rewritten Fun is what both lowerings see; the dump's tier ops are untouched.
struct SlotGraph {
  long n;
  std::vector<std::vector<char>> adj;
  explicit SlotGraph(long count) : n(count), adj((std::size_t)count, std::vector<char>((std::size_t)count, 0)) {}
  void edge(long a, long b) {
    if (a >= 0 && b >= 0 && a < n && b < n && a != b) adj[(std::size_t)a][(std::size_t)b] = adj[(std::size_t)b][(std::size_t)a] = 1;
  }
  void clique(const SlotSet &set) {
    for (long a : set)
      for (long b : set) edge(a, b);
  }
};

static void slot_interference(const std::vector<Op> &ops, const SlotSet &after, SlotGraph &g) {
  std::vector<SlotSet> lin(ops.size() + 1);
  lin[ops.size()] = after;
  for (std::size_t i = ops.size(); i-- > 0;) lin[i] = live_op(ops[i], lin[i + 1]);
  for (std::size_t i = 0; i < ops.size(); ++i) {
    const Op &o = ops[i];
    SlotSet defs, uses;
    op_defs(o, defs);
    op_uses(o, uses);
    g.clique(lin[i]);
    g.clique(lin[i + 1]);
    for (long d : defs) {
      for (long sl : lin[i + 1]) g.edge(d, sl);
      for (long sl : uses) g.edge(d, sl);
    }
    if (o.kind == Op::Kind::If) {
      slot_interference(o.then_ops, lin[i + 1], g);
      slot_interference(o.else_ops, lin[i + 1], g);
    } else if (o.kind == Op::Kind::Switch) {
      for (const auto &c : o.cases) slot_interference(c.second, lin[i + 1], g);
      slot_interference(o.default_ops, lin[i + 1], g);
    }
  }
}

// Rewrites every slot operand of ops through color. Callee indices, constructor tags, field indices and
// constants are not slots and are left alone.
static void remap_slots(std::vector<Op> &ops, const std::vector<long> &color) {
  auto M = [&](long &sl) {
    if (sl >= 0 && sl < (long)color.size()) sl = color[(std::size_t)sl];
  };
  for (Op &o : ops) {
    switch (o.kind) {
      case Op::Kind::Const: case Op::Kind::World: case Op::Kind::Str: case Op::Kind::Return:
        M(o.dst);
        break;
      case Op::Kind::Add: case Op::Kind::Sub: case Op::Kind::Mul: case Op::Kind::Div: case Op::Kind::Mod:
      case Op::Kind::Eq: case Op::Kind::Lt:
        M(o.dst);
        M(o.a);
        M(o.b);
        break;
      case Op::Kind::Call: case Op::Kind::Pap: case Op::Kind::Extern: case Op::Kind::Ctor:
        M(o.dst);
        for (long &a : o.args) M(a);
        break;
      case Op::Kind::Apply:
        M(o.dst);
        M(o.a);
        for (long &a : o.args) M(a);
        break;
      case Op::Kind::Proj: case Op::Kind::Ctag: case Op::Kind::Tagof: case Op::Kind::Copy:
        M(o.dst);
        M(o.a);
        break;
      case Op::Kind::If: case Op::Kind::Switch:
        M(o.a);
        break;
      default:
        break;
    }
    remap_slots(o.then_ops, color);
    remap_slots(o.else_ops, color);
    for (auto &c : o.cases) remap_slots(c.second, color);
    remap_slots(o.default_ops, color);
    remap_slots(o.body_ops, color);
    remap_slots(o.step_ops, color);
  }
}

// Shape tests the typed IR makes redundant (a projection or tag of a non-constructor): off unless
// LEAN_PATHB_PROJ_CHECK asks for them back (the runtime helpers then panic as before).
static const bool g_shape_checks = std::getenv("LEAN_PATHB_PROJ_CHECK") != nullptr;

// Per fun index: every return hands back a scalar (set by compute_ret_small; empty means unknown).
static std::vector<char> g_ret_small;

// Slots whose every definition is a scalar (see the use in lower_fun): constants, comparisons, constructor tags,
// calls of funs that return only scalars, bounds tests, and copies of such slots. Params are excluded.
static std::vector<char> compute_always_small(const Fun &f, long nloc) {
  std::vector<char> always_small(nloc > 0 ? (std::size_t)nloc : 1, 0);
  {
    const long P = (long)f.params.size();
    std::vector<char> has_def(always_small.size(), 0);
    std::vector<std::pair<long, const Op *>> defs;
    std::function<void(const std::vector<Op> &)> walk = [&](const std::vector<Op> &ops) {
      for (const Op &o : ops) {
        SlotSet d;
        op_defs(o, d);
        for (long x : d)
          if (x >= 0 && x < nloc) defs.push_back({x, &o});
        walk(o.then_ops);
        walk(o.else_ops);
        walk(o.default_ops);
        walk(o.body_ops);
        walk(o.step_ops);
        for (const auto &c : o.cases) walk(c.second);
      }
    };
    walk(f.ops);
    for (const auto &xd : defs) has_def[(std::size_t)xd.first] = 1;
    for (long i = P; i < nloc; ++i) always_small[(std::size_t)i] = has_def[(std::size_t)i];
    for (bool changed = true; changed;) {
      changed = false;
      for (const auto &xd : defs) {
        const long x = xd.first;
        const Op &o = *xd.second;
        if (!always_small[(std::size_t)x]) continue;
        bool ok = false;
        switch (o.kind) {
          case Op::Kind::Const: case Op::Kind::Eq: case Op::Kind::Lt: case Op::Kind::Ctag: case Op::Kind::Tagof:
            ok = o.dst == x;
            break;
          case Op::Kind::Copy:
            ok = o.dst == x && o.a >= 0 && o.a < nloc && always_small[(std::size_t)o.a];
            break;
          case Op::Kind::Call:
            ok = o.dst == x && o.a >= 0 && (std::size_t)o.a < g_ret_small.size() && g_ret_small[(std::size_t)o.a];
            break;
          case Op::Kind::Extern:
            ok = o.dst == x && o.ext == "leanrt_arr_inbounds";
            break;
          default:
            break;
        }
        if (!ok) {
          always_small[(std::size_t)x] = 0;
          changed = true;
        }
      }
    }
  }
  return always_small;
}

static void collect_returns(const std::vector<Op> &ops, std::vector<long> &rets) {
  for (const Op &o : ops) {
    if (o.kind == Op::Kind::Return) rets.push_back(o.dst);
    collect_returns(o.then_ops, rets);
    collect_returns(o.else_ops, rets);
    collect_returns(o.default_ops, rets);
    collect_returns(o.body_ops, rets);
    collect_returns(o.step_ops, rets);
    for (const auto &c : o.cases) collect_returns(c.second, rets);
  }
}

// Greatest fixpoint: a fun returns only scalars when each return slot is scalar-only, counting calls
// to such funs as scalar defs (sound by induction on the terminating run).
static void compute_ret_small(const std::vector<Fun> &fns) {
  g_ret_small.assign(fns.size(), 0);
  if (std::getenv("LEAN_PATHB_NORETSMALL")) return;
  std::vector<std::vector<long>> rets(fns.size());
  for (std::size_t k = 0; k < fns.size(); ++k) {
    collect_returns(fns[k].ops, rets[k]);
    g_ret_small[k] = !rets[k].empty();
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t k = 0; k < fns.size(); ++k) {
      if (!g_ret_small[k]) continue;
      const Fun &f = fns[k];
      long nloc = std::max<long>(f.nlocals, (long)f.params.size());
      std::vector<char> sm = compute_always_small(f, nloc);
      for (long r : rets[k])
        if (r < 0 || r >= nloc || !sm[(std::size_t)r]) {
          g_ret_small[k] = 0;
          changed = true;
          break;
        }
    }
  }
}

// The fun with its slots colored, or the fun itself when the liveness scheme does not apply to it.
static Fun color_fun(const Fun &f) {
  g_label_live.clear();
  if (!rc_structured(f.ops) || !terminal_block(f.ops)) return f;
  long P = (long)f.params.size();
  long n = std::max<long>(f.nlocals, P);
  SlotGraph g(n);
  slot_interference(f.ops, SlotSet{}, g);
  SlotSet params;
  for (long i = 0; i < P; ++i) params.insert(i);
  g.clique(params);
  std::vector<long> color((std::size_t)n, -1);
  for (long i = 0; i < P; ++i) color[(std::size_t)i] = i;
  long ncolors = P;
  // A scalar-only slot shares a frame slot only with other scalar-only slots, so the merged slot stays
  // scalar-only (compute_always_small on the colored fun finds it again).
  const std::vector<char> sm = compute_always_small(f, n);
  std::map<long, char> color_class;
  for (long i = 0; i < P; ++i) color_class[i] = 0;
  for (long v = P; v < n; ++v) {
    std::set<long> used;
    for (long u = 0; u < n; ++u)
      if (g.adj[(std::size_t)v][(std::size_t)u] && color[(std::size_t)u] >= 0) used.insert(color[(std::size_t)u]);
    long c = 0;
    while (used.count(c) || (color_class.count(c) && color_class[c] != sm[(std::size_t)v])) ++c;
    color_class[c] = sm[(std::size_t)v];
    color[(std::size_t)v] = c;
    ncolors = std::max(ncolors, c + 1);
  }
  Fun out = f;
  out.nlocals = ncolors;
  remap_slots(out.ops, color);
  if (std::getenv("LEAN_PATHB_SLOT_STATS"))
    std::cerr << "slots " << f.name << ": " << f.nlocals << " -> " << ncolors << "\n";
  return out;
}

// Runtime helpers that take ownership of their arguments (they update an exclusive value in place): the Array
// helpers, String.push and String.append. The others borrow.
static bool extern_owns_args(const std::string &name) {
  return name.rfind("leanrt_array_", 0) == 0 || name == "leanrt_string_push" || name == "leanrt_string_append";
}

// Parameter ownership (Lean's borrow inference, on the lowered funs). A borrowed parameter stays the caller's for
// the whole call: the callee reads it in place and never releases it. An owned one is handed over: the caller moves a
// value that dies at the call (its slot is cleared) and incs any other, and the callee releases it where it dies, so
// an exclusive value stays exclusive down a call chain and Array/String updates on it happen in place. A parameter is
// owned when the body writes it (a self tail call with another argument included), or passes it on to a position
// that takes ownership: an owned parameter of a callee, the closure or an argument of an apply, or a runtime helper
// that owns its arguments (extern_owns_args). The second rule feeds on the callees' masks, so the masks are iterated
// to a fixpoint (a parameter only ever goes from borrowed to owned).
static std::vector<std::vector<char>> g_param_borrowed;

static bool param_is_borrowed(long fn, std::size_t i) {
  if (fn < 0 || (std::size_t)fn >= g_param_borrowed.size()) return false;
  const auto &m = g_param_borrowed[(std::size_t)fn];
  return i < m.size() && m[i] != 0;
}

static std::vector<std::vector<char>> infer_param_borrowed(const std::vector<Fun> &fns) {
  std::vector<std::vector<char>> m(fns.size());
  for (std::size_t k = 0; k < fns.size(); ++k) m[k].assign(fns[k].params.size(), 1);
  bool changed = true;
  while (changed) {
    changed = false;
    for (std::size_t k = 0; k < fns.size(); ++k) {
      const Fun &f = fns[k];
      auto &mk = m[k];
      const long np = (long)f.params.size();
      auto own = [&](long sl) {
        if (sl >= 0 && sl < np && mk[(std::size_t)sl]) {
          mk[(std::size_t)sl] = 0;
          changed = true;
        }
      };
      std::function<void(const std::vector<Op> &)> walk = [&](const std::vector<Op> &ops) {
        for (std::size_t idx = 0; idx < ops.size(); ++idx) {
          const Op &o = ops[idx];
          SlotSet d;
          op_defs(o, d);
          for (long sl : d) own(sl);
          if (o.kind == Op::Kind::Call) {
            const bool self_tail = o.a == (long)k && o.args.size() == f.params.size() && idx + 1 < ops.size() &&
                                   ops[idx + 1].kind == Op::Kind::Return && ops[idx + 1].dst == o.dst;
            for (std::size_t i = 0; i < o.args.size(); ++i) {
              if (self_tail) {
                if (o.args[i] != (long)i) own((long)i);
              } else if (o.a >= 0 && (std::size_t)o.a < m.size() && i < m[(std::size_t)o.a].size() &&
                         !m[(std::size_t)o.a][i]) {
                own(o.args[i]);
              }
            }
          } else if (o.kind == Op::Kind::Apply) {
            own(o.a);
            for (long a : o.args) own(a);
          } else if (o.kind == Op::Kind::Extern && extern_owns_args(o.ext)) {
            for (long a : o.args) own(a);
          }
          walk(o.then_ops);
          walk(o.else_ops);
          walk(o.default_ops);
          walk(o.body_ops);
          walk(o.step_ops);
          for (const auto &c : o.cases) walk(c.second);
        }
      };
      walk(f.ops);
    }
  }
  return m;
}

static std::string lower_fun(const Fun &f, int k, const std::vector<Fun> &all, bool is_entry,
                               const std::map<std::string, std::size_t> &str_index, bool noinline) {
  std::size_t max_args = 0, max_uargs = 0;
  bool any_ub_callee = false;
  max_call_args(f.ops, all, max_args, max_uargs, any_ub_callee);
  if (f.unboxed && !f.params.empty()) max_uargs = std::max(max_uargs, f.params.size());
  std::ostringstream out;
  long nloc = f.nlocals;
  out << "(function \"leanf_" << k << "\" (ret void) (params (param %0 \"ret\" (ptr (struct \"LO\"))) (param %1 \"args\" (ptr (struct \"LO\"))))\n";
  for (long i = 0; i < std::max<long>(nloc, 1); ++i) out << "  (slot \"s" << i << "\" long 8 8)\n";
  if (max_args > 0)
    out << "  (slot \"argv\" (struct \"LO\") " << max_args * kLoBytes << " 8)\n";
  // Scratch for dummy values (erased pap captures).
  out << "  (slot \"tmp\" (struct \"LO\") " << kLoBytes << " 8)\n";
  bool use_lloc = f.unboxed || any_ub_callee;
  // Raw shadows of scalar slots (lr<i>) are never read in a boxed body: an unboxed call's raw result goes through
  // the one ubres slot and is boxed into its slot at once. LEAN_PATHB_LLOC_SHADOW keeps the old shadow stores.
  const bool lloc_shadow = use_lloc && std::getenv("LEAN_PATHB_LLOC_SHADOW");
  if (lloc_shadow) {
    for (long i = 0; i < std::max<long>(nloc, 1); ++i) out << "  (slot \"lr" << i << "\" long 8 8)\n";
  }
  if (use_lloc) out << "  (slot \"ubres\" long 8 8)\n";
  // A call whose result is scalar-only lands here and is copied to its slot, so the slot's address never escapes
  // to the callee (QBE keeps such a slot in a register).
  out << "  (slot \"cres\" long 8 8)\n";
  // A raw constructor tag for the switch just after its ctag (raw_tag_switch).
  out << "  (slot \"rtag\" long 8 8)\n";
  if (f.unboxed) out << "  (slot \"ubret\" long 8 8)\n";
  // Reuse tokens (one per constructor size): a dying constructor's cell handed to the next constructor of its size.
  for (int n = 1; n <= 4; ++n) out << "  (slot \"rtok" << n << "\" long 8 8)\n";
  if (max_uargs > 0)
    out << "  (slot \"uargv\" long " << max_uargs * 8 << " 8)\n";
  int next_reg = 3;
  auto reg = [&]() { return "%" + std::to_string(next_reg++); };
  if (is_entry) {
    // Fun 0 runs first: hand every fun's ops to the runtime once per process.
    std::string rf = reg(), need = reg();
    out << "  (let " << rf << " int (load int @\"leanops_reg\"))\n";
    out << "  (let " << need << " bool (eq int " << rf << " (const int 0)))\n";
    out << "  (if " << need << " (then\n";
    out << "    (store int @\"leanops_reg\" (const int 1))\n";
    for (std::size_t i = 0; i < all.size(); ++i) {
      out << "    (eval (call void &\"leanrt_register_ops\" (const long " << i << ") @\"leanops_" << i << "\"))\n";
    }
    out << "  ))\n";
  }
  if (f.unboxed) {
    // Boxed-entry -> unboxed fast path: check param scalar tags, run leanf_K_ub,
    // and return without initializing loc[] or doing any RC work on success.
    std::string allok = reg();
    out << "  (let " << allok << " bool (eq int (const int 0) (const int 0)))\n";
    std::string uargp = reg();
    if (f.params.empty()) {
      out << "  (let " << uargp << " (ptr long) $\"ubret\")\n";
    } else {
      out << "  (let " << uargp << " (ptr long) $\"uargv\")\n";
      for (std::size_t i = 0; i < f.params.size(); ++i) {
        std::string sp = reg(), wv = reg(), is1 = reg(), next = reg(), uv, di = reg();
        out << "  (let " << sp << " (ptr (struct \"LO\")) (offset %1 " << i * kLoBytes << "))\n";
        out << "  (let " << wv << " long (load long " << sp << "))\n";
        is1 = emit_is_scalar(out, reg, wv);
        out << "  (let " << next << " bool (and bool " << allok << " " << is1 << "))\n";
        allok = next;
        uv = emit_unbox(out, reg, wv);
        out << "  (let " << di << " (ptr long) (offset " << uargp << " " << i * 8 << "))\n";
        out << "  (store long " << di << " " << uv << ")\n";
      }
    }
    std::string uret = reg(), ok = reg(), okb = reg();
    out << "  (let " << uret << " (ptr long) $\"ubret\")\n";
    out << "  (if " << allok << " (then (let " << ok << " int (call int &\"leanf_" << k << "_ub\" " << uret << " "
        << uargp << ")) (let " << okb << " bool (ne int " << ok << " (const int 0))) (if " << okb << " (then";
    std::string uv = reg(), bw;
    out << " (let " << uv << " long (load long " << uret << "))";
    bw = emit_box(out, reg, uv);
    out << " (store long %0 " << bw << ")";
    out << " (return)))))\n";
  }
  // Parameter slots are overwritten by the param copies below before anything reads them, so only the
  // other slots need the UNBOUND zeroing (a dec_before_write reads the old value of any local slot).
  for (long i = (long)f.params.size(); i < nloc; ++i) {
    const std::string zp = reg();
    out << "  (let " << zp << " (ptr long) $\"s" << i << "\")\n";
    out << "  (store long " << zp << " (const long 0))\n";
  }
  // Borrowed or owned, per parameter: the module-wide masks (infer_param_borrowed), which every caller sees too.
  std::vector<char> param_borrowed(f.params.size(), 1);
  for (std::size_t i = 0; i < f.params.size(); ++i) param_borrowed[i] = param_is_borrowed(k, i) ? 1 : 0;
  auto is_borrowed = [&](long sl) { return sl >= 0 && sl < (long)f.params.size() && param_borrowed[(std::size_t)sl] != 0; };
  // A slot's address. A borrowed parameter lives in args (the caller keeps it for the whole call), every other
  // slot in the frame. Parameter slots are never written when they are borrowed (writes_param), so this is the
  // only place their location is decided.
  auto slot_ptr = [&](long slot) -> std::string {
    if (is_borrowed(slot)) return std::string("(offset %1 ") + std::to_string(slot * kLoBytes) + ")";
    return "$\"s" + std::to_string(slot) + "\"";
  };
  auto locp = [&](long slot, const std::string &r) {
    out << "  (let " << r << " (ptr (struct \"LO\")) " << slot_ptr(slot) << ")\n";
  };
  auto llocp = [&](long slot, const std::string &r) {
    out << "  (let " << r << " (ptr long) $\"lr" << slot << "\")\n";
  };
  // Unboxed-ness per slot: small consts are small; unboxed call results land in
  // lloc. Params are NOT trusted here (boxed callers are untrusted); the ub call
  // sites below check LO tags at run time, so soundness never depends on tracking.
  // Large functions use out-of-line RC calls so deep match trees don't blow up QBE's CFG.
  g_outline_rc = (nloc > 48);
  // Slots that hold a scalar wherever they hold anything: every definition is a constant, a comparison, a
  // constructor tag or a copy of such a slot (params excluded: their callers are not tracked). They count as
  // small at every point, so the facts that reset at join points and loop heads start from them, and a slot
  // reused per iteration (a self tail call's body) needs no release or tag test before it is written or read.
  std::vector<char> always_small = compute_always_small(f, nloc);
  std::vector<char> small = always_small;
  // Slots known to hold a heap constructor: a projection from them succeeded (the runtime helper panics on
  // anything else) and nothing has written them since. A later projection skips the shape test.
  std::vector<char> isctor(nloc > 0 ? (std::size_t)nloc : 1, 0);
  // Join points: the number of gotos to each label in the whole body, and the meet of what is known at the ones
  // emitted so far (count, facts).
  std::map<long, long> goto_total;
  std::map<long, std::pair<long, std::vector<char>>> label_small;
  {
    std::function<void(const std::vector<Op> &)> count = [&](const std::vector<Op> &ops) {
      for (const Op &x : ops) {
        if (x.kind == Op::Kind::Goto) ++goto_total[x.a];
        count(x.then_ops);
        count(x.else_ops);
        count(x.body_ops);
        count(x.step_ops);
        count(x.default_ops);
        for (const auto &c : x.cases) count(c.second);
      }
    };
    count(f.ops);
  }
  // Borrowed parameters: the caller keeps each argument alive until the call returns, so they are read in place
  // from args and never released here. Owned parameters were handed over by the caller (moved or inc'd there):
  // their values move into frame slots, and the frame releases them where they die.
  for (std::size_t i = 0; i < f.params.size(); ++i) {
    std::string dst = reg(), src = reg();
    if (is_borrowed((long)i)) continue;  // read in place from args (slot_ptr)
    out << "  (let " << dst << " (ptr (struct \"LO\")) $\"s" << i << "\")\n";
    out << "  (let " << src << " (ptr (struct \"LO\")) (offset %1 " << i * kLoBytes << "))\n";
    out << "  (copy " << kLoBytes << " " << dst << " " << src << ")\n";
  }
  // Release a slot's old reference before overwriting it (UNBOUND/small are
  // no-ops). Skipped when dst aliases a source (e.g. call args): the old value
  // flows into the op, so freeing it first would be use-after-free; the one
  // leaked ref in that rare shape is documented in lean-pathb.md.
  auto dec_before_write = [&](long dst, const std::vector<long> &srcs) {
    for (long s : srcs) {
      if (s == dst) return;
    }
    if (dst < 0 || dst >= nloc || small[(std::size_t)dst]) return;
    std::string dp = reg();
    locp(dst, dp);
    emit_rc(out, dp, false, reg);
  };
  auto dec_slot = [&](long dst) {
    if (dst < 0 || dst >= nloc) return;
    std::string dp = reg();
    locp(dst, dp);
    emit_rc(out, dp, false, reg);
  };
  // Recursive over nested arms (if/switch/loop bodies). Indentation is cosmetic:
  // the emitter tokenizes, so nested emission reuses the same two-space prefix.
  std::function<void(const std::vector<Op> &, const SlotSet &)> emit_ops;
  // A call to this fun with one argument per parameter (none erased), whose result the next op returns.
  auto self_tail_call = [&](const Op &o, const std::vector<Op> &ops) {
    // A Call only: for other ops `a` is an operand slot, which may equal this fun's index by accident.
    if (o.kind != Op::Kind::Call || o.a != k || o.args.size() != f.params.size()) return false;
    for (long a : o.args)
      if (a < 0) return false;
    std::size_t idx = (std::size_t)(&o - ops.data());
    return idx + 1 < ops.size() && ops[idx + 1].kind == Op::Kind::Return && ops[idx + 1].dst == o.dst;
  };
  g_label_live.clear();
  const bool rc_live = rc_structured(f.ops) && terminal_block(f.ops);
  const SlotSet body_in = rc_live ? live_block(f.ops, SlotSet{}) : SlotSet{};
  // Arguments in consecutive caller slots (none erased): the callee can read them in place, so no argv copy.
  // The callee's entry copies its params out of args before it writes its result, and the caller's frame
  // outlives the call, so the in-place pointer is as valid as argv (see the call emission).
  auto consecutive_args = [&](const Op &o) {
    if (o.args.empty()) return false;
    for (std::size_t i = 0; i < o.args.size(); ++i)
      if (o.args[i] < 0 || o.args[i] != o.args[0] + (long)i) return false;
    // Only borrowed parameters: they sit contiguously in args (slot_ptr). A frame slot is its own alloca now
    // (per-slot storage), so consecutive slot numbers are not consecutive addresses; those calls stage argv.
    for (long a : o.args)
      if (!is_borrowed(a)) return false;
    return true;
  };
  // Deferred projection counts (Lean's expanded reset): a projection from an owned constructor slot X does not inc
  // the field at once. The field's slot D is "pending": it shares X's reference while X is alive and D is only read
  // (compared, tested, passed to a borrowed position, copied). Anything else that would consume D or change X first
  // emits the deferred inc (materialize). When X is released with fields still pending, an exclusive X is freed
  // without touching those fields (their references move to the D slots) and a shared X incs them and is dec'd; a
  // pending D released first drops nothing (its reference was never counted, X's field still holds it).
  std::map<long, std::vector<std::pair<long, long>>> pend;  // X -> (field index, D)
  std::map<long, long> pend_of;                              // D -> X
  // Constructor reuse (Lean's reset/reuse): when a split release frees a cell whose every field was kept, and a
  // constructor of the same size follows in the same straight-line run of ops, the cell goes to that constructor
  // through rtok<n> (0 when the cell turned out unfit at run time) instead of the free list. reuse_scan names the
  // ops that follow the release point; reuse_target maps each constructor op that takes a token to its size.
  const std::vector<Op> *reuse_scan = nullptr;
  std::size_t reuse_from = 0;
  std::map<const Op *, int> reuse_target;
  // A comparison read at once by the switch after it: the switch branches on the comparison's bool (an if) rather
  // than matching the tagged word stored for the slot.
  std::map<const Op *, std::string> fused_bool;
  // A switch on a raw constructor tag (the ctag just before it, when the switch is the tag's last reader): it
  // compares the raw case values, and the ctag skips boxing the tag.
  std::set<const Op *> raw_tag_switch;
  // Within one straight run of ops: the bool register of a slot a fast comparison just set, and the value of a slot
  // a constant just set. A comparison of such a slot with the constant 1 (true) is that bool again.
  std::map<long, std::string> bool_of;
  std::map<long, long> const_of;
  // Transparent labels (Fun::transparent_labels): the pending projections every edge into each carries. They must
  // agree; the label then starts from them instead of a flush.
  std::map<long, std::pair<std::map<long, std::vector<std::pair<long, long>>>, std::map<long, long>>> tl_state;
  auto transparent = [&](const Op &x) {
    return (x.kind == Op::Kind::Goto || x.kind == Op::Kind::Label) && f.transparent_labels.count(x.a) > 0;
  };
  const bool fuse_on = !std::getenv("LEAN_PATHB_NOFUSE");
  std::set<int> tok_live;
  const bool reuse_on = !std::getenv("LEAN_PATHB_NOREUSE");
  auto materialize_d = [&](long d) {
    auto it = pend_of.find(d);
    if (it == pend_of.end()) return;
    auto &v = pend[it->second];
    for (std::size_t i = 0; i < v.size(); ++i)
      if (v[i].second == d) {
        v.erase(v.begin() + (long)i);
        break;
      }
    if (v.empty()) pend.erase(it->second);
    pend_of.erase(it);
    std::string p = reg();
    locp(d, p);
    emit_rc(out, p, true, reg);
  };
  auto materialize_x = [&](long x) {
    auto it = pend.find(x);
    if (it == pend.end()) return;
    std::vector<long> ds;
    for (const auto &fd : it->second) ds.push_back(fd.second);
    for (long d : ds) materialize_d(d);
  };
  auto materialize_all = [&]() {
    std::vector<long> ds;
    for (const auto &kv : pend_of) ds.push_back(kv.first);
    for (long d : ds) materialize_d(d);
  };
  // Release X with pending fields: the split described above.
  auto release_split = [&](long x) {
    auto it = pend.find(x);
    std::vector<std::pair<long, long>> fds = it->second;
    pend.erase(it);
    long keep = 0;
    for (const auto &fd : fds) {
      pend_of.erase(fd.second);
      keep |= 1L << fd.first;
    }
    std::string p = reg(), w = reg(), cp = reg(), rc = reg(), ex = reg();
    locp(x, p);
    out << "  (let " << w << " long (load long " << p << "))\n";
    out << "  (let " << cp << " (ptr long) (i2p (ptr long) " << w << "))\n";
    out << "  (let " << rc << " long (load long " << cp << "))\n";
    out << "  (let " << ex << " bool (eq long " << rc << " (const long 1)))\n";
    int reuse_n = 0;
    if (reuse_on && reuse_scan) {
      for (std::size_t j = reuse_from; j < reuse_scan->size(); ++j) {
        const Op &q = (*reuse_scan)[j];
        const Op::Kind k = q.kind;
        if (k == Op::Kind::Label || k == Op::Kind::Goto || k == Op::Kind::Return || k == Op::Kind::Unreachable ||
            k == Op::Kind::Break || k == Op::Kind::Continue || k == Op::Kind::If || k == Op::Kind::Switch ||
            k == Op::Kind::Loop || (k == Op::Kind::Call && self_tail_call(q, *reuse_scan)))
          break;
        if (k != Op::Kind::Ctor || q.args.empty() || q.args.size() > 4) continue;
        const int n = (int)q.args.size();
        if (reuse_target.count(&q) || tok_live.count(n)) continue;
        if ((keep & ((1L << n) - 1)) != (1L << n) - 1) continue;
        reuse_n = n;
        reuse_target[&q] = n;
        tok_live.insert(n);
        break;
      }
    }
    if (reuse_n) {
      // Fit: rc 1 and exactly reuse_n fields (all kept, so nothing inside is dropped). Unfit cells take the
      // usual free; the token stays 0 and the constructor allocates.
      std::string hp = reg(), hw = reg(), nf = reg(), nf2 = reg(), fit = reg();
      out << "  (store long $\"rtok" << reuse_n << "\" (const long 0))\n";
      out << "  (if " << ex << " (then\n";
      out << "  (let " << hp << " (ptr long) (offset " << cp << " 8))\n";
      out << "  (let " << hw << " long (load long " << hp << "))\n";
      out << "  (let " << nf << " long (cshr long " << hw << " (const long 16)))\n";
      out << "  (let " << nf2 << " long (and long " << nf << " (const long 65535)))\n";
      out << "  (let " << fit << " bool (eq long " << nf2 << " (const long " << reuse_n << ")))\n";
      out << "  (if " << fit << " (then (store long $\"rtok" << reuse_n << "\" " << w
          << ")) (else (eval (call void &\"leanrt_ctor_free_keep_v\" " << w << " (const long " << keep << ")))))";
      out << ") (else\n";
    } else {
    out << "  (if " << ex << " (then (eval (call void &\"leanrt_ctor_free_keep_v\" " << w << " (const long " << keep
        << ")))) (else\n";
    }
    for (const auto &fd : fds) {
      std::string fp = reg(), fw = reg();
      out << "  (let " << fp << " (ptr long) (offset " << cp << " " << kCtorFields + 8 * fd.first << "))\n";
      out << "  (let " << fw << " long (load long " << fp << "))\n";
      emit_rc_val(out, fw, true, reg, true);
    }
    std::string r2 = reg();
    out << "  (let " << r2 << " long (wsub long " << rc << " (const long 1)))\n";
    out << "  (store long " << cp << " " << r2 << ")\n";
    out << "  ))\n";
    std::string t = reg();
    out << "  (let " << t << " (ptr long) (offset " << p << " 0))\n";
    out << "  (store long " << t << " (const long 0))\n";
    small[(std::size_t)x] = 1;  // holds nothing now: a later release or overwrite has nothing to drop
  };
  // Release a slot's value now (dec) and clear its tag, so no later overwrite or exit releases it again.
  auto release_slot = [&](long sl, bool known_bound = false) {
    if (sl < 0 || sl >= nloc) return;
    if (is_borrowed(sl)) return;  // the caller owns this value for the whole call
    if (pend.count(sl)) {
      release_split(sl);
      return;
    }
    if (pend_of.count(sl)) {  // its reference is X's: nothing to drop
      long x = pend_of[sl];
      auto &v = pend[x];
      for (std::size_t i = 0; i < v.size(); ++i)
        if (v[i].second == sl) {
          v.erase(v.begin() + (long)i);
          break;
        }
      if (v.empty()) pend.erase(x);
      pend_of.erase(sl);
      std::string p = reg(), t = reg();
      locp(sl, p);
      out << "  (let " << t << " (ptr long) (offset " << p << " 0))\n";
      out << "  (store long " << t << " (const long 0))\n";
      small[(std::size_t)sl] = 1;
      return;
    }
    if (small[(std::size_t)sl]) return;  // known small on every path here: nothing to release
    std::string p = reg(), t = reg();
    locp(sl, p);
    emit_rc(out, p, false, reg, known_bound);
    out << "  (let " << t << " (ptr long) (offset " << p << " 0))\n";
    out << "  (store long " << t << " (const long 0))\n";
    small[(std::size_t)sl] = 1;  // cleared: holds nothing (every def sets small for its dst again)
  };
  // Slots that die at the arm/op boundary: live before, not live after.
  auto release_dying = [&](const Op &prev, const SlotSet &after) {
    SlotSet touched;
    op_uses(prev, touched);
    op_defs(prev, touched);
    for (long sl : touched)
      if (!after.count(sl)) release_slot(sl);
  };
  auto arm_releases = [&](const SlotSet &in_branch, const std::vector<Op> &arm, const SlotSet &after) {
    SlotSet in_arm = live_block(arm, after);
    for (long sl : in_branch)
      if (!in_arm.count(sl)) release_slot(sl);
  };
  emit_ops = [&](const std::vector<Op> &ops, const SlotSet &after_block) {
  // Live-in per op position (only when the liveness scheme applies; otherwise the sets are unused).
  std::vector<SlotSet> lin(ops.size() + 1);
  lin[ops.size()] = after_block;
  if (rc_live)
    for (std::size_t i = ops.size(); i-- > 0;) lin[i] = live_op(ops[i], lin[i + 1]);
  // An argument handed over to an owned position (an owned parameter of a callee, an apply): the value at di (a
  // copy of slot sl) gets a count of its own, or, when the slot dies at this op and the op names it once, the slot
  // gives its count up instead (it is cleared, so no later release drops it).
  auto hand_over = [&](std::ostream &b, std::size_t at, const Op &op, long sl, const std::string &di,
                       const std::string &sp) {
    if (sl < 0 || sl >= nloc) return;
    std::size_t uses = 0;
    for (long a : op.args) uses += a == sl;
    if (op.kind == Op::Kind::Apply && op.a == sl) ++uses;
    const bool dies = rc_live && !is_borrowed(sl) && at + 1 < lin.size() && !lin[at + 1].count(sl);
    if (dies && uses == 1) {
      std::string t = reg();
      b << "  (let " << t << " (ptr long) (offset " << sp << " 0))\n";
      b << "  (store long " << t << " (const long 0))\n";
      return;
    }
    if (small[(std::size_t)sl]) return;
    std::ostringstream tmp;
    emit_rc(tmp, di, true, reg);
    b << tmp.str();
  };
  bool_of.clear();
  const_of.clear();
  for (std::size_t idx = 0; idx < ops.size(); ++idx) {
  const Op &o = ops[idx];
  if (o.dst >= 0 && o.dst < nloc) isctor[(std::size_t)o.dst] = 0;  // over-clears (Inc/Dec): harmless
  {
    // The facts hold in one straight run: forget them at control flow (and after a branch, whose arms set their
    // own), and for every slot this op writes.
    auto ctl = [](const Op &x) {
      return x.kind == Op::Kind::Label || x.kind == Op::Kind::Goto || x.kind == Op::Kind::Return ||
             x.kind == Op::Kind::If || x.kind == Op::Kind::Switch || x.kind == Op::Kind::Loop ||
             x.kind == Op::Kind::Break || x.kind == Op::Kind::Continue;
    };
    if (ctl(o) || (idx > 0 && ctl(ops[idx - 1]))) {
      bool_of.clear();
      const_of.clear();
    } else {
      SlotSet dd;
      op_defs(o, dd);
      for (long x : dd) {
        bool_of.erase(x);
        const_of.erase(x);
      }
    }
  }
  // The previous op's dying slots are released before this op (a block ends in a terminator, so the
  // last op never needs this). A self tail call releases its own dying slots before its jump. A label is only
  // reached by its gotos (the op before it is a terminator), so nothing is released in front of it.
  if (rc_live && idx > 0 && o.kind != Op::Kind::Label && !self_tail_call(ops[idx - 1], ops)) {
    reuse_scan = &ops;
    reuse_from = idx;
    release_dying(ops[idx - 1], lin[idx]);
    reuse_scan = nullptr;
  }
  if (!pend_of.empty()) {
    // Pending projections (see pend): emit the deferred incs this op needs first.
    const bool flush = ((o.kind == Op::Kind::Label || o.kind == Op::Kind::Goto) && !transparent(o)) ||
                       o.kind == Op::Kind::Return ||
                       o.kind == Op::Kind::Loop || o.kind == Op::Kind::Break || o.kind == Op::Kind::Continue ||
                       ((o.kind == Op::Kind::If || o.kind == Op::Kind::Switch) && !terminal_op(o)) ||
                       (o.kind == Op::Kind::Call && self_tail_call(o, ops)) || o.kind == Op::Kind::Inc ||
                       o.kind == Op::Kind::Dec;
    if (flush) {
      materialize_all();
    } else {
      SlotSet defs, uses;
      op_defs(o, defs);
      op_uses(o, uses);
      // A use that only reads the value (it stays where it is, uncounted by the op).
      auto reads_only = [&](long sl) {
        switch (o.kind) {
          case Op::Kind::Eq: case Op::Kind::Lt: case Op::Kind::Add: case Op::Kind::Sub: case Op::Kind::Mul:
          case Op::Kind::Div: case Op::Kind::Mod: case Op::Kind::Ctag: case Op::Kind::Tagof: case Op::Kind::Proj:
          case Op::Kind::Copy: case Op::Kind::If: case Op::Kind::Switch:
            return true;
          case Op::Kind::Extern:
            return !extern_owns_args(o.ext);
          case Op::Kind::Call:
            for (std::size_t i = 0; i < o.args.size(); ++i)
              if (o.args[i] == sl && !param_is_borrowed(o.a, i)) return false;
            return true;
          default:
            return false;
        }
      };
      for (long sl : defs) {
        materialize_d(sl);
        materialize_x(sl);
      }
      for (long sl : uses) {
        if (reads_only(sl)) continue;
        materialize_d(sl);
        materialize_x(sl);
      }
    }
  }
    if (o.kind == Op::Kind::Const) {
      dec_before_write(o.dst, {});
      std::string p = reg();
      locp(o.dst, p);
      // Scalar word (n << 1) | 1 for Nat, Bool and Unit alike (Unit and false are 0, true is 1).
      if (o.value < 0 || o.value > (long)((1L << 62) - 1)) refuse("constant wider than 62 bits not lowered yet");
      out << "  (store long " << p << " (const long " << ((o.value << 1) | 1L) << "))\n";
      const_of[o.dst] = o.value;
      if (o.dst < nloc) {  // Nat, Bool and Unit constants are all scalar words
        small[(std::size_t)o.dst] = 1;
        if (lloc_shadow) {
          std::string lp = reg();
          llocp(o.dst, lp);
          out << "  (store long " << lp << " (const long " << o.value << "))\n";
        }
      }
    } else if (o.kind == Op::Kind::Add || o.kind == Op::Kind::Sub || o.kind == Op::Kind::Mul ||
               o.kind == Op::Kind::Div || o.kind == Op::Kind::Mod || o.kind == Op::Kind::Eq ||
               o.kind == Op::Kind::Lt) {
      dec_before_write(o.dst, {o.a, o.b});
      if (o.kind == Op::Kind::Eq || o.kind == Op::Kind::Lt) {
        // Comparison to a 0/1 scalar: inline payload compare with a scalar guard, falling back to
        // leanrt_nat_eq/lt (same GMP semantics for bignums). The result word is box(0) or box(1).
        std::string dst = reg();
        locp(o.dst, dst);
        std::string la = reg(), lb = reg();
        locp(o.a, la);
        locp(o.b, lb);
        std::string wa = reg(), wb = reg();
        out << "  (let " << wa << " long (load long " << la << "))\n";
        out << "  (let " << wb << " long (load long " << lb << "))\n";
        const bool ka = o.a >= 0 && o.a < nloc && small[(std::size_t)o.a];
        const bool kb = o.b >= 0 && o.b < nloc && small[(std::size_t)o.b];
        if ((o.kind == Op::Kind::Eq && (ka || kb)) || (ka && kb)) {
          // One side is a known scalar (a literal, a comparison result): a Nat equals it exactly when the words are
          // equal, since bignums are normalized above the scalar range and so never equal one. Two known scalars
          // order as their payloads do, so `<` compares the tagged words. No guard, no helper.
          std::string c = reg();
          const std::string x = reg(), y = reg(), z = reg();
          auto fwd = [&](long flag, long other) {
            auto bi = bool_of.find(flag);
            auto ci = const_of.find(other);
            return bi != bool_of.end() && ci != const_of.end() && ci->second == 1 ? bi->second : std::string();
          };
          std::string same = o.kind == Op::Kind::Eq && fuse_on ? fwd(o.a, o.b) : std::string();
          if (same.empty() && o.kind == Op::Kind::Eq && fuse_on) same = fwd(o.b, o.a);
          if (!same.empty()) c = same;  // flag == true is the flag
          else
            out << "  (let " << c << " bool (" << (o.kind == Op::Kind::Eq ? "eq" : "lt.s") << " long " << wa << " "
                << wb << "))\n";
          if (fuse_on) bool_of[o.dst] = c;
          out << "  (let " << x << " long (iconv long " << c << "))\n";
          out << "  (let " << y << " long (wadd long " << x << " " << x << "))\n";
          out << "  (let " << z << " long (or long " << y << " (const long 1)))\n";
          out << "  (store long " << dst << " " << z << ")\n";
          if (fuse_on && idx + 1 < ops.size() &&
              (ops[idx + 1].kind == Op::Kind::Switch || ops[idx + 1].kind == Op::Kind::If) && ops[idx + 1].a == o.dst)
            fused_bool[&ops[idx + 1]] = c;
          if (o.dst < nloc) {
            small[(std::size_t)o.dst] = 1;
            if (lloc_shadow) {
              std::string lp = reg();
              llocp(o.dst, lp);
              out << "  (store long " << lp << " " << x << ")\n";
            }
          }
          continue;
        }
        std::string sa = emit_is_scalar(out, reg, wa), sb = emit_is_scalar(out, reg, wb), both = reg();
        out << "  (let " << both << " bool (and bool " << sa << " " << sb << "))\n";
        std::string xa, xb, r = reg();
        out << "  (if " << both << " (then\n";
        xa = emit_unbox(out, reg, wa);
        xb = emit_unbox(out, reg, wb);
        const char *cmp = o.kind == Op::Kind::Eq ? "eq" : "lt.s";
        out << "  (let " << r << " bool (" << cmp << " long " << xa << " " << xb << "))\n";
        out << "  (if " << r << " (then (store long " << dst << " (const long 3))) (else (store long " << dst << " (const long 1))))\n";
        out << "  ) (else";
        const char *hfn = o.kind == Op::Kind::Eq ? "leanrt_nat_eq" : "leanrt_nat_lt";
        {
          const std::string wa = reg(), wb = reg(), wr = reg();
          out << " (let " << wa << " long (load long " << la << ")) (let " << wb << " long (load long " << lb
              << ")) (let " << wr << " long (call long &\"" << hfn << "_v\" " << wa << " " << wb << ")) (store long "
              << dst << " " << wr << ")";
        }
        out << "))\n";
        // Both paths produce a 0/1 scalar: usable as an if condition or ub arg.
        if (o.dst < nloc) {
          small[(std::size_t)o.dst] = 1;
          if (lloc_shadow) {
            std::string lp = reg(), wv = reg();
            llocp(o.dst, lp);
            out << "  (let " << wv << " long (load long " << dst << "))\n";
            std::string lv = emit_unbox(out, reg, wv);
            out << "  (store long " << lp << " " << lv << ")\n";
          }
        }
        continue;
      }
      std::string dst = reg(), lhs = reg(), rhs = reg();
      locp(o.dst, dst);
      locp(o.a, lhs);
      locp(o.b, rhs);
      const char *fn = o.kind == Op::Kind::Add   ? "leanrt_nat_add"
                       : o.kind == Op::Kind::Sub ? "leanrt_nat_sub"
                       : o.kind == Op::Kind::Mul ? "leanrt_nat_mul"
                       : o.kind == Op::Kind::Div ? "leanrt_nat_div"
                                                : "leanrt_nat_mod";
      {
        const std::string wa = reg(), wb = reg(), wr = reg();
        out << "  (let " << wa << " long (load long " << lhs << "))\n";
        out << "  (let " << wb << " long (load long " << rhs << "))\n";
        // The other operand a small constant c just set (const_of): work on the tagged word, whose payload is n in
        // 2n+1 (mod 2^64). Adding 2c carries out of the word exactly when n + c reaches 2^63; subtracting stays at
        // or above the word 1 (payload 0) exactly when the word exceeds 2c.
        long kc = -1;
        if (fuse_on && (o.kind == Op::Kind::Add || o.kind == Op::Kind::Sub) && const_of.count(o.b) &&
            const_of[o.b] >= 0 && const_of[o.b] < (1L << 60))
          kc = const_of[o.b];
        if (kc > 0) {
          const std::string lo = reg(), odd = reg(), r = reg(), in = reg(), ok = reg(), res = reg(), slow = reg();
          out << "  (let " << lo << " long (and long " << wa << " (const long 1)))\n";
          out << "  (let " << odd << " bool (ne long " << lo << " (const long 0)))\n";
          out << "  (let " << res << " long (const long 0))\n";
          if (o.kind == Op::Kind::Add) {
            out << "  (let " << r << " long (wadd long " << wa << " (const long " << 2 * kc << ")))\n";
            out << "  (let " << in << " bool (lt.u long " << wa << " " << r << "))\n";
            out << "  (let " << ok << " bool (and bool " << odd << " " << in << "))\n";
            out << "  (if " << ok << " (then (set " << res << " " << r << ")) (else (let " << slow
                << " long (call long &\"leanrt_nat_add_v\" " << wa << " " << wb << ")) (set " << res << " " << slow
                << ")))\n";
          } else {
            out << "  (let " << r << " long (wsub long " << wa << " (const long " << 2 * kc << ")))\n";
            out << "  (let " << in << " bool (lt.u long (const long " << 2 * kc << ") " << wa << "))\n";
            out << "  (if " << odd << " (then (if " << in << " (then (set " << res << " " << r << ")) (else (set "
                << res << " (const long 1))))) (else (let " << slow << " long (call long &\"leanrt_nat_sub_v\" "
                << wa << " " << wb << ")) (set " << res << " " << slow << ")))\n";
          }
          out << "  (store long " << dst << " " << res << ")\n";
        } else if (o.kind == Op::Kind::Add || o.kind == Op::Kind::Sub) {
          // Inline small-Nat fast path (lean.h does the same): both operands scalars, payloads x = w >> 1 are
          // non-negative and below 2^63. Add overflows past 2^63 exactly when the signed sum is negative;
          // Sub saturates at 0 (a comparison). Anything else takes the runtime helper, which keeps the
          // bignum and overflow rules.
          const std::string xa = emit_unbox(out, reg, wa), xb = emit_unbox(out, reg, wb);
          const std::string ba = emit_is_scalar(out, reg, wa), bb = emit_is_scalar(out, reg, wb);
          const std::string both = reg(), res = reg(), r = reg();
          // emit_unbox: a masked arithmetic shift, so the payload is right for every scalar (a plain cshr on long
          // is arithmetic and sign-extends payloads at or above 2^62).
          out << "  (let " << both << " bool (and bool " << ba << " " << bb << "))\n";
          out << "  (let " << res << " long (const long 0))\n";
          const std::string slow = reg();
          if (o.kind == Op::Kind::Add) {
            const std::string sum = reg(), top = reg(), okn = reg(), ok = reg(), dbl = reg();
            out << "  (let " << sum << " long (wadd long " << xa << " " << xb << "))\n";
            out << "  (let " << top << " long (cshr long " << sum << " (const long 63)))\n";
            out << "  (let " << okn << " bool (eq long " << top << " (const long 0)))\n";
            out << "  (let " << ok << " bool (and bool " << both << " " << okn << "))\n";
            const std::string tag1 = reg();
            out << "  (if " << ok << " (then (let " << dbl << " long (wmul long " << sum << " (const long 2)))"
                << " (let " << tag1 << " long (or long " << dbl << " (const long 1))) (set " << res << " " << tag1 << "))"
                << " (else (let " << slow << " long (call long &\"leanrt_nat_add_v\" " << wa << " " << wb << ")) (set " << res << " " << slow << ")))\n";
          } else {
            const std::string lt = reg(), diff = reg(), dbl = reg();
            out << "  (let " << lt << " bool (lt.s long " << xa << " " << xb << "))\n";
            out << "  (let " << diff << " long (wsub long " << xa << " " << xb << "))\n";
            out << "  (let " << dbl << " long (wmul long " << diff << " (const long 2)))\n";
            const std::string tag2 = reg();
            out << "  (let " << tag2 << " long (or long " << dbl << " (const long 1)))\n";
            out << "  (if " << both << " (then (if " << lt << " (then (set " << res << " (const long 1)))"
                << " (else (set " << res << " " << tag2 << "))))"
                << " (else (let " << slow << " long (call long &\"leanrt_nat_sub_v\" " << wa << " " << wb << ")) (set " << res << " " << slow << ")))\n";
          }
          out << "  (store long " << dst << " " << res << ")\n";
        } else {
          out << "  (let " << wr << " long (call long &\"" << fn << "_v\" " << wa << " " << wb << "))\n";
          out << "  (store long " << dst << " " << wr << ")\n";
        }
      }
      if (o.dst < nloc) small[(std::size_t)o.dst] = 0;
    } else if (o.kind == Op::Kind::Call && self_tail_call(o, ops)) {
      // Self tail call (the call's result is returned at once): load the new arguments (unless unchanged or
      // borrowed), release the old parameters, store the loaded values into the parameter slots, and jump back to
      // ltail. Dying non-param args used once are moved without inc/dec.
      // The new arguments are loaded into registers first (a parallel assignment), so the staging needs no memory.
      std::vector<std::string> nw(o.args.size());
      std::vector<char> move_arg(o.args.size(), 0);
      // Parameter slots whose value moved into a new argument (cleared there): nothing to release below.
      std::vector<char> param_moved(f.params.size(), 0);
      for (std::size_t i = 0; i < o.args.size(); ++i) {
        if (o.args[i] == (long)i || is_borrowed((long)i)) continue;
        const long a = o.args[i];
        const bool a_small = a >= 0 && a < nloc && small[(std::size_t)a];
        if (rc_live && a >= 0 && a < nloc && !a_small && !(a < (long)f.params.size() && is_borrowed(a))) {
          // Named once: the staged value takes the slot's count (everything dies at the jump). A parameter slot
          // (the coloring reuses them for locals) is cleared now, so its release below has nothing to drop.
          std::size_t uses = 0;
          for (long x : o.args) uses += x == a;
          if (uses == 1) move_arg[i] = 1;
        }
        std::string src = reg(), w = reg();
        locp(a, src);
        out << "  (let " << w << " long (load long " << src << "))\n";
        nw[i] = w;
        if (move_arg[i] && a < (long)f.params.size()) {
          std::string t = reg();
          out << "  (let " << t << " (ptr long) (offset " << src << " 0))\n";
          out << "  (store long " << t << " (const long 0))\n";
          param_moved[(std::size_t)a] = 1;
        }
        if (!move_arg[i] && !a_small) emit_rc_val(out, w, true, reg, true);
      }
      for (std::size_t i = 0; i < o.args.size(); ++i) {
        // A parameter known to hold nothing or a scalar (moved out, released, or cleared) has nothing to drop.
        if (o.args[i] == (long)i || is_borrowed((long)i) || param_moved[i] || small[i]) continue;
        std::string p = reg();
        locp((long)i, p);
        emit_rc(out, p, false, reg);
      }
      for (std::size_t i = 0; i < o.args.size(); ++i) {
        if (o.args[i] == (long)i || is_borrowed((long)i)) continue;
        std::string dst = reg();
        locp((long)i, dst);
        out << "  (store long " << dst << " " << nw[i] << ")\n";
      }
      if (rc_live) {
        // Params were released by the overwrite loop above; the other arg slots die here.
        for (std::size_t i = 0; i < o.args.size(); ++i) {
          long a = o.args[i];
          if (a < (long)f.params.size()) continue;
          if (move_arg[i]) {
            if (!small[(std::size_t)a]) {
              std::string p = reg(), t = reg();
              locp(a, p);
              out << "  (let " << t << " (ptr long) (offset " << p << " 0))\n";
              out << "  (store long " << t << " (const long 0))\n";
            }
          } else {
            release_slot(a);
          }
        }
      }
      out << "  (goto \"ltail\")\n";
    } else if (o.kind == Op::Kind::Call) {
      const Fun &callee = all[(std::size_t)o.a];  // validated above
      // The call overwrites dst with a fresh owned value: release the old one
      // first (unless dst aliases an arg, handled inside dec_before_write).
      // argv borrows from caller slots (valid for the whole call); the callee
      // frame takes ownership via entry incs, balanced by exit decs.
      dec_before_write(o.dst, o.args);
      // Unboxed first when the callee has a ub version: check every arg's LO tag
      // at run time (free for slots already known small), call leanf_F_ub writing
      // its raw result to lloc[dst], materialize loc[dst] on success. Any check or
      // overflow bail runs the boxed path with tier dispatch. Sound by construction:
      // the ub body only ever sees proven-small values.
      bool take_ub = callee.unboxed;
      // Erased positions (-1) force the boxed path: a ub twin for an
      // erased-arg call adds a call layer (ub body + boxed) with no Nat work
      // to amortize it (measured 2x slower on getD-style forwarders), while the
      // boxed path calls directly. The ub-body dummy support below stays for
      // ub->ub calls, which can carry erased args from unboxed callers.
      for (long a : o.args) {
        if (a < 0) take_ub = false;
      }
      std::string dst = reg(), argp = reg();
      std::string real_dst;
      const bool via_cres = o.dst >= 0 && o.dst < nloc && always_small[(std::size_t)o.dst] &&
                            !std::getenv("LEAN_PATHB_NOCRES");
      if (via_cres) {
        real_dst = reg();
        locp(o.dst, real_dst);
        out << "  (let " << dst << " (ptr (struct \"LO\")) $\"cres\")\n";
      } else {
        locp(o.dst, dst);
      }
      auto finish_dst = [&]() {
        if (!via_cres) return;
        const std::string v = reg();
        out << "  (let " << v << " long (load long " << dst << "))\n";
        out << "  (store long " << real_dst << " " << v << ")\n";
      };
      bool do_inline = take_ub && can_inline_ub(callee, noinline);
      // Per-site labels for the inline bail/join.
      int lin_id = -1;
      if (do_inline) {
        // Reserve label ids from the register counter (unique per site).
        lin_id = next_reg;
        next_reg += 1;
      }
      auto linlab = [&](const char *tag, int id) { return "lin" + std::string(tag) + std::to_string(id); };
      if (take_ub) {
        // Fill uargv only when actually calling out (not for inline).
        if (!do_inline) out << "  (let " << argp << " (ptr long) $\"uargv\")\n";
        std::string allok = reg();
        out << "  (let " << allok << " bool (eq int (const int 0) (const int 0)))\n";
        std::vector<std::string> argvals;
        for (std::size_t i = 0; i < o.args.size(); ++i) {
          // Erased positions (-1) fill a dummy 0 (never read, small by
          // construction): no slot access, no tag check.
          if (o.args[i] < 0) {
            argvals.push_back("(const long 0)");
            if (!do_inline) {
              std::string di = reg();
              out << "  (let " << di << " (ptr long) (offset " << argp << " " << i * 8 << "))\n";
              out << "  (store long " << di << " (const long 0))\n";
            }
            continue;
          }
          std::string si = reg(), wv = reg(), av;
          locp(o.args[i], si);
          out << "  (let " << wv << " long (load long " << si << "))\n";
          if (!(o.args[i] >= 0 && o.args[i] < nloc && small[(std::size_t)o.args[i]])) {
            std::string is1 = emit_is_scalar(out, reg, wv), next = reg();
            out << "  (let " << next << " bool (and bool " << allok << " " << is1 << "))\n";
            allok = next;
          }
          av = emit_unbox(out, reg, wv);
          argvals.push_back(av);
          if (!do_inline) {
            std::string di = reg();
            out << "  (let " << di << " (ptr long) (offset " << argp << " " << i * 8 << "))\n";
            out << "  (store long " << di << " " << av << ")\n";
          }
        }
        // (if allok (then ub-call; if ok materialize else boxed-path) (else boxed-path)).
        // The boxed path is emitted by a helper lambda to avoid duplication.
        std::string ures = reg(), ok = reg(), okb = reg();
        out << "  (let " << ures << " (ptr long) $\"ubres\")\n";
        // boxedPath emits statements (multi-line form, ends without newline).
        auto boxedPath = [&](const std::string &pad) {
          std::ostringstream b;
          std::string argp2 = reg();
          if (o.args.empty()) {
            // Zero-arg callee: pass the frame base (unused), like the direct path.
            b << pad << "(let " << argp2 << " (ptr (struct \"LO\")) $\"s0\")";
          } else if (consecutive_args(o)) {
            // The caller's own borrowed parameters, read in place: an owned position gets an inc (no move).
            b << pad << "(let " << argp2 << " (ptr (struct \"LO\")) " << slot_ptr(o.args[0]) << ")\n";
            for (std::size_t i = 0; i < o.args.size(); ++i) {
              if (param_is_borrowed(o.a, i)) continue;
              std::string di = reg();
              b << "  (let " << di << " (ptr (struct \"LO\")) " << slot_ptr(o.args[i]) << ")\n";
              std::ostringstream tmp;
              emit_rc(tmp, di, true, reg);
              b << tmp.str();
            }
          } else {
            b << pad << "(let " << argp2 << " (ptr (struct \"LO\")) $\"argv\")";
          for (std::size_t i = 0; i < o.args.size(); ++i) {
            // Erased positions (-1) get a small-0 dummy (entry incs/exit decs
            // touch every slot, so garbage is unsound).
            std::string di = reg(), si = reg();
            b << pad << "(let " << di << " (ptr (struct \"LO\")) (offset " << argp2 << " " << i * kLoBytes << "))";
            if (o.args[i] < 0) {
              std::string t = reg(), a = reg(), bb = reg();
              b << pad << "(store long " << di << " (const long 1))";
              continue;
            }
            // locp writes with two-space indent; rebuild inline for nesting.
            b << pad << "(let " << si << " (ptr (struct \"LO\")) " << slot_ptr(o.args[i]) << ")";
            b << pad << "(copy " << kLoBytes << " " << di << " " << si << ")\n";
            if (!param_is_borrowed(o.a, i)) hand_over(b, idx, o, o.args[i], di, si);
          }
          }  // end else (non-empty args; empty uses the frame base above)
          std::ostringstream d;
          emit_tier_dispatch(d, pad, o.a, dst, argp2, reg, ops_tier_eligible(callee.ops));
          b << d.str();
          return b.str();
        };
        // Materialize helper: loc[dst] = small(uv).
        auto materialize = [&](const std::string &pad, const std::string &uv) {
          std::ostringstream b;
          std::string w = emit_box(b, reg, uv);
          b << pad << "(store long " << dst << " " << w << ")\n";
          return b.str();
        };
        if (do_inline) {
          std::string bail = linlab("bail", lin_id), join = linlab("join", lin_id);
          std::vector<UbVal> uargs;
          uargs.reserve(argvals.size());
          for (std::size_t i = 0; i < argvals.size(); ++i) {
            if (o.args[i] < 0) uargs.push_back({"(const long 0)", true, 0});
            else uargs.push_back({argvals[i], false, 0});
          }
          out << "  (if " << allok << " (then";
          UbVal uresult = emit_ub_inline(out, reg, callee, uargs, bail, " ");
          out << " " << materialize(" ", uresult.reg);
          out << " (goto \"" << join << "\")";
          out << ") (else (goto \"" << bail << "\")))";
          out << " (label \"" << bail << "\")" << boxedPath(" ");
          out << " (label \"" << join << "\")\n";
          finish_dst();
          if (o.dst < nloc) small[(std::size_t)o.dst] = always_small[(std::size_t)o.dst];
          continue;
        }
        out << "  (if " << allok << " (then";
        out << " (let " << ok << " int (call int &\"leanf_" << o.a << "_ub\" " << ures << " " << argp << "))";
        out << " (let " << okb << " bool (ne int " << ok << " (const int 0)))";
        out << " (if " << okb << " (then";
        std::string uv = reg();
        out << " (let " << uv << " long (load long " << ures << "))";
        out << " " << materialize(" ", uv);
        out << ") (else" << boxedPath(" ") << "))";
        out << ") (else" << boxedPath(" ") << "))\n";
        finish_dst();
        if (o.dst < nloc) small[(std::size_t)o.dst] = always_small[(std::size_t)o.dst];
      } else {
        if (o.args.empty()) {
          // Zero-arg callee: pass the frame base (unused).
          out << "  (let " << argp << " (ptr (struct \"LO\")) $\"s0\")\n";
        } else if (consecutive_args(o)) {
          // The caller's own borrowed parameters, read in place: an owned position gets an inc (no move).
          out << "  (let " << argp << " (ptr (struct \"LO\")) " << slot_ptr(o.args[0]) << ")\n";
          for (std::size_t i = 0; i < o.args.size(); ++i) {
            if (param_is_borrowed(o.a, i)) continue;
            std::string di = reg();
            locp(o.args[i], di);
            emit_rc(out, di, true, reg);
          }
        } else {
          out << "  (let " << argp << " (ptr (struct \"LO\")) $\"argv\")\n";
          for (std::size_t i = 0; i < o.args.size(); ++i) {
            // Erased positions (-1) get a small-0 dummy (entry incs/exit decs
            // touch every slot, so garbage is unsound).
            std::string di = reg(), si = reg();
            out << "  (let " << di << " (ptr (struct \"LO\")) (offset " << argp << " " << i * kLoBytes << "))\n";
            if (o.args[i] < 0) {
              std::string t = reg(), a = reg(), b = reg();
              out << "  (store long " << di << " (const long 1))\n";
              continue;
            }
            locp(o.args[i], si);
            out << "  (copy " << kLoBytes << " " << di << " " << si << ")\n";
            if (!param_is_borrowed(o.a, i)) hand_over(out, idx, o, o.args[i], di, si);
          }
        }
        // Tier dispatch (mirrors nfcast tier_dispatch): count, try the C-tier version,
        // fall back to the generic leanf_F when it reports a guard miss (0).
        emit_tier_dispatch(out, "  ", o.a, dst, argp, reg, ops_tier_eligible(callee.ops));
        finish_dst();
        if (o.dst < nloc) small[(std::size_t)o.dst] = always_small[(std::size_t)o.dst];
      }
    } else if (o.kind == Op::Kind::Return) {
      // Ownership moves to the caller: copy out, inc the returned slot (its new
      // owner is the caller), then release every frame slot including it (the
      // inc balances the frame's own dec). Caller already dec'd its dst-old.
      std::string src = reg();
      locp(o.dst, src);
      out << "  (copy " << kLoBytes << " %0 " << src << ")\n";
      if (rc_live && !is_borrowed(o.dst)) {
        // Move ownership from slot o.dst to %0: no inc(%0) and no release_slot(o.dst).
      } else {
        emit_rc(out, "%0", true, reg, true);
        if (rc_live) {
          release_slot(o.dst);  // every other slot was released where it died
        } else {
          for (long s = 0; s < nloc; ++s)
            if (!is_borrowed(s)) dec_slot(s);
        }
      }
      out << "  (return)\n";
    } else if (o.kind == Op::Kind::Unreachable) {
      out << "  (unreachable)\n";
    } else if (o.kind == Op::Kind::Pap) {
      // Closure creation: allocate + capture each arg (capture incs).
      // Erased positions (-1) capture a dummy small 0 (never read).
      dec_before_write(o.dst, o.args);
      if ((std::size_t)o.a >= all.size())
        refuse("pap of leanf_" + std::to_string(o.a) + " not lowered yet (only module functions)");
      const Fun &tgt = all[(std::size_t)o.a];
      if (o.args.size() > tgt.params.size())
        refuse("pap of " + tgt.name + " with more captures than parameters not lowered yet");
      std::string dst = reg();
      locp(o.dst, dst);
      if (o.args.empty() && !std::getenv("LEAN_PATHB_NOSHARED_PAP")) {
        // No captures: one closure per function, shared by every evaluation (made on first use, with a count
        // that never reaches zero, as for string literals); applying a shared closure leaves it as it is.
        const std::string gp = reg(), w = reg(), z = reg(), w2 = reg();
        out << "  (let " << gp << " (ptr long) (offset @\"leanclo_" << o.a << "\" 0))\n";
        out << "  (let " << w << " long (load long " << gp << "))\n";
        out << "  (let " << z << " bool (eq long " << w << " (const long 0)))\n";
        out << "  (if " << z << " (then (eval (call void &\"leanrt_closure_shared\" " << gp << " (const long " << o.a
            << ") (const long " << tgt.params.size() << ")))))\n";
        out << "  (let " << w2 << " long (load long " << gp << "))\n";
        out << "  (store long " << dst << " " << w2 << ")\n";
      } else if (o.args.size() >= 1 && o.args.size() <= 3) {
        std::vector<std::string> vals;
        vals.reserve(o.args.size());
        for (std::size_t i = 0; i < o.args.size(); ++i) {
          if (o.args[i] < 0) {
            vals.push_back("(const long 1)");
          } else {
            std::string si = reg(), vi = reg();
            locp(o.args[i], si);
            out << "  (let " << vi << " long (load long " << si << "))\n";
            vals.push_back(vi);
          }
        }
        std::string hn = reg();
        out << "  (let " << hn << " long (call long &\"leanrt_pap" << o.args.size() << "_v\" (const long "
            << o.a << ") (const long " << tgt.params.size() << ")";
        for (const auto &v : vals) out << " " << v;
        out << "))\n";
        out << "  (store long " << dst << " " << hn << ")\n";
      } else {
        out << "  (eval (call void &\"leanrt_closure\" " << dst << " (const long " << o.a << ") (const long "
            << tgt.params.size() << ") (const long " << o.args.size() << ")))\n";
        for (std::size_t i = 0; i < o.args.size(); ++i) {
          std::string si = reg();
          if (o.args[i] < 0) {
            out << "  (let " << si << " (ptr (struct \"LO\")) $\"tmp\")\n";
            out << "  (store long " << si << " (const long 1))\n";
          } else {
            locp(o.args[i], si);
          }
          out << "  (eval (call void &\"leanrt_capture\" " << dst << " (const long " << i << ") " << si << "))\n";
        }
      }
      if (o.dst < nloc) small[(std::size_t)o.dst] = 0;
    } else if (o.kind == Op::Kind::Apply) {
      // Unknown-function application through leanrt_apply_own, which takes the closure and the arguments (Lean's
      // lean_apply_n): each is moved when its slot dies here, else inc'd. Erased positions (-1) get a small-0 dummy.
      dec_before_write(o.dst, o.args);
      std::string dst = reg(), fnp = reg(), fnw = reg(), argp = reg();
      locp(o.dst, dst);
      locp(o.a, fnp);
      out << "  (let " << fnw << " long (load long " << fnp << "))\n";
      {
        // The closure word itself is handed over (the slot is cleared, or the count raised).
        const long sl = o.a;
        std::size_t uses = 1;
        for (long x : o.args) uses += x == sl;
        const bool dies = rc_live && !is_borrowed(sl) && idx + 1 < lin.size() && !lin[idx + 1].count(sl);
        if (dies && uses == 1) {
          std::string t = reg();
          out << "  (let " << t << " (ptr long) (offset " << fnp << " 0))\n";
          out << "  (store long " << t << " (const long 0))\n";
        } else {
          emit_rc_val(out, fnw, true, reg);
        }
      }
      if (o.args.empty()) {
        out << "  (let " << argp << " (ptr (struct \"LO\")) $\"s0\")\n";
      } else {
        out << "  (let " << argp << " (ptr (struct \"LO\")) $\"argv\")\n";
        for (std::size_t i = 0; i < o.args.size(); ++i) {
          std::string di = reg(), si = reg();
          out << "  (let " << di << " (ptr (struct \"LO\")) (offset " << argp << " " << i * kLoBytes << "))\n";
          if (o.args[i] < 0) {
            out << "  (store long " << di << " (const long 1))\n";
            continue;
          }
          locp(o.args[i], si);
          out << "  (copy " << kLoBytes << " " << di << " " << si << ")\n";
          hand_over(out, idx, o, o.args[i], di, si);
        }
      }
      out << "  (eval (call void &\"leanrt_apply_own\" " << dst << " " << fnw << " (const long " << o.args.size() << ") "
          << argp << "))\n";
      if (o.dst < nloc) small[(std::size_t)o.dst] = 0;
    } else if (o.kind == Op::Kind::Extern && (o.ext == "leanrt_arr_inbounds" || o.ext == "leanrt_arr_fget") &&
               o.args.size() == 2 && o.args[0] >= 0 && o.args[1] >= 0) {
      // The halves of a fused Array.get? (fuse_get_opt): by-value helpers that borrow both arguments.
      dec_before_write(o.dst, o.args);
      std::string dst = reg(), pa = reg(), pi = reg(), wa = reg(), wi = reg(), r = reg();
      locp(o.dst, dst);
      locp(o.args[0], pa);
      locp(o.args[1], pi);
      out << "  (let " << wa << " long (load long " << pa << "))\n";
      out << "  (let " << wi << " long (load long " << pi << "))\n";
      if (g_shape_checks) {
        out << "  (let " << r << " long (call long &\"" << o.ext << "_v\" " << wa << " " << wi << "))\n";
      } else if (o.ext == "leanrt_arr_inbounds") {
        // Inline on the Arr layout (leanrt.h: size at 16, elements at 32): a scalar index below the size.
        const std::string n = reg(), sp = reg(), sz = reg(), lt = reg(), lo = reg(), odd = reg(), c = reg(), x = reg(),
                          y = reg();
        out << "  (let " << n << " long (cshr long " << wi << " (const long 1)))\n";
        const std::string sa = reg();
        out << "  (let " << sa << " long (wadd long " << wa << " (const long 16)))\n";
        out << "  (let " << sp << " (ptr long) (i2p (ptr long) " << sa << "))\n";
        out << "  (let " << sz << " long (load long " << sp << "))\n";
        out << "  (let " << lt << " bool (lt.s long " << n << " " << sz << "))\n";
        out << "  (let " << lo << " long (and long " << wi << " (const long 1)))\n";
        out << "  (let " << odd << " bool (ne long " << lo << " (const long 0)))\n";
        out << "  (let " << c << " bool (and bool " << lt << " " << odd << "))\n";
        out << "  (let " << x << " long (iconv long " << c << "))\n";
        out << "  (let " << y << " long (wadd long " << x << " " << x << "))\n";
        out << "  (let " << r << " long (or long " << y << " (const long 1)))\n";
        if (fuse_on && idx + 1 < ops.size() &&
            (ops[idx + 1].kind == Op::Kind::Switch || ops[idx + 1].kind == Op::Kind::If) && ops[idx + 1].a == o.dst)
          fused_bool[&ops[idx + 1]] = c;
      } else {
        // The element at an index the bounds test just passed, with a count of its own.
        const std::string n = reg(), off = reg(), ad = reg(), ep = reg();
        out << "  (let " << n << " long (cshr long " << wi << " (const long 1)))\n";
        out << "  (let " << off << " long (wmul long " << n << " (const long 8)))\n";
        out << "  (let " << ad << " long (wadd long " << wa << " " << off << "))\n";
        const std::string ea = reg();
        out << "  (let " << ea << " long (wadd long " << ad << " (const long 32)))\n";
        out << "  (let " << ep << " (ptr long) (i2p (ptr long) " << ea << "))\n";
        out << "  (let " << r << " long (load long " << ep << "))\n";
        emit_rc_val(out, r, true, reg, true);
      }
      out << "  (store long " << dst << " " << r << ")\n";
      if (o.dst < nloc) small[(std::size_t)o.dst] = o.ext == "leanrt_arr_inbounds";
    } else if (o.kind == Op::Kind::Extern) {
      // Direct extern call with the runtime-helper convention NAME(dst, args...).
      // Borrowed args, fresh dst (helpers must not retain args without incing).
      // Erased positions get a small-0 dummy (same soundness reason as above).
      dec_before_write(o.dst, o.args);
      std::string dst = reg();
      locp(o.dst, dst);
      std::vector<long> moved_ext;  // argument slots the generic path cleared (moved into the helper)
      auto emit_generic = [&]() {
      moved_ext.clear();
      std::string argp = reg();
      if (o.args.empty()) {
        out << "  (let " << argp << " (ptr (struct \"LO\")) $\"s0\")\n";
      } else {
        out << "  (let " << argp << " (ptr (struct \"LO\")) $\"argv\")\n";
        // Helpers that own their arguments (extern_owns_args): an argument that dies at this op is moved (its slot
        // is cleared, so no later release drops it); any other is inc'd, so the helper's reference is its own.
        const bool owned = extern_owns_args(o.ext);
        for (std::size_t i = 0; i < o.args.size(); ++i) {
          if (o.args[i] < 0) {
            // An erased argument is a scalar (box 0): the callee reads and releases the slot, so it must be set.
            std::string di = reg();
            out << "  (let " << di << " (ptr (struct \"LO\")) (offset " << argp << " " << i * kLoBytes << "))\n";
            out << "  (store long " << di << " (const long 1))\n";
            continue;
          }
          std::string di = reg(), si = reg();
          out << "  (let " << di << " (ptr (struct \"LO\")) (offset " << argp << " " << i * kLoBytes << "))\n";
          locp(o.args[i], si);
          out << "  (copy " << kLoBytes << " " << di << " " << si << ")\n";
          if (!owned) continue;
          std::size_t uses = 0;
          for (long a : o.args) uses += a == o.args[i];
          const bool dies = rc_live && !is_borrowed(o.args[i]) && idx + 1 < lin.size() && !lin[idx + 1].count(o.args[i]);
          if (dies && uses == 1) {
            std::string t = reg();
            out << "  (let " << t << " (ptr long) (offset " << si << " 0))\n";
            out << "  (store long " << t << " (const long 0))\n";
            moved_ext.push_back(o.args[i]);
          } else {
            emit_rc(out, di, true, reg);
          }
        }
      }
      out << "  (eval (call void &\"" << o.ext << "\" " << dst << " " << argp << "))\n";
      };
      // String.push of an ASCII char onto a string this op owns outright (the slot dies here, named once) with
      // room left: the byte is stored inline (Str in leanrt.c: len at 16, cap at 24, bytes at 32, NUL-terminated).
      // Anything else (shared, full, not a String, not ASCII) takes the runtime helper.
      bool push_fast = false;
      if (o.ext == "leanrt_string_push" && o.args.size() == 2 && o.args[0] >= 0 && o.args[0] < nloc &&
          o.args[1] >= 0 && o.args[0] != o.args[1] && rc_live && !is_borrowed(o.args[0]) && idx + 1 < lin.size() &&
          !lin[idx + 1].count(o.args[0]))
        push_fast = true;
      if (push_fast) {
        const std::string sp = reg(), cp = reg(), ws = reg(), wc = reg(), lo = reg(), heap = reg(), nz = reg(), h2 = reg();
        locp(o.args[0], sp);
        locp(o.args[1], cp);
        out << "  (let " << ws << " long (load long " << sp << "))\n";
        out << "  (let " << wc << " long (load long " << cp << "))\n";
        out << "  (let " << lo << " long (and long " << ws << " (const long 1)))\n";
        out << "  (let " << heap << " bool (eq long " << lo << " (const long 0)))\n";
        out << "  (let " << nz << " bool (ne long " << ws << " (const long 0)))\n";
        out << "  (let " << h2 << " bool (and bool " << heap << " " << nz << "))\n";
        // Typed IR passes a String (a heap Str) and a Char (a scalar): only the count, the room and ASCII-ness need
        // a test, unless LEAN_PATHB_PROJ_CHECK asks for the shape tests too.
        if (g_shape_checks) out << "  (if " << h2 << " (then\n";
        const std::string b = reg(), rc = reg(), kp = reg(), kd = reg(), kk = reg(), lp = reg(), len = reg(),
                          cpp = reg(), cap = reg(), l2 = reg(), c1 = reg(), c2 = reg(), c3 = reg(), c4 = reg(),
                          c5 = reg(), a1 = reg(), a2 = reg(), a3 = reg(), a4 = reg();
        out << "  (let " << b << " (ptr long) (i2p (ptr long) " << ws << "))\n";
        out << "  (let " << rc << " long (load long " << b << "))\n";
        out << "  (let " << kp << " (ptr long) (offset " << b << " 8))\n";
        out << "  (let " << kd << " long (load long " << kp << "))\n";
        out << "  (let " << kk << " long (and long " << kd << " (const long 65535)))\n";
        out << "  (let " << lp << " (ptr long) (offset " << b << " 16))\n";
        out << "  (let " << len << " long (load long " << lp << "))\n";
        out << "  (let " << cpp << " (ptr long) (offset " << b << " 24))\n";
        out << "  (let " << cap << " long (load long " << cpp << "))\n";
        out << "  (let " << l2 << " long (wadd long " << len << " (const long 1)))\n";
        out << "  (let " << c1 << " bool (eq long " << rc << " (const long 1)))\n";
        out << "  (let " << c2 << " bool (eq long " << kk << " (const long " << kLeanrtStringKind << ")))\n";
        out << "  (let " << c3 << " bool (lt.s long " << l2 << " " << cap << "))\n";
        // wc is 2c+1 for a scalar c: odd, and below 257 exactly when c < 128.
        const std::string wl = reg();
        out << "  (let " << wl << " long (and long " << wc << " (const long 1)))\n";
        out << "  (let " << c4 << " bool (ne long " << wl << " (const long 0)))\n";
        out << "  (let " << c5 << " bool (lt.u long " << wc << " (const long 257)))\n";
        if (g_shape_checks) {
          out << "  (let " << a1 << " bool (and bool " << c1 << " " << c2 << "))\n";
          out << "  (let " << a2 << " bool (and bool " << c3 << " " << c4 << "))\n";
          out << "  (let " << a3 << " bool (and bool " << a1 << " " << a2 << "))\n";
          out << "  (let " << a4 << " bool (and bool " << a3 << " " << c5 << "))\n";
        } else {
          out << "  (let " << a1 << " bool (and bool " << c1 << " " << c3 << "))\n";
          out << "  (let " << a4 << " bool (and bool " << a1 << " " << c5 << "))\n";
        }
        out << "  (if " << a4 << " (then\n";
        const std::string cv = reg(), ch = reg(), bp = reg(), bp1 = reg(), off = reg(), off1 = reg(),
                          ia = reg();
        out << "  (let " << cv << " long (cshr long " << wc << " (const long 1)))\n";
        out << "  (let " << ch << " char (iconv char " << cv << "))\n";
        out << "  (let " << off << " long (wadd long " << len << " (const long 32)))\n";
        out << "  (let " << ia << " long (wadd long " << ws << " " << off << "))\n";
        out << "  (let " << bp << " (ptr char) (i2p (ptr char) " << ia << "))\n";
        out << "  (store char " << bp << " " << ch << ")\n";
        out << "  (let " << off1 << " long (wadd long " << ia << " (const long 1)))\n";
        out << "  (let " << bp1 << " (ptr char) (i2p (ptr char) " << off1 << "))\n";
        out << "  (store char " << bp1 << " (const char 0))\n";
        out << "  (store long " << lp << " " << l2 << ")\n";
        out << "  (store long " << sp << " (const long 0))\n";  // moved into dst (dst may be the same slot)
        out << "  (store long " << dst << " " << ws << ")\n";
        out << "  ) (else\n";
        emit_generic();
        out << "  ))\n";
        if (g_shape_checks) {
          out << "  ) (else\n";
          emit_generic();
          out << "  ))\n";
        }
      } else {
        emit_generic();
      }
      // A moved argument's slot was cleared on every path (both push paths move the string): it holds nothing.
      for (long m : moved_ext)
        if (m >= 0 && m < nloc) small[(std::size_t)m] = 1;
      if (o.dst < nloc) small[(std::size_t)o.dst] = 0;
    } else if (o.kind == Op::Kind::Ctor) {
      // Heap constructor: {rc, tag, nfields, fields...}; the LO holds the pointer
      // (CTOR tag). Fresh object (rc=1); cstore takes ownership of each field.
      dec_before_write(o.dst, o.args);
      std::string dst = reg();
      locp(o.dst, dst);
      if (o.args.size() >= 1 && o.args.size() <= 4) {
        // One by-value call for the whole constructor (leanrt_ctorN_v): the field words are loaded from their
        // slots, the new object's word is stored back to dst. The slots are never passed by address.
        // Inline allocation: pop a cell from the constructor's free list (leanrt_pool_ctor[n]); the cell's first
        // word is the next link. A popped cell gets the header (rc 1, kind CTOR), tag, field count and fields, and
        // each field's count is raised (fresh_set in leanrt.c). An empty list takes the runtime helper.
        const std::size_t n = o.args.size();
        std::vector<std::string> fws;
        for (std::size_t i = 0; i < n; ++i) {
          std::string si = reg(), fw = reg();
          locp(o.args[i], si);
          out << "  (let " << fw << " long (load long " << si << "))\n";
          fws.push_back(fw);
        }
        // A field whose slot dies here (named once, owned) moves into the cell: no inc for the field, and the slot
        // is cleared (before dst is written, which may be the same slot), so no release follows for it.
        std::vector<char> moved(n, 0);
        for (std::size_t i = 0; i < n; ++i) {
          const long sl = o.args[i];
          if (sl < 0 || sl >= nloc || small[(std::size_t)sl] || !rc_live || is_borrowed(sl)) continue;
          std::size_t uses = 0;
          for (long a : o.args) uses += a == sl;
          if (uses != 1 || lin[idx + 1].count(sl)) continue;
          moved[i] = 1;
          std::string sp = reg();
          locp(sl, sp);
          out << "  (store long " << sp << " (const long 0))\n";
          small[(std::size_t)sl] = 1;  // holds nothing now: no release
        }
        const auto rt = reuse_target.find(&o);
        const bool reuse = rt != reuse_target.end();
        if (reuse) {
          // A cell handed over by a split release just before (see reuse_target), when it was fit.
          const std::string tk = reg(), ht = reg();
          out << "  (let " << tk << " long (load long $\"rtok" << n << "\"))\n";
          out << "  (let " << ht << " bool (ne long " << tk << " (const long 0)))\n";
          out << "  (if " << ht << " (then (store long " << dst << " " << tk << ")) (else\n";
          tok_live.erase(rt->second);
          reuse_target.erase(rt);
        }
        const std::string hp = reg(), head = reg(), has = reg(), hn = reg();
        if (g_portable) {
          // An empty list, always: the cell comes from the runtime helper.
          out << "  (let " << hp << " (ptr long) $\"cres\")\n";
          out << "  (let " << head << " long (const long 0))\n";
        } else {
          out << "  (let " << hp << " (ptr long) (offset @\"leanrt_pool_ctor\" " << n * 8 << "))\n";
          out << "  (let " << head << " long (load long " << hp << "))\n";
        }
        out << "  (let " << has << " bool (ne long " << head << " (const long 0)))\n";
        const std::string np = reg(), next = reg();
        // The cell's address goes to dst on both paths: popped from the list, or from the runtime when it is empty.
        out << "  (if " << has << " (then\n";
        out << "  (let " << np << " (ptr long) (i2p (ptr long) " << head << "))\n";
        out << "  (let " << next << " long (load long " << np << "))\n";
        out << "  (store long " << hp << " " << next << ")\n";
        out << "  (store long " << dst << " " << head << ")\n";
        out << "  ) (else\n";
        out << "  (let " << hn << " long (call long &\"leanrt_ctor_cell_v\" (const long " << n << ")))\n";
        out << "  (store long " << dst << " " << hn << ")\n";
        out << "  ))\n";
        if (reuse) out << "  ))\n";
        const std::string cw = reg(), cell = reg();
        out << "  (let " << cw << " long (load long " << dst << "))\n";
        out << "  (let " << cell << " (ptr long) (i2p (ptr long) " << cw << "))\n";
        out << "  (store long " << cell << " (const long 1))\n";  // rc
        const std::string kp = reg();
        if (o.a < 0 || o.a > 0x7fffffffL) refuse("constructor tag out of range");
        const long hw = (long)kLeanrtCtorKind | ((long)n << 16) | (o.a << 32);
        out << "  (let " << kp << " (ptr long) (offset " << cell << " 8))\n";
        out << "  (store long " << kp << " (const long " << hw << "))\n";
        for (std::size_t i = 0; i < n; ++i) {
          const std::string fp = reg();
          out << "  (let " << fp << " (ptr long) (offset " << cell << " " << kCtorFields + 8 * i << "))\n";
          out << "  (store long " << fp << " " << fws[i] << ")\n";
          if (!moved[i] && !(o.args[i] >= 0 && o.args[i] < nloc && small[(std::size_t)o.args[i]]))
            emit_rc_val(out, fws[i], true, reg, true);
        }
      } else {
        out << "  (eval (call void &\"leanrt_ctor\" " << dst << " (const long " << o.a << ") (const long "
            << o.args.size() << ")))\n";
        for (std::size_t i = 0; i < o.args.size(); ++i) {
          std::string si = reg();
          locp(o.args[i], si);
          out << "  (eval (call void &\"leanrt_cinit\" " << dst << " (const long " << i << ") " << si << "))\n";
        }
      }
      if (o.dst < nloc) small[(std::size_t)o.dst] = 0;
    } else if (o.kind == Op::Kind::Proj) {
      // Field load: dst = fields[I] of the heap object in slot A (cfield incs
      // it, so dst owns a reference).
      dec_before_write(o.dst, {o.a});
      std::string dst = reg(), src = reg();
      locp(o.dst, dst);
      locp(o.a, src);
      {
        // Inline when the source is a heap constructor: the header is 16 bytes, then the tag and the field count,
        // then the fields (Ctor in leanrt.c). The field is copied and its count raised here. Any other source takes
        // the runtime helper, which checks the shape and panics as before (it incs the field itself, so the
        // inline path incs and the helper path must not).
        const std::string sw = reg(), sl = reg(), even = reg(), nz = reg(), okh = reg();
        out << "  (let " << sw << " long (load long " << src << "))\n";
        out << "  (let " << sl << " long (and long " << sw << " (const long 1)))\n";
        out << "  (let " << even << " bool (eq long " << sl << " (const long 0)))\n";
        out << "  (let " << nz << " bool (ne long " << sw << " (const long 0)))\n";
        out << "  (let " << okh << " bool (and bool " << even << " " << nz << "))\n";
        std::ostringstream fast, slow;
        const std::string pp = reg(), kp = reg(), kd = reg(), okc = reg(), fp = reg(), fw = reg();
        fast << "  (let " << pp << " (ptr long) (i2p (ptr long) " << sw << "))\n";
        fast << "  (let " << kp << " (ptr long) (offset " << pp << " 8))\n";
        const std::string km = reg();
        fast << "  (let " << kd << " long (load long " << kp << "))\n";
        fast << "  (let " << km << " long (and long " << kd << " (const long 65535)))\n";
        fast << "  (let " << okc << " bool (eq long " << km << " (const long " << kLeanrtCtorKind << ")))\n";
        std::ostringstream inl;
        inl << "  (let " << fp << " (ptr long) (offset " << pp << " " << kCtorFields + 8 * o.b << "))\n";
        inl << "  (let " << fw << " long (load long " << fp << "))\n";
        inl << "  (store long " << dst << " " << fw << ")\n";
        // Deferred (see pend) when X is an owned slot of this frame and the field is not pending already.
        bool defer = rc_live && o.a >= 0 && o.a < nloc && o.dst >= 0 && o.dst < nloc && o.dst != o.a &&
                     !is_borrowed(o.a) && o.b >= 0 && o.b < 63 &&
                     !pend_of.count(o.a);  // X must own its reference (a pending X's count is its parent's)
        if (defer && pend.count(o.a))
          for (const auto &fd : pend[o.a])
            if (fd.first == o.b) defer = false;
        if (defer) {
          pend[o.a].push_back({o.b, o.dst});
          pend_of[o.dst] = o.a;
        } else {
          emit_rc_val(inl, fw, true, reg, true);
        }
        // The helper call is emitted in both fall-back branches, each with its own register names.
        auto callText = [&]() {
          std::ostringstream c;
          const std::string rw = reg();
          c << "  (let " << rw << " long (call long &\"leanrt_cfield_v\" " << sw << " (const long " << o.b << ")))\n";
          c << "  (store long " << dst << " " << rw << ")\n";
          return c.str();
        };
        if (o.a >= 0 && o.a < nloc && isctor[(std::size_t)o.a]) {
          out << "  (let " << pp << " (ptr long) (i2p (ptr long) " << sw << "))\n" << inl.str();
        } else {
          out << "  (if " << okh << " (then\n" << fast.str() << "  (if " << okc << " (then\n" << inl.str()
              << "  ) (else\n" << callText() << "  ))\n  ) (else\n" << callText() << "  ))\n";
        }
      }
      if (o.dst < nloc) small[(std::size_t)o.dst] = 0;
      if (o.a >= 0 && o.a < nloc && o.a != o.dst) isctor[(std::size_t)o.a] = 1;
    } else if (o.kind == Op::Kind::Ctag) {
      // Heap ctor index: dst = small(heap_tag(src)). Fresh small, no RC.
      dec_before_write(o.dst, {o.a});
      std::string dst = reg(), src = reg();
      locp(o.dst, dst);
      locp(o.a, src);
      {
        const std::string sw = reg(), sl = reg(), odd = reg(), nz = reg();
        out << "  (let " << sw << " long (load long " << src << "))\n";
        out << "  (let " << sl << " long (and long " << sw << " (const long 1)))\n";
        out << "  (let " << odd << " bool (ne long " << sl << " (const long 0)))\n";
        auto slowCtag = [&]() {
          std::ostringstream c;
          const std::string rw = reg();
          c << "  (let " << rw << " long (call long &\"leanrt_ctag_v\" " << sw << "))\n";
          c << "  (store long " << dst << " " << rw << ")\n";
          return c.str();
        };
        const std::string pp = reg(), kp = reg(), kd = reg(), okc = reg(), tp = reg(), tg = reg();
        std::ostringstream tb;
        tb << "  (let " << tp << " long (cshr long " << kd << " (const long 32)))\n";
        tb << "  (let " << tg << " long (and long " << tp << " (const long 4294967295)))\n";
        const std::string bw = emit_box(tb, reg, tg);
        tb << "  (store long " << dst << " " << bw << ")\n";
        bool raw = !g_shape_checks && !std::getenv("LEAN_PATHB_NORAWTAG") && idx + 1 < ops.size() &&
                   ops[idx + 1].kind == Op::Kind::Switch && ops[idx + 1].a == o.dst && o.dst != o.a && o.dst >= 0 &&
                   o.dst < nloc && idx + 2 < lin.size();
        if (raw) {
          // The switch must be the tag's last reader: no arm reads it (the slot may hold other values elsewhere,
          // the coloring shares slots).
          const Op &sw_op = ops[idx + 1];
          auto reads = [&](const std::vector<Op> &arm) { return live_block(arm, lin[idx + 2]).count(o.dst) != 0; };
          for (const auto &c : sw_op.cases) raw = raw && !reads(c.second);
          raw = raw && !reads(sw_op.default_ops) && !lin[idx + 2].count(o.dst);
        }
        if (raw) {
          // The tag itself, for the switch just after (its only reader): a scalar's payload, or the header's tag.
          // It goes to the scratch slot rtag; the ctag's own slot, dead after the switch, gets a scalar.
          raw_tag_switch.insert(&ops[idx + 1]);
          out << "  (store long " << dst << " (const long 1))\n";
          const std::string sv = reg(), pq = reg(), kq = reg(), hq = reg(), tq = reg(), gq = reg();
          out << "  (if " << odd << " (then\n  (let " << sv << " long (cshr long " << sw << " (const long 1)))\n"
              << "  (store long $\"rtag\" " << sv << ")\n  ) (else\n";
          out << "  (let " << pq << " (ptr long) (i2p (ptr long) " << sw << "))\n";
          out << "  (let " << kq << " (ptr long) (offset " << pq << " 8))\n";
          out << "  (let " << hq << " long (load long " << kq << "))\n";
          out << "  (let " << tq << " long (cshr long " << hq << " (const long 32)))\n";
          out << "  (let " << gq << " long (and long " << tq << " (const long 4294967295)))\n";
          out << "  (store long $\"rtag\" " << gq << ")\n  ))\n";
        } else if (!g_shape_checks) {
          // Typed IR takes the tag only of a constructor (the runtime helper panics on anything else): a scalar is
          // its own tag word, a heap value is a constructor cell with the tag in its header, as in Lean's C code.
          const std::string pq = reg(), kq = reg(), hq = reg(), tq = reg(), gq = reg();
          std::ostringstream hb;
          hb << "  (let " << pq << " (ptr long) (i2p (ptr long) " << sw << "))\n";
          hb << "  (let " << kq << " (ptr long) (offset " << pq << " 8))\n";
          hb << "  (let " << hq << " long (load long " << kq << "))\n";
          hb << "  (let " << tq << " long (cshr long " << hq << " (const long 32)))\n";
          hb << "  (let " << gq << " long (and long " << tq << " (const long 4294967295)))\n";
          const std::string bq = emit_box(hb, reg, gq);
          hb << "  (store long " << dst << " " << bq << ")\n";
          out << "  (if " << odd << " (then\n  (store long " << dst << " " << sw << ")\n  ) (else\n" << hb.str()
              << "  ))\n";
        } else {
        out << "  (if " << odd << " (then\n  (store long " << dst << " " << sw << ")\n  ) (else\n";
        out << "  (let " << nz << " bool (ne long " << sw << " (const long 0)))\n";
        out << "  (if " << nz << " (then\n";
        out << "  (let " << pp << " (ptr long) (i2p (ptr long) " << sw << "))\n";
        out << "  (let " << kp << " (ptr long) (offset " << pp << " 8))\n";
        const std::string km = reg();
        out << "  (let " << kd << " long (load long " << kp << "))\n";
        out << "  (let " << km << " long (and long " << kd << " (const long 65535)))\n";
        out << "  (let " << okc << " bool (eq long " << km << " (const long " << kLeanrtCtorKind << ")))\n";
        out << "  (if " << okc << " (then\n" << tb.str() << "  ) (else\n" << slowCtag() << "  ))\n";
        out << "  ) (else\n" << slowCtag() << "  ))\n";
        out << "  ))\n";
        }
      }
      if (o.dst < nloc) {
        small[(std::size_t)o.dst] = 1;
        if (lloc_shadow) {
          std::string lp = reg(), ap = reg(), lv = reg();
          llocp(o.dst, lp);
          std::string wv = reg();
          out << "  (let " << wv << " long (load long " << dst << "))\n";
          std::string lvv = emit_unbox(out, reg, wv);
          out << "  (store long " << lp << " " << lvv << ")\n";
        }
      }
    } else if (o.kind == Op::Kind::World) {
      // The World token: unique per token value, never small. Fresh, no RC.
      dec_before_write(o.dst, {});
      std::string p = reg();
      locp(o.dst, p);
      std::string tok = reg();
      out << "  (let " << tok << " long (call long &\"leanrt_world_token\"))\n";
      std::string w = emit_box(out, reg, tok);
      out << "  (store long " << p << " " << w << ")\n";
      if (o.dst < nloc) small[(std::size_t)o.dst] = 0;
    } else if (o.kind == Op::Kind::Str) {
      // Heap string from the module table blob: fresh owned value.
      dec_before_write(o.dst, {});
      auto it = str_index.find(o.str);
      if (it == str_index.end()) fail("lcnf: string literal missing from table in fun " + f.name);
      std::string dst = reg();
      locp(o.dst, dst);
      // One object per literal, shared by every evaluation: its count never reaches zero, so it is never freed
      // and never exclusive (an update copies it, as for any shared string).
      const std::string gp = reg(), w = reg(), z = reg(), w2 = reg();
      out << "  (let " << gp << " (ptr long) (offset @\"leanlit_" << it->second << "\" 0))\n";
      out << "  (let " << w << " long (load long " << gp << "))\n";
      out << "  (let " << z << " bool (eq long " << w << " (const long 0)))\n";
      out << "  (if " << z << " (then (eval (call void &\"leanrt_string_lit_shared\" " << gp << " @\"leanstr_"
          << it->second << "\" (const long " << (long)o.str.size() << ")))))\n";
      out << "  (let " << w2 << " long (load long " << gp << "))\n";
      out << "  (store long " << dst << " " << w2 << ")\n";
      if (o.dst < nloc) small[(std::size_t)o.dst] = 0;
    } else if (o.kind == Op::Kind::Tagof) {
      // The constructor index of SRC as a scalar (same as ctag: heap constructors, or a scalar's own value).
      dec_before_write(o.dst, {o.a});
      std::string sp = reg(), dp = reg();
      locp(o.a, sp);
      locp(o.dst, dp);
      {
        const std::string sw = reg(), rw = reg();
        out << "  (let " << sw << " long (load long " << sp << "))\n";
        out << "  (let " << rw << " long (call long &\"leanrt_ctag_v\" " << sw << "))\n";
        out << "  (store long " << dp << " " << rw << ")\n";
      }
      if (o.dst < nloc) {
        small[(std::size_t)o.dst] = 1;
        if (lloc_shadow) {
          std::string lp = reg(), wv = reg();
          llocp(o.dst, lp);
          out << "  (let " << wv << " long (load long " << dp << "))\n";
          std::string lv = emit_unbox(out, reg, wv);
          out << "  (store long " << lp << " " << lv << ")\n";
        }
      }
    } else if (o.kind == Op::Kind::If) {
      // Condition: nonzero payload means true. Non-small conditions trap via
      // unreachable (subset boundary, documented): only 0/1 small-Nats flow here.
      std::string cp = reg(), wv = reg(), cnd = reg();
      locp(o.a, cp);
      out << "  (let " << wv << " long (load long " << cp << "))\n";
      if (!(o.a >= 0 && o.a < nloc && small[(std::size_t)o.a])) {
        std::string sc = emit_is_scalar(out, reg, wv);
        out << "  (if " << sc << " (then) (else (unreachable)))\n";
      }
      std::string cb = reg();
      if (fused_bool.count(&o)) {
        cb = fused_bool[&o];  // the comparison just before (fused_bool)
      } else if (o.a >= 0 && o.a < nloc && small[(std::size_t)o.a]) {
        out << "  (let " << cb << " bool (ne long " << wv << " (const long 1)))\n";  // a scalar is 0 as the word 1
      } else {
        std::string av = emit_unbox(out, reg, wv);
        out << "  (let " << cb << " bool (ne long " << av << " (const long 0)))\n";
      }
      fused_bool.erase(&o);
      // Flush: nested arms share slots, so drop unboxed knowledge across branches
      // (a slot set small in one arm is not small after the join). Simplest sound
      // rule: invalidate all. (A join-aware lattice is a follow-up.)
      // Each arm starts from what is known before the branch: one arm's writes (a slot the coloring reuses there)
      // say nothing about the other's.
      std::vector<char> small_in = small, isctor_in = isctor;
      // A test of a constructor tag (ctag just before): as for a switch on it, the arms' projections read a
      // constructor in well-typed IR.
      if (idx > 0 && ops[idx - 1].kind == Op::Kind::Ctag && ops[idx - 1].dst == o.a && ops[idx - 1].a != o.a &&
          ops[idx - 1].a >= 0 && ops[idx - 1].a < nloc && !g_shape_checks)
        isctor_in[(std::size_t)ops[idx - 1].a] = 1;
      isctor = isctor_in;
      const auto pend_in = pend;
      const auto pend_of_in = pend_of;
      out << "  (if " << cb << " (then";
      if (rc_live) {
        reuse_scan = &o.then_ops;
        reuse_from = 0;
        arm_releases(lin[idx], o.then_ops, lin[idx + 1]);
        reuse_scan = nullptr;
      }
      emit_ops(o.then_ops, lin[idx + 1]);
      out << ") (else";
      small = small_in;
      isctor = isctor_in;
      pend = pend_in;
      pend_of = pend_of_in;
      if (rc_live) {
        reuse_scan = &o.else_ops;
        reuse_from = 0;
        arm_releases(lin[idx], o.else_ops, lin[idx + 1]);
        reuse_scan = nullptr;
      }
      emit_ops(o.else_ops, lin[idx + 1]);
      out << "))\n";
      pend.clear();  // a non-terminal branch had nothing pending before it, and each arm flushed its own at its end
      pend_of.clear();
      if (nloc > 0) { small = always_small; std::fill(isctor.begin(), isctor.end(), 0); }
      // Re-learn consts? No: arms may have overwritten them. Stay invalidated.
    } else if (o.kind == Op::Kind::Switch && fused_bool.count(&o) &&
               std::all_of(o.cases.begin(), o.cases.end(), [](const auto &c) { return c.first == 0 || c.first == 1; }) &&
               (o.cases.size() == 2 || o.default_ops.empty())) {
      // The bool of the comparison just before (fused_bool): case 1 is the then arm, case 0 the else arm; a missing
      // case takes the default.
      const std::string cb = fused_bool[&o];
      fused_bool.erase(&o);
      const std::vector<Op> *arm1 = &o.default_ops, *arm0 = &o.default_ops;
      for (const auto &c : o.cases) (c.first == 1 ? arm1 : arm0) = &c.second;
      const std::vector<char> small_in = small, isctor_in = isctor;
      const auto pend_in = pend;
      const auto pend_of_in = pend_of;
      auto arm = [&](const std::vector<Op> &ops_arm) {
        small = small_in;
        isctor = isctor_in;
        pend = pend_in;
        pend_of = pend_of_in;
        if (rc_live) {
          reuse_scan = &ops_arm;
          reuse_from = 0;
          arm_releases(lin[idx], ops_arm, lin[idx + 1]);
          reuse_scan = nullptr;
        }
        emit_ops(ops_arm, lin[idx + 1]);
      };
      out << "  (if " << cb << " (then";
      arm(*arm1);
      out << ") (else";
      arm(*arm0);
      out << "))\n";
      pend.clear();
      pend_of.clear();
      if (nloc > 0) { small = always_small; std::fill(isctor.begin(), isctor.end(), 0); }
    } else if (o.kind == Op::Kind::Switch) {
      fused_bool.erase(&o);
      std::string sp = reg(), wv = reg();
      const bool sw_raw = raw_tag_switch.count(&o) != 0;
      if (sw_raw) out << "  (let " << sp << " (ptr long) $\"rtag\")\n";
      else locp(o.a, sp);
      out << "  (let " << wv << " long (load long " << sp << "))\n";
      // A known scalar is matched on its tagged word (case K is the word 2K+1): no unboxing. A raw tag (the ctag
      // just before, in rtag) is matched as it is.
      const bool sw_small = !sw_raw && o.a >= 0 && o.a < nloc && small[(std::size_t)o.a];
      for (const auto &c : o.cases)
        if (c.first < -(1L << 61) || c.first > (1L << 61)) refuse("switch case out of range");
      std::string av = wv;
      if (!sw_small && !sw_raw) {
        std::string sc = emit_is_scalar(out, reg, wv);
        out << "  (if " << sc << " (then) (else (unreachable)))\n";
        av = emit_unbox(out, reg, wv);
      }
      out << "  (switch " << av << " (body";
      std::vector<char> small_in = small, isctor_in = isctor;  // each arm starts from what is known before the branch
      // A match on a constructor tag (ctag just before): a projection in any arm reads a constructor in well-typed
      // IR (a nullary arm has no projection), so the arms skip the shape test, as Lean's own C code does.
      if (idx > 0 && ops[idx - 1].kind == Op::Kind::Ctag && ops[idx - 1].dst == o.a && ops[idx - 1].a != o.a &&
          ops[idx - 1].a >= 0 && ops[idx - 1].a < nloc && !g_shape_checks)
        isctor_in[(std::size_t)ops[idx - 1].a] = 1;
      const auto pend_in = pend;
      const auto pend_of_in = pend_of;
      for (const auto &c : o.cases) {
        out << " (case (const long " << (sw_small ? 2 * c.first + 1 : c.first) << "))";
        small = small_in;
        isctor = isctor_in;
        pend = pend_in;
        pend_of = pend_of_in;
        if (rc_live) {
        reuse_scan = &c.second;
        reuse_from = 0;
        arm_releases(lin[idx], c.second, lin[idx + 1]);
        reuse_scan = nullptr;
      }
        emit_ops(c.second, lin[idx + 1]);
        // C fallthrough: no break emitted, matching the dump's C semantics.
      }
      if (!o.default_ops.empty()) {
        out << " (default)";
        small = small_in;
        isctor = isctor_in;
        pend = pend_in;
        pend_of = pend_of_in;
        if (rc_live) {
        reuse_scan = &o.default_ops;
        reuse_from = 0;
        arm_releases(lin[idx], o.default_ops, lin[idx + 1]);
        reuse_scan = nullptr;
      }
        emit_ops(o.default_ops, lin[idx + 1]);
      }
      out << "))\n";
      pend.clear();
      pend_of.clear();
      if (nloc > 0) { small = always_small; std::fill(isctor.begin(), isctor.end(), 0); }
    } else if (o.kind == Op::Kind::Loop) {
      if (nloc > 0) std::fill(isctor.begin(), isctor.end(), 0);  // the body runs again after writing its slots
      out << "  (loop (body";
      emit_ops(o.body_ops, SlotSet{});
      out << ") (step";
      emit_ops(o.step_ops, SlotSet{});
      out << "))\n";
      if (nloc > 0) { small = always_small; std::fill(isctor.begin(), isctor.end(), 0); }
    } else if (o.kind == Op::Kind::Goto) {
      if (transparent(o)) {
        auto st = std::make_pair(pend, pend_of);
        auto it = tl_state.find(o.a);
        if (it == tl_state.end()) tl_state[o.a] = st;
        else if (it->second != st) refuse("pending projections differ on the edges of an inlined label in " + f.name);
      }
      out << "  (goto \"l" << o.a << "\")\n";
      // What is known at the goto holds at the label (nothing runs between them): the label keeps the facts true
      // on every edge into it.
      auto &in = label_small[o.a];
      if (in.first++ == 0) in.second = small;
      else
        for (std::size_t i = 0; i < in.second.size(); ++i) in.second[i] &= small[i];
      if (nloc > 0) { small = always_small; std::fill(isctor.begin(), isctor.end(), 0); }
    } else if (o.kind == Op::Kind::Label) {
      out << "  (label \"l" << o.a << "\")\n";
      if (transparent(o)) {
        auto it = tl_state.find(o.a);
        const bool falls_in = idx > 0 && !terminal_op(ops[idx - 1]);
        if (it != tl_state.end()) {
          if (falls_in && (it->second.first != pend || it->second.second != pend_of))
            refuse("pending projections differ on the edges of an inlined label in " + f.name);
          pend = it->second.first;
          pend_of = it->second.second;
        }
      }
      // Every goto to it already emitted (forward jumps only) and its facts recorded: keep their meet, with the
      // fall-through edge's when the op before can fall through. Otherwise forget everything.
      auto it = label_small.find(o.a);
      const long total = goto_total.count(o.a) ? goto_total[o.a] : 0;
      const bool falls = idx == 0 || !terminal_op(ops[idx - 1]);
      if (nloc > 0) std::fill(isctor.begin(), isctor.end(), 0);
      if (it != label_small.end() && it->second.first == total && total > 0) {
        std::vector<char> in = it->second.second;
        if (falls)
          for (std::size_t i = 0; i < in.size(); ++i) in[i] &= small[i];
        small = in;
      } else if (nloc > 0) {
        { small = always_small; std::fill(isctor.begin(), isctor.end(), 0); }
      }
    } else if (o.kind == Op::Kind::Break) {
      out << "  (break)\n";
    } else if (o.kind == Op::Kind::Continue) {
      out << "  (continue)\n";
    } else if (o.kind == Op::Kind::Copy) {
      // Owned copy: release dst-old (unless self-copy, which is a no-op),
      // struct-copy, then inc (dst owns a reference now).
      if (o.dst != o.a) {
        dec_before_write(o.dst, {o.a});
        std::string dst = reg(), src = reg();
        locp(o.dst, dst);
        locp(o.a, src);
        out << "  (copy " << kLoBytes << " " << dst << " " << src << ")\n";
        const bool src_small = o.a >= 0 && o.a < nloc && small[(std::size_t)o.a];
        if (!src_small) emit_rc(out, dst, true, reg);
        if (o.dst < nloc) {
          small[(std::size_t)o.dst] = src_small;  // a copy of a known scalar is one too
          if (src_small && lloc_shadow) {
            std::string lp = reg(), sp = reg(), v = reg();
            llocp(o.a, sp);
            llocp(o.dst, lp);
            out << "  (let " << v << " long (load long " << sp << "))\n";
            out << "  (store long " << lp << " " << v << ")\n";
          }
        }
      }
    } else if (o.kind == Op::Kind::Inc) {
      std::string dp = reg();
      locp(o.dst, dp);
      emit_rc(out, dp, true, reg);
    } else if (o.kind == Op::Kind::Dec) {
      std::string dp = reg();
      locp(o.dst, dp);
      emit_rc(out, dp, false, reg);
    }
  }
  if (!pend_of.empty() && !terminal_block(ops)) materialize_all();  // falls through: nothing stays pending
  };  // emit_ops
  if (rc_live) {
    for (std::size_t i = 0; i < f.params.size(); ++i)
      if (!body_in.count((long)i)) release_slot((long)i);
  }
  // Self tail calls jump here (after the param copies above), see the Call branch.
  out << "  (label \"ltail\")\n";
  // Every slot but the parameters holds nothing or a scalar here: zeroed at entry, and released (or cleared, or
  // left with a scalar) where it died before a self tail call jumps back. So the body's first write to one needs
  // no release of an old value.
  if (rc_live && !std::getenv("LEAN_PATHB_NOEMPTY_ENTRY"))
    for (long i = (long)f.params.size(); i < nloc; ++i) small[(std::size_t)i] = 1;
  emit_ops(f.ops, SlotSet{});
  if (!reuse_target.empty()) refuse("constructor reuse target not emitted in " + f.name);
  out << ")\n";
  return out.str();
}

// The ops of one fun, serialized back to dump S-expr: the tier compiler (leanrt.c)
// parses this same text, so the IR carries its own tier source. Nat ops, calls,
// control flow, copy/inc/dec serialize faithfully; heap ops refuse tiering
// (tier_gen returns -1), like kMaxVersions giving up.
static std::string dump_arm(const std::vector<Op> &ops) {
  std::ostringstream out;
  for (const Op &o : ops) {
    switch (o.kind) {
      case Op::Kind::Const:
        out << "(const " << o.dst << " " << o.value;
        if (o.value_kind == 2) out << " bool";
        else if (o.value_kind == 3) out << " unit";
        out << ")";
        break;
      case Op::Kind::Add: out << "(add " << o.dst << " " << o.a << " " << o.b << ")"; break;
      case Op::Kind::Sub: out << "(sub " << o.dst << " " << o.a << " " << o.b << ")"; break;
      case Op::Kind::Mul: out << "(mul " << o.dst << " " << o.a << " " << o.b << ")"; break;
      case Op::Kind::Div: out << "(div " << o.dst << " " << o.a << " " << o.b << ")"; break;
      case Op::Kind::Mod: out << "(mod " << o.dst << " " << o.a << " " << o.b << ")"; break;
      case Op::Kind::Eq: out << "(eq " << o.dst << " " << o.a << " " << o.b << ")"; break;
      case Op::Kind::Lt: out << "(lt " << o.dst << " " << o.a << " " << o.b << ")"; break;
      case Op::Kind::Call:
        out << "(call " << o.dst << " " << o.a;
        for (long a : o.args) out << " " << a;
        out << ")";
        break;
      case Op::Kind::Return: out << "(return " << o.dst << ")"; break;
      case Op::Kind::Unreachable: out << "(unreachable)"; break;
      case Op::Kind::Copy: out << "(copy " << o.dst << " " << o.a << ")"; break;
      case Op::Kind::Inc: out << "(inc " << o.dst << ")"; break;
      case Op::Kind::Dec: out << "(dec " << o.dst << ")"; break;
      case Op::Kind::If:
        out << "(if " << o.a << " (then " << dump_arm(o.then_ops) << ")";
        if (!o.else_ops.empty()) out << " (else " << dump_arm(o.else_ops) << ")";
        out << ")";
        break;
      case Op::Kind::Switch: {
        out << "(switch " << o.a << " (body";
        for (const auto &c : o.cases) out << " (case (const long " << c.first << ") " << dump_arm(c.second) << ")";
        if (!o.default_ops.empty()) out << " (default " << dump_arm(o.default_ops) << ")";
        out << "))";
        break;
      }
      case Op::Kind::Loop:
        out << "(loop (body " << dump_arm(o.body_ops) << ") (step " << dump_arm(o.step_ops) << "))";
        break;
      case Op::Kind::Goto: out << "(goto " << o.a << ")"; break;
      case Op::Kind::Label: out << "(label " << o.a << ")"; break;
      case Op::Kind::Break: out << "(break)"; break;
      case Op::Kind::Continue: out << "(continue)"; break;
      default: out << "(unsupported-tier-op)";
    }
    out << "\n";
  }
  return out.str();
}

static std::string dump_ops(const Fun &f) { return dump_arm(f.ops); }

// Small-function inlining, before lowering. A call to a straight-line, non-recursive function with at most
// kInlineMaxOps ops is replaced by a renamed copy of its body. Each parameter becomes a copy of its argument (a new
// reference, released by the liveness release like any other value), the callee's own slots become fresh slots of
// the caller, and its return becomes a copy into the call's dst. One round, on the callees as they were before.
namespace {
constexpr std::size_t kInlineMaxOps = 16;

bool inline_kind_ok(Op::Kind k) {
  switch (k) {
    case Op::Kind::Const: case Op::Kind::Add: case Op::Kind::Sub: case Op::Kind::Mul: case Op::Kind::Div:
    case Op::Kind::Mod: case Op::Kind::Eq: case Op::Kind::Lt: case Op::Kind::Call: case Op::Kind::Pap:
    case Op::Kind::Apply: case Op::Kind::Extern: case Op::Kind::World: case Op::Kind::Tagof: case Op::Kind::Ctor:
    case Op::Kind::Proj: case Op::Kind::Ctag: case Op::Kind::Copy: case Op::Kind::Str:
      return true;
    default:
      return false;
  }
}

// `into_unboxed`: the caller is (unboxed). Its raw twin has no form for a constant that is not a Nat (it refuses the
// dump), so a callee holding one (a unit: `pure ()` of a state monad) stays a call there, which the twin runs boxed.
bool inline_candidate(const Fun &callee, std::size_t self, std::size_t callee_index, bool into_unboxed) {
  if (callee_index == self || callee.ops.empty() || callee.ops.size() > kInlineMaxOps) return false;
  if (callee.ops.back().kind != Op::Kind::Return) return false;
  for (std::size_t i = 0; i + 1 < callee.ops.size(); ++i) {
    const Op &c = callee.ops[i];
    if (!inline_kind_ok(c.kind)) return false;
    if (into_unboxed && c.kind == Op::Kind::Const && c.value_kind != 1) return false;
    if (c.kind == Op::Kind::Call && (std::size_t)c.a == callee_index) return false;  // a recursive call
  }
  return true;
}

// The slot fields of an op (its tag, field index and fun index are not slots and stay as they are).
Op rename_op(const Op &c, long base) {
  Op r = c;
  auto S = [&](long s) { return s < 0 ? s : s + base; };
  switch (c.kind) {
    case Op::Kind::Add: case Op::Kind::Sub: case Op::Kind::Mul: case Op::Kind::Div: case Op::Kind::Mod:
    case Op::Kind::Eq: case Op::Kind::Lt:
      r.dst = S(c.dst); r.a = S(c.a); r.b = S(c.b);
      break;
    case Op::Kind::Call: case Op::Kind::Pap: case Op::Kind::Extern: case Op::Kind::Ctor:
      r.dst = S(c.dst);
      for (long &a : r.args) a = S(a);
      break;
    case Op::Kind::Apply:
      r.dst = S(c.dst); r.a = S(c.a);
      for (long &a : r.args) a = S(a);
      break;
    case Op::Kind::Tagof: case Op::Kind::Ctag: case Op::Kind::Copy: case Op::Kind::Proj:
      r.dst = S(c.dst); r.a = S(c.a);
      break;
    default:  // Const, World, Str: dst only
      r.dst = S(c.dst);
      break;
  }
  return r;
}

void inline_ops(std::vector<Op> &ops, Fun &caller, std::size_t self, const std::vector<Fun> &orig) {
  std::vector<Op> out;
  out.reserve(ops.size());
  for (Op o : ops) {
    if (o.kind == Op::Kind::If) {
      inline_ops(o.then_ops, caller, self, orig);
      inline_ops(o.else_ops, caller, self, orig);
    } else if (o.kind == Op::Kind::Switch) {
      for (auto &c : o.cases) inline_ops(c.second, caller, self, orig);
      inline_ops(o.default_ops, caller, self, orig);
    } else if (o.kind == Op::Kind::Loop) {
      inline_ops(o.body_ops, caller, self, orig);
      inline_ops(o.step_ops, caller, self, orig);
    }
    if (o.kind == Op::Kind::Call && (std::size_t)o.a < orig.size() && inline_candidate(orig[(std::size_t)o.a], self, (std::size_t)o.a, caller.unboxed) &&
        o.args.size() == orig[(std::size_t)o.a].params.size()) {
      bool erased = false;
      for (long a : o.args) erased = erased || a < 0;
      if (!erased) {
        const Fun &callee = orig[(std::size_t)o.a];
        const long base = (long)caller.nlocals;
        caller.nlocals += callee.nlocals;
        for (std::size_t i = 0; i < o.args.size(); ++i) {
          Op cp;
          cp.kind = Op::Kind::Copy;
          cp.dst = base + (long)i;
          cp.a = o.args[i];
          out.push_back(cp);
        }
        for (std::size_t i = 0; i + 1 < callee.ops.size(); ++i) out.push_back(rename_op(callee.ops[i], base));
        Op ret;
        ret.kind = Op::Kind::Copy;
        ret.dst = o.dst;
        ret.a = base + callee.ops.back().dst;
        out.push_back(ret);
        continue;
      }
    }
    out.push_back(std::move(o));
  }
  ops = std::move(out);
}

// Except.bind in tail position. The exporter keeps `ma >>= f` as a call to its wrapper (__wrap_Except.bind), which
// applies the closure f, so a `do` block that recurses after a `←` (tokenize, parseItems) recursed through the
// wrapper, leanf_apply and the closure: several stack frames per step and a deep stack (155 MB on a 2 MB input).
// Lean's compiler inlines the bind and the continuation. Here, for `call d BIND ma f; return d` where f is a closure
// built in the same block with one argument missing and used nowhere else:
//   ctag t ma; if t (then proj v ma 0; <f's function applied to its captures and v, in tail position>)
//              (else return ma)
// and the closure is dropped. The continuation's body is inlined there when it is small and structured (its params
// stand for the captures and v, its other slots and labels are renamed), so the step's recursive call becomes a
// self tail call, which the lowering turns into a jump; otherwise it is a direct call and return.
constexpr std::size_t kTailInlineMaxOps = 80;

void count_ops(const std::vector<Op> &ops, std::size_t &n, bool &ok) {
  for (const Op &o : ops) {
    ++n;
    if (o.kind == Op::Kind::Loop || o.kind == Op::Kind::Break || o.kind == Op::Kind::Continue ||
        o.kind == Op::Kind::Inc || o.kind == Op::Kind::Dec)
      ok = false;
    count_ops(o.then_ops, n, ok);
    count_ops(o.else_ops, n, ok);
    count_ops(o.default_ops, n, ok);
    for (const auto &c : o.cases) count_ops(c.second, n, ok);
  }
}

void max_label(const std::vector<Op> &ops, long &m) {
  for (const Op &o : ops) {
    if (o.kind == Op::Kind::Label || o.kind == Op::Kind::Goto) m = std::max(m, o.a);
    max_label(o.then_ops, m);
    max_label(o.else_ops, m);
    max_label(o.default_ops, m);
    max_label(o.body_ops, m);
    max_label(o.step_ops, m);
    for (const auto &c : o.cases) max_label(c.second, m);
  }
}

// Every slot an op tree names, as use or def (count of mentions).
void slot_mentions(const std::vector<Op> &ops, std::map<long, long> &m) {
  for (const Op &o : ops) {
    SlotSet u, d;
    op_uses(o, u);
    op_defs(o, d);
    for (long x : u) ++m[x];
    for (long x : d) ++m[x];
    slot_mentions(o.then_ops, m);
    slot_mentions(o.else_ops, m);
    slot_mentions(o.default_ops, m);
    slot_mentions(o.body_ops, m);
    slot_mentions(o.step_ops, m);
    for (const auto &c : o.cases) slot_mentions(c.second, m);
  }
}

bool defines_any(const std::vector<Op> &ops, long below) {
  for (const Op &o : ops) {
    SlotSet d;
    op_defs(o, d);
    for (long x : d)
      if (x < below) return true;
    if (defines_any(o.then_ops, below) || defines_any(o.else_ops, below) || defines_any(o.default_ops, below))
      return true;
    for (const auto &c : o.cases)
      if (defines_any(c.second, below)) return true;
  }
  return false;
}

std::vector<Op> rename_tree(const std::vector<Op> &ops, const std::function<long(long)> &S, long lbase) {
  std::vector<Op> out;
  out.reserve(ops.size());
  for (const Op &c : ops) {
    Op r = c;
    switch (c.kind) {
      case Op::Kind::Add: case Op::Kind::Sub: case Op::Kind::Mul: case Op::Kind::Div: case Op::Kind::Mod:
      case Op::Kind::Eq: case Op::Kind::Lt:
        r.dst = S(c.dst); r.a = S(c.a); r.b = S(c.b);
        break;
      case Op::Kind::Call: case Op::Kind::Pap: case Op::Kind::Extern: case Op::Kind::Ctor:
        r.dst = S(c.dst);
        for (long &a : r.args) a = S(a);
        break;
      case Op::Kind::Apply:
        r.dst = S(c.dst); r.a = S(c.a);
        for (long &a : r.args) a = S(a);
        break;
      case Op::Kind::Tagof: case Op::Kind::Ctag: case Op::Kind::Copy: case Op::Kind::Proj:
        r.dst = S(c.dst); r.a = S(c.a);
        break;
      case Op::Kind::If:
        r.a = S(c.a);
        r.then_ops = rename_tree(c.then_ops, S, lbase);
        r.else_ops = rename_tree(c.else_ops, S, lbase);
        break;
      case Op::Kind::Switch:
        r.a = S(c.a);
        for (auto &cs : r.cases) cs.second = rename_tree(cs.second, S, lbase);
        r.default_ops = rename_tree(c.default_ops, S, lbase);
        break;
      case Op::Kind::Return:
        r.dst = S(c.dst);
        break;
      case Op::Kind::Goto: case Op::Kind::Label:
        r.a = c.a + lbase;
        break;
      case Op::Kind::Const: case Op::Kind::World: case Op::Kind::Str:
        r.dst = S(c.dst);
        break;
      default:  // Unreachable
        break;
    }
    out.push_back(std::move(r));
  }
  return out;
}

struct TailBind {
  long bind = -1;                 // index of __wrap_Except.bind
  const std::vector<Fun> *orig;   // the functions before this pass
  std::size_t inlined = 0;
};

void tail_binds(std::vector<Op> &ops, Fun &caller, std::size_t self, TailBind &tb, std::map<long, long> &mentions,
                long &next_label) {
  for (Op &o : ops) {
    tail_binds(o.then_ops, caller, self, tb, mentions, next_label);
    tail_binds(o.else_ops, caller, self, tb, mentions, next_label);
    tail_binds(o.default_ops, caller, self, tb, mentions, next_label);
    for (auto &c : o.cases) tail_binds(c.second, caller, self, tb, mentions, next_label);
  }
  for (std::size_t i = 0; i + 1 < ops.size(); ++i) {
    const Op &call = ops[i];
    if (call.kind != Op::Kind::Call || call.a != tb.bind || call.args.size() != 2) continue;
    if (ops[i + 1].kind != Op::Kind::Return || ops[i + 1].dst != call.dst) continue;
    const long ma = call.args[0], f = call.args[1];
    if (ma < 0 || f < 0 || mentions[f] != 2) continue;  // the pap's def and this use
    std::size_t j = i;
    while (j-- > 0)
      if (ops[j].kind == Op::Kind::Pap && ops[j].dst == f) break;
    if (j >= i) continue;
    const Op pap = ops[j];
    if ((std::size_t)pap.a >= tb.orig->size()) continue;
    const Fun &fn = (*tb.orig)[(std::size_t)pap.a];
    if (pap.b != (long)pap.args.size() + 1 || fn.params.size() != pap.args.size() + 1) continue;
    bool caps_ok = true;
    for (long c : pap.args) caps_ok = caps_ok && c >= 0;
    if (!caps_ok) continue;
    const long t = caller.nlocals++, v = caller.nlocals++;
    std::vector<Op> then_ops;
    Op pr;
    pr.kind = Op::Kind::Proj;
    pr.dst = v;
    pr.a = ma;
    pr.b = 0;
    then_ops.push_back(pr);
    std::size_t n = 0;
    bool ok = true;
    count_ops(fn.ops, n, ok);
    const long np = (long)fn.params.size();
    if (ok && n <= kTailInlineMaxOps && (std::size_t)pap.a != self && !fn.unboxed && !fn.ops.empty() &&
        !defines_any(fn.ops, np)) {
      std::vector<long> pmap(pap.args.begin(), pap.args.end());
      pmap.push_back(v);
      const long base = caller.nlocals;
      caller.nlocals += fn.nlocals;
      long lmax = -1;
      max_label(fn.ops, lmax);
      const long lbase = next_label;
      next_label += lmax + 1;
      auto S = [&](long x) { return x < 0 ? x : x < np ? pmap[(std::size_t)x] : x + base; };
      for (Op &x : rename_tree(fn.ops, S, lbase)) then_ops.push_back(std::move(x));
    } else {
      const long r = caller.nlocals++;
      Op c;
      c.kind = Op::Kind::Call;
      c.dst = r;
      c.a = pap.a;
      c.args = pap.args;
      c.args.push_back(v);
      then_ops.push_back(c);
      Op ret;
      ret.kind = Op::Kind::Return;
      ret.dst = r;
      then_ops.push_back(ret);
    }
    Op ct;
    ct.kind = Op::Kind::Ctag;
    ct.dst = t;
    ct.a = ma;
    Op br;
    br.kind = Op::Kind::If;
    br.a = t;
    br.then_ops = std::move(then_ops);
    Op er;
    er.kind = Op::Kind::Return;
    er.dst = ma;
    br.else_ops.push_back(er);
    // Replace: drop the pap, then the call and the return become the test.
    std::vector<Op> out(ops.begin(), ops.begin() + (long)j);
    out.insert(out.end(), ops.begin() + (long)j + 1, ops.begin() + (long)i);
    out.push_back(ct);
    out.push_back(std::move(br));
    out.insert(out.end(), ops.begin() + (long)i + 2, ops.end());
    ops = std::move(out);
    ++tb.inlined;
    return;  // the block changed; the caller's loop runs again
  }
}

// Join-point duplication: a label whose tail (the ops after it, to the end of its block) is small and ends the
// block (return/goto/unreachable) is copied into each goto that reaches it, and dropped when nothing falls into
// it. The facts the lowering tracks per path (known scalars, deferred projection counts, the join parameter's
// value) then survive the join instead of meeting there: in `lexAtom`, `isSpace c || c == '(' || c == ')'`
// joins before the push, and the meet used to give up the deferred counts of the list cell for every char.
constexpr std::size_t kJoinDupMaxOps = 24;

void labels_defined(const std::vector<Op> &ops, std::set<long> &out) {
  for (const Op &o : ops) {
    if (o.kind == Op::Kind::Label) out.insert(o.a);
    labels_defined(o.then_ops, out);
    labels_defined(o.else_ops, out);
    labels_defined(o.default_ops, out);
    labels_defined(o.body_ops, out);
    labels_defined(o.step_ops, out);
    for (const auto &c : o.cases) labels_defined(c.second, out);
  }
}

void relabel(std::vector<Op> &ops, const std::map<long, long> &m) {
  for (Op &o : ops) {
    if (o.kind == Op::Kind::Label || o.kind == Op::Kind::Goto) {
      auto it = m.find(o.a);
      if (it != m.end()) o.a = it->second;
    }
    relabel(o.then_ops, m);
    relabel(o.else_ops, m);
    relabel(o.default_ops, m);
    relabel(o.body_ops, m);
    relabel(o.step_ops, m);
    for (auto &c : o.cases) relabel(c.second, m);
  }
}

// Gotos to L in an op tree: their count, and whether one sits inside a loop (left alone: the copy would move
// the tail into the loop, where break/continue and the loop's own facts differ).
void gotos_to(const std::vector<Op> &ops, long L, bool in_loop, std::size_t &n, bool &bad) {
  for (const Op &o : ops) {
    if (o.kind == Op::Kind::Goto && o.a == L) {
      ++n;
      if (in_loop) bad = true;
    }
    gotos_to(o.then_ops, L, in_loop, n, bad);
    gotos_to(o.else_ops, L, in_loop, n, bad);
    gotos_to(o.default_ops, L, in_loop, n, bad);
    gotos_to(o.body_ops, L, true, n, bad);
    gotos_to(o.step_ops, L, true, n, bad);
    for (const auto &c : o.cases) gotos_to(c.second, L, in_loop, n, bad);
  }
}

void replace_gotos(std::vector<Op> &ops, long L, const std::vector<Op> &tail, long &next_label) {
  std::vector<Op> out;
  out.reserve(ops.size());
  for (Op &o : ops) {
    if (o.kind == Op::Kind::Goto && o.a == L) {
      std::set<long> defs;
      labels_defined(tail, defs);
      std::map<long, long> m;
      for (long d : defs) m[d] = next_label++;
      std::vector<Op> copy = tail;
      relabel(copy, m);
      for (Op &c : copy) out.push_back(std::move(c));
      continue;
    }
    replace_gotos(o.then_ops, L, tail, next_label);
    replace_gotos(o.else_ops, L, tail, next_label);
    replace_gotos(o.default_ops, L, tail, next_label);
    for (auto &c : o.cases) replace_gotos(c.second, L, tail, next_label);
    out.push_back(std::move(o));
  }
  ops = std::move(out);
}

std::size_t g_joins_dup = 0;

void dup_joins(std::vector<Op> &ops, long &next_label) {
  for (std::size_t i = 0; i < ops.size(); ++i) {
    if (ops[i].kind != Op::Kind::Label) continue;
    const long L = ops[i].a;
    std::vector<Op> tail(ops.begin() + (long)i + 1, ops.end());
    if (!terminal_block(tail)) continue;
    std::size_t n = 0;
    bool ok = true;
    count_ops(tail, n, ok);
    if (!ok || n > kJoinDupMaxOps) continue;
    std::size_t in_tail = 0;
    bool tail_bad = false;
    gotos_to(tail, L, false, in_tail, tail_bad);
    if (in_tail) continue;  // the tail jumps back to its own label: a loop
    std::vector<Op> head(ops.begin(), ops.begin() + (long)i);
    std::size_t ng = 0;
    bool bad = false;
    gotos_to(head, L, false, ng, bad);
    if (bad || ng == 0 || ng > 4) continue;
    {  // a label inside the tail reached from before L (flattened join points) would lose its target
      std::set<long> defs;
      labels_defined(tail, defs);
      bool outside = false;
      for (long d : defs) {
        std::size_t nd = 0;
        bool b2 = false;
        gotos_to(head, d, false, nd, b2);
        if (nd) outside = true;
      }
      if (outside) continue;
    }
    const bool falls_in = i == 0 || !terminal_op(ops[i - 1]);
    replace_gotos(head, L, tail, next_label);
    ++g_joins_dup;
    if (falls_in) {
      head.push_back(ops[i]);
      for (Op &t : tail) head.push_back(std::move(t));
    }
    ops = std::move(head);
    i = 0;  // rescan: the copies may hold joins of their own (fresh labels, so this terminates)
    if (ops.empty()) break;
  }
  for (Op &o : ops) {
    dup_joins(o.then_ops, next_label);
    dup_joins(o.else_ops, next_label);
    dup_joins(o.default_ops, next_label);
    dup_joins(o.body_ops, next_label);
    dup_joins(o.step_ops, next_label);
    for (auto &c : o.cases) dup_joins(c.second, next_label);
  }
}

// Dead pure ops dropped before lowering. LCNF keeps bindings Lean's own IR passes later remove: parseExpr and
// parseItems built a bounds-test closure and a GetElem instance closure on every call and never used them (1.4M
// closures allocated and freed on a 2 MB input). An op goes when its result slot is never read anywhere in the
// function and it only builds a value: a closure, constant, literal, constructor, copy, comparison or tag read, or a
// call of a "builder" function (straight-line, made of such ops and builder calls, no recursion).
std::size_t g_dead_dropped = 0;

bool pure_op_kind(Op::Kind k) {
  switch (k) {
    case Op::Kind::Pap: case Op::Kind::Const: case Op::Kind::Str: case Op::Kind::Ctor: case Op::Kind::Copy:
    case Op::Kind::Eq: case Op::Kind::Lt: case Op::Kind::Ctag: case Op::Kind::Tagof:
      return true;
    default:
      return false;
  }
}

std::vector<char> builder_fns(const std::vector<Fun> &fns) {
  std::vector<char> b(fns.size(), 0);
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t k = 0; k < fns.size(); ++k) {
      if (b[k] || fns[k].ops.empty() || fns[k].ops.back().kind != Op::Kind::Return) continue;
      bool ok = true;
      for (std::size_t i = 0; i + 1 < fns[k].ops.size() && ok; ++i) {
        const Op &o = fns[k].ops[i];
        if (pure_op_kind(o.kind)) continue;
        ok = o.kind == Op::Kind::Call && o.a >= 0 && (std::size_t)o.a < fns.size() && (std::size_t)o.a != k &&
             b[(std::size_t)o.a];
      }
      if (ok) {
        b[k] = 1;
        changed = true;
      }
    }
  }
  return b;
}

void slot_reads(const std::vector<Op> &ops, std::map<long, long> &m) {
  for (const Op &o : ops) {
    SlotSet u;
    op_uses(o, u);
    for (long x : u) ++m[x];
    slot_reads(o.then_ops, m);
    slot_reads(o.else_ops, m);
    slot_reads(o.default_ops, m);
    slot_reads(o.body_ops, m);
    slot_reads(o.step_ops, m);
    for (const auto &c : o.cases) slot_reads(c.second, m);
  }
}

void drop_dead(std::vector<Op> &ops, const std::map<long, long> &reads, const std::vector<char> &builder, bool &changed) {
  std::vector<Op> out;
  out.reserve(ops.size());
  for (Op &o : ops) {
    drop_dead(o.then_ops, reads, builder, changed);
    drop_dead(o.else_ops, reads, builder, changed);
    drop_dead(o.default_ops, reads, builder, changed);
    drop_dead(o.body_ops, reads, builder, changed);
    drop_dead(o.step_ops, reads, builder, changed);
    for (auto &c : o.cases) drop_dead(c.second, reads, builder, changed);
    const bool pure = pure_op_kind(o.kind) ||
                      (o.kind == Op::Kind::Call && o.a >= 0 && (std::size_t)o.a < builder.size() && builder[(std::size_t)o.a]);
    if (pure && o.dst >= 0 && !reads.count(o.dst)) {
      changed = true;
      ++g_dead_dropped;
      continue;
    }
    out.push_back(std::move(o));
  }
  ops = std::move(out);
}

void drop_dead_ops(Lcnf &mod) {
  if (getenv("LEAN_PATHB_NODCE")) return;
  const std::vector<char> builder = builder_fns(mod.fns);
  for (Fun &f : mod.fns) {
    for (bool changed = true; changed;) {
      changed = false;
      std::map<long, long> reads;
      slot_reads(f.ops, reads);
      drop_dead(f.ops, reads, builder, changed);
    }
  }
}

void inline_tail_binds(Lcnf &mod);

// Array.get? matched at once: (extern X get_opt A I) (ctag T X) (switch T ... (case 1 (proj Y X 0) ...)), with X
// and T named nowhere else, becomes (extern T arr_inbounds A I) (switch T ... (case 1 (extern Y arr_fget A I) ...)):
// no Option cell is made and freed, and the array is borrowed rather than handed over.
static void fuse_get_opt(std::vector<Op> &ops, const std::map<long, long> &mentions) {
  for (std::size_t i = 0; i < ops.size(); ++i) {
    Op &o = ops[i];
    fuse_get_opt(o.then_ops, mentions);
    fuse_get_opt(o.else_ops, mentions);
    fuse_get_opt(o.default_ops, mentions);
    fuse_get_opt(o.body_ops, mentions);
    fuse_get_opt(o.step_ops, mentions);
    for (auto &c : o.cases) fuse_get_opt(c.second, mentions);
    if (o.kind != Op::Kind::Extern || o.ext != "leanrt_array_get_opt" || o.args.size() != 2 || i + 2 >= ops.size())
      continue;
    const long x = o.dst, a = o.args[0], ix = o.args[1];
    if (a < 0 || ix < 0 || a == x || ix == x) continue;
    const Op &ct = ops[i + 1];
    Op &sw = ops[i + 2];
    if (ct.kind != Op::Kind::Ctag || ct.a != x || ct.dst == x || sw.kind != Op::Kind::Switch || sw.a != ct.dst) continue;
    const long t = ct.dst;
    auto cnt = [&](long s) { auto it = mentions.find(s); return it == mentions.end() ? 0L : it->second; };
    if (cnt(x) != 3 || cnt(t) != 2) continue;
    std::vector<Op> *some = nullptr;
    for (auto &c : sw.cases)
      if (c.first == 1) some = &c.second;
    if (!some || some->empty()) continue;
    Op &pr = (*some)[0];
    if (pr.kind != Op::Kind::Proj || pr.a != x || pr.b != 0 || pr.dst == a || pr.dst == ix) continue;
    o.ext = "leanrt_arr_inbounds";
    o.dst = t;
    const long y = pr.dst;
    pr = Op{};
    pr.kind = Op::Kind::Extern;
    pr.dst = y;
    pr.ext = "leanrt_arr_fget";
    pr.args = {a, ix};
    ops.erase(ops.begin() + (long)i + 1);
  }
}

// A pure decision tree: an unboxed fun made only of constants, comparisons, copies and branches on them, writing no
// parameter. Its call can be inlined without touching anything the caller counts.
static bool pure_tree(const Fun &f) {
  if (!f.unboxed || f.ops.empty()) return false;
  const long P = (long)f.params.size();
  std::size_t n = 0;
  bool ok = true;
  std::function<void(const std::vector<Op> &)> walk = [&](const std::vector<Op> &ops) {
    for (const Op &o : ops) {
      ++n;
      switch (o.kind) {
        case Op::Kind::Const: case Op::Kind::Eq: case Op::Kind::Lt: case Op::Kind::Copy: case Op::Kind::Switch:
        case Op::Kind::Label: case Op::Kind::Goto: case Op::Kind::Return: case Op::Kind::Unreachable:
          break;
        default:
          ok = false;
      }
      SlotSet d;
      op_defs(o, d);
      for (long x : d)
        if (x < P) ok = false;
      if (!o.default_ops.empty() || !o.then_ops.empty() || !o.else_ops.empty() || !o.body_ops.empty()) {
        if (o.kind != Op::Kind::Switch) ok = false;
        walk(o.default_ops);
      }
      for (const auto &c : o.cases) walk(c.second);
    }
  };
  walk(f.ops);
  return ok && n <= 48;
}

// The callee's ops for one call site: params read the call's args, locals move to base.., labels to fresh ids, and
// each return copies into dst and jumps to join.
static void remap_pure(std::vector<Op> &ops, long P, const std::vector<long> &args, long base,
                       std::map<long, long> &lab, long &next_label, long dst, long join) {
  auto sl = [&](long x) { return x < P ? args[(std::size_t)x] : base + x; };
  auto lb = [&](long l) {
    auto it = lab.find(l);
    if (it != lab.end()) return it->second;
    return lab[l] = next_label++;
  };
  std::vector<Op> out;
  for (Op o : ops) {
    switch (o.kind) {
      case Op::Kind::Const: o.dst = sl(o.dst); break;
      case Op::Kind::Eq: case Op::Kind::Lt: o.dst = sl(o.dst); o.a = sl(o.a); o.b = sl(o.b); break;
      case Op::Kind::Copy: o.dst = sl(o.dst); o.a = sl(o.a); break;
      case Op::Kind::Switch:
        o.a = sl(o.a);
        for (auto &c : o.cases) remap_pure(c.second, P, args, base, lab, next_label, dst, join);
        remap_pure(o.default_ops, P, args, base, lab, next_label, dst, join);
        break;
      case Op::Kind::Label: case Op::Kind::Goto: o.a = lb(o.a); break;
      case Op::Kind::Return: {
        Op c;
        c.kind = Op::Kind::Copy;
        c.dst = dst;
        c.a = sl(o.dst);
        out.push_back(c);
        Op g;
        g.kind = Op::Kind::Goto;
        g.a = join;
        out.push_back(g);
        continue;
      }
      default: break;
    }
    out.push_back(o);
  }
  ops = out;
}

static void uses_defs_all(const std::vector<Op> &ops, SlotSet &u, SlotSet &d) {
  for (const Op &o : ops) {
    op_uses(o, u);
    op_defs(o, d);
    uses_defs_all(o.then_ops, u, d);
    uses_defs_all(o.else_ops, u, d);
    uses_defs_all(o.default_ops, u, d);
    uses_defs_all(o.body_ops, u, d);
    uses_defs_all(o.step_ops, u, d);
    for (const auto &c : o.cases) uses_defs_all(c.second, u, d);
  }
}

// Inline calls of pure decision trees (pure_tree) whose arguments are never written after the call. An argument
// that dies in the inlined code is released on every path before its jump to the join, so the edges into each of
// its labels agree on what is pending, and the labels can be transparent (lower_fun checks it).
static void inline_pure(std::vector<Op> &ops, Fun &f, std::size_t self, const std::vector<Fun> &all,
                        const std::vector<char> &pure, long &next_label) {
  for (std::size_t i = 0; i < ops.size(); ++i) {
    Op &o = ops[i];
    inline_pure(o.then_ops, f, self, all, pure, next_label);
    inline_pure(o.else_ops, f, self, all, pure, next_label);
    inline_pure(o.default_ops, f, self, all, pure, next_label);
    inline_pure(o.body_ops, f, self, all, pure, next_label);
    inline_pure(o.step_ops, f, self, all, pure, next_label);
    for (auto &c : o.cases) inline_pure(c.second, f, self, all, pure, next_label);
    if (o.kind != Op::Kind::Call || o.a < 0 || (std::size_t)o.a >= all.size() || (std::size_t)o.a == self ||
        !pure[(std::size_t)o.a])
      continue;
    const Fun &callee = all[(std::size_t)o.a];
    if (o.args.size() != callee.params.size()) continue;
    bool ok = o.dst >= 0;
    SlotSet u, d;
    std::vector<Op> rest(ops.begin() + (long)i + 1, ops.end());
    uses_defs_all(rest, u, d);
    for (long a : o.args)
      if (a < 0 || d.count(a) || a == o.dst) ok = false;
    if (!ok) continue;
    const long base = f.nlocals;
    f.nlocals += std::max<long>(callee.nlocals, (long)callee.params.size());
    const long join = next_label++;
    std::map<long, long> lab;
    std::vector<Op> body = callee.ops;
    const long dst = o.dst;
    const std::vector<long> args = o.args;
    remap_pure(body, (long)callee.params.size(), args, base, lab, next_label, dst, join);
    for (const auto &l : lab) f.transparent_labels.insert(l.second);
    f.transparent_labels.insert(join);
    Op jl;
    jl.kind = Op::Kind::Label;
    jl.a = join;
    body.push_back(jl);
    ops.erase(ops.begin() + (long)i);
    ops.insert(ops.begin() + (long)i, body.begin(), body.end());
    i += body.size() - 1;
  }
}

void inline_small_calls(Lcnf &mod) {
  drop_dead_ops(mod);
  if (!getenv("LEAN_PATHB_NOINLINE_PURE")) {
    std::vector<char> pure(mod.fns.size(), 0);
    for (std::size_t k = 0; k < mod.fns.size(); ++k) pure[k] = pure_tree(mod.fns[k]);
    const std::vector<Fun> orig = mod.fns;
    for (std::size_t k = 0; k < mod.fns.size(); ++k) {
      Fun &f = mod.fns[k];
      if (f.unboxed) continue;
      long lmax = -1;
      max_label(f.ops, lmax);
      long next_label = lmax + 1;
      inline_pure(f.ops, f, k, orig, pure, next_label);
    }
  }
  if (!getenv("LEAN_PATHB_NOFUSE_GETOPT"))
    for (Fun &f : mod.fns) {
      std::map<long, long> m;
      slot_mentions(f.ops, m);
      fuse_get_opt(f.ops, m);
    }
  if (getenv("LEAN_PATHB_NOINLINE_SMALL")) return;
  const std::vector<Fun> orig = mod.fns;
  for (std::size_t k = 0; k < mod.fns.size(); ++k) inline_ops(mod.fns[k].ops, mod.fns[k], k, orig);
  inline_tail_binds(mod);
  if (getenv("LEAN_PATHB_NODUP_JOIN")) return;
  for (Fun &f : mod.fns) {
    long lmax = -1;
    max_label(f.ops, lmax);
    long next_label = lmax + 1;
    dup_joins(f.ops, next_label);
  }
}

void inline_tail_binds(Lcnf &mod) {
  TailBind tb;
  for (std::size_t k = 0; k < mod.fns.size(); ++k)
    if (mod.fns[k].name == "__wrap_Except.bind") tb.bind = (long)k;
  if (tb.bind < 0 || getenv("LEAN_PATHB_NOINLINE_BIND")) return;
  const std::vector<Fun> before = mod.fns;
  tb.orig = &before;
  for (std::size_t k = 0; k < mod.fns.size(); ++k) {
    Fun &f = mod.fns[k];
    if (f.unboxed) continue;
    for (int round = 0; round < 64; ++round) {
      const std::size_t was = tb.inlined;
      std::map<long, long> mentions;
      slot_mentions(f.ops, mentions);
      long lmax = -1;
      max_label(f.ops, lmax);
      long next_label = lmax + 1;
      tail_binds(f.ops, f, k, tb, mentions, next_label);
      if (tb.inlined == was) break;
    }
  }
}
}  // namespace

std::string lower_module(const Lcnf &mod_in, const std::string &source_name) {
  Lcnf mod = mod_in;
  inline_small_calls(mod);
  std::ostringstream out;
  out << "(ir-module \"" << ir_escape(source_name) << "\" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4)"
      << " (double 8) (long_double 16)))\n";
  out << "(producer \"" << ir_escape(mod.producer) << "\")\n";
  out << "(abi-type \"LO\" 24 8 (memory))\n";
  out << "(global \"leanops_reg\" int 4 4 (static) (init (scalar 0 int (const int 0))))\n";
  // Runtime counters (leanrt.c): the per-function call counts (LEAN_TIER_MAXFNS = 256) and the hot threshold. The
  // lowered call sites read and update them inline (dispatch below).
  out << "(global \"leanrt_tier_calls\" long 2048 8 (extern))\n";
  out << "(global \"leanrt_tier_hot_at\" long 2048 8 (extern))\n";
  out << "(global \"leanrt_pool_ctor\" long 40 8 (extern))\n";  // the constructor free lists (leanrt.c), by field count
  // The tier source: each fun's ops as a string constant, registered by fun 0's
  // prologue so the runtime tier compiler can specialize hot functions.
  std::vector<std::string> ops_text;
  for (const Fun &f : mod.fns) {
    std::ostringstream ops;
    ops << f.params.size() << " " << f.nlocals << "\n" << dump_ops(f);
    ops_text.push_back(ops.str());
  }
  for (std::size_t k = 0; k < ops_text.size(); ++k) {
    out << "(data \"leanops_" << k << "\" (const (array " << ops_text[k].size() + 1 << " (const char))) (string \""
        << ir_escape(ops_text[k]) << "\\000\"))\n";
  }
  // String literal table: dedupe module-wide, one NUL-terminated blob each.
  std::vector<std::string> strings;
  std::map<std::string, std::size_t> str_index;
  for (const Fun &f : mod.fns) {
    std::function<void(const std::vector<Op> &)> collect = [&](const std::vector<Op> &ops) {
      for (const Op &o : ops) {
        if (o.kind == Op::Kind::Str && !str_index.count(o.str)) {
          str_index[o.str] = strings.size();
          strings.push_back(o.str);
        }
        collect(o.then_ops);
        collect(o.else_ops);
        for (const auto &c : o.cases) collect(c.second);
        collect(o.default_ops);
        collect(o.body_ops);
        collect(o.step_ops);
      }
    };
    collect(f.ops);
  }
  for (std::size_t k = 0; k < strings.size(); ++k) {
    out << "(data \"leanstr_" << k << "\" (const (array " << strings[k].size() + 1 << " (const char))) (string \""
        << ir_escape(strings[k]) << "\\000\"))\n";    // The literal's one shared object, made on first use (leanrt_string_lit_shared).
    out << "(global \"leanlit_" << k << "\" long 8 8 (static) (init (scalar 0 long (const long 0))))\n";
  }
  // The shared capture-free closure of each function (made on first use by a pap with no arguments).
  for (std::size_t k = 0; k < mod.fns.size(); ++k)
    out << "(global \"leanclo_" << k << "\" long 8 8 (static) (init (scalar 0 long (const long 0))))\n";
  bool noinline = std::getenv("LEAN_PATHB_NOINLINE") != nullptr;
  std::vector<Fun> colored_fns;
  colored_fns.reserve(mod.fns.size());
  compute_ret_small(mod.fns);
  for (const Fun &f : mod.fns) colored_fns.push_back(color_fun(f));
  g_param_borrowed = infer_param_borrowed(colored_fns);
  for (std::size_t k = 0; k < mod.fns.size(); ++k) {
    const Fun &colored = colored_fns[k];
    out << "\n" << lower_fun(colored, (int)k, mod.fns, k == 0, str_index, noinline) << "\n";
    if (colored.unboxed) out << "\n" << lower_fun_ub(colored, (int)k, mod.fns, noinline) << "\n";
  }
  // The per-module apply switch: leanrt_apply unpacks a closure and tail-calls
  // here with (fn_id, dst, argv). Unknown ids are unreachable by construction
  // (the runtime checks the range against NFUNS).
  {
    std::ostringstream apply;
    apply << "(function \"leanf_apply\" (ret void) (params (param %0 \"fid\" long) (param %1 \"ret\" (ptr (struct \"LO\"))) (param %2 \"argv\" (ptr (struct \"LO\"))))\n";
    apply << "  (switch %0 (body";
    for (std::size_t k = 0; k < mod.fns.size(); ++k) {
      // Each arm ends with (break): unlike user switches (C fallthrough), the
      // dispatcher must not fall through to the next callee.
      // The arm owns every argument (leanrt_apply_own hands them over): what the callee only borrows is released
      // after the call.
      apply << " (case (const long " << k << ")) (eval (call void &\"leanf_" << k << "\" %1 %2))";
      for (std::size_t i = 0; i < mod.fns[k].params.size(); ++i)
        if (param_is_borrowed((long)k, i))
          apply << " (eval (call void &\"leanrt_dec\" (offset %2 " << i * kLoBytes << ")))";
      apply << " (break)";
    }
    // Closes: default, body, switch; then the function itself.
    apply << " (default (unreachable))))\n)\n";
    out << "\n" << apply.str() << "\n";
    // The same dispatch as a table the runtime indexes (one indirect call in place of the switch's compare chain):
    // entry k is leanf_k itself when it borrows nothing, else a small wrapper that releases the borrowed arguments.
    std::ostringstream tab;
    tab << "(global \"leanf_apply_tab\" (array " << mod.fns.size() << " long) " << mod.fns.size() * 8 << " 8 (init";
    for (std::size_t k = 0; k < mod.fns.size(); ++k) {
      bool any = false;
      for (std::size_t i = 0; i < mod.fns[k].params.size(); ++i) any = any || param_is_borrowed((long)k, i);
      std::string target = "leanf_" + std::to_string(k);
      if (any) {
        target = "leanf_ap_" + std::to_string(k);
        out << "\n(function \"" << target << "\" (ret void) (params (param %0 \"ret\" (ptr (struct \"LO\"))) (param %1 \"argv\" (ptr (struct \"LO\"))))\n"
            << "  (eval (call void &\"leanf_" << k << "\" %0 %1))";
        for (std::size_t i = 0; i < mod.fns[k].params.size(); ++i)
          if (param_is_borrowed((long)k, i))
            out << " (eval (call void &\"leanrt_dec\" (offset %1 " << i * kLoBytes << ")))";
        out << "\n)\n";
      }
      tab << " (addr " << k * 8 << " long &\"" << target << "\" 0)";
    }
    tab << "))\n";
    out << "\n" << tab.str();
  }
  return out.str();
}

}  // namespace lean
