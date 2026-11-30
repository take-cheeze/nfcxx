// LCNF dump reader + LCNF-to-Path-B lowering (see docs/notes/lean-pathb.md).
// Frame/IR idioms mirror tools/cpython/cpy_lower.cpp: the IR holds control flow,
// frame and calls; Lean semantics live in tests/lean-pathb/runtime/leanrt.c.
#include <cctype>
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

constexpr int kLoBytes = 24;
constexpr int kTagSmallNat = 1;

}  // namespace

[[noreturn]] void refuse(const std::string &what) { throw std::runtime_error("refused: " + what); }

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
    if (f.nlocals > 256) refuse("fun " + f.name + " has too many locals (spilling not lowered yet)");
    while (ps.peek().k == Tok::LPar) {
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
      } else if (op == "add" || op == "sub" || op == "mul" || op == "div" || op == "mod") {
        o.kind = op == "add" ? Op::Kind::Add
               : op == "sub" ? Op::Kind::Sub
               : op == "mul" ? Op::Kind::Mul : op == "div" ? Op::Kind::Div : Op::Kind::Mod;
        o.dst = parse_long(ps.atom());
        o.a = parse_long(ps.atom());
        o.b = parse_long(ps.atom());
      } else if (op == "call") {
        o.kind = Op::Kind::Call;
        o.dst = parse_long(ps.atom());
        o.a = parse_long(ps.atom());
        while (ps.peek().k == Tok::Atom) o.args.push_back(parse_long(ps.atom()));
      } else if (op == "return") {
        o.kind = Op::Kind::Return;
        o.dst = parse_long(ps.atom());
      } else {
        refuse("LCNF op '" + op + "' not lowered yet");
      }
      if (o.kind == Op::Kind::Call) {
        if (o.dst < 0 || o.dst >= f.nlocals) fail("lcnf: slot out of range in fun " + f.name);
      } else {
        for (const long v : {o.dst, o.a, o.b}) {
          if (v < 0 || v >= f.nlocals) fail("lcnf: slot out of range in fun " + f.name);
        }
      }
      for (const long v : o.args) {
        if (v < 0 || v >= f.nlocals) fail("lcnf: call arg out of range in fun " + f.name);
      }
      if (o.kind == Op::Kind::Const && (o.value < 0 || o.value >= (1L << 62)))
        refuse("integer constant wider than 62 bits not lowered yet (bignum const)");
      ps.expect_rpar();
      if (o.kind == Op::Kind::Call && o.a < 0) fail("lcnf: negative callee in fun " + f.name);
      f.ops.push_back(o);
    }
    ps.expect_rpar();
    if (f.ops.empty() || f.ops.back().kind != Op::Kind::Return)
      refuse("fun " + f.name + " without a trailing (return ...) not lowered yet");
    mod.fns.push_back(std::move(f));
  }
  if (mod.fns.empty()) refuse("empty LCNF module (no monomorphized FunDecls)");
  return mod;
}

