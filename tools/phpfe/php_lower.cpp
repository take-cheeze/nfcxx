// PHP syntax tree -> Path B IR (php_lower.hpp; the producer rule is docs/notes/pathb-stage2.md section 1).
//
// Every PHP function becomes one IR function `php_fn_NAME(PV *ret, PV *args, int nargs)` (NAME lowercased; the top-level
// code is `php_main(PV *ret)`). A function's variables and temporaries are the values of one stack slot, `frame`, an
// array of PV (16 bytes: the tag at offset 0, the payload at 8; tools/phpfe/runtime/phprt.h): the variables first, in
// order of appearance, then the temporaries of the expression being evaluated (reused from one statement to the next). A
// value is an index of that array, and the IR passes its address, `(offset $"frame" 16*i)`, to the runtime.
//
// The IR holds the control flow: if, the loops, switch, break/continue N, &&, ||, ?:, ?? and the calls between user
// functions are labels, gotos and direct calls. The operations on values are calls of the runtime (phprt_binop, ...),
// which keeps PHP's dynamic typing, copy-on-write arrays and error texts in one place; the IR gains no PHP-specific form.
//
// Evaluation order follows the Zend compiler where it shows: a variable operand is read when the operator runs (so in
// `$i + $i++` the left operand sees the increment), the offsets of an assignment target are evaluated before the value,
// and the element is fetched for writing after it.
#include "php_lower.hpp"

#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <sstream>

extern "C" {
#include "runtime/phprt.h"
}

namespace php {

constexpr int kCoalesceOp = 100;  // php_parse.cpp

namespace {

struct BuiltinInfo {
  int id;
  int min, max;
  bool byref;
};

const std::map<std::string, BuiltinInfo> &builtins() {
  static const std::map<std::string, BuiltinInfo> table = [] {
    std::map<std::string, BuiltinInfo> t;
    int id = 0;
#define BUILTIN(ID, name, mn, mx, br) t[name] = BuiltinInfo{id++, mn, mx, br != 0};
#include "php_builtins.inc"
#undef BUILTIN
    return t;
  }();
  return table;
}

std::string c_int(long long v) { return "(const int " + std::to_string(v) + ")"; }
std::string c_long(long long v) { return "(const long " + std::to_string(v) + ")"; }
const char *kPV = "(ptr (struct \"PV\"))";

// What the whole module shares: the user functions (by lowercased name) and the string data items.
class Module {
 public:
  explicit Module(const Program &p) : prog(p) {
    for (const Function &f : p.functions) {
      if (builtins().count(f.lname)) refuse("redeclaring the builtin " + f.name + "()", f.line);
      if (!fns.emplace(f.lname, &f).second) refuse("redeclaring " + f.name + "()", f.line);
    }
  }

  const Program &prog;
  std::map<std::string, const Function *> fns;

  std::string str_name(const std::string &bytes) {
    auto it = names_.find(bytes);
    if (it != names_.end()) return it->second;
    std::string name = "phps_" + std::to_string(names_.size());
    names_[bytes] = name;
    std::ostringstream esc;
    for (unsigned char c : bytes) {
      char buf[8];
      std::snprintf(buf, sizeof buf, "\\%03o", static_cast<unsigned>(c));
      esc << buf;
    }
    esc << "\\000";
    data_ << "(data \"" << name << "\" (array " << bytes.size() + 1 << " (const char)) (string \"" << esc.str()
          << "\"))\n";
    return name;
  }

  std::string data_text() const { return data_.str(); }

 private:
  std::map<std::string, std::string> names_;
  std::ostringstream data_;
};

// The declared type of a parameter or return value: the runtime's PHPTYPE_* and nullability, or refused.
struct TypeDecl {
  int type = 0;  // 0: none
  bool nullable = false;
};

TypeDecl parse_type(const std::string &t, int line, bool is_return) {
  TypeDecl d;
  if (t.empty()) return d;
  std::string s = t;
  if (s[0] == '?') {
    d.nullable = true;
    s = s.substr(1);
  }
  if (s == "int") d.type = PHPTYPE_INT;
  else if (s == "float") d.type = PHPTYPE_FLOAT;
  else if (s == "string") d.type = PHPTYPE_STRING;
  else if (s == "bool") d.type = PHPTYPE_BOOL;
  else if (s == "array") d.type = PHPTYPE_ARRAY;
  else if (s == "mixed") d.type = PHPTYPE_MIXED;
  else if (s == "void" && is_return) d.type = PHPTYPE_VOID;
  else if (s == "null") {
    d.type = PHPTYPE_MIXED;  // only null: checked as nothing
  } else refuse("the type " + t, line);
  return d;
}

class Fn {
 public:
  Fn(Module &mod, const Function *f) : mod_(mod), f_(f) {}

