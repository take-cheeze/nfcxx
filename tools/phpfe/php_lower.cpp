// PHP syntax tree -> Path B IR (php_lower.hpp; the producer rule is docs/notes/pathb-stage2.md section 1).
//
// The tree is PHP's own: php-ast's (AST version 90), printed by php_ast_dump.php and read by php_tree.cpp. A construct
// the lowering does not take is refused by name (`refused: ... (line N)`, exit status 3).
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
#include <map>
#include <set>
#include <sstream>

extern "C" {
#include "runtime/phprt.h"
}

namespace php {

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
const std::string kNullPV = "(null (ptr (struct \"PV\")))";

std::string lower_ascii(std::string s) {
  for (char &c : s)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return s;
}

// The node of V, or nullptr when V is not a node (a literal, or absent).
const Node *N(const Value &v) { return v.is_node() ? v.n.get() : nullptr; }
bool is_kind(const Value &v, const char *k) { return v.is_node() && v.n->kind == k; }
int line_of(const Value &v, int dflt) { return v.is_node() ? v.n->line : dflt; }

// A refusal that names a node kind the lowering does not take: BINARY_OP -> "binary op".
std::string kind_text(const std::string &kind) {
  static const std::map<std::string, std::string> names = {
      {"CLASS", "classes"},
      {"NEW", "objects (new)"},
      {"PROP", "objects (->)"},
      {"NULLSAFE_PROP", "objects (?->)"},
      {"METHOD_CALL", "objects (->)"},
      {"NULLSAFE_METHOD_CALL", "objects (?->)"},
      {"STATIC_CALL", "classes (::)"},
      {"STATIC_PROP", "classes (::)"},
      {"CLASS_CONST", "classes (::)"},
      {"CLASS_NAME", "classes (::class)"},
      {"INSTANCEOF", "instanceof"},
      {"CLOSURE", "closures"},
      {"ARROW_FUNC", "closures (fn)"},
      {"MATCH", "match"},
      {"TRY", "try"},
      {"THROW", "throw"},
      {"GLOBAL", "global"},
      {"STATIC", "static variables"},
      {"ASSIGN_REF", "assignment by reference"},
      {"REF", "references"},
      {"NAMESPACE", "namespaces"},
      {"USE", "namespaces (use)"},
      {"GROUP_USE", "namespaces (use)"},
      {"SHELL_EXEC", "shell execution (backticks)"},
      {"INCLUDE_OR_EVAL", "include, require and eval"},
      {"YIELD", "generators (yield)"},
      {"YIELD_FROM", "generators (yield from)"},
      {"GOTO", "goto"},
      {"LABEL", "goto labels"},
      {"CONST_DECL", "const declarations"},
      {"HALT_COMPILER", "__halt_compiler"},
      {"UNPACK", "unpacking (...)"},
      {"NAMED_ARG", "named arguments"},
      {"CALLABLE_CONVERT", "first-class callables"},
      {"CLONE", "objects (clone)"},
  };
  auto it = names.find(kind);
  if (it != names.end()) return it->second;
  return "the construct " + kind;
}

[[noreturn]] void refuse_node(const Node &n) { refuse(kind_text(n.kind), n.line); }

// A function: its name as written, the PARAM_LIST, the STMT_LIST and the return type (null: none).
struct FnDecl {
  std::string name, lname;
  const Node *params = nullptr;
  const Node *stmts = nullptr;
  Value ret_type;
  int line = 0;
};

// What the whole module shares: the user functions (by lowercased name) and the string data items.
class Module {
 public:
  bool strict_types = false;
  std::vector<FnDecl> decls;
  std::map<std::string, const FnDecl *> fns;