// The unboxed version leanf_K_ub(ret ptr long, args ptr long) -> int: the same ops
// on raw longs, no LO boxing. Overflow bails (returns 0) and the caller runs the
// boxed version, so it never miscompiles. Calls inside use the boxed path (box args,
// direct leanf_F call, unbox-or-bail); nested callu is a follow-up. div/mod by zero
// bails too: the boxed path raises the identical panic.
static std::string lower_fun_ub(const Fun &f, int k, const std::vector<Fun> &all) {
  std::size_t max_args = 0;
  for (const Op &o : f.ops) {
    if (o.kind == Op::Kind::Call) {
      if ((std::size_t)o.a >= all.size())
        refuse("call of leanf_" + std::to_string(o.a) + " not lowered yet (only module functions)");
      max_args = std::max(max_args, o.args.size());
    }
  }
  std::ostringstream out;
  long nloc = f.nlocals;
  out << "(function \"leanf_" << k << "_ub\" (ret int) (params (param %0 \"ret\" (ptr long)) (param %1 \"args\" (ptr long)))\n";
  if (max_args > 0)
    out << "  (slot \"argv\" (struct \"LO\") " << max_args * kLoBytes << " 8)\n";
  out << "  (slot \"tmp\" (struct \"LO\") " << kLoBytes << " 8)\n";
  int next_reg = 2;
  auto reg = [&]() { return "%" + std::to_string(next_reg++); };
  // Slot state in the ub body: a long reg, or an immediate small constant.
  struct UVal {
    bool imm = false;
    long value = 0;
    std::string reg;
  };
  std::vector<UVal> uv(nloc > 0 ? (std::size_t)nloc : 1);
  for (std::size_t i = 0; i < f.params.size(); ++i) {
    std::string r = reg(), p = reg();
    out << "  (let " << p << " (ptr long) (offset %1 " << i * 8 << "))\n";
    out << "  (let " << r << " long (load long " << p << "))\n";
    uv[i] = UVal{false, 0, r};
  }
  auto use = [&](long slot) -> std::string {
    // Returns a reg holding the slot's value, materializing immediates.
    const UVal &u = uv[(std::size_t)slot];
    if (!u.imm) return u.reg;
    std::string r = reg();
    out << "  (let " << r << " long (const long " << u.value << "))\n";
    return r;
  };
  for (const Op &o : f.ops) {
    if (o.kind == Op::Kind::Const) {
      if (o.value_kind != 1) refuse("unboxed fun " + f.name + " with a non-Nat constant");
      if (o.dst < nloc) uv[(std::size_t)o.dst] = UVal{true, o.value, ""};
    } else if (o.kind == Op::Kind::Add || o.kind == Op::Kind::Sub || o.kind == Op::Kind::Mul ||
               o.kind == Op::Kind::Div || o.kind == Op::Kind::Mod) {
      std::string a = use(o.a), b = use(o.b), r = reg();
      if (o.kind == Op::Kind::Add) {
        out << "  (let " << r << " long (wadd long " << a << " " << b << "))\n";
        std::string neg = reg();
        out << "  (let " << neg << " bool (lt.s long " << r << " (const long 0)))\n";
        out << "  (if " << neg << " (then (goto \"bail\")))\n";
      } else if (o.kind == Op::Kind::Sub) {
        out << "  (let " << r << " long (wsub long " << a << " " << b << "))\n";
        std::string neg = reg();
        out << "  (let " << neg << " bool (lt.s long " << r << " (const long 0)))\n";
        out << "  (if " << neg << " (then (set " << r << " (const long 0))))\n";
      } else if (o.kind == Op::Kind::Mul) {
        out << "  (let " << r << " long (wmul long " << a << " " << b << "))\n";
        std::string zb = reg(), isz = reg();
        out << "  (let " << zb << " bool (eq long " << b << " (const long 0)))\n";
        out << "  (if " << zb << " (then) (else";
        std::string q = reg(), ok = reg();
        out << " (let " << q << " long (cdiv long " << r << " " << b << "))";
        out << " (let " << ok << " bool (eq long " << q << " " << a << "))";
        out << " (if " << ok << " (then) (else (goto \"bail\")))";
        out << "))\n";
      } else {
        // div/mod: zero divisor bails (the boxed path panics identically).
        std::string zb = reg();
        out << "  (let " << zb << " bool (eq long " << b << " (const long 0)))\n";
        out << "  (if " << zb << " (then (goto \"bail\")))\n";
        const char *op = o.kind == Op::Kind::Div ? "cdiv" : "crem";
        out << "  (let " << r << " long (" << op << " long " << a << " " << b << "))\n";
      }
      if (o.dst < nloc) uv[(std::size_t)o.dst] = UVal{false, 0, r};
    } else if (o.kind == Op::Kind::Call) {
      // Boxed path: box the long args, direct call, unbox-or-bail the result.
      std::string argp = reg();
      if (o.args.empty()) {
        out << "  (let " << argp << " (ptr long) (offset $\"tmp\" 0))\n";
      } else {
        out << "  (let " << argp << " (ptr (struct \"LO\")) $\"argv\")\n";
        for (std::size_t i = 0; i < o.args.size(); ++i) {
          std::string v = use(o.args[i]), di = reg(), ti = reg(), ai = reg(), bi = reg();
          out << "  (let " << di << " (ptr (struct \"LO\")) (offset " << argp << " " << i * kLoBytes << "))\n";
          out << "  (let " << ti << " (ptr long) (offset " << di << " 0))\n";
          out << "  (let " << ai << " (ptr long) (offset " << di << " 8))\n";
          out << "  (let " << bi << " (ptr long) (offset " << di << " 16))\n";
          out << "  (store long " << ti << " (const long 1))\n";
          out << "  (store long " << ai << " " << v << ")\n";
          out << "  (store long " << bi << " (const long 0))\n";
        }
      }
      std::string dlo = reg();
      out << "  (let " << dlo << " (ptr (struct \"LO\")) $\"tmp\")\n";
      out << "  (eval (call void &\"leanf_" << o.a << "\" " << dlo << " " << argp << "))\n";
      std::string tp = reg(), ap = reg(), tv = reg(), av = reg(), okb = reg();
      out << "  (let " << tp << " (ptr long) (offset " << dlo << " 0))\n";
      out << "  (let " << ap << " (ptr long) (offset " << dlo << " 8))\n";
      out << "  (let " << tv << " long (load long " << tp << "))\n";
      out << "  (let " << av << " long (load long " << ap << "))\n";
      out << "  (let " << okb << " bool (eq long " << tv << " (const long 1)))\n";
      out << "  (if " << okb << " (then) (else (goto \"bail\")))\n";
      if (o.dst < nloc) uv[(std::size_t)o.dst] = UVal{false, 0, av};
    } else if (o.kind == Op::Kind::Return) {
      std::string v = use(o.dst);
      out << "  (store long %0 " << v << ")\n";
      out << "  (return (const int 1))\n";
    }
  }
  out << "  (label \"bail\")\n";
  out << "  (return (const int 0))\n";
  out << ")\n";
  return out.str();
}