  std::string lower(const std::vector<StmtP> &body) {
    // The variables: the parameters first, then every $name of the body, in order.
    if (f_)
      for (const Param &p : f_->params) cv(p.name);
    for (const StmtP &s : body) scan(*s);
    ntmp_cur_ = ntmp_max_ = 0;

    if (f_) prologue();
    for (const StmtP &s : body) stmt(*s);
    // Falling off the end returns null (a void function, or the top-level code).
    if (f_ && ret_.type != 0 && ret_.type != PHPTYPE_VOID && !ret_.nullable) {
      // PHP raises "none returned" here; the coercion of null raises the TypeError.
      call("phprt_coerce", {"%0", c_int(ret_.type), c_int(0), c_int(mod_.prog.strict_types), fname_ptr(),
                            c_int(0), "(null (ptr (const char)))"});
    }
    call("phprt_set_null", {"%0"});
    line("(return)");

    int n = ncv_ + ntmp_max_;
    if (n == 0) n = 1;
    std::ostringstream out;
    if (f_) {
      out << "(function \"php_fn_" << f_->lname << "\" (ret void) (params (param %0 \"ret\" " << kPV
          << ") (param %1 \"args\" " << kPV << ") (param %2 \"nargs\" int))\n";
    } else {
      out << "(function \"php_main\" (ret void) (params (param %0 \"ret\" " << kPV << "))\n";
    }
    out << "  (slot \"frame\" (array " << n << " (struct \"PV\")) " << n * 16 << " 8)\n";
    out << "  (eval (call void &\"phprt_frame_init\" " << frame_ptr_text() << " " << c_int(n) << "))\n";
    out << body_.str() << ")\n";
    return out.str();
  }

 private:
  Module &mod_;
  const Function *f_;
  std::ostringstream body_;
  int next_reg_ = 3;  // %0 ret, %1 args, %2 nargs
  std::map<std::string, int> cv_;
  int ncv_ = 0;
  int ntmp_cur_ = 0, ntmp_max_ = 0;
  int labels_ = 0;
  struct Loop {
    std::string brk, cont;
  };
  std::vector<Loop> loops_;
  TypeDecl ret_;
  bool scanning_ = true;
  std::string frame_reg_;

  // ---------------------------------------------------------------- emission helpers

  void line(const std::string &s) { body_ << "  " << s << "\n"; }
  std::string reg() { return "%" + std::to_string(next_reg_++); }
  std::string label() { return "L" + std::to_string(labels_++); }
  void put_label(const std::string &l) { line("(label \"" + l + "\")"); }
  void jump(const std::string &l) { line("(goto \"" + l + "\")"); }

  std::string frame_ptr_text() const { return "$\"frame\""; }

  // The address of value I of the frame.
  std::string P(int i) {
    std::string r = reg();
    line("(let " + r + " " + kPV + " (offset $\"frame\" " + std::to_string(i * 16) + "))");
    return r;
  }

  void call(const std::string &fn, const std::vector<std::string> &args) {
    std::string s = "(eval (call void &\"" + fn + "\"";
    for (const std::string &a : args) s += " " + a;
    line(s + "))");
  }
  std::string call_int(const std::string &fn, const std::vector<std::string> &args) {
    std::string r = reg();
    std::string s = "(let " + r + " int (call int &\"" + fn + "\"";
    for (const std::string &a : args) s += " " + a;
    line(s + "))");
    return r;
  }
  std::string call_ptr(const std::string &fn, const std::vector<std::string> &args) {
    std::string r = reg();
    std::string s = "(let " + r + " " + kPV + " (call " + kPV + " &\"" + fn + "\"";
    for (const std::string &a : args) s += " " + a;
    line(s + "))");
    return r;
  }
  // goto L when the int register R is zero (WHEN_ZERO) or not zero.
  void branch(const std::string &r, bool when_zero, const std::string &l) {
    std::string b = reg();
    line("(let " + b + " bool (" + (when_zero ? "eq" : "ne") + " int " + r + " (const int 0)))");
    line("(if " + b + " (then (goto \"" + l + "\")))");
  }