  void index() {
    for (const FnDecl &f : decls) {
      if (builtins().count(f.lname)) refuse("redeclaring the builtin " + f.name + "()", f.line);
      if (!fns.emplace(f.lname, &f).second) refuse("redeclaring " + f.name + "()", f.line);
    }
  }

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

TypeDecl parse_type(const Value &tv, int line, bool is_return) {
  TypeDecl d;
  if (tv.is_null()) return d;
  const Node *t = N(tv);
  if (!t) refuse("this type", line);
  if (t->is("NULLABLE_TYPE")) {
    d.nullable = true;
    t = t->node("type");
    if (!t) refuse("this type", line);
  }
  if (t->is("TYPE_UNION")) refuse("union types", t->line);
  if (t->is("TYPE_INTERSECTION")) refuse("intersection types", t->line);
  if (t->is("NAME")) refuse("the type " + t->str("name"), t->line);
  if (!t->is("TYPE")) refuse("this type", t->line);
  const std::string f = t->flag_text();
  if (f == "TYPE_LONG") d.type = PHPTYPE_INT;
  else if (f == "TYPE_DOUBLE") d.type = PHPTYPE_FLOAT;
  else if (f == "TYPE_STRING") d.type = PHPTYPE_STRING;
  else if (f == "TYPE_BOOL") d.type = PHPTYPE_BOOL;
  else if (f == "TYPE_ARRAY") d.type = PHPTYPE_ARRAY;
  else if (f == "TYPE_MIXED") d.type = PHPTYPE_MIXED;
  else if (f == "TYPE_VOID" && is_return) d.type = PHPTYPE_VOID;
  else if (f == "TYPE_NULL") d.type = PHPTYPE_MIXED;  // only null: checked as nothing
  else refuse("the type " + lower_ascii(f.substr(5)), t->line);
  return d;
}

// The binary operators of BINARY_OP and ASSIGN_OP (the short-circuit ones and ?? are lowered apart).
int binop_of(const Node &n) {
  static const std::map<std::string, int> ops = {
      {"BINARY_ADD", PHPOP_ADD},
      {"BINARY_SUB", PHPOP_SUB},
      {"BINARY_MUL", PHPOP_MUL},
      {"BINARY_DIV", PHPOP_DIV},
      {"BINARY_MOD", PHPOP_MOD},
      {"BINARY_POW", PHPOP_POW},
      {"BINARY_CONCAT", PHPOP_CONCAT},
      {"BINARY_BITWISE_AND", PHPOP_BAND},
      {"BINARY_BITWISE_OR", PHPOP_BOR},
      {"BINARY_BITWISE_XOR", PHPOP_BXOR},
      {"BINARY_SHIFT_LEFT", PHPOP_SL},
      {"BINARY_SHIFT_RIGHT", PHPOP_SR},
      {"BINARY_IS_EQUAL", PHPOP_EQ},
      {"BINARY_IS_NOT_EQUAL", PHPOP_NE},
      {"BINARY_IS_IDENTICAL", PHPOP_IDENTICAL},
      {"BINARY_IS_NOT_IDENTICAL", PHPOP_NOT_IDENTICAL},
      {"BINARY_IS_SMALLER", PHPOP_LT},
      {"BINARY_IS_SMALLER_OR_EQUAL", PHPOP_LE},
      {"BINARY_IS_GREATER", PHPOP_GT},
      {"BINARY_IS_GREATER_OR_EQUAL", PHPOP_GE},
      {"BINARY_SPACESHIP", PHPOP_SPACESHIP},
  };
  auto it = ops.find(n.flag_text());
  if (it == ops.end()) refuse("the operator " + n.flag_text(), n.line);
  return it->second;
}

// The variables PHP fills itself: refused (the runtime has no request, no $argv, no objects).
bool is_superglobal(const std::string &name) {
  static const std::set<std::string> super = {"GLOBALS", "_GET",     "_POST",    "_SERVER", "_ENV", "_COOKIE",
                                              "_FILES",  "_REQUEST", "_SESSION", "this",    "argv", "argc"};
  return super.count(name) != 0;
}

class Fn {
 public:
  Fn(Module &mod, const FnDecl *f) : mod_(mod), f_(f) {}