// One lowered function: leanf_K(ret ptr LO, args ptr LO) with a loc frame plus an
// argv scratch slot for call arguments (the callee reads args[0..P) contiguously).
// all validates (call ...) against the module; refuse() on mismatch.
//
// Unboxed slots: when the fun or a callee is (unboxed), slots holding small-Nats are
// tracked (params of an unboxed fun, small consts, unboxed call results in lloc) and
// call sites with all-small args take the leanf_F_ub fast path first, materializing
// the LO result on success and falling back to the boxed call otherwise.
static std::string lower_fun(const Fun &f, int k, const std::vector<Fun> &all, bool is_entry) {
  std::size_t max_args = 0, max_uargs = 0;
  bool any_ub_callee = false;
  for (const Op &o : f.ops) {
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
    }
  }
  std::ostringstream out;
  long nloc = f.nlocals;
  out << "(function \"leanf_" << k << "\" (ret void) (params (param %0 \"ret\" (ptr (struct \"LO\"))) (param %1 \"args\" (ptr (struct \"LO\"))))\n";
  out << "  (slot \"loc\" (struct \"LO\") " << std::max<long>(nloc, 1) * kLoBytes << " 8)\n";
  if (max_args > 0)
    out << "  (slot \"argv\" (struct \"LO\") " << max_args * kLoBytes << " 8)\n";
  bool use_lloc = f.unboxed || any_ub_callee;
  if (use_lloc)
    out << "  (slot \"lloc\" long " << std::max<long>(nloc, 1) * 8 << " 8)\n";
  if (max_uargs > 0)
    out << "  (slot \"uargv\" long " << max_uargs * 8 << " 8)\n";
  out << "  (let %2 (ptr (struct \"LO\")) $\"loc\")\n";
  out << "  (eval (call void &\"leanrt_init_frame\" %2 (const long " << nloc << ")))\n";
  if (is_entry) {
    // Fun 0 runs first: hand every fun's ops to the runtime for the tier compiler.
    for (std::size_t i = 0; i < all.size(); ++i) {
      out << "  (eval (call void &\"leanrt_register_ops\" (const long " << i << ") @\"leanops_" << i << "\"))\n";
    }
  }
  int next_reg = 3;
  auto reg = [&]() { return "%" + std::to_string(next_reg++); };
  auto locp = [&](long slot, const std::string &r) {
    out << "  (let " << r << " (ptr (struct \"LO\")) (offset %2 " << slot * kLoBytes << "))\n";
  };
  auto field = [&](const std::string &p, int off, const std::string &r) {
    out << "  (let " << r << " (ptr long) (offset " << p << " " << off << "))\n";
  };
  auto llocp = [&](long slot, const std::string &r) {
    out << "  (let " << r << " (ptr long) (offset $\"lloc\" " << slot * 8 << "))\n";
  };
  // Unboxed-ness per slot: small consts are small; unboxed call results land in
  // lloc. Params are NOT trusted here (boxed callers are untrusted); the ub call
  // sites below check LO tags at run time, so soundness never depends on tracking.
  std::vector<char> small(nloc > 0 ? (std::size_t)nloc : 1, 0);
  // Copy params from args[0..P).
  for (std::size_t i = 0; i < f.params.size(); ++i) {
    std::string dst = reg(), src = reg();
    out << "  (let " << dst << " (ptr (struct \"LO\")) (offset %2 " << i * kLoBytes << "))\n";
    out << "  (let " << src << " (ptr (struct \"LO\")) (offset %1 " << i * kLoBytes << "))\n";
    out << "  (copy " << kLoBytes << " " << dst << " " << src << ")\n";
  }
  for (const Op &o : f.ops) {
    if (o.kind == Op::Kind::Const) {
      std::string p = reg(), t = reg(), a = reg(), b = reg();
      locp(o.dst, p);
      field(p, 0, t);
      field(p, 8, a);
      field(p, 16, b);
      out << "  (store long " << t << " (const long " << o.value_kind << "))\n";
      out << "  (store long " << a << " (const long " << o.value << "))\n";
      out << "  (store long " << b << " (const long 0))\n";
      if (o.value_kind == 1 && o.dst < nloc) {
        small[(std::size_t)o.dst] = 1;
        if (use_lloc) {
          std::string lp = reg();
          llocp(o.dst, lp);
          out << "  (store long " << lp << " (const long " << o.value << "))\n";
        }
      } else if (o.dst < nloc) {
        small[(std::size_t)o.dst] = 0;
      }
    } else if (o.kind == Op::Kind::Add || o.kind == Op::Kind::Sub || o.kind == Op::Kind::Mul ||
               o.kind == Op::Kind::Div || o.kind == Op::Kind::Mod) {
      std::string dst = reg(), lhs = reg(), rhs = reg();
      locp(o.dst, dst);
      locp(o.a, lhs);
      locp(o.b, rhs);
      const char *fn = o.kind == Op::Kind::Add   ? "leanrt_nat_add"
                       : o.kind == Op::Kind::Sub ? "leanrt_nat_sub"
                       : o.kind == Op::Kind::Mul ? "leanrt_nat_mul"
                       : o.kind == Op::Kind::Div ? "leanrt_nat_div"
                                                : "leanrt_nat_mod";
      out << "  (eval (call void &\"" << fn << "\" " << dst << " " << lhs << " " << rhs << "))\n";
      if (o.dst < nloc) small[(std::size_t)o.dst] = 0;
    } else if (o.kind == Op::Kind::Call) {
      const Fun &callee = all[(std::size_t)o.a];  // validated above
      // Unboxed first when the callee has a ub version: check every arg's LO tag
      // at run time (free for slots already known small), call leanf_F_ub writing
      // its raw result to lloc[dst], materialize loc[dst] on success. Any check or
      // overflow bail runs the boxed path with tier dispatch. Sound by construction:
      // the ub body only ever sees proven-small values.
      bool take_ub = callee.unboxed;
      std::string dst = reg(), argp = reg();
      locp(o.dst, dst);
      if (take_ub) {
        out << "  (let " << argp << " (ptr long) $\"uargv\")\n";
        std::string allok = reg();
        out << "  (let " << allok << " bool (eq int (const int 0) (const int 0)))\n";
        for (std::size_t i = 0; i < o.args.size(); ++i) {
          std::string si = reg(), ap = reg(), av = reg();
          locp(o.args[i], si);
          if (o.args[i] >= 0 && o.args[i] < nloc && small[(std::size_t)o.args[i]]) {
            out << "  (let " << ap << " (ptr long) (offset " << si << " 8))\n";
            out << "  (let " << av << " long (load long " << ap << "))\n";
          } else {
            std::string tp = reg(), tv = reg(), is1 = reg(), next = reg();
            out << "  (let " << tp << " (ptr long) (offset " << si << " 0))\n";
            out << "  (let " << tv << " long (load long " << tp << "))\n";
            out << "  (let " << is1 << " bool (eq long " << tv << " (const long 1)))\n";
            out << "  (let " << next << " bool (and bool " << allok << " " << is1 << "))\n";
            allok = next;
            out << "  (let " << ap << " (ptr long) (offset " << si << " 8))\n";
            out << "  (let " << av << " long (load long " << ap << "))\n";
          }
          std::string di = reg();
          out << "  (let " << di << " (ptr long) (offset " << argp << " " << i * 8 << "))\n";
          out << "  (store long " << di << " " << av << ")\n";
        }
        // (if allok (then ub-call; if ok materialize else boxed-path) (else boxed-path)).
        // The boxed path is emitted by a helper lambda to avoid duplication.
        std::string ures = reg(), ok = reg(), okb = reg();
        llocp(o.dst, ures);
        // boxedPath emits statements (multi-line form, ends without newline).
        auto boxedPath = [&](const std::string &pad) {
          std::ostringstream b;
          std::string argp2 = reg();
          b << pad << "(let " << argp2 << " (ptr (struct \"LO\")) $\"argv\")";
          for (std::size_t i = 0; i < o.args.size(); ++i) {
            std::string di = reg(), si = reg();
            b << pad << "(let " << di << " (ptr (struct \"LO\")) (offset " << argp2 << " " << i * kLoBytes << "))";
            // locp writes with two-space indent; rebuild inline for nesting.
            b << pad << "(let " << si << " (ptr (struct \"LO\")) (offset %2 " << o.args[i] * kLoBytes << "))";
            b << pad << "(copy " << kLoBytes << " " << di << " " << si << ")";
          }
          b << pad << "(eval (call void &\"leanrt_note_call\" (const long " << o.a << ")))";
          std::string handled = reg(), hbool = reg();
          b << pad << "(let " << handled << " int (call int &\"leanrt_tier_try\" (const long " << o.a << ") " << dst
            << " " << argp2 << "))";
          b << pad << "(let " << hbool << " bool (ne int " << handled << " (const int 0)))";
          b << pad << "(if " << hbool << " (then) (else (eval (call void &\"leanf_" << o.a << "\" " << dst << " "
            << argp2 << "))))";
          return b.str();
        };
        out << "  (if " << allok << " (then";
        out << " (let " << ok << " int (call int &\"leanf_" << o.a << "_ub\" " << ures << " " << argp << "))";
        out << " (let " << okb << " bool (ne int " << ok << " (const int 0)))";
        out << " (if " << okb << " (then";
        std::string uv = reg(), t = reg(), a = reg(), b = reg();
        out << " (let " << uv << " long (load long " << ures << "))";
        out << " (let " << t << " (ptr long) (offset " << dst << " 0))";
        out << " (let " << a << " (ptr long) (offset " << dst << " 8))";
        out << " (let " << b << " (ptr long) (offset " << dst << " 16))";
        out << " (store long " << t << " (const long 1))";
        out << " (store long " << a << " " << uv << ")";
        out << " (store long " << b << " (const long 0))";
        out << ") (else" << boxedPath(" ") << "))";
        out << ") (else" << boxedPath(" ") << "))\n";
        if (o.dst < nloc) small[(std::size_t)o.dst] = 0;
      } else {
        if (o.args.empty()) {
          // Zero-arg callee: pass the frame base (unused).
          out << "  (let " << argp << " (ptr (struct \"LO\")) (offset %2 0))\n";
        } else {
          out << "  (let " << argp << " (ptr (struct \"LO\")) $\"argv\")\n";
          for (std::size_t i = 0; i < o.args.size(); ++i) {
            std::string di = reg(), si = reg();
            out << "  (let " << di << " (ptr (struct \"LO\")) (offset " << argp << " " << i * kLoBytes << "))\n";
            locp(o.args[i], si);
            out << "  (copy " << kLoBytes << " " << di << " " << si << ")\n";
          }
        }
        // Tier dispatch (mirrors nfcast tier_dispatch): count, try the C-tier version,
        // fall back to the generic leanf_F when it reports a guard miss (0).
        out << "  (eval (call void &\"leanrt_note_call\" (const long " << o.a << ")))\n";
        std::string handled = reg(), hbool = reg();
        out << "  (let " << handled << " int (call int &\"leanrt_tier_try\" (const long " << o.a << ") " << dst << " "
            << argp << "))\n";
        out << "  (let " << hbool << " bool (ne int " << handled << " (const int 0)))\n";
        out << "  (if " << hbool << " (then) (else (eval (call void &\"leanf_" << o.a << "\" " << dst << " " << argp
            << "))))\n";
        if (o.dst < nloc) small[(std::size_t)o.dst] = 0;
      }
    } else if (o.kind == Op::Kind::Return) {
      std::string src = reg();
      locp(o.dst, src);
      out << "  (copy " << kLoBytes << " %0 " << src << ")\n";
      out << "  (return)\n";
    }
  }
  out << ")\n";
  return out.str();
}