  std::string fname_ptr() { return "@\"" + mod_.str_name(f_ ? f_->name : "{main}") + "\""; }
  std::string cstr_ptr(const std::string &s) { return "@\"" + mod_.str_name(s) + "\""; }

  int tmp() {
    int i = ncv_ + ntmp_cur_++;
    if (ntmp_cur_ > ntmp_max_) ntmp_max_ = ntmp_cur_;
    return i;
  }

  int cv(const std::string &name) {
    auto it = cv_.find(name);
    if (it != cv_.end()) return it->second;
    if (!scanning_) throw std::logic_error("variable $" + name + " missed by the scan");
    cv_[name] = ncv_;
    return ncv_++;
  }

  // ---------------------------------------------------------------- the variable scan

  void scan(const Expr &e) {
    if (e.k == EK::Var) cv(e.sval);
    for (const ExprP &k : e.kids)
      if (k) scan(*k);
    for (const ExprP &k : e.keys)
      if (k) scan(*k);
  }
  void scan(const Stmt &s) {
    for (const auto *v : {&s.exprs, &s.init, &s.cond, &s.step})
      for (const ExprP &e : *v)
        if (e) scan(*e);
    for (const StmtP &b : s.body) scan(*b);
    for (const StmtP &b : s.els) scan(*b);
    for (const SwitchCase &c : s.cases) {
      if (c.match) scan(*c.match);
      for (const StmtP &b : c.body) scan(*b);
    }
  }

  // ---------------------------------------------------------------- functions

  void prologue() {
    scanning_ = false;
    const Function &f = *f_;
    ret_ = parse_type(f.ret_type, f.line, true);
    int required = 0;
    for (std::size_t i = 0; i < f.params.size(); ++i)
      if (!f.params[i].def) required = static_cast<int>(i) + 1;
    call("phprt_check_args", {fname_ptr(), "%2", c_int(required), c_int(static_cast<long long>(f.params.size()))});
    for (std::size_t i = 0; i < f.params.size(); ++i) {
      const Param &p = f.params[i];
      TypeDecl td = parse_type(p.type, p.line, false);
      int slot = cv_.at(p.name);
      std::string arg = reg();
      line("(let " + arg + " " + kPV + " (offset %1 " + std::to_string(i * 16) + "))");
      if (static_cast<int>(i) < required) {
        call("phprt_assign", {P(slot), arg});
      } else {
        std::string has = reg(), lskip = label(), lend = label();
        line("(let " + has + " bool (lt.s int " + c_int(static_cast<long long>(i)) + " %2))");
        line("(if " + has + " (then (goto \"" + lskip + "\")))");
        int save = ntmp_cur_;
        int v = expr(*p.def);
        call("phprt_assign", {P(slot), P(v)});
        ntmp_cur_ = save;
        jump(lend);
        put_label(lskip);
        call("phprt_assign", {P(slot), arg});
        put_label(lend);
      }
      if (td.type != 0)
        call("phprt_coerce", {P(slot), c_int(td.type), c_int(td.nullable), c_int(mod_.prog.strict_types), fname_ptr(),
                              c_int(static_cast<long long>(i + 1)), cstr_ptr(p.name)});
    }
  }

  // ---------------------------------------------------------------- statements

  void stmts(const std::vector<StmtP> &v) {
    for (const StmtP &s : v) stmt(*s);
  }