  std::string lower(const std::vector<const Value *> &body) {
    // The variables: the parameters first, then every $name of the body, in order.
    if (f_)
      for (const Value *p : f_->params->list()) cv(N(*p)->str("name"));
    for (const Value *s : body) scan(*s);
    scanning_ = false;
    ntmp_cur_ = ntmp_max_ = 0;

    if (f_) prologue();
    for (const Value *s : body) stmt(*s);
    // Falling off the end returns null (a void function, or the top-level code).
    if (f_ && ret_.type != 0 && ret_.type != PHPTYPE_VOID && !ret_.nullable) {
      // PHP raises "none returned" here; the coercion of null raises the TypeError.
      call("phprt_coerce", {"%0", c_int(ret_.type), c_int(0), c_int(mod_.strict_types), fname_ptr(), c_int(0),
                            "(null (ptr (const char)))"});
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
    out << "  (eval (call void &\"phprt_frame_init\" $\"frame\" " << c_int(n) << "))\n";
    out << body_.str() << ")\n";
    return out.str();
  }

 private:
  Module &mod_;
  const FnDecl *f_;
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

  // ---------------------------------------------------------------- emission helpers

  void line(const std::string &s) { body_ << "  " << s << "\n"; }
  std::string reg() { return "%" + std::to_string(next_reg_++); }
  std::string label() { return "L" + std::to_string(labels_++); }
  void put_label(const std::string &l) { line("(label \"" + l + "\")"); }
  void jump(const std::string &l) { line("(goto \"" + l + "\")"); }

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

  // The frame value of the variable node V (a VAR).
  int var(const Node &v) {
    if (v.get("name").k != Value::Str) refuse("variable variables", v.line);
    const std::string &name = v.str("name");
    if (is_superglobal(name)) refuse("the variable $" + name, v.line);
    return cv_.at(name);
  }

  // ---------------------------------------------------------------- the variable scan

  void scan(const Value &v) {
    const Node *n = N(v);
    if (!n) return;
    // A nested function or class has variables of its own (and is refused when lowered).
    if (n->is("FUNC_DECL") || n->is("CLOSURE") || n->is("ARROW_FUNC") || n->is("CLASS")) return;
    if (n->is("VAR")) {
      const Value &name = n->get("name");
      if (name.k == Value::Str && !is_superglobal(name.s)) cv(name.s);
    }
    for (const auto &kv : n->kids) scan(kv.second);
  }

  // ---------------------------------------------------------------- functions

  void prologue() {
    const FnDecl &f = *f_;
    ret_ = parse_type(f.ret_type, f.line, true);
    std::vector<const Value *> params = f.params->list();
    int required = 0;
    for (std::size_t i = 0; i < params.size(); ++i)
      if (N(*params[i])->get("default").is_null()) required = static_cast<int>(i) + 1;
    call("phprt_check_args", {fname_ptr(), "%2", c_int(required), c_int(static_cast<long long>(params.size()))});
    for (std::size_t i = 0; i < params.size(); ++i) {
      const Node &p = *N(*params[i]);
      if (p.flag("PARAM_REF")) refuse("by-reference parameters", p.line);
      if (p.flag("PARAM_VARIADIC")) refuse("variadic parameters", p.line);
      for (const std::string &fl : p.flags)
        if (fl.rfind("PARAM_MODIFIER_", 0) == 0) refuse("promoted constructor parameters", p.line);
      TypeDecl td = parse_type(p.get("type"), p.line, false);
      int slot = cv_.at(p.str("name"));
      std::string arg = reg();
      line("(let " + arg + " " + kPV + " (offset %1 " + std::to_string(i * 16) + "))");
      if (static_cast<int>(i) < required) {
        call("phprt_assign", {P(slot), arg});
      } else {
        std::string has = reg(), lskip = label(), lend = label();
        line("(let " + has + " bool (lt.s int " + c_int(static_cast<long long>(i)) + " %2))");
        line("(if " + has + " (then (goto \"" + lskip + "\")))");
        int save = ntmp_cur_;
        int v = expr(p.get("default"));
        call("phprt_assign", {P(slot), P(v)});
        ntmp_cur_ = save;
        jump(lend);
        put_label(lskip);
        call("phprt_assign", {P(slot), arg});
        put_label(lend);
      }
      if (td.type != 0)
        call("phprt_coerce", {P(slot), c_int(td.type), c_int(td.nullable), c_int(mod_.strict_types), fname_ptr(),
                              c_int(static_cast<long long>(i + 1)), cstr_ptr(p.str("name"))});
    }
  }

  // ---------------------------------------------------------------- statements

  // A statement list (STMT_LIST), a single statement, or nothing.
  void stmts(const Value &v) {
    const Node *n = N(v);
    if (!n) return;
    if (n->is("STMT_LIST")) {
      for (const Value *s : n->list()) stmt(*s);
    } else {
      stmt(v);
    }
  }

  // The expressions of an EXPR_LIST (or none).
  static std::vector<const Value *> exprs_of(const Value &v) {
    const Node *n = N(v);
    if (!n) return {};
    return n->list();
  }

  void stmt(const Value &sv) {
    const Node *sp = N(sv);
    if (!sp) return;  // a literal as a statement (`1;`) does nothing
    const Node &s = *sp;
    int save = ntmp_cur_;
    if (s.is("STMT_LIST")) {
      stmts(sv);
    } else if (s.is("ECHO")) {
      int v = expr(s.get("expr"));
      call("phprt_echo", {P(v)});
    } else if (s.is("IF")) {
      std::string lend = label();
      for (const Value *ev : s.list()) {
        const Node &el = *N(*ev);
        const Value &cond = el.get("cond");
        if (cond.is_null()) {  // else
          stmts(el.get("stmts"));
          break;
        }
        std::string lnext = label();
        cond_false(cond, lnext);
        ntmp_cur_ = save;
        stmts(el.get("stmts"));
        jump(lend);
        put_label(lnext);
      }
      put_label(lend);
    } else if (s.is("WHILE")) {
      std::string ltop = label(), lend = label();
      put_label(ltop);
      cond_false(s.get("cond"), lend);
      ntmp_cur_ = save;
      loops_.push_back({lend, ltop});
      stmts(s.get("stmts"));
      loops_.pop_back();
      jump(ltop);
      put_label(lend);
    } else if (s.is("DO_WHILE")) {
      std::string ltop = label(), lcont = label(), lend = label();
      put_label(ltop);
      loops_.push_back({lend, lcont});
      stmts(s.get("stmts"));
      loops_.pop_back();
      put_label(lcont);
      int v = expr(s.get("cond"));
      branch(call_int("phprt_truthy", {P(v)}), false, ltop);
      put_label(lend);
    } else if (s.is("FOR")) {
      std::string ltop = label(), lcont = label(), lend = label();
      for (const Value *e : exprs_of(s.get("init"))) {
        expr(*e, true);
        ntmp_cur_ = save;
      }
      put_label(ltop);
      // Every condition is evaluated; the last one decides.
      std::vector<const Value *> conds = exprs_of(s.get("cond"));
      for (std::size_t i = 0; i < conds.size(); ++i) {
        if (i + 1 == conds.size()) cond_false(*conds[i], lend);
        else expr(*conds[i], true);
        ntmp_cur_ = save;
      }
      loops_.push_back({lend, lcont});
      stmts(s.get("stmts"));
      loops_.pop_back();
      put_label(lcont);
      for (const Value *e : exprs_of(s.get("loop"))) {
        expr(*e, true);
        ntmp_cur_ = save;
      }
      jump(ltop);
      put_label(lend);
    } else if (s.is("FOREACH")) {
      const Value &val = s.get("value");
      const Value &key = s.get("key");
      if (is_kind(val, "REF")) refuse("foreach by reference", s.line);
      if (!is_kind(val, "VAR") && !is_kind(val, "ARRAY"))
        refuse("a foreach value target other than a variable or a list", s.line);
      if (!key.is_null() && !is_kind(key, "VAR")) refuse("a foreach key target other than a variable", s.line);
      int subj = expr(s.get("expr"));
      int iter = tmp(), pos = tmp();
      call("phprt_fe_reset", {P(iter), P(pos), P(subj)});
      int body_save = ntmp_cur_;
      std::string ltop = label(), lend = label();
      put_label(ltop);
      std::string kp = key.is_null() ? kNullPV : P(var(*N(key)));
      if (is_kind(val, "VAR")) {
        branch(call_int("phprt_fe_fetch", {P(iter), P(pos), kp, P(var(*N(val)))}), true, lend);
      } else {
        int t = tmp();
        branch(call_int("phprt_fe_fetch", {P(iter), P(pos), kp, P(t)}), true, lend);
        destructure(*N(val), t);
        ntmp_cur_ = body_save;
      }
      loops_.push_back({lend, ltop});
      stmts(s.get("stmts"));
      loops_.pop_back();
      jump(ltop);
      put_label(lend);
    } else if (s.is("SWITCH")) {
      int subj = expr(s.get("cond"));
      int t = tmp();
      call("phprt_assign", {P(t), P(subj)});
      int case_save = ntmp_cur_;
      std::vector<const Value *> cases = N(s.get("stmts"))->list();
      std::vector<std::string> labels;
      std::string ldefault, lend = label();
      for (const Value *cv : cases) {
        const Node &c = *N(*cv);
        labels.push_back(label());
        if (c.get("cond").is_null()) {
          ldefault = labels.back();
          continue;
        }
        int v = expr(c.get("cond"));
        int r = tmp();
        call("phprt_binop", {c_int(PHPOP_EQ), P(r), P(t), P(v)});
        branch(call_int("phprt_truthy", {P(r)}), false, labels.back());
        ntmp_cur_ = case_save;
      }
      jump(ldefault.empty() ? lend : ldefault);
      // `continue` inside a switch acts as `break` (PHP's rule), so both leave the switch.
      loops_.push_back({lend, lend});
      for (std::size_t i = 0; i < cases.size(); ++i) {
        put_label(labels[i]);
        stmts(N(*cases[i])->get("stmts"));
      }
      loops_.pop_back();
      put_label(lend);
    } else if (s.is("BREAK") || s.is("CONTINUE")) {
      bool brk = s.is("BREAK");
      const char *word = brk ? "break" : "continue";
      const Value &dv = s.get("depth");
      long long depth = 1;
      if (dv.k == Value::Int) depth = dv.i;
      else if (!dv.is_null()) refuse(std::string("'") + word + "' with a non-constant operand", s.line);
      if (depth < 1) refuse(std::string("'") + word + "' operator accepts only positive integers", s.line);
      if (depth > static_cast<long long>(loops_.size())) {
        if (loops_.empty()) refuse(std::string("'") + word + "' not in a loop or switch", s.line);
        refuse(std::string("cannot '") + word + "' " + std::to_string(depth) + " levels", s.line);
      }
      const Loop &l = loops_[loops_.size() - static_cast<std::size_t>(depth)];
      jump(brk ? l.brk : l.cont);
    } else if (s.is("RETURN")) {
      const Value &e = s.get("expr");
      if (e.is_null()) {
        call("phprt_set_null", {"%0"});
      } else {
        int v = expr(e);
        call("phprt_assign", {"%0", P(v)});
      }
      if (f_ && ret_.type != 0)
        call("phprt_coerce", {"%0", c_int(ret_.type), c_int(ret_.nullable), c_int(mod_.strict_types), fname_ptr(),
                              c_int(0), "(null (ptr (const char)))"});
      if (!f_) call("phprt_set_null", {"%0"});  // `return` at the top level ends the script
      line("(return)");
    } else if (s.is("UNSET")) {
      const Value &tv = s.get("var");
      const Node *t = N(tv);
      if (t && t->is("VAR")) {
        call("phprt_unset_var", {P(var(*t))});
      } else if (t && t->is("DIM") && !t->get("dim").is_null()) {
        int k = expr(t->get("dim"));
        std::string c = lval_ptr(t->get("expr"));
        call("phprt_unset_dim", {c, P(k)});
      } else {
        refuse("unset() of this expression", s.line);
      }
    } else if (s.is("FUNC_DECL")) {
      refuse("a function declared inside a block or function", s.line);
    } else if (s.is("DECLARE")) {
      refuse("declare other than strict_types at the top of the file", s.line);
    } else if (is_statement_only(s)) {
      refuse_node(s);
    } else {
      expr(sv, true);  // an expression statement
    }
    ntmp_cur_ = save;
  }

  static bool is_statement_only(const Node &s) {
    static const std::set<std::string> kinds = {"CLASS",  "TRY",   "GLOBAL",    "STATIC",         "NAMESPACE",
                                                "USE",    "GROUP_USE", "GOTO",  "LABEL", "CONST_DECL",
                                                "HALT_COMPILER", "THROW"};
    return kinds.count(s.kind) != 0;
  }

  // goto L when E is falsy.
  void cond_false(const Value &e, const std::string &l) {
    int v = expr(e);
    branch(call_int("phprt_truthy", {P(v)}), true, l);
  }

  // ---------------------------------------------------------------- lvalues

  [[noreturn]] void refuse_target(const Value &v) {
    const Node *n = N(v);
    int ln = n ? n->line : 0;
    if (n && n->is("CALL")) refuse("writing to the result of a call", ln);
    if (n && (n->is("PROP") || n->is("STATIC_PROP") || n->is("NULLSAFE_PROP"))) refuse_node(*n);
    refuse("an assignment to this expression", ln);
  }

  // The address of the variable or element V, for a write (phprt_dim_w: a missing element is created, a shared array
  // is copied). The offsets are evaluated here, base first.
  std::string lval_ptr(const Value &v) {
    const Node *n = N(v);
    if (n && n->is("VAR")) return P(var(*n));
    if (n && n->is("DIM")) {
      std::string base = lval_ptr(n->get("expr"));
      const Value &dim = n->get("dim");
      if (dim.is_null()) return call_ptr("phprt_dim_w", {base, kNullPV});
      int k = expr(dim);
      return call_ptr("phprt_dim_w", {base, P(k)});
    }
    refuse_target(v);
  }

  // An assignment target with its offsets evaluated into values, in source order; ptr() fetches it for writing.
  struct Target {
    const Node *base = nullptr;  // the variable
    std::vector<int> offsets;    // the offset values, -1 for [] (append)
  };

  Target target(const Value &v) {
    const Node *n = N(v);
    if (n && n->is("VAR")) {
      var(*n);  // refuses a superglobal
      Target t;
      t.base = n;
      return t;
    }
    if (n && n->is("DIM")) {
      Target t = target(n->get("expr"));
      const Value &dim = n->get("dim");
      if (!dim.is_null()) {
        int k = expr(dim);
        // A variable used as an offset is read now (its later changes do not move the target).
        if (is_kind(dim, "VAR")) {
          int c = tmp();
          call("phprt_assign", {P(c), P(k)});
          k = c;
        }
        t.offsets.push_back(k);
      } else {
        t.offsets.push_back(-1);
      }
      return t;
    }
    refuse_target(v);
  }

  std::string ptr(const Target &t) {
    std::string p = P(var(*t.base));
    for (int off : t.offsets) p = call_ptr("phprt_dim_w", {p, off < 0 ? kNullPV : P(off)});
    return p;
  }

  // [$a, 'k' => $b, ...] = the value at slot V (LIST is an ARRAY node used as a target).
  void destructure(const Node &list, int v) {
    long long next = 0;
    for (const Value *iv : list.list()) {
      const Node *item = N(*iv);
      if (!item) {  // [, $b] skips an element
        ++next;
        continue;
      }
      if (!item->is("ARRAY_ELEM")) refuse_node(*item);
      if (item->flag("ARRAY_ELEM_REF")) refuse("references in a list", item->line);
      int key = tmp();
      const Value &kv = item->get("key");
      if (!kv.is_null()) {
        int k = expr(kv);
        call("phprt_assign", {P(key), P(k)});
      } else {
        call("phprt_set_long", {P(key), c_long(next++)});
      }
      int elem = tmp();
      call("phprt_dim_r", {P(elem), P(v), P(key), c_int(0)});
      const Value &target_v = item->get("value");
      if (is_kind(target_v, "ARRAY")) {
        destructure(*N(target_v), elem);
      } else {
        Target t = target(target_v);
        call("phprt_assign", {ptr(t), P(elem)});
      }
    }
  }

  // ---------------------------------------------------------------- expressions

  int dbl(double d) {
    int t = tmp();
    long long bits;
    std::memcpy(&bits, &d, sizeof bits);
    call("phprt_set_double_bits", {P(t), c_long(bits)});
    return t;
  }
  int lng(long long v) {
    int t = tmp();
    call("phprt_set_long", {P(t), c_long(v)});
    return t;
  }
  int str(const std::string &s) {
    int t = tmp();
    call("phprt_str", {P(t), cstr_ptr(s), c_long(static_cast<long long>(s.size()))});
    return t;
  }

  int constant(const Node &e) {
    const Node *nm = e.node("name");
    if (!nm) refuse("this constant", e.line);
    const std::string &n = nm->str("name");
    std::string ln = lower_ascii(n);
    int t;
    if (ln == "true" || ln == "false") {
      t = tmp();
      call("phprt_set_bool", {P(t), c_int(ln == "true")});
    } else if (ln == "null") {
      t = tmp();
      call("phprt_set_null", {P(t)});
    } else if (n == "PHP_EOL") t = str("\n");
    else if (n == "PHP_INT_MAX") {
      t = tmp();
      call("phprt_set_long", {P(t), "(const long 9223372036854775807)"});
    } else if (n == "PHP_INT_MIN") {
      t = tmp();
      call("phprt_set_long", {P(t), "(const long -9223372036854775808)"});
    } else if (n == "PHP_INT_SIZE") t = lng(8);
    else if (n == "PHP_FLOAT_EPSILON") t = dbl(2.220446049250313e-16);
    else if (n == "PHP_FLOAT_MAX") t = dbl(1.7976931348623157e308);
    else if (n == "PHP_FLOAT_MIN") t = dbl(2.2250738585072014e-308);
    else if (n == "M_PI") t = dbl(3.14159265358979323846);
    else if (n == "M_E") t = dbl(2.7182818284590452354);
    else if (n == "INF") t = dbl(__builtin_inf());
    else if (n == "NAN") t = dbl(__builtin_nan(""));
    else if (n == "STR_PAD_LEFT") t = lng(0);
    else if (n == "STR_PAD_RIGHT") t = lng(1);
    else if (n == "STR_PAD_BOTH") t = lng(2);
    else refuse("the constant " + n, e.line);
    return t;
  }

  // The value of V: the index of a frame value that holds it. A variable is its own value (not copied). VOID: the value
  // is not used (an expression statement), so a post-increment needs no copy of the old value.
  int expr(const Value &v, bool void_ctx = false) {
    switch (v.k) {
      case Value::Int: return lng(v.i);
      case Value::Float: return dbl(v.d);
      case Value::Str: return str(v.s);
      case Value::Null: {
        int t = tmp();
        call("phprt_set_null", {P(t)});
        return t;
      }
      case Value::Node_: break;
    }
    const Node &e = *v.n;
    const std::string &k = e.kind;
    if (k == "VAR") return var(e);
    if (k == "CONST") return constant(e);
    if (k == "MAGIC_CONST") {
      const std::string f = e.flag_text();
      if (f == "MAGIC_LINE") return lng(e.line);
      if (f == "MAGIC_FUNCTION") return str(f_ ? f_->name : "");
      refuse("the magic constant " + f.substr(6), e.line);
    }
    if (k == "ARRAY") return array(e);
    if (k == "ENCAPS_LIST") {
      // "a $b c": each part converted to a string and concatenated (Zend's rope)
      int t = str("");
      for (const Value *part : e.list()) {
        int save = ntmp_cur_;
        int p = expr(*part);
        call("phprt_binop", {c_int(PHPOP_CONCAT), P(t), P(t), P(p)});
        ntmp_cur_ = save;
      }
      return t;
    }
    if (k == "DIM") {
      const Value &dim = e.get("dim");
      if (dim.is_null()) refuse("[] used for reading", e.line);
      int b = expr(e.get("expr"));
      int kk = expr(dim);
      int t = tmp();
      call("phprt_dim_r", {P(t), P(b), P(kk), c_int(0)});
      return t;
    }
    if (k == "ASSIGN") {
      const Value &lhs = e.get("var");
      const Value &rhs = e.get("expr");
      if (is_kind(lhs, "ARRAY")) {
        int val = expr(rhs);
        int t = tmp();
        call("phprt_assign", {P(t), P(val)});
        destructure(*N(lhs), t);
        return t;
      }
      if (is_kind(lhs, "VAR")) {
        int val = expr(rhs);
        int c = var(*N(lhs));
        if (val != c) call("phprt_assign", {P(c), P(val)});
        return c;
      }
      Target t = target(lhs);
      int val = expr(rhs);
      if (is_kind(rhs, "VAR")) {
        // the value is read before the element is fetched (a write may copy the array the variable shares)
        int c = tmp();
        call("phprt_assign", {P(c), P(val)});
        val = c;
      }
      call("phprt_assign", {ptr(t), P(val)});
      return val;
    }
    if (k == "ASSIGN_OP") {
      const Value &lhs = e.get("var");
      if (e.flag_text() == "BINARY_COALESCE") return coalesce_assign(e);
      int op = binop_of(e);
      if (is_kind(lhs, "VAR")) {
        int val = expr(e.get("expr"));
        int c = var(*N(lhs));
        call("phprt_binop", {c_int(op), P(c), P(c), P(val)});
        return c;
      }
      Target t = target(lhs);
      int val = expr(e.get("expr"));
      int rv = tmp();
      call("phprt_assign", {P(rv), P(val)});
      std::string p = ptr(t);
      call("phprt_binop", {c_int(op), p, p, P(rv)});
      int r = tmp();
      call("phprt_assign", {P(r), p});
      return r;
    }
    if (k == "BINARY_OP") {
      const std::string f = e.flag_text();
      if (f == "BINARY_BOOL_AND" || f == "BINARY_BOOL_OR") return short_circuit(e, f == "BINARY_BOOL_AND");
      if (f == "BINARY_BOOL_XOR") {
        int a = expr(e.get("left"));
        int ta = tmp();
        call("phprt_set_bool", {P(ta), call_int("phprt_truthy", {P(a)})});
        int b = expr(e.get("right"));
        int tb = tmp();
        call("phprt_set_bool", {P(tb), call_int("phprt_truthy", {P(b)})});
        int t = tmp();
        call("phprt_binop", {c_int(PHPOP_NOT_IDENTICAL), P(t), P(ta), P(tb)});
        return t;
      }
      if (f == "BINARY_COALESCE") {
        int t = tmp();
        std::string lend = label();
        int a = quiet(e.get("left"));
        call("phprt_assign", {P(t), P(a)});
        branch(call_int("phprt_isset", {P(t)}), false, lend);
        int b = expr(e.get("right"));
        call("phprt_assign", {P(t), P(b)});
        put_label(lend);
        return t;
      }
      int op = binop_of(e);
      int a = expr(e.get("left"));
      // A temporary left operand stays; a variable is read when the operator runs (Zend's CV operands).
      int b = expr(e.get("right"));
      int t = tmp();
      call("phprt_binop", {c_int(op), P(t), P(a), P(b)});
      return t;
    }
    if (k == "UNARY_OP") {
      const std::string f = e.flag_text();
      int op;
      if (f == "UNARY_MINUS") op = PHPOP_NEG;
      else if (f == "UNARY_PLUS") op = PHPOP_PLUS;
      else if (f == "UNARY_BITWISE_NOT") op = PHPOP_BNOT;
      else if (f == "UNARY_BOOL_NOT") op = PHPOP_NOT;
      else if (f == "UNARY_SILENCE") refuse("the @ operator", e.line);
      else refuse("the operator " + f, e.line);
      int a = expr(e.get("expr"));
      int t = tmp();
      call("phprt_unop", {c_int(op), P(t), P(a)});
      return t;
    }
    if (k == "CAST") {
      const std::string f = e.flag_text();
      int op;
      if (f == "TYPE_LONG") op = PHPOP_CAST_INT;
      else if (f == "TYPE_DOUBLE") op = PHPOP_CAST_DOUBLE;
      else if (f == "TYPE_STRING") op = PHPOP_CAST_STRING;
      else if (f == "TYPE_BOOL") op = PHPOP_CAST_BOOL;
      else if (f == "TYPE_ARRAY") op = PHPOP_CAST_ARRAY;
      else refuse("the (" + lower_ascii(f.substr(5)) + ") cast", e.line);
      int a = expr(e.get("expr"));
      int t = tmp();
      call("phprt_unop", {c_int(op), P(t), P(a)});
      return t;
    }
    if (k == "PRE_INC" || k == "PRE_DEC" || k == "POST_INC" || k == "POST_DEC") {
      int op = k == "PRE_INC" ? PHPOP_PRE_INC : k == "PRE_DEC" ? PHPOP_PRE_DEC : k == "POST_INC" ? PHPOP_POST_INC
                                                                                                  : PHPOP_POST_DEC;
      const Value &tv = e.get("var");
      if (!is_kind(tv, "VAR") && !is_kind(tv, "DIM")) refuse("++/-- of this expression", e.line);
      Target tg = target(tv);
      std::string p = ptr(tg);
      if (void_ctx) {
        call("phprt_incdec", {c_int(op), p, kNullPV});
        return ncv_;  // unused
      }
      int t = tmp();
      call("phprt_incdec", {c_int(op), p, P(t)});
      return t;
    }
    if (k == "CONDITIONAL") {
      int t = tmp();
      std::string lelse = label(), lend = label();
      int c = expr(e.get("cond"));
      const Value &tv = e.get("true");
      if (tv.is_null()) {  // a ?: b
        call("phprt_assign", {P(t), P(c)});
        branch(call_int("phprt_truthy", {P(t)}), false, lend);
      } else {
        branch(call_int("phprt_truthy", {P(c)}), true, lelse);
        int a = expr(tv);
        call("phprt_assign", {P(t), P(a)});
        jump(lend);
      }
      put_label(lelse);
      int b = expr(e.get("false"));
      call("phprt_assign", {P(t), P(b)});
      put_label(lend);
      return t;
    }
    if (k == "ISSET") {
      // isset($a, $b) is isset($a) && isset($b) in the tree
      int t = tmp();
      const Value &tv = e.get("var");
      const Node *n = N(tv);
      std::string r;
      if (n && n->is("VAR")) {
        r = call_int("phprt_isset", {P(var(*n))});
      } else if (n && n->is("DIM") && !n->get("dim").is_null()) {
        int b = quiet(n->get("expr"));
        int off = expr(n->get("dim"));
        r = call_int("phprt_isset_dim", {P(b), P(off)});
      } else {
        refuse("isset() of an expression", e.line);
      }
      call("phprt_set_bool", {P(t), r});
      return t;
    }
    if (k == "EMPTY") {
      int val = quiet(e.get("expr"));
      int t = tmp();
      call("phprt_unop", {c_int(PHPOP_NOT), P(t), P(val)});
      return t;
    }
    if (k == "PRINT") {
      int val = expr(e.get("expr"));
      call("phprt_echo", {P(val)});
      return lng(1);
    }
    if (k == "EXIT") {
      const Value &x = e.get("expr");
      if (x.is_null()) {
        call("phprt_exit", {kNullPV});
      } else {
        int val = expr(x);
        call("phprt_exit", {P(val)});
      }
      int t = tmp();
      call("phprt_set_null", {P(t)});
      return t;
    }
    if (k == "CALL") return call_expr(e);
    refuse_node(e);
  }

  int short_circuit(const Node &e, bool is_and) {
    int t = tmp();
    std::string lend = label();
    int a = expr(e.get("left"));
    std::string ra = call_int("phprt_truthy", {P(a)});
    call("phprt_set_bool", {P(t), ra});
    branch(ra, is_and, lend);
    int b = expr(e.get("right"));
    call("phprt_set_bool", {P(t), call_int("phprt_truthy", {P(b)})});
    put_label(lend);
    return t;
  }

  int array(const Node &e) {
    int t = tmp();
    call("phprt_new_array", {P(t)});
    for (const Value *iv : e.list()) {
      const Node *item = N(*iv);
      if (!item) refuse("an empty element in an array literal", e.line);
      if (!item->is("ARRAY_ELEM")) refuse_node(*item);
      if (item->flag("ARRAY_ELEM_REF")) refuse("references in an array", item->line);
      int save = ntmp_cur_;
      std::string key = kNullPV;
      const Value &kv = item->get("key");
      if (!kv.is_null()) {
        int kk = expr(kv);
        int kc = tmp();
        call("phprt_assign", {P(kc), P(kk)});
        key = P(kc);
      }
      int val = expr(item->get("value"));
      call("phprt_array_add", {P(t), key, P(val)});
      ntmp_cur_ = save;
    }
    return t;
  }

  // The value of V for ?? and isset: no warning for an undefined variable, a missing key or a non-array.
  int quiet(const Value &v) {
    const Node *n = N(v);
    if (n && n->is("VAR")) return var(*n);
    if (n && n->is("DIM") && !n->get("dim").is_null()) {
      int b = quiet(n->get("expr"));
      int kk = expr(n->get("dim"));
      int t = tmp();
      call("phprt_dim_r", {P(t), P(b), P(kk), c_int(1)});
      return t;
    }
    return expr(v);
  }

  int coalesce_assign(const Node &e) {
    const Value &lhs = e.get("var");
    if (!is_kind(lhs, "VAR") && !is_kind(lhs, "DIM")) refuse("?\?= of this expression", e.line);
    int t = tmp();
    std::string lend = label();
    int cur = quiet(lhs);
    call("phprt_assign", {P(t), P(cur)});
    branch(call_int("phprt_isset", {P(t)}), false, lend);
    Target tg = target(lhs);
    int val = expr(e.get("expr"));
    call("phprt_assign", {P(t), P(val)});
    call("phprt_assign", {ptr(tg), P(t)});
    put_label(lend);
    return t;
  }

  int call_expr(const Node &e) {
    const Node *callee = e.node("expr");
    if (!callee || !callee->is("NAME")) refuse("calling a value (closures, callable strings)", e.line);
    const Node *argl = e.node("args");
    if (!argl || argl->is("CALLABLE_CONVERT")) refuse("first-class callables", e.line);
    std::string name = lower_ascii(callee->str("name"));
    std::vector<const Value *> args = argl->list();
    for (const Value *a : args)
      if (is_kind(*a, "UNPACK") || is_kind(*a, "NAMED_ARG")) refuse_node(*N(*a));
    int n = static_cast<int>(args.size());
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
        int v = expr(*args[i]);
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
      int v = expr(*args[i]);
      call("phprt_assign", {P(base + i), P(v)});
      ntmp_cur_ = save;
    }
    if (b.byref) {
      const Value &a0 = *args[0];
      if (!is_kind(a0, "VAR") && !is_kind(a0, "DIM")) refuse(name + "() of a value that is not a variable", e.line);
      int save = ntmp_cur_;
      Target t = target(a0);
      call("phprt_make_ref", {P(base), ptr(t)});
      ntmp_cur_ = save;
    }
    call("phprt_builtin", {c_int(b.id), P(ret), P(base), c_int(n)});
    return ret;
  }
};

// `declare(strict_types=1);`: true for strict_types=1, false for 0; anything else is refused.
bool strict_types_of(const Node &d) {
  const Node *decls = d.node("declares");
  if (!decls || !d.get("stmts").is_null()) refuse("declare other than strict_types", d.line);
  bool on = false;
  for (const Value *ev : decls->list()) {
    const Node *el = N(*ev);
    if (!el || lower_ascii(el->str("name")) != "strict_types") refuse("declare other than strict_types", d.line);
    const Value &v = el->get("value");
    if (v.k != Value::Int || (v.i != 0 && v.i != 1)) refuse("strict_types other than 0 or 1", d.line);
    on = v.i == 1;
  }
  return on;
}

}  // namespace

std::string lower_module(const Node &file, const std::string &source_name) {
  if (!file.is("STMT_LIST")) throw std::runtime_error("the tree is not a file (STMT_LIST)");
  Module mod;
  // The top level: the functions (declared before the code runs, as PHP hoists them), strict_types (only as the first
  // statement, PHP's rule) and the code.
  std::vector<const Value *> main_body;
  bool first = true;
  for (const Value *sv : file.list()) {
    const Node *s = N(*sv);
    if (s && s->is("FUNC_DECL")) {
      FnDecl f;
      f.name = s->str("name");
      f.lname = lower_ascii(f.name);
      f.params = s->node("params");
      f.stmts = s->node("stmts");
      f.ret_type = s->get("returnType");
      f.line = s->line;
      if (s->flag("FUNC_RETURNS_REF")) refuse("functions returning by reference", s->line);
      if (s->flag("FUNC_GENERATOR")) refuse("generators (yield)", s->line);
      if (!f.params || !f.stmts) refuse("this function declaration", s->line);
      mod.decls.push_back(f);
    } else if (s && s->is("DECLARE")) {
      if (!first) refuse("declare other than strict_types at the top of the file", s->line);
      mod.strict_types = strict_types_of(*s);
    } else {
      main_body.push_back(sv);
    }
    first = false;
  }
  mod.index();

  std::ostringstream fns;
  for (const FnDecl &f : mod.decls) {
    Fn g(mod, &f);
    fns << "\n" << g.lower(f.stmts->list());
  }
  {
    Fn g(mod, nullptr);
    fns << "\n" << g.lower(main_body);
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