// The ops of one fun, serialized back to dump S-expr: the tier compiler (leanrt.c)
// parses this same text, so the IR carries its own tier source.
static std::string dump_ops(const Fun &f) {
  std::ostringstream out;
  for (const Op &o : f.ops) {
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
      case Op::Kind::Call:
        out << "(call " << o.dst << " " << o.a;
        for (long a : o.args) out << " " << a;
        out << ")";
        break;
      case Op::Kind::Return: out << "(return " << o.dst << ")"; break;
    }
    out << "\n";
  }
  return out.str();
}

std::string lower_module(const Lcnf &mod, const std::string &source_name) {
  std::ostringstream out;
  out << "(ir-module \"" << ir_escape(source_name) << "\" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4)"
      << " (double 8) (long_double 16)))\n";
  out << "(producer \"" << ir_escape(mod.producer) << "\")\n";
  out << "(abi-type \"LO\" 24 8 (memory))\n";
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
  for (std::size_t k = 0; k < mod.fns.size(); ++k) {
    out << "\n" << lower_fun(mod.fns[k], (int)k, mod.fns, k == 0) << "\n";
    if (mod.fns[k].unboxed) out << "\n" << lower_fun_ub(mod.fns[k], (int)k, mod.fns) << "\n";
  }
  return out.str();
}

}  // namespace lean