  void stmt(const Stmt &s) {
    scanning_ = false;
    int save = ntmp_cur_;
    switch (s.k) {
      case SK::Nop: break;
      case SK::Echo:
        for (const ExprP &e : s.exprs) {
          int v = expr(*e);
          call("phprt_echo", {P(v)});
          ntmp_cur_ = save;
        }
        break;
      case SK::ExprS: expr(*s.exprs[0], true); break;
      case SK::Block: stmts(s.body); break;
      case SK::If: {
        std::string lelse = label(), lend = label();
        cond_false(*s.exprs[0], lelse);
        ntmp_cur_ = save;
        stmts(s.body);
        jump(lend);
        put_label(lelse);
        stmts(s.els);
        put_label(lend);
        break;
      }
      case SK::While: {
        std::string ltop = label(), lend = label();
        put_label(ltop);
        cond_false(*s.exprs[0], lend);
        ntmp_cur_ = save;
        loops_.push_back({lend, ltop});
        stmts(s.body);
        loops_.pop_back();
        jump(ltop);
        put_label(lend);
        break;
      }
      case SK::DoWhile: {
        std::string ltop = label(), lcont = label(), lend = label();
        put_label(ltop);
        loops_.push_back({lend, lcont});
        stmts(s.body);
        loops_.pop_back();
        put_label(lcont);
        int v = expr(*s.exprs[0]);
        branch(call_int("phprt_truthy", {P(v)}), false, ltop);
        put_label(lend);
        break;
      }
      case SK::For: {
        std::string ltop = label(), lcont = label(), lend = label();
        for (const ExprP &e : s.init) {
          expr(*e, true);
          ntmp_cur_ = save;
        }
        put_label(ltop);
        // Every condition is evaluated; the last one decides.
        for (std::size_t i = 0; i < s.cond.size(); ++i) {
          if (i + 1 == s.cond.size()) cond_false(*s.cond[i], lend);
          else expr(*s.cond[i], true);
          ntmp_cur_ = save;
        }
        loops_.push_back({lend, lcont});
        stmts(s.body);
        loops_.pop_back();
        put_label(lcont);
        for (const ExprP &e : s.step) {
          expr(*e, true);
          ntmp_cur_ = save;
        }
        jump(ltop);
        put_label(lend);
        break;
      }
      case SK::Foreach: {
        const Expr &val = *s.exprs[1];
        const Expr *key = s.exprs.size() > 2 ? s.exprs[2].get() : nullptr;
        if (val.k != EK::Var && val.k != EK::Array) refuse("a foreach value target other than a variable or a list", s.line);
        if (key && key->k != EK::Var) refuse("a foreach key target other than a variable", s.line);
        int subj = expr(*s.exprs[0]);
        int iter = tmp(), pos = tmp();
        call("phprt_fe_reset", {P(iter), P(pos), P(subj)});
        int body_save = ntmp_cur_;
        std::string ltop = label(), lend = label();
        put_label(ltop);
        std::string kp = key ? P(cv_.at(key->sval)) : "(null " + std::string(kPV) + ")";
        if (val.k == EK::Var) {
          branch(call_int("phprt_fe_fetch", {P(iter), P(pos), kp, P(cv_.at(val.sval))}), true, lend);
        } else {
          int t = tmp();
          branch(call_int("phprt_fe_fetch", {P(iter), P(pos), kp, P(t)}), true, lend);
          destructure(val, t);
          ntmp_cur_ = body_save;
        }
        loops_.push_back({lend, ltop});
        stmts(s.body);
        loops_.pop_back();
        jump(ltop);
        put_label(lend);
        break;
      }
      case SK::Switch: {
        int subj = expr(*s.exprs[0]);
        int t = tmp();
        call("phprt_assign", {P(t), P(subj)});
        int case_save = ntmp_cur_;
        std::vector<std::string> labels;
        std::string ldefault, lend = label();
        for (const SwitchCase &c : s.cases) {
          labels.push_back(label());
          if (!c.match) {
            ldefault = labels.back();
            continue;
          }
          int v = expr(*c.match);
          int r = tmp();
          call("phprt_binop", {c_int(PHPOP_EQ), P(r), P(t), P(v)});
          branch(call_int("phprt_truthy", {P(r)}), false, labels.back());
          ntmp_cur_ = case_save;
        }
        jump(ldefault.empty() ? lend : ldefault);
        // `continue` inside a switch acts as `break` (PHP's rule), so both leave the switch.
        loops_.push_back({lend, lend});
        for (std::size_t i = 0; i < s.cases.size(); ++i) {
          put_label(labels[i]);
          stmts(s.cases[i].body);
        }
        loops_.pop_back();
        put_label(lend);
        break;
      }
      case SK::Break:
      case SK::Continue: {
        if (s.depth > static_cast<int>(loops_.size())) {
          if (loops_.empty()) refuse(std::string("'") + (s.k == SK::Break ? "break" : "continue") + "' not in a loop or switch", s.line);
          refuse("cannot '" + std::string(s.k == SK::Break ? "break" : "continue") + "' " + std::to_string(s.depth) + " levels", s.line);
        }
        const Loop &l = loops_[loops_.size() - static_cast<std::size_t>(s.depth)];
        jump(s.k == SK::Break ? l.brk : l.cont);
        break;
      }
      case SK::Return: {
        if (s.exprs.empty()) {
          call("phprt_set_null", {"%0"});
        } else {
          int v = expr(*s.exprs[0]);
          call("phprt_assign", {"%0", P(v)});
        }
        if (f_ && ret_.type != 0)
          call("phprt_coerce", {"%0", c_int(ret_.type), c_int(ret_.nullable), c_int(mod_.prog.strict_types),
                                fname_ptr(), c_int(0), "(null (ptr (const char)))"});
        if (!f_) {
          // `return` at the top level ends the script.
          call("phprt_set_null", {"%0"});
        }
        line("(return)");
        break;
      }
      case SK::Unset:
        for (const ExprP &e : s.exprs) {
          if (e->k == EK::Var) {
            call("phprt_unset_var", {P(cv_.at(e->sval))});
          } else if (e->k == EK::Index && e->kids[1]) {
            int k = expr(*e->kids[1]);
            std::string c = lval_ptr(*e->kids[0]);
            call("phprt_unset_dim", {c, P(k)});
          } else {
            refuse("unset() of this expression", e->line);
          }
          ntmp_cur_ = save;
        }
        break;
    }
    ntmp_cur_ = save;
  }

  // goto L when E is falsy.
  void cond_false(const Expr &e, const std::string &l) {
    int v = expr(e);
    branch(call_int("phprt_truthy", {P(v)}), true, l);
  }

  // ---------------------------------------------------------------- lvalues

  // The address of the variable or element E, for a write (php_dim_w: a missing element is created, a shared array is
  // copied). The offsets must already be evaluated (see Target).
  std::string lval_ptr(const Expr &e) {
    if (e.k == EK::Var) return P(cv_.at(e.sval));
    if (e.k == EK::Index) {
      std::string base = lval_ptr(*e.kids[0]);
      return dim_w(base, e.kids[1].get());
    }
    if (e.k == EK::Call) refuse("writing to the result of a call", e.line);
    refuse("an assignment to this expression", e.line);
  }

  // An assignment target with its offsets evaluated into values, in source order; ptr() fetches it for writing.
  struct Target {
    const Expr *base = nullptr;            // the variable
    std::vector<int> offsets;              // the offset values, -1 for [] (append)
  };

  Target target(const Expr &e) {
    if (e.k == EK::Var) {
      Target t;
      t.base = &e;
      return t;
    }
    if (e.k == EK::Index) {
      Target t = target(*e.kids[0]);
      if (e.kids[1]) {
        int v = expr(*e.kids[1]);
        // A variable used as an offset is read now (its later changes do not move the target).
        if (e.kids[1]->k == EK::Var) {
          int c = tmp();
          call("phprt_assign", {P(c), P(v)});
          v = c;
        }
        t.offsets.push_back(v);
      } else {
        t.offsets.push_back(-1);
      }
      return t;
    }
    if (e.k == EK::Call) refuse("writing to the result of a call", e.line);
    refuse("an assignment to this expression", e.line);
  }

  std::string dim_w(const std::string &container, const Expr *key) {
    if (!key) return call_ptr("phprt_dim_w", {container, "(null " + std::string(kPV) + ")"});
    int k = expr(*key);
    return call_ptr("phprt_dim_w", {container, P(k)});
  }

  std::string ptr(const Target &t) {
    std::string p = P(cv_.at(t.base->sval));
    for (int off : t.offsets)
      p = call_ptr("phprt_dim_w", {p, off < 0 ? "(null " + std::string(kPV) + ")" : P(off)});
    return p;
  }

  // [$a, 'k' => $b, ...] = the value at slot V.
  void destructure(const Expr &list, int v) {
    long long next = 0;
    for (std::size_t i = 0; i < list.kids.size(); ++i) {
      const ExprP &item = list.kids[i];
      if (!item) {
        ++next;
        continue;
      }
      int key = tmp();
      if (list.keys[i]) {
        int k = expr(*list.keys[i]);
        call("phprt_assign", {P(key), P(k)});
      } else {
        call("phprt_set_long", {P(key), c_long(next++)});
      }
      int elem = tmp();
      call("phprt_dim_r", {P(elem), P(v), P(key), c_int(0)});
      if (item->k == EK::Array) {
        destructure(*item, elem);
      } else {
        Target t = target(*item);
        call("phprt_assign", {ptr(t), P(elem)});
      }
    }
  }

  // ---------------------------------------------------------------- expressions

  int constant(const Expr &e) {
    int t = tmp();
    const std::string &n = e.sval;
    auto dbl = [&](double d) {
      long long bits;
      std::memcpy(&bits, &d, sizeof bits);
      call("phprt_set_double_bits", {P(t), c_long(bits)});
    };
    if (n == "true") call("phprt_set_bool", {P(t), c_int(1)});
    else if (n == "false") call("phprt_set_bool", {P(t), c_int(0)});
    else if (n == "null") call("phprt_set_null", {P(t)});
    else if (n == "PHP_EOL") call("phprt_str", {P(t), cstr_ptr("\n"), c_long(1)});
    else if (n == "PHP_INT_MAX") call("phprt_set_long", {P(t), "(const long 9223372036854775807)"});
    else if (n == "PHP_INT_MIN") call("phprt_set_long", {P(t), "(const long -9223372036854775808)"});
    else if (n == "PHP_INT_SIZE") call("phprt_set_long", {P(t), c_long(8)});
    else if (n == "PHP_FLOAT_EPSILON") dbl(2.220446049250313e-16);
    else if (n == "PHP_FLOAT_MAX") dbl(1.7976931348623157e308);
    else if (n == "PHP_FLOAT_MIN") dbl(2.2250738585072014e-308);
    else if (n == "M_PI") dbl(3.14159265358979323846);
    else if (n == "M_E") dbl(2.7182818284590452354);
    else if (n == "INF") dbl(__builtin_inf());
    else if (n == "NAN") dbl(__builtin_nan(""));
    else if (n == "STR_PAD_LEFT") call("phprt_set_long", {P(t), c_long(0)});
    else if (n == "STR_PAD_RIGHT") call("phprt_set_long", {P(t), c_long(1)});
    else if (n == "STR_PAD_BOTH") call("phprt_set_long", {P(t), c_long(2)});
    else refuse("the constant " + n, e.line);
    return t;
  }

  // The value of E: the index of a frame value that holds it. A variable is its own value (not copied). VOID: the value
  // is not used (an expression statement), so a post-increment needs no copy of the old value.
  int expr(const Expr &e, bool void_ctx = false) {
    switch (e.k) {
      case EK::Int: {
        int t = tmp();
        call("phprt_set_long", {P(t), c_long(e.ival)});
        return t;
      }
      case EK::Float: {
        int t = tmp();
        long long bits;
        std::memcpy(&bits, &e.dval, sizeof bits);
        call("phprt_set_double_bits", {P(t), c_long(bits)});
        return t;
      }
      case EK::Str: {
        int t = tmp();
        call("phprt_str", {P(t), cstr_ptr(e.sval), c_long(static_cast<long long>(e.sval.size()))});
        return t;
      }
      case EK::Const: return constant(e);
      case EK::Var: return cv_.at(e.sval);
      case EK::Array: {
        int t = tmp();
        call("phprt_new_array", {P(t)});
        for (std::size_t i = 0; i < e.kids.size(); ++i) {
          if (!e.kids[i]) refuse("an empty element in an array literal", e.line);
          int save = ntmp_cur_;
          std::string key = "(null " + std::string(kPV) + ")";
          if (e.keys[i]) {
            int k = expr(*e.keys[i]);
            int kc = tmp();
            call("phprt_assign", {P(kc), P(k)});
            key = P(kc);
          }
          int v = expr(*e.kids[i]);
          call("phprt_array_add", {P(t), key, P(v)});
          ntmp_cur_ = save;
        }
        return t;
      }
      case EK::Index: {
        if (!e.kids[1]) refuse("[] used for reading", e.line);
        int b = expr(*e.kids[0]);
        int k = expr(*e.kids[1]);
        int t = tmp();
        call("phprt_dim_r", {P(t), P(b), P(k), c_int(0)});
        return t;
      }
      case EK::Assign: {
        const Expr &lhs = *e.kids[0];
        if (lhs.k == EK::Array) {
          int v = expr(*e.kids[1]);
          int t = tmp();
          call("phprt_assign", {P(t), P(v)});
          destructure(lhs, t);
          return t;
        }
        if (lhs.k == EK::Var) {
          int v = expr(*e.kids[1]);
          int c = cv_.at(lhs.sval);
          if (v != c) call("phprt_assign", {P(c), P(v)});
          return c;
        }
        Target t = target(lhs);
        int v = expr(*e.kids[1]);
        if (e.kids[1]->k == EK::Var) {
          // the value is read before the element is fetched (a write may copy the array the variable shares)
          int c = tmp();
          call("phprt_assign", {P(c), P(v)});
          v = c;
        }
        call("phprt_assign", {ptr(t), P(v)});
        return v;
      }
      case EK::AssignOp: {
        const Expr &lhs = *e.kids[0];
        if (e.op == kCoalesceOp) return coalesce_assign(e);
        if (lhs.k == EK::Var) {
          int v = expr(*e.kids[1]);
          int c = cv_.at(lhs.sval);
          call("phprt_binop", {c_int(e.op), P(c), P(c), P(v)});
          return c;
        }
        Target t = target(lhs);
        int v = expr(*e.kids[1]);
        int rv = tmp();
        call("phprt_assign", {P(rv), P(v)});
        std::string p = ptr(t);
        call("phprt_binop", {c_int(e.op), p, p, P(rv)});
        int r = tmp();
        call("phprt_assign", {P(r), p});
        return r;
      }
      case EK::Bin: {
        int a = expr(*e.kids[0]);
        // A temporary left operand stays; a variable is read when the operator runs (Zend's CV operands).
        int b = expr(*e.kids[1]);
        int t = tmp();
        call("phprt_binop", {c_int(e.op), P(t), P(a), P(b)});
        return t;
      }
      case EK::And:
      case EK::Or: {
        bool is_and = e.k == EK::And;
        int t = tmp();
        std::string lend = label();
        int a = expr(*e.kids[0]);
        std::string ra = call_int("phprt_truthy", {P(a)});
        call("phprt_set_bool", {P(t), ra});
        branch(ra, is_and, lend);
        int b = expr(*e.kids[1]);
        call("phprt_set_bool", {P(t), call_int("phprt_truthy", {P(b)})});
        put_label(lend);
        return t;
      }
      case EK::Xor: {
        int a = expr(*e.kids[0]);
        int ta = tmp();
        call("phprt_set_bool", {P(ta), call_int("phprt_truthy", {P(a)})});
        int b = expr(*e.kids[1]);
        int tb = tmp();
        call("phprt_set_bool", {P(tb), call_int("phprt_truthy", {P(b)})});
        int t = tmp();
        call("phprt_binop", {c_int(PHPOP_NOT_IDENTICAL), P(t), P(ta), P(tb)});
        return t;
      }
      case EK::Unary: {
        int a = expr(*e.kids[0]);
        int t = tmp();
        call("phprt_unop", {c_int(e.op), P(t), P(a)});
        return t;
      }
      case EK::IncDec: {
        const Expr &target_e = *e.kids[0];
        if (target_e.k != EK::Var && target_e.k != EK::Index) refuse("++/-- of this expression", e.line);
        Target tg = target(target_e);
        std::string p = ptr(tg);
        if (void_ctx) {
          call("phprt_incdec", {c_int(e.op), p, "(null " + std::string(kPV) + ")"});
          return ncv_;  // unused
        }
        int t = tmp();
        call("phprt_incdec", {c_int(e.op), p, P(t)});
        return t;
      }
      case EK::Ternary: {
        int t = tmp();
        std::string lelse = label(), lend = label();
        int c = expr(*e.kids[0]);
        if (!e.kids[1]) {
          call("phprt_assign", {P(t), P(c)});
          branch(call_int("phprt_truthy", {P(t)}), false, lend);
        } else {
          branch(call_int("phprt_truthy", {P(c)}), true, lelse);
          int a = expr(*e.kids[1]);
          call("phprt_assign", {P(t), P(a)});
          jump(lend);
        }
        put_label(lelse);
        int b = expr(*e.kids[2]);
        call("phprt_assign", {P(t), P(b)});
        put_label(lend);
        return t;
      }
      case EK::Coalesce: {
        int t = tmp();
        std::string lend = label();
        int a = quiet(*e.kids[0]);
        call("phprt_assign", {P(t), P(a)});
        branch(call_int("phprt_isset", {P(t)}), false, lend);
        int b = expr(*e.kids[1]);
        call("phprt_assign", {P(t), P(b)});
        put_label(lend);
        return t;
      }
      case EK::Isset: {
        int t = tmp();
        std::string lend = label();
        call("phprt_set_bool", {P(t), c_int(0)});
        for (const ExprP &k : e.kids) {
          std::string r;
          if (k->k == EK::Var) {
            r = call_int("phprt_isset", {P(cv_.at(k->sval))});
          } else if (k->k == EK::Index && k->kids[1]) {
            int b = quiet(*k->kids[0]);
            int off = expr(*k->kids[1]);
            r = call_int("phprt_isset_dim", {P(b), P(off)});
          } else {
            refuse("isset() of an expression", k->line);
          }
          branch(r, true, lend);
        }
        call("phprt_set_bool", {P(t), c_int(1)});
        put_label(lend);
        return t;
      }
      case EK::Empty: {
        int v = quiet(*e.kids[0]);
        int t = tmp();
        call("phprt_unop", {c_int(PHPOP_NOT), P(t), P(v)});
        return t;
      }
      case EK::Print: {
        int v = expr(*e.kids[0]);
        call("phprt_echo", {P(v)});
        int t = tmp();
        call("phprt_set_long", {P(t), c_long(1)});
        return t;
      }
      case EK::Exit: {
        if (e.kids.empty()) {
          call("phprt_exit", {"(null " + std::string(kPV) + ")"});
        } else {
          int v = expr(*e.kids[0]);
          call("phprt_exit", {P(v)});
        }
        int t = tmp();
        call("phprt_set_null", {P(t)});
        return t;
      }
      case EK::Call: return call_expr(e);
    }
    refuse("this expression", e.line);
  }

  // The value of E for ?? and isset: no warning for an undefined variable, a missing key or a non-array.
  int quiet(const Expr &e) {
    if (e.k == EK::Var) return cv_.at(e.sval);
    if (e.k == EK::Index && e.kids[1]) {
      int b = quiet(*e.kids[0]);
      int k = expr(*e.kids[1]);
      int t = tmp();
      call("phprt_dim_r", {P(t), P(b), P(k), c_int(1)});
      return t;
    }
    return expr(e);
  }

  int coalesce_assign(const Expr &e) {
    const Expr &lhs = *e.kids[0];
    if (lhs.k != EK::Var && lhs.k != EK::Index) refuse("?\?= of this expression", e.line);
    int t = tmp();
    std::string lend = label();
    int cur = quiet(lhs);
    call("phprt_assign", {P(t), P(cur)});
    branch(call_int("phprt_isset", {P(t)}), false, lend);
    Target tg = target(lhs);
    int v = expr(*e.kids[1]);
    call("phprt_assign", {P(t), P(v)});
    call("phprt_assign", {ptr(tg), P(t)});
    put_label(lend);
    return t;
  }

  int call_expr(const Expr &e) {
    const std::string &name = e.sval;
    int n = static_cast<int>(e.kids.size());
    auto fit = mod_.fns.find(name);
    auto bit = builtins().find(name);
    if (fit == mod_.fns.end() && bit == builtins().end()) refuse("the function " + name + "()", e.line);
    // The arguments: N consecutive values of the frame.
    int base = ncv_ + ntmp_cur_;
    for (int i = 0; i < (n ? n : 1); ++i) tmp();
    int ret = tmp();
    if (fit != mod_.fns.end()) {
      for (int i = 0; i < n; ++i) {
        int save = ntmp_cur_;
        int v = expr(*e.kids[i]);
        call("phprt_assign", {P(base + i), P(v)});
        ntmp_cur_ = save;
      }
      call("php_fn_" + name, {P(ret), P(base), c_int(n)});
      return ret;
    }
    const BuiltinInfo &b = bit->second;
    if (n < b.min || (b.max >= 0 && n > b.max))
      refuse(name + "() with " + std::to_string(n) + " arguments (PHP's ArgumentCountError)", e.line);
    for (int i = b.byref ? 1 : 0; i < n; ++i) {
      int save = ntmp_cur_;
      int v = expr(*e.kids[i]);
      call("phprt_assign", {P(base + i), P(v)});
      ntmp_cur_ = save;
    }
    if (b.byref) {
      const Expr &a0 = *e.kids[0];
      if (a0.k != EK::Var && a0.k != EK::Index) refuse(name + "() of a value that is not a variable", e.line);
      int save = ntmp_cur_;
      Target t = target(a0);
      call("phprt_make_ref", {P(base), ptr(t)});
      ntmp_cur_ = save;
    }
    call("phprt_builtin", {c_int(b.id), P(ret), P(base), c_int(n)});
    return ret;
  }
};

}  // namespace

std::string lower_module(const Program &prog, const std::string &source_name) {
  Module mod(prog);
  std::ostringstream fns;
  for (const Function &f : prog.functions) {
    Fn g(mod, &f);
    fns << "\n" << g.lower(f.body);
  }
  {
    Fn g(mod, nullptr);
    fns << "\n" << g.lower(prog.main);
  }
  std::ostringstream out;
  out << "(ir-module \"" << source_name << "\" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4)"
      << " (double 8) (long_double 16)))\n";
  out << "(producer \"php\")\n";
  out << "(abi-type \"PV\" 16 8 (memory))\n";
  out << mod.data_text();
  out << fns.str();
  return out.str();
}

}  // namespace php
