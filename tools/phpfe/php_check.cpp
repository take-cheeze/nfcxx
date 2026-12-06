// php_check: the static type check of --php-strict-types (docs/notes/php-pathb.md, "Strict types"). It reads every file of
// a program (their trees from php_ast_dump.php --check), infers the types of expressions and variables from the types
// the program declares (native types, and PHPDoc in the syntax of PHPStan and Psalm, which it trusts), and reports
// the places where a value can only be of a type PHP rejects there: an argument, a return value, a typed property, a
// variable with a @var, and calls with too few arguments. PHP's own rules decide what is accepted: the coercions of the
// file's strict_types mode for native types, none for PHPDoc types (whose types PHP does not check when it runs). A
// value whose type is not known (mixed) is never an error.
//
//   php_check [--vendor] prog.php [lib.php ...]
//   php_check [--vendor] --files LIST      the files named by LIST's lines (the entry first)
//
// The files under a vendor/ directory (Composer's packages) give their declarations to the check of the others, and are
// checked themselves only with --vendor: PHPStan's practice, which analyses a project's own paths.
//
// Exit status: 0 no type error; 4 type errors (each `FILE:LINE: type error: MESSAGE` on stderr); 1 no PHP parser; 2 usage.
// A file PHP does not parse is left out (its message on stderr).
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "php_tree.hpp"

#ifndef PHPFE_AST_DUMP
#define PHPFE_AST_DUMP "php_ast_dump.php"
#endif

namespace php {
namespace {

std::string lower(std::string s) {
  for (char &c : s)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return s;
}
const Node *N(const Value &v) { return v.is_node() ? v.n.get() : nullptr; }
bool is_kind(const Value &v, const char *k) { return v.is_node() && v.n->is(k); }

// ---- Types ----------------------------------------------------------------------------------------------------------

enum : unsigned {
  B_NULL = 1, B_FALSE = 2, B_TRUE = 4, B_INT = 8, B_FLOAT = 16, B_STRING = 32, B_ARRAY = 64, B_OBJECT = 128,
  B_RESOURCE = 256, B_ALL = 511, B_BOOL = B_FALSE | B_TRUE, B_SCALAR = B_BOOL | B_INT | B_FLOAT | B_STRING,
};

// A class of an object type: its name, and whether the object is of exactly that class (new C) rather than of it or a
// subclass.
struct Cls {
  std::string name;  // as declared, qualified; "static": the class of the call (a method's static or $this)
  bool exact = false;
};

// A set of values: the kinds (B_*), the classes of an object (none: any object) and the type of an array's elements
// (none: any).
struct Ty {
  unsigned bits = 0;
  std::vector<Cls> classes;
  std::shared_ptr<Ty> elem;

  static Ty of(unsigned b) {
    Ty t;
    t.bits = b;
    return t;
  }
  static Ty mixed() { return of(B_ALL); }
  static Ty object(const std::string &cls, bool exact = false) {
    Ty t = of(B_OBJECT);
    t.classes.push_back({cls, exact});
    return t;
  }
  static Ty array(const Ty &e) {
    Ty t = of(B_ARRAY);
    t.elem = std::make_shared<Ty>(e);
    return t;
  }
  bool is_mixed() const { return bits == B_ALL && classes.empty() && !elem; }
};

bool same(const Ty &a, const Ty &b);

bool same_elem(const std::shared_ptr<Ty> &a, const std::shared_ptr<Ty> &b) {
  if (!a || !b) return !a && !b;
  return same(*a, *b);
}
bool same(const Ty &a, const Ty &b) {
  if (a.bits != b.bits || a.classes.size() != b.classes.size() || !same_elem(a.elem, b.elem)) return false;
  for (std::size_t i = 0; i < a.classes.size(); ++i)
    if (lower(a.classes[i].name) != lower(b.classes[i].name) || a.classes[i].exact != b.classes[i].exact) return false;
  return true;
}

Ty unite(const Ty &a, const Ty &b) {
  if (!a.bits) return b;
  if (!b.bits) return a;
  Ty t = Ty::of(a.bits | b.bits);
  if ((a.bits & B_OBJECT) && (b.bits & B_OBJECT)) {
    if (!a.classes.empty() && !b.classes.empty()) {
      t.classes = a.classes;
      for (const Cls &c : b.classes) {
        bool found = false;
        for (Cls &x : t.classes)
          if (lower(x.name) == lower(c.name)) {
            x.exact = x.exact && c.exact;
            found = true;
          }
        if (!found) t.classes.push_back(c);
      }
      if (t.classes.size() > 8) t.classes.clear();
    }
  } else if (a.bits & B_OBJECT) {
    t.classes = a.classes;
  } else if (b.bits & B_OBJECT) {
    t.classes = b.classes;
  }
  if ((a.bits & B_ARRAY) && (b.bits & B_ARRAY)) {
    if (a.elem && b.elem) t.elem = std::make_shared<Ty>(unite(*a.elem, *b.elem));
  } else if (a.bits & B_ARRAY) {
    t.elem = a.elem;
  } else if (b.bits & B_ARRAY) {
    t.elem = b.elem;
  }
  return t;
}

// ---- Declarations ---------------------------------------------------------------------------------------------------

struct NsCtx {
  std::string ns;
  std::map<std::string, std::string> classes, functions, consts;
};

std::string resolve_class_name(const NsCtx *ns, const std::string &name, const Node *nn) {
  if (!name.empty() && name[0] == '\\') return name.substr(1);
  if (nn && nn->flag("NAME_FQ")) return name;
  if (nn && nn->flag("NAME_RELATIVE")) return ns && !ns->ns.empty() ? ns->ns + "\\" + name : name;
  std::string ln = lower(name);
  if (ln == "self" || ln == "static" || ln == "parent") return name;
  if (!ns) return name;
  std::size_t sl = name.find('\\');
  auto it = ns->classes.find(lower(name.substr(0, sl)));
  if (it != ns->classes.end()) return sl == std::string::npos ? it->second : it->second + name.substr(sl);
  return ns->ns.empty() ? name : ns->ns + "\\" + name;
}

struct ClassInfo;

struct Param {
  std::string name;
  Ty native;            // its native type (mixed when none)
  std::string native_text;
  bool has_native = false;
  Ty doc;               // its PHPDoc type
  std::string doc_text;
  bool has_doc = false;
  bool byref = false, variadic = false, optional = false;
};

struct Fn {
  std::string name;  // as PHP's messages name it: f, C::m, {closure}
  std::vector<Param> params;
  Ty ret = Ty::mixed();       // the type it returns, for its callers: the PHPDoc's, else the native one
  Ty native_ret = Ty::mixed();
  std::string native_ret_text, doc_ret_text;
  bool has_native_ret = false, has_doc_ret = false;
  bool builtin = false;
  bool is_static = false;
  bool generator = false;
  bool strict = false;           // its file's strict_types
  const ClassInfo *cls = nullptr;
  const Node *node = nullptr;
  int file = -1;
};

// A property: its type for who reads it (ty: the PHPDoc's, else the native one; has: one of them is declared), and the
// two types an assignment is checked against.
struct Prop {
  Ty ty = Ty::mixed();
  bool has = false, is_public = true;
  Ty native = Ty::mixed(), doc = Ty::mixed();
  std::string native_text, doc_text;
  bool has_native = false, has_doc = false;
};

struct ClassInfo {
  std::string name;
  std::string parent;
  std::vector<std::string> ifaces, traits;
  bool iface = false, final_ = false, enum_ = false, trait = false, user = false;
  std::map<std::string, Fn *> methods;  // lowercased
  std::map<std::string, Prop> props, static_props;
  std::map<std::string, Ty> consts;
  std::set<std::string> templates;  // @template names
  const NsCtx *ns = nullptr;
};

struct Doc {
  std::map<std::string, std::string> params;  // name -> type text
  std::string ret, var, var_name;
  std::set<std::string> templates;
};

struct File {
  std::string name;
  std::shared_ptr<Node> tree;
  bool strict = false;
  std::deque<NsCtx> nss;
  std::map<int, std::vector<std::string>> docs;  // doc comments by the line each ends on
  std::set<int> ignored;                          // lines whose errors @phpstan-ignore comments silence
};

// ---- The program ----------------------------------------------------------------------------------------------------

struct Error {
  int file, line;
  std::string msg;
};

class Checker {
 public:
  std::vector<File> files;
  std::vector<Error> errors;

  void load_builtins();
  void collect(int fi);
  // after collect: the types the declarations name, with what the program declares
  void finalize();
  Ty settle(const Ty &t, bool doc) const;
  void check(int fi);

 private:
  std::deque<Fn> fns_;
  std::deque<ClassInfo> classes_;
  std::map<std::string, Fn *> functions_;          // lowercased qualified name
  std::set<std::string> ambiguous_fns_, ambiguous_classes_;
  std::map<std::string, ClassInfo *> class_by_;    // lowercased
  std::map<std::string, Fn *> builtins_;
  std::set<std::string> byref_methods_;            // lowercased names of methods with a by-reference parameter
  std::set<std::string> method_names_;             // lowercased names of every method declared
  std::map<const Node *, const NsCtx *> ns_of_;    // declarations
  std::map<const Node *, Fn *> fn_of_;
  std::map<const Node *, ClassInfo *> class_of_;
  std::map<std::string, Ty> constants_;
  std::map<const Node *, const NsCtx *> ns_stmt_;  // NAMESPACE statements

  friend class Scope;

 public:
  // ---- type syntax (PHPDoc, reflection, native) ----
  struct TypeCtx {
    const NsCtx *ns = nullptr;
    const ClassInfo *cls = nullptr;
    const std::set<std::string> *tpl1 = nullptr, *tpl2 = nullptr;
  };
  bool parse_type(const std::string &text, const TypeCtx &c, Ty &out);
  Ty native_type(const Value &v, const TypeCtx &c, std::string &text);
  static Doc parse_doc(const std::string &doc);

  const ClassInfo *find_class(const std::string &name) const {
    std::string n = lower(!name.empty() && name[0] == '\\' ? name.substr(1) : name);
    auto it = class_by_.find(n);
    return it == class_by_.end() ? nullptr : it->second;
  }
  const Fn *find_method(const ClassInfo *c, const std::string &lname, int depth = 0) const;
  const Prop *find_prop(const ClassInfo *c, const std::string &name, bool is_static, int depth = 0) const;
  // whether class A is B or a subclass of it, or implements it: 1 yes, 0 no, -1 not known
  int is_sub(const std::string &a, const std::string &b, int depth = 0) const;
  bool maybe_compatible(const Cls &v, const std::string &e) const;
  bool maybe_stringable(const Ty &v) const;
  // What VALUE becomes where TYPE is expected (PHP's coercions in MODE): its bits 0 when no value of VALUE is accepted.
  enum Mode { Strict, Weak, WeakBuiltin, Doc_ };
  Ty pass(const Ty &v, const Ty &e, Mode m) const;
  std::string show(const Ty &t) const;

  void error(int file, int line, const std::string &msg) { errors.push_back({file, line, msg}); }

 private:
  bool parse_union(const std::string &s, std::size_t &p, const TypeCtx &c, Ty &out, int depth);
  bool parse_atom(const std::string &s, std::size_t &p, const TypeCtx &c, Ty &out, int depth);
  void walk_decls(const Value &v, int fi, const NsCtx *ns, const ClassInfo *cls);
  void top(const Node &list, int fi, NsCtx *ns);
  Fn *make_fn(const Node &d, int fi, const NsCtx *ns, ClassInfo *cls, const std::string &name);
  ClassInfo *make_class(const Node &d, int fi, const NsCtx *ns);
};

// ---- PHPDoc ---------------------------------------------------------------------------------------------------------

// The type at P of a tag's text: up to a space outside brackets (and a callable's `: RET`).
std::string take_type(const std::string &s, std::size_t &p) {
  while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
  std::size_t b = p;
  int depth = 0;
  while (p < s.size()) {
    char c = s[p];
    if (c == '<' || c == '(' || c == '{' || c == '[') ++depth;
    else if (c == '>' || c == ')' || c == '}' || c == ']') --depth;
    else if ((c == ' ' || c == '\t' || c == '\n') && depth <= 0) {
      // `callable(int): string`, `A | B`
      std::size_t q = p;
      while (q < s.size() && (s[q] == ' ' || s[q] == '\t')) ++q;
      if (q < s.size() && (s[q] == '|' || s[q] == '&' || s[q] == ':') && !(s[q] == '&' && q + 1 < s.size() && (s[q + 1] == '$' || s[q + 1] == '.'))) {
        p = q + 1;
        while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
        continue;
      }
      if (p > b && (s[p - 1] == '|' || s[p - 1] == ':' || s[p - 1] == ',')) {
        p = q;
        continue;
      }
      break;
    } else if (c == '\'' || c == '"') {
      std::size_t e = s.find(c, p + 1);
      if (e == std::string::npos) break;
      p = e;
    }
    ++p;
  }
  return s.substr(b, p - b);
}

Doc Checker::parse_doc(const std::string &doc) {
  Doc d;
  // the tags, a prefixed one (@phpstan-param, @psalm-param) over the plain one
  std::map<std::string, int> rank;
  std::size_t p = 0;
  while ((p = doc.find('@', p)) != std::string::npos) {
    std::size_t b = ++p;
    while (p < doc.size() && (std::isalnum(static_cast<unsigned char>(doc[p])) || doc[p] == '-' || doc[p] == '_')) ++p;
    std::string tag = doc.substr(b, p - b);
    int r = 0;
    if (tag.rfind("phpstan-", 0) == 0) {
      tag = tag.substr(8);
      r = 2;
    } else if (tag.rfind("psalm-", 0) == 0) {
      tag = tag.substr(6);
      r = 1;
    }
    if (tag == "template" || tag == "template-covariant" || tag == "template-contravariant") {
      while (p < doc.size() && doc[p] == ' ') ++p;
      std::size_t s = p;
      while (p < doc.size() && (std::isalnum(static_cast<unsigned char>(doc[p])) || doc[p] == '_')) ++p;
      if (p > s) d.templates.insert(doc.substr(s, p - s));
      continue;
    }
    if (tag != "param" && tag != "return" && tag != "var") continue;
    std::string ty = take_type(doc, p);
    if (ty.empty() || ty[0] == '$') continue;
    std::string name;
    std::size_t q = p;
    while (q < doc.size() && (doc[q] == ' ' || doc[q] == '\t')) ++q;
    if (q < doc.size() && doc[q] == '&') ++q;
    if (q + 2 < doc.size() && doc.compare(q, 3, "...") == 0) q += 3;
    if (q < doc.size() && doc[q] == '$') {
      std::size_t s = ++q;
      while (q < doc.size() && (std::isalnum(static_cast<unsigned char>(doc[q])) || doc[q] == '_' ||
                                static_cast<unsigned char>(doc[q]) >= 0x80))
        ++q;
      name = doc.substr(s, q - s);
    }
    std::string key = tag + "$" + name;
    auto it = rank.find(key);
    if (it != rank.end() && it->second > r) continue;
    rank[key] = r;
    if (tag == "param") {
      if (!name.empty()) d.params[name] = ty;
    } else if (tag == "return") {
      d.ret = ty;
    } else {
      d.var = ty;
      d.var_name = name;
    }
  }
  return d;
}

bool is_ident_char(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '\\' || c == '-' || static_cast<unsigned char>(c) >= 0x80;
}

void skip_ws(const std::string &s, std::size_t &p) {
  while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' || s[p] == '*')) ++p;
}

bool Checker::parse_type(const std::string &text, const TypeCtx &c, Ty &out) {
  std::size_t p = 0;
  Ty t;
  if (!parse_union(text, p, c, t, 0)) return false;
  skip_ws(text, p);
  if (p != text.size()) return false;
  out = t;
  return true;
}

bool Checker::parse_union(const std::string &s, std::size_t &p, const TypeCtx &c, Ty &out, int depth) {
  if (depth > 20) return false;
  Ty t;
  bool first = true;
  for (;;) {
    skip_ws(s, p);
    Ty a;
    if (!parse_atom(s, p, c, a, depth + 1)) return false;
    // intersections: the first of them (an object of it)
    for (;;) {
      skip_ws(s, p);
      if (p < s.size() && s[p] == '&') {
        ++p;
        Ty b;
        skip_ws(s, p);
        if (!parse_atom(s, p, c, b, depth + 1)) return false;
        continue;
      }
      break;
    }
    t = first ? a : unite(t, a);
    first = false;
    skip_ws(s, p);
    if (p < s.size() && s[p] == '|') {
      ++p;
      continue;
    }
    break;
  }
  out = t;
  return true;
}

bool Checker::parse_atom(const std::string &s, std::size_t &p, const TypeCtx &c, Ty &out, int depth) {
  skip_ws(s, p);
  if (p >= s.size()) return false;
  Ty t;
  if (s[p] == '?') {
    ++p;
    if (!parse_atom(s, p, c, t, depth + 1)) return false;
    out = unite(t, Ty::of(B_NULL));
    return true;
  }
  if (s[p] == '(') {
    // a group, or a conditional type ($x is T ? A : B): mixed
    ++p;
    std::size_t save = p;
    if (parse_union(s, p, c, t, depth + 1)) {
      skip_ws(s, p);
      if (p < s.size() && s[p] == ')') {
        ++p;
      } else {
        p = save;
        t = Ty::mixed();
      }
    } else {
      t = Ty::mixed();
    }
    if (t.is_mixed()) {
      int d = 1;
      while (p < s.size() && d > 0) {
        if (s[p] == '(') ++d;
        else if (s[p] == ')') --d;
        ++p;
      }
      if (d) return false;
    }
  } else if (s[p] == '\'' || s[p] == '"') {
    std::size_t e = s.find(s[p], p + 1);
    if (e == std::string::npos) return false;
    p = e + 1;
    t = Ty::of(B_STRING);
  } else if (std::isdigit(static_cast<unsigned char>(s[p])) || s[p] == '-' || s[p] == '+') {
    std::size_t b = p++;
    bool fl = false;
    while (p < s.size() && (std::isalnum(static_cast<unsigned char>(s[p])) || s[p] == '.' || s[p] == '_')) {
      if (s[p] == '.') fl = true;
      ++p;
    }
    if (p == b + 1 && !std::isdigit(static_cast<unsigned char>(s[b]))) return false;
    t = Ty::of(fl ? B_FLOAT : B_INT);
  } else if (s[p] == '$' || is_ident_char(s[p])) {
    std::size_t b = p;
    if (s[p] == '$') ++p;
    while (p < s.size() && is_ident_char(s[p])) ++p;
    std::string name = s.substr(b, p - b);
    std::string ln = lower(name);
    // generic parameters, a shape, a callable's parameters
    std::vector<Ty> args;
    if (p < s.size() && s[p] == '<') {
      ++p;
      for (;;) {
        skip_ws(s, p);
        Ty a;
        std::size_t save = p;
        if (!parse_union(s, p, c, a, depth + 1)) {
          // int<0, max>, a variance (covariant T), *: skip the argument
          p = save;
          int d = 0;
          while (p < s.size() && !(d == 0 && (s[p] == ',' || s[p] == '>'))) {
            if (s[p] == '<' || s[p] == '(' || s[p] == '{') ++d;
            else if (s[p] == '>' || s[p] == ')' || s[p] == '}') --d;
            ++p;
          }
          a = Ty::mixed();
        }
        args.push_back(a);
        skip_ws(s, p);
        if (p < s.size() && s[p] == ',') {
          ++p;
          continue;
        }
        if (p < s.size() && s[p] == '>') {
          ++p;
          break;
        }
        return false;
      }
    }
    bool shape = false;
    if (p < s.size() && s[p] == '{') {
      // array{a: int, b?: string}, object{...}: the element type is not kept
      shape = true;
      int d = 0;
      while (p < s.size()) {
        if (s[p] == '{') ++d;
        else if (s[p] == '}' && --d == 0) break;
        ++p;
      }
      if (p >= s.size()) return false;
      ++p;
    }
    if (p < s.size() && s[p] == '(') {
      int d = 0;
      while (p < s.size()) {
        if (s[p] == '(') ++d;
        else if (s[p] == ')' && --d == 0) break;
        ++p;
      }
      if (p >= s.size()) return false;
      ++p;
      std::size_t q = p;
      skip_ws(s, q);
      if (q < s.size() && s[q] == ':') {
        p = q + 1;
        Ty r;
        if (!parse_atom(s, p, c, r, depth + 1)) return false;
      }
    }
    auto ends_with = [&](const char *suf) {
      std::size_t n = std::strlen(suf);
      return ln.size() >= n && ln.compare(ln.size() - n, n, suf) == 0;
    };
    // Class::CONST, Class::CONST_*
    if (p + 1 < s.size() && s[p] == ':' && s[p + 1] == ':') {
      p += 2;
      while (p < s.size() && (is_ident_char(s[p]) || s[p] == '*')) ++p;
      t = Ty::mixed();
    } else if ((c.tpl1 && c.tpl1->count(name)) || (c.tpl2 && c.tpl2->count(name))) {
      t = Ty::mixed();
    } else if (ln == "int" || ln == "integer" || ln == "positive-int" || ln == "negative-int" || ln == "non-positive-int" ||
               ln == "non-negative-int" || ln == "non-zero-int" || ln == "int-mask" || ln == "int-mask-of") {
      t = Ty::of(B_INT);
    } else if (ln == "float" || ln == "double") {
      t = Ty::of(B_FLOAT);
    } else if (ln == "string" || (ends_with("-string") && ln != "class-string-map")) {
      t = Ty::of(B_STRING);
    } else if (ln == "bool" || ln == "boolean") {
      t = Ty::of(B_BOOL);
    } else if (ln == "true") {
      t = Ty::of(B_TRUE);
    } else if (ln == "false") {
      t = Ty::of(B_FALSE);
    } else if (ln == "null" || ln == "void") {
      t = Ty::of(B_NULL);
    } else if (ln == "never" || ln == "never-return" || ln == "never-returns" || ln == "no-return" || ln == "noreturn") {
      t = Ty::of(0);
    } else if (ln == "array" || ln == "non-empty-array" || ln == "list" || ln == "non-empty-list" || ln == "associative-array") {
      t = Ty::of(B_ARRAY);
      if (!args.empty() && !shape) t.elem = std::make_shared<Ty>(args.back());
    } else if (ln == "iterable") {
      t = Ty::object("Traversable");
      t.bits |= B_ARRAY;
      if (!args.empty()) t.elem = std::make_shared<Ty>(args.back());
    } else if (ln == "object") {
      t = Ty::of(B_OBJECT);
    } else if (ln == "mixed" || ln == "non-empty-mixed" || ln == "key-of" || ln == "value-of" || ln == "properties-of" ||
               ln == "template-type" || ln == "new" || ln == "empty") {
      t = Ty::mixed();
    } else if (ln == "resource" || ln == "closed-resource" || ln == "open-resource") {
      t = Ty::of(B_RESOURCE);
    } else if (ln == "scalar" || ln == "non-empty-scalar") {
      t = Ty::of(B_SCALAR);
    } else if (ln == "numeric") {
      t = Ty::of(B_INT | B_FLOAT | B_STRING);
    } else if (ln == "array-key") {
      t = Ty::of(B_INT | B_STRING);
    } else if (ln == "callable" || ln == "callable-array" || ln == "callable-object" || ln == "pure-callable") {
      t = Ty::of(B_STRING | B_ARRAY | B_OBJECT);
    } else if (ln == "static" || ln == "$this") {
      t = c.cls && !c.cls->trait ? Ty::object("static") : Ty::of(B_OBJECT);
    } else if (ln == "self") {
      t = c.cls && !c.cls->trait ? Ty::object(c.cls->name) : Ty::of(B_OBJECT);
    } else if (ln == "parent") {
      t = c.cls && !c.cls->parent.empty() ? Ty::object(c.cls->parent) : Ty::of(B_OBJECT);
    } else if (name[0] == '$' || ln.find('-') != std::string::npos) {
      t = Ty::mixed();
    } else {
      std::string q = resolve_class_name(c.ns, name, nullptr);
      t = Ty::object(q);
    }
  } else {
    return false;
  }
  // T[]
  for (;;) {
    std::size_t q = p;
    if (q + 1 < s.size() && s[q] == '[' && s[q + 1] == ']') {
      p = q + 2;
      t = Ty::array(t);
      continue;
    }
    break;
  }
  out = t;
  return true;
}

Ty Checker::native_type(const Value &v, const TypeCtx &c, std::string &text) {
  const Node *n = N(v);
  if (!n) {
    text = "mixed";
    return Ty::mixed();
  }
  if (n->is("NULLABLE_TYPE")) {
    std::string inner;
    Ty t = native_type(n->get("type"), c, inner);
    text = "?" + inner;
    return unite(t, Ty::of(B_NULL));
  }
  if (n->is("TYPE_UNION") || n->is("TYPE_INTERSECTION")) {
    Ty t;
    bool first = true;
    for (const Value *e : n->list()) {
      std::string part;
      Ty a = native_type(*e, c, part);
      text += (first ? "" : (n->is("TYPE_UNION") ? "|" : "&")) + part;
      if (n->is("TYPE_UNION") || first) t = first ? a : unite(t, a);
      first = false;
    }
    return t;
  }
  if (n->is("NAME")) {
    std::string name = resolve_class_name(c.ns, n->str("name"), n);
    std::string ln = lower(name);
    if (ln == "self") {
      text = c.cls ? c.cls->name : "self";
      return c.cls && !c.cls->trait ? Ty::object(c.cls->name) : Ty::of(B_OBJECT);
    }
    if (ln == "parent") {
      text = c.cls && !c.cls->parent.empty() ? c.cls->parent : "parent";
      return c.cls && !c.cls->parent.empty() ? Ty::object(c.cls->parent) : Ty::of(B_OBJECT);
    }
    text = name;
    return Ty::object(name);
  }
  if (n->is("TYPE")) {
    std::string f = n->flag_text();
    struct M {
      const char *flag, *text;
      unsigned bits;
    };
    static const M table[] = {
        {"TYPE_NULL", "null", B_NULL}, {"TYPE_FALSE", "false", B_FALSE}, {"TYPE_TRUE", "true", B_TRUE},
        {"TYPE_BOOL", "bool", B_BOOL}, {"TYPE_LONG", "int", B_INT}, {"TYPE_DOUBLE", "float", B_FLOAT},
        {"TYPE_STRING", "string", B_STRING}, {"TYPE_ARRAY", "array", B_ARRAY}, {"TYPE_OBJECT", "object", B_OBJECT},
        {"TYPE_CALLABLE", "callable", B_STRING | B_ARRAY | B_OBJECT}, {"TYPE_VOID", "void", B_NULL},
        {"TYPE_MIXED", "mixed", B_ALL}, {"TYPE_NEVER", "never", 0},
    };
    for (const M &m : table)
      if (f == m.flag) {
        text = m.text;
        return Ty::of(m.bits);
      }
    if (f == "TYPE_ITERABLE") {
      text = "iterable";
      Ty t = Ty::object("Traversable");
      t.bits |= B_ARRAY;
      return t;
    }
    if (f == "TYPE_STATIC") {
      text = "static";
      return c.cls && !c.cls->trait ? Ty::object("static") : Ty::of(B_OBJECT);
    }
  }
  text = "mixed";
  return Ty::mixed();
}

// ---- Classes and coercion -------------------------------------------------------------------------------------------

const Fn *Checker::find_method(const ClassInfo *c, const std::string &lname, int depth) const {
  if (!c || depth > 30) return nullptr;
  auto it = c->methods.find(lname);
  if (it != c->methods.end()) return it->second;
  for (const std::string &t : c->traits)
    if (const Fn *f = find_method(find_class(t), lname, depth + 1)) return f;
  if (!c->parent.empty())
    if (const Fn *f = find_method(find_class(c->parent), lname, depth + 1)) return f;
  for (const std::string &i : c->ifaces)
    if (const Fn *f = find_method(find_class(i), lname, depth + 1)) return f;
  return nullptr;
}

const Prop *Checker::find_prop(const ClassInfo *c, const std::string &name, bool is_static, int depth) const {
  if (!c || depth > 30) return nullptr;
  const auto &m = is_static ? c->static_props : c->props;
  auto it = m.find(name);
  if (it != m.end()) return &it->second;
  for (const std::string &t : c->traits)
    if (const Prop *p = find_prop(find_class(t), name, is_static, depth + 1)) return p;
  if (!c->parent.empty()) return find_prop(find_class(c->parent), name, is_static, depth + 1);
  return nullptr;
}

int Checker::is_sub(const std::string &a, const std::string &b, int depth) const {
  std::string la = lower(a), lb = lower(b);
  if (!la.empty() && la[0] == '\\') la = la.substr(1);
  if (!lb.empty() && lb[0] == '\\') lb = lb.substr(1);
  if (la == lb) return 1;
  if (depth > 30) return -1;
  if (ambiguous_classes_.count(la)) return -1;
  const ClassInfo *c = find_class(la);
  if (!c) return -1;
  if (lb == "stringable" && find_method(c, "__tostring")) return 1;
  if (c->enum_ && (lb == "unitenum" || lb == "backedenum")) return -1;
  bool unknown = false;
  auto up = [&](const std::string &x) {
    int r = is_sub(x, lb, depth + 1);
    if (r == 1) return true;
    if (r < 0) unknown = true;
    return false;
  };
  if (!c->parent.empty() && up(c->parent)) return 1;
  for (const std::string &i : c->ifaces)
    if (up(i)) return 1;
  return unknown ? -1 : 0;
}

bool Checker::maybe_compatible(const Cls &v, const std::string &e) const {
  if (lower(v.name) == "static") return true;
  int r = is_sub(v.name, e);
  if (r != 0) return true;
  if (v.exact) return false;
  const ClassInfo *vc = find_class(v.name), *ec = find_class(e);
  if (!vc || !ec || ambiguous_classes_.count(lower(e))) return true;
  if (vc->final_ || vc->enum_) return false;
  if (vc->iface || ec->iface || vc->trait || ec->trait) return true;
  return is_sub(e, v.name) != 0;
}

bool Checker::maybe_stringable(const Ty &v) const {
  if (v.classes.empty()) return true;
  for (const Cls &c : v.classes) {
    if (maybe_compatible(c, "Stringable")) return true;
  }
  return false;
}

Ty Checker::pass(const Ty &v, const Ty &e, Mode m) const {
  if (e.is_mixed() || v.is_mixed()) return v;
  // a class the program does not declare (nor PHP): a type alias of PHPDoc (@phpstan-type), a constant's name, or a
  // class from outside the program; nothing is known of it
  for (const Cls &c : e.classes)
    if (lower(c.name) != "static" && (!find_class(c.name) || ambiguous_classes_.count(lower(c.name)))) return v;
  Ty out;
  bool weak = m == Weak || m == WeakBuiltin;
  for (unsigned b = 1; b <= B_RESOURCE; b <<= 1) {
    if (!(v.bits & b)) continue;
    if (b == B_OBJECT) {
      if (e.bits & B_OBJECT) {
        Ty o = Ty::of(B_OBJECT);
        if (e.classes.empty() || v.classes.empty()) {
          o.classes = e.classes.empty() ? v.classes : std::vector<Cls>{};
          out = unite(out, o);
        } else {
          for (const Cls &vc : v.classes)
            for (const Cls &ec : e.classes)
              if (lower(ec.name) == "static" || maybe_compatible(vc, ec.name)) {
                o.classes = {vc};
                out = unite(out, o);
              }
        }
      }
      if (weak && (e.bits & B_STRING) && maybe_stringable(v)) out = unite(out, Ty::of(B_STRING));
      continue;
    }
    // null where a PHPDoc type has none: accepted, as PHPStan does below its level 8 (checkNullables), the level real
    // code is written to
    if (b == B_NULL && m == Doc_) {
      out = unite(out, Ty::of(B_NULL));
      continue;
    }
    if (e.bits & b) {
      Ty x = Ty::of(b);
      if (b == B_ARRAY) {
        x.elem = v.elem;
        // a PHPDoc's element type: an array whose elements can only be of another type is not accepted
        if (m == Doc_ && v.elem && e.elem && !e.elem->is_mixed() && v.elem->bits && !pass(*v.elem, *e.elem, Doc_).bits)
          continue;
      }
      out = unite(out, x);
      continue;
    }
    if (b == B_INT && (e.bits & B_FLOAT)) {
      out = unite(out, Ty::of(B_FLOAT));
      continue;
    }
    if (!weak) continue;
    if ((b & B_SCALAR) && (e.bits & B_SCALAR)) {
      out = unite(out, Ty::of(e.bits & B_SCALAR));
      continue;
    }
    if (b == B_NULL && m == WeakBuiltin && (e.bits & B_SCALAR)) out = unite(out, Ty::of(e.bits & B_SCALAR));
  }
  return out;
}

std::string Checker::show(const Ty &t) const {
  if (t.is_mixed() || t.bits == B_ALL) return "mixed";
  std::vector<std::string> parts;
  if (t.bits & B_NULL) parts.push_back("null");
  if ((t.bits & B_BOOL) == B_BOOL) parts.push_back("bool");
  else if (t.bits & B_FALSE) parts.push_back("false");
  else if (t.bits & B_TRUE) parts.push_back("true");
  if (t.bits & B_INT) parts.push_back("int");
  if (t.bits & B_FLOAT) parts.push_back("float");
  if (t.bits & B_STRING) parts.push_back("string");
  if (t.bits & B_ARRAY) parts.push_back(t.elem && t.elem->bits && !t.elem->is_mixed() ? "array<" + show(*t.elem) + ">" : "array");
  if (t.bits & B_OBJECT) {
    if (t.classes.empty()) parts.push_back("object");
    for (const Cls &c : t.classes) {
      const ClassInfo *ci = find_class(c.name);
      parts.push_back(ci ? ci->name : c.name);
    }
  }
  if (t.bits & B_RESOURCE) parts.push_back("resource");
  if (parts.empty()) return "never";
  std::string out;
  for (const std::string &p : parts) out += (out.empty() ? "" : "|") + p;
  return out;
}

// ---- Collection -----------------------------------------------------------------------------------------------------

void Checker::load_builtins() {
  struct FnRow {
    const char *name, *ret, *params;
  };
  struct ClsRow {
    const char *name, *parent, *ifaces, *flags;
  };
  struct MethRow {
    const char *cls, *name, *flags, *ret, *params;
  };
  static const FnRow fn_rows[] = {
#define FN(n, r, p) {n, r, p},
#define CLS(n, pa, i, f)
#define METH(c, n, f, r, p)
#include "php_types.inc"
#undef FN
#undef CLS
#undef METH
  };
  static const ClsRow cls_rows[] = {
#define FN(n, r, p)
#define CLS(n, pa, i, f) {n, pa, i, f},
#define METH(c, n, f, r, p)
#include "php_types.inc"
#undef FN
#undef CLS
#undef METH
  };
  static const MethRow meth_rows[] = {
#define FN(n, r, p)
#define CLS(n, pa, i, f)
#define METH(c, n, f, r, p) {c, n, f, r, p},
#include "php_types.inc"
#undef FN
#undef CLS
#undef METH
  };
  auto words = [](const std::string &s) {
    std::vector<std::string> out;
    std::size_t p = 0;
    while (p < s.size()) {
      std::size_t e = s.find(' ', p);
      if (e == std::string::npos) e = s.size();
      if (e > p) out.push_back(s.substr(p, e - p));
      p = e + 1;
    }
    return out;
  };
  auto sig = [&](Fn &f, const char *ret, const char *params, const ClassInfo *cls) {
    TypeCtx c;
    c.cls = cls;
    f.builtin = true;
    f.has_native_ret = true;
    f.native_ret_text = ret;
    if (!parse_type(ret, c, f.native_ret)) f.native_ret = Ty::mixed();
    f.ret = f.native_ret;
    for (const std::string &w : words(params)) {
      Param p;
      std::string s = w;
      if (s[0] == '&') {
        p.byref = true;
        s = s.substr(1);
      }
      if (s.compare(0, 3, "...") == 0) {
        p.variadic = p.optional = true;
        s = s.substr(3);
      }
      if (s.back() == '=') {
        p.optional = true;
        s.pop_back();
      }
      std::size_t colon = s.rfind(':');
      p.name = s.substr(colon + 1);
      p.native_text = s.substr(0, colon);
      if (!parse_type(p.native_text, c, p.native)) p.native = Ty::mixed();
      p.has_native = p.native_text != "mixed";
      f.params.push_back(p);
    }
  };
  for (const FnRow &r : fn_rows) {
    fns_.emplace_back();
    Fn &f = fns_.back();
    f.name = r.name;
    sig(f, r.ret, r.params, nullptr);
    builtins_[lower(r.name)] = &f;
  }
  for (const ClsRow &r : cls_rows) {
    classes_.emplace_back();
    ClassInfo &c = classes_.back();
    c.name = r.name;
    c.parent = r.parent;
    c.ifaces = words(r.ifaces);
    c.iface = std::strchr(r.flags, 'i');
    c.final_ = std::strchr(r.flags, 'f');
    c.enum_ = std::strchr(r.flags, 'e');
    class_by_[lower(c.name)] = &c;
  }
  for (const MethRow &r : meth_rows) {
    ClassInfo *c = class_by_.at(lower(r.cls));
    fns_.emplace_back();
    Fn &f = fns_.back();
    f.name = c->name + "::" + r.name;
    f.cls = c;
    f.is_static = std::strchr(r.flags, 's');
    sig(f, r.ret, r.params, c);
    c->methods[lower(r.name)] = &f;
    method_names_.insert(lower(r.name));
    for (const Param &p : f.params)
      if (p.byref) byref_methods_.insert(lower(r.name));
  }
#define CONST(name, kind, v) constants_[name] = Ty::of(#kind[0] == 'L' ? B_INT : #kind[0] == 'D' ? B_FLOAT : #kind[0] == 'S' ? B_STRING : #kind[0] == 'B' ? B_BOOL : B_NULL);
#include "php_constants.inc"
#undef CONST
  constants_.erase("PHP_SAPI");
}

void Checker::top(const Node &list, int fi, NsCtx *ns) {
  File &f = files[fi];
  for (const Value *sv : list.list()) {
    const Node *s = N(*sv);
    if (!s) continue;
    if (s->is("NAMESPACE")) {
      f.nss.emplace_back();
      NsCtx *n = &f.nss.back();
      n->ns = s->get("name").is_null() ? "" : s->str("name");
      ns_stmt_[s] = n;
      if (const Node *b = s->node("stmts")) top(*b, fi, n);
      else ns = n;
      continue;
    }
    if (s->is("USE") || s->is("GROUP_USE")) {
      std::string prefix = s->is("GROUP_USE") ? s->str("prefix") : "";
      const Node &u = s->is("GROUP_USE") ? *N(s->get("uses")) : *s;
      for (const Value *ev : u.list()) {
        const Node &el = *N(*ev);
        std::string name = el.str("name");
        if (!prefix.empty()) name = prefix + "\\" + name;
        if (!name.empty() && name[0] == '\\') name = name.substr(1);
        std::size_t sl = name.rfind('\\');
        std::string alias = el.get("alias").is_null() ? name.substr(sl == std::string::npos ? 0 : sl + 1) : el.str("alias");
        const Node &kn = el.flag("USE_FUNCTION") || el.flag("USE_CONST") || el.flag("USE_NORMAL") ? el : *s;
        if (kn.flag("USE_FUNCTION")) ns->functions[lower(alias)] = name;
        else if (kn.flag("USE_CONST")) ns->consts[alias] = name;
        else ns->classes[lower(alias)] = name;
      }
      continue;
    }
    walk_decls(*sv, fi, ns, nullptr);
  }
}

void Checker::walk_decls(const Value &v, int fi, const NsCtx *ns, const ClassInfo *cls) {
  const Node *n = N(v);
  if (!n) return;
  if (n->is("FUNC_DECL") || n->is("CLOSURE") || n->is("ARROW_FUNC")) {
    std::string name = n->is("FUNC_DECL") ? (ns && !ns->ns.empty() ? ns->ns + "\\" : "") + n->str("name") : "{closure}";
    Fn *f = make_fn(*n, fi, ns, const_cast<ClassInfo *>(cls), name);
    if (n->is("FUNC_DECL")) {
      std::string ln = lower(name);
      if (functions_.count(ln) || ambiguous_fns_.count(ln)) {
        functions_.erase(ln);
        ambiguous_fns_.insert(ln);
      } else {
        functions_[ln] = f;
      }
    }
    ns_of_[n] = ns;
    for (const auto &kv : n->kids)
      if (kv.first == "stmts") walk_decls(kv.second, fi, ns, cls);
    return;
  }
  if (n->is("CLASS")) {
    ClassInfo *c = make_class(*n, fi, ns);
    for (const auto &kv : n->kids)
      if (kv.first == "stmts" || kv.first == "args") walk_decls(kv.second, fi, ns, c);
    return;
  }
  if (n->is("METHOD")) {
    ClassInfo *c = const_cast<ClassInfo *>(cls);
    Fn *f = make_fn(*n, fi, ns, c, (c ? c->name : std::string("class@anonymous")) + "::" + n->str("name"));
    f->is_static = n->flag("MODIFIER_STATIC");
    if (c) {
      c->methods[lower(n->str("name"))] = f;
      method_names_.insert(lower(n->str("name")));
      for (const Param &p : f->params)
        if (p.byref) byref_methods_.insert(lower(n->str("name")));
    }
    ns_of_[n] = ns;
    walk_decls(n->get("stmts"), fi, ns, cls);
    return;
  }
  for (const auto &kv : n->kids) walk_decls(kv.second, fi, ns, cls);
}

Fn *Checker::make_fn(const Node &d, int fi, const NsCtx *ns, ClassInfo *cls, const std::string &name) {
  fns_.emplace_back();
  Fn &f = fns_.back();
  f.name = name;
  f.cls = cls;
  f.node = &d;
  f.file = fi;
  f.strict = files[fi].strict;
  f.generator = d.flag("FUNC_GENERATOR");
  fn_of_[&d] = &f;
  Doc doc;
  if (const Value &dc = d.get("docComment"); dc.k == Value::Str) doc = parse_doc(dc.s);
  TypeCtx c;
  c.ns = ns;
  c.cls = cls;
  c.tpl1 = &doc.templates;
  if (cls) c.tpl2 = &cls->templates;
  if (const Node *ps = d.node("params")) {
    for (const Value *pv : ps->list()) {
      const Node &pn = *N(*pv);
      Param p;
      p.name = pn.str("name");
      p.byref = pn.flag("PARAM_REF");
      p.variadic = pn.flag("PARAM_VARIADIC");
      p.optional = !pn.get("default").is_null() || p.variadic;
      if (!pn.get("type").is_null()) {
        p.has_native = true;
        p.native = native_type(pn.get("type"), c, p.native_text);
        // int $x = null: implicitly nullable
        const Value &dv = pn.get("default");
        if (is_kind(dv, "CONST") && N(dv)->node("name") && lower(N(dv)->node("name")->str("name")) == "null" &&
            !(p.native.bits & B_NULL)) {
          p.native = unite(p.native, Ty::of(B_NULL));
          p.native_text = "?" + p.native_text;
        }
      } else {
        p.native = Ty::mixed();
      }
      auto it = doc.params.find(p.name);
      if (it != doc.params.end()) {
        Ty t;
        if (parse_type(it->second, c, t) && !t.is_mixed()) {
          // `@param T[] ...$x` describes the array of them; `@param T ...$x` each
          if (p.variadic && t.bits == B_ARRAY && !(p.native.bits & B_ARRAY)) t = t.elem ? *t.elem : Ty::mixed();
          p.doc = t;
          p.doc_text = it->second;
          p.has_doc = true;
          if (p.has_native && (p.native.bits & B_NULL) && !(t.bits & B_NULL)) {
            // a default of null keeps null
            const Value &dv = pn.get("default");
            if (is_kind(dv, "CONST")) p.doc = unite(p.doc, Ty::of(B_NULL));
          }
        }
      }
      // a promoted constructor parameter is a property
      if (cls && (pn.flag("PARAM_MODIFIER_PUBLIC") || pn.flag("PARAM_MODIFIER_PROTECTED") || pn.flag("PARAM_MODIFIER_PRIVATE"))) {
        Prop pr;
        pr.has = true;
        pr.has_native = p.has_native;
        pr.native = p.native;
        pr.native_text = p.native_text;
        pr.has_doc = p.has_doc;
        pr.doc = p.doc;
        pr.doc_text = p.doc_text;
        pr.ty = p.has_doc ? p.doc : p.native;
        pr.is_public = pn.flag("PARAM_MODIFIER_PUBLIC");
        if (p.has_native || p.has_doc) cls->props[p.name] = pr;
      }
      f.params.push_back(p);
    }
  }
  if (!d.get("returnType").is_null()) {
    f.has_native_ret = true;
    f.native_ret = native_type(d.get("returnType"), c, f.native_ret_text);
    f.ret = f.native_ret;
  }
  if (!doc.ret.empty()) {
    Ty t;
    if (parse_type(doc.ret, c, t) && !t.is_mixed()) {
      f.has_doc_ret = true;
      f.doc_ret_text = doc.ret;
      f.ret = t;
    }
  }
  if (f.generator) f.ret = f.has_native_ret ? f.native_ret : Ty::object("Generator", true);
  return &f;
}

ClassInfo *Checker::make_class(const Node &d, int, const NsCtx *ns) {
  classes_.emplace_back();
  ClassInfo &c = classes_.back();
  bool anon = d.flag("CLASS_ANONYMOUS");
  c.name = anon ? "class@anonymous" : (ns && !ns->ns.empty() ? ns->ns + "\\" : "") + d.str("name");
  c.user = true;
  c.ns = ns;
  c.iface = d.flag("CLASS_INTERFACE");
  c.trait = d.flag("CLASS_TRAIT");
  c.enum_ = d.flag("CLASS_ENUM");
  c.final_ = d.flag("CLASS_FINAL") || c.enum_;
  if (const Node *e = d.node("extends")) c.parent = resolve_class_name(ns, e->str("name"), e);
  if (const Node *im = d.node("implements"))
    for (const Value *iv : im->list()) {
      const Node *in = N(*iv);
      std::string nm = resolve_class_name(ns, in->str("name"), in);
      // an interface's extends are its implements in the tree
      c.ifaces.push_back(nm);
    }
  if (c.enum_) {
    c.ifaces.push_back("UnitEnum");
    if (!d.get("type").is_null()) c.ifaces.push_back("BackedEnum");
  }
  Doc doc;
  if (const Value &dc = d.get("docComment"); dc.k == Value::Str) doc = parse_doc(dc.s);
  c.templates = doc.templates;
  class_of_[&d] = &c;
  ns_of_[&d] = ns;
  if (!anon) {
    std::string ln = lower(c.name);
    auto it = class_by_.find(ln);
    if ((it != class_by_.end() && it->second->user) || ambiguous_classes_.count(ln)) {
      class_by_.erase(ln);
      ambiguous_classes_.insert(ln);
    } else {
      class_by_[ln] = &c;
    }
  }
  TypeCtx tc;
  tc.ns = ns;
  tc.cls = &c;
  tc.tpl1 = &c.templates;
  if (const Node *st = d.node("stmts"))
    for (const Value *mv : st->list()) {
      const Node *m = N(*mv);
      if (!m) continue;
      if (m->is("USE_TRAIT")) {
        for (const Value *tv : N(m->get("traits"))->list()) c.traits.push_back(resolve_class_name(ns, N(*tv)->str("name"), N(*tv)));
      } else if (m->is("PROP_GROUP")) {
        bool is_static = m->flag("MODIFIER_STATIC");
        Prop base;
        base.is_public = !m->flag("MODIFIER_PRIVATE") && !m->flag("MODIFIER_PROTECTED");
        if (!m->get("type").is_null()) {
          base.has = base.has_native = true;
          base.native = native_type(m->get("type"), tc, base.native_text);
          base.ty = base.native;
        }
        for (const Value *ev : N(m->get("props"))->list()) {
          const Node &el = *N(*ev);
          Prop p = base;
          if (const Value &dc = el.get("docComment"); dc.k == Value::Str) {
            Doc pd = parse_doc(dc.s);
            Ty t;
            if (!pd.var.empty() && parse_type(pd.var, tc, t) && !t.is_mixed()) {
              // the native type is what PHP checks; a PHPDoc narrows it
              p.has = p.has_doc = true;
              // a property without a native type is null until it is assigned
              p.doc = base.has_native ? t : unite(t, Ty::of(B_NULL));
              p.doc_text = pd.var;
              p.ty = p.doc;
            }
          }
          (is_static ? c.static_props : c.props)[el.str("name")] = p;
        }
      } else if (m->is("CLASS_CONST_GROUP")) {
        for (const Value *ev : N(m->get("const"))->list()) {
          const Node &el = *N(*ev);
          const Value &v = el.get("value");
          Ty t = Ty::mixed();
          if (v.k == Value::Int) t = Ty::of(B_INT);
          else if (v.k == Value::Float) t = Ty::of(B_FLOAT);
          else if (v.k == Value::Str) t = Ty::of(B_STRING);
          c.consts[el.str("name")] = t;
        }
      } else if (m->is("ENUM_CASE")) {
        c.consts[m->str("name")] = Ty::object(c.name, true);
      }
    }
  return &c;
}

// A type naming a class that neither the program nor PHP declares: in a PHPDoc an alias (@phpstan-type, @psalm-type)
// or a constant (MB_CASE_*), which are not checked (mixed); a native type an object of a class not known.
Ty Checker::settle(const Ty &t, bool doc) const {
  Ty r = t;
  if (r.elem) r.elem = std::make_shared<Ty>(settle(*r.elem, doc));
  bool unknown = false;
  for (const Cls &c : r.classes)
    if (lower(c.name) != "static" && !find_class(c.name) && !ambiguous_classes_.count(lower(c.name))) unknown = true;
  if (unknown) {
    if (doc) return Ty::mixed();
    r.classes.clear();
  }
  return r;
}

void Checker::finalize() {
  for (Fn &f : fns_) {
    if (f.builtin) continue;
    for (Param &p : f.params) {
      p.native = settle(p.native, false);
      if (p.has_doc) {
        p.doc = settle(p.doc, true);
        if (p.doc.is_mixed()) p.has_doc = false;
      }
    }
    f.native_ret = settle(f.native_ret, false);
    if (f.has_doc_ret) {
      f.ret = settle(f.ret, true);
      if (f.ret.is_mixed()) {
        f.has_doc_ret = false;
        f.ret = f.has_native_ret ? f.native_ret : Ty::mixed();
      }
    } else {
      f.ret = settle(f.ret, false);
    }
  }
  for (ClassInfo &c : classes_)
    for (auto *m : {&c.props, &c.static_props})
      for (auto &kv : *m) {
        Prop &p = kv.second;
        p.native = settle(p.native, false);
        if (p.has_doc) {
          p.doc = settle(p.doc, true);
          if (p.doc.is_mixed()) p.has_doc = false;
        }
        p.ty = p.has_doc ? p.doc : p.native;
        p.has = p.has_doc || p.has_native;
      }
}

void Checker::collect(int fi) {
  File &f = files[fi];
  std::vector<const Value *> topl = f.tree->list();
  if (!topl.empty() && is_kind(*topl[0], "DECLARE")) {
    const Node *decls = N(*topl[0])->node("declares");
    if (decls)
      for (const Value *ev : decls->list()) {
        const Node *el = N(*ev);
        if (el && lower(el->str("name")) == "strict_types" && el->get("value").k == Value::Int) f.strict = el->get("value").i == 1;
      }
  }
  f.nss.emplace_back();
  top(*f.tree, fi, &f.nss.back());
}

// ---- Bodies ---------------------------------------------------------------------------------------------------------

// A function's body (or a file's top-level code): the types of its variables, then the checks.
class Scope {
 public:
  Scope(Checker &ck, int fi, const Fn *fn, const ClassInfo *cls, const NsCtx *ns, const Scope *parent, bool main)
      : ck_(ck), fi_(fi), fn_(fn), cls_(cls), ns_(ns), parent_(parent), main_(main) {}

  void run(const Value &body);

 private:
  Checker &ck_;
  int fi_;
  const Fn *fn_;
  const ClassInfo *cls_;
  const NsCtx *ns_;
  const Scope *parent_;
  bool main_;
  bool all_mixed_ = false;
  std::map<std::string, Ty> vars_;
  std::set<std::string> fixed_;   // their type is not inferred: mixed, or a parameter's when it is never assigned
  struct Site {
    enum K { Assign, AssignOp, IncDec, Dim, ForeachVal, ForeachKey, Catch, Unset, Destructure, Docvar } k;
    std::string var;
    const Node *n;
    Ty doc;
  };
  std::vector<Site> sites_;
  std::map<const Node *, std::pair<Ty, std::string>> var_docs_;  // an assignment's @var
  // what the conditions of the code being checked tell of a variable or a property of $this ($x, $this->p): a type it
  // is narrowed to (restrict), or kinds it cannot be (remove)
  struct Narrow {
    std::string key;
    Ty ty;
    unsigned remove = 0;
  };
  std::vector<Narrow> narrow_;
  static std::string key_of(const Value &v);
  void guards(const Value &cond, std::vector<Narrow> &out);
  Ty narrowed(const Ty &cur, const Narrow &g) const;
  void writes(const Value &v, std::set<std::string> &out);
  // which arguments of a call may be by reference (all when not known)
  std::vector<bool> byref_args(const Node &call, bool &all);
  // checks CODE with what COND being true tells
  void walk_under(const Value &cond, const Value &code);

  bool strict() const { return ck_.files[fi_].strict; }
  void mix(const std::string &v) {
    fixed_.insert(v);
    vars_[v] = Ty::mixed();
  }
  void scan(const Value &v, bool in_stmt_list_doc);
  void scan_target(const Value &t, Site::K k, const Node *site);
  void docs_for(const Node &stmt);
  Ty var_type(const std::string &name) const;
  void check_walk(const Value &v);
  void check_call(const Node &call, const Fn *f, const Ty *recv);
  void check_assign_prop(const Node &assign, const Ty &val);

 public:
  Ty type_of(const Value &v);
  const Fn *callee(const Node &n, Ty *recv);
};

const std::set<std::string> &superglobals() {
  static const std::set<std::string> s = {"GLOBALS", "_GET", "_POST", "_COOKIE", "_SERVER", "_ENV", "_FILES", "_REQUEST", "_SESSION"};
  return s;
}

Ty Scope::var_type(const std::string &name) const {
  if (name == "this") {
    if (fn_ && fn_->node && (fn_->node->is("CLOSURE") || fn_->node->is("ARROW_FUNC"))) return Ty::of(B_OBJECT);
    return cls_ && !cls_->trait ? Ty::object("static") : Ty::of(B_OBJECT);
  }
  if (superglobals().count(name)) return Ty::of(B_ARRAY);
  if (all_mixed_) return Ty::mixed();
  auto it = vars_.find(name);
  if (it != vars_.end()) return it->second;
  if (parent_) return parent_->var_type(name);
  if (main_ && fi_ != 0) return Ty::mixed();
  return Ty::of(B_NULL);
}

// The @var of the statement starting on the line after a doc comment (or on its line).
void Scope::docs_for(const Node &stmt) {
  const File &f = ck_.files[fi_];
  for (int l : {stmt.line - 1, stmt.line}) {
    auto it = f.docs.find(l);
    if (it == f.docs.end()) continue;
    for (const std::string &text : it->second) {
      Doc d = Checker::parse_doc(text);
      if (d.var.empty()) continue;
      Checker::TypeCtx c;
      c.ns = ns_;
      c.cls = cls_;
      Doc fd;
      if (fn_ && fn_->node)
        if (const Value &dc = fn_->node->get("docComment"); dc.k == Value::Str) fd = Checker::parse_doc(dc.s);
      c.tpl1 = &fd.templates;
      if (cls_) c.tpl2 = &cls_->templates;
      Ty t;
      if (!ck_.parse_type(d.var, c, t)) continue;
      t = ck_.settle(t, true);
      if (t.is_mixed()) continue;
      // the assignment it describes: of $NAME (or of the statement's variable when it names none)
      const Node *target = &stmt;
      if (stmt.is("ASSIGN") && is_kind(stmt.get("var"), "VAR") && N(stmt.get("var"))->get("name").k == Value::Str &&
          (d.var_name.empty() || d.var_name == N(stmt.get("var"))->str("name"))) {
        var_docs_[target] = {t, d.var};
      } else if (stmt.is("FOREACH") && is_kind(stmt.get("value"), "VAR") && N(stmt.get("value"))->get("name").k == Value::Str &&
                 (d.var_name.empty() || d.var_name == N(stmt.get("value"))->str("name"))) {
        var_docs_[target] = {t, d.var};
      }
    }
  }
}

void Scope::scan_target(const Value &t, Site::K k, const Node *site) {
  const Node *n = N(t);
  if (!n) return;
  if (n->is("VAR")) {
    if (n->get("name").k != Value::Str) {
      all_mixed_ = true;
      return;
    }
    sites_.push_back({k, n->str("name"), site, Ty()});
    return;
  }
  if (n->is("DIM")) {
    // $a[..] = ...: $a becomes an array (or stays a string)
    const Node *b = n;
    while (b && b->is("DIM")) b = N(b->get("expr"));
    if (b && b->is("VAR") && b->get("name").k == Value::Str) sites_.push_back({Site::Dim, b->str("name"), site, Ty()});
    else if (b && b->is("VAR")) all_mixed_ = true;
    return;
  }
  if (n->is("ARRAY")) {
    for (const Value *ev : n->list()) {
      const Node *el = N(*ev);
      if (!el) continue;
      if (el->flag("ARRAY_ELEM_REF")) {
        const Node *b = N(el->get("value"));
        while (b && (b->is("DIM") || b->is("ARRAY"))) b = b->is("DIM") ? N(b->get("expr")) : nullptr;
        if (b && b->is("VAR") && b->get("name").k == Value::Str) mix(b->str("name"));
        continue;
      }
      scan_target(el->get("value"), Site::Destructure, site);
    }
  }
}

void Scope::scan(const Value &v, bool) {
  const Node *n = N(v);
  if (!n) return;
  const std::string &k = n->kind;
  if (k == "FUNC_DECL" || k == "CLASS") return;
  if (k == "CLOSURE") {
    if (const Node *u = n->node("uses"))
      for (const Value *uv : u->list())
        if (N(*uv)->flag("CLOSURE_USE_REF")) mix(N(*uv)->str("name"));
    return;
  }
  if (k == "ARROW_FUNC") return;
  if (k == "STMT_LIST") {
    for (const Value *sv : n->list()) {
      if (const Node *s = N(*sv)) {
        docs_for(*s);
      }
      scan(*sv, true);
    }
    return;
  }
  if (k == "ARRAY_ELEM" && n->flag("ARRAY_ELEM_REF")) {
    const Node *b = N(n->get("value"));
    while (b && b->is("DIM")) b = N(b->get("expr"));
    if (b && b->is("VAR") && b->get("name").k == Value::Str) mix(b->str("name"));
  }
  if (k == "VAR") {
    if (n->get("name").k != Value::Str) all_mixed_ = true;
    else if (n->str("name") == "GLOBALS") all_mixed_ = true;
  } else if (k == "ASSIGN") {
    scan_target(n->get("var"), Site::Assign, n);
  } else if (k == "ASSIGN_REF") {
    for (const char *side : {"var", "expr"}) {
      const Node *b = N(n->get(side));
      while (b && b->is("DIM")) b = N(b->get("expr"));
      if (b && b->is("VAR")) {
        if (b->get("name").k == Value::Str) mix(b->str("name"));
        else all_mixed_ = true;
      }
    }
  } else if (k == "ASSIGN_OP") {
    scan_target(n->get("var"), Site::AssignOp, n);
  } else if (k == "PRE_INC" || k == "PRE_DEC" || k == "POST_INC" || k == "POST_DEC") {
    scan_target(n->get("var"), Site::IncDec, n);
  } else if (k == "FOREACH") {
    const Value &val = n->get("value");
    if (is_kind(val, "REF")) {
      const Node *b = N(N(val)->get("var"));
      if (b && b->is("VAR") && b->get("name").k == Value::Str) mix(b->str("name"));
      const Node *e = N(n->get("expr"));
      while (e && e->is("DIM")) e = N(e->get("expr"));
      if (e && e->is("VAR") && e->get("name").k == Value::Str) mix(e->str("name"));
    } else {
      scan_target(val, is_kind(val, "VAR") ? Site::ForeachVal : Site::Destructure, n);
    }
    scan_target(n->get("key"), Site::ForeachKey, n);
  } else if (k == "CATCH") {
    scan_target(n->get("var"), Site::Catch, n);
  } else if (k == "GLOBAL" || k == "STATIC") {
    const Node *b = N(n->get("var"));
    if (b && b->get("name").k == Value::Str) mix(b->str("name"));
    else all_mixed_ = true;
  } else if (k == "UNSET") {
    if (is_kind(n->get("var"), "VAR")) scan_target(n->get("var"), Site::Unset, n);
  } else if (k == "INCLUDE_OR_EVAL") {
    all_mixed_ = true;
  } else if (k == "CALL" || k == "METHOD_CALL" || k == "NULLSAFE_METHOD_CALL" || k == "STATIC_CALL" || k == "NEW") {
    // a variable passed where a parameter may be by reference
    const Node *args = n->node("args");
    if (k == "CALL" && is_kind(n->get("expr"), "NAME")) {
      std::string nm = lower(N(n->get("expr"))->str("name"));
      if (nm == "extract" || nm == "parse_str" || nm == "get_defined_vars") all_mixed_ = true;
    }
    bool unknown = false;
    std::vector<bool> byref = byref_args(*n, unknown);
    if (args && !args->is("CALLABLE_CONVERT")) {
      std::size_t i = 0;
      for (const Value *a : args->list()) {
        const Node *b = N(*a);
        if (b && b->is("NAMED_ARG")) b = N(b->get("expr"));
        bool ref = unknown || (i < byref.size() && byref[i]);
        ++i;
        while (b && (b->is("DIM") || b->is("PROP"))) b = b->is("DIM") ? N(b->get("expr")) : nullptr;
        if (ref && b && b->is("VAR")) {
          if (b->get("name").k == Value::Str) mix(b->str("name"));
          else all_mixed_ = true;
        }
      }
    }
  }
  for (const auto &kv : n->kids) scan(kv.second, false);
}

std::vector<bool> Scope::byref_args(const Node &n, bool &all) {
  std::vector<bool> byref;
  all = true;
  if (n.is("CALL")) {
    if (!is_kind(n.get("expr"), "NAME")) return byref;
    Ty dummy;
    const Fn *f = callee(n, &dummy);
    if (!f) return byref;
    all = false;
    for (const Param &p : f->params) byref.push_back(p.byref);
    if (!f->params.empty() && f->params.back().variadic && f->params.back().byref) all = true;
    return byref;
  }
  std::string mname;
  if (n.get("method").k == Value::Str) mname = lower(n.str("method"));
  if (n.is("NEW")) mname = "__construct";
  // a method no class of the program declares (of a class from outside it) may have one
  if (!mname.empty() && !ck_.byref_methods_.count(mname) && ck_.method_names_.count(mname)) all = false;
  return byref;
}

const Fn *Scope::callee(const Node &n, Ty *recv) {
  if (n.is("CALL")) {
    const Node *e = N(n.get("expr"));
    if (!e || !e->is("NAME")) return nullptr;
    std::string name = e->str("name");
    std::string q, fallback;
    if (e->flag("NAME_FQ")) {
      q = name;
    } else {
      std::size_t sl = name.find('\\');
      if (sl != std::string::npos) {
        auto it = ns_ ? ns_->classes.find(lower(name.substr(0, sl))) : decltype(ns_->classes.end()){};
        if (ns_ && it != ns_->classes.end()) q = it->second + name.substr(sl);
        else q = ns_ && !ns_->ns.empty() ? ns_->ns + "\\" + name : name;
      } else {
        auto it = ns_ ? ns_->functions.find(lower(name)) : decltype(ns_->functions.end()){};
        if (ns_ && it != ns_->functions.end()) q = it->second;
        else if (ns_ && !ns_->ns.empty()) {
          q = ns_->ns + "\\" + name;
          fallback = name;
        } else {
          q = name;
        }
      }
    }
    std::string lq = lower(q);
    if (ck_.ambiguous_fns_.count(lq)) return nullptr;
    auto it = ck_.functions_.find(lq);
    if (it != ck_.functions_.end()) return it->second;
    if (!fallback.empty()) {
      lq = lower(fallback);
      if (ck_.ambiguous_fns_.count(lq)) return nullptr;
      it = ck_.functions_.find(lq);
      if (it != ck_.functions_.end()) return it->second;
    }
    auto bt = ck_.builtins_.find(lq);
    return bt == ck_.builtins_.end() ? nullptr : bt->second;
  }
  if (n.is("METHOD_CALL") || n.is("NULLSAFE_METHOD_CALL")) {
    if (n.get("method").k != Value::Str) return nullptr;
    Ty r = type_of(n.get("expr"));
    if (!(r.bits & B_OBJECT) || r.classes.size() != 1) return nullptr;
    std::string cn = r.classes[0].name;
    if (lower(cn) == "static") {
      if (!cls_) return nullptr;
      cn = cls_->name;
    }
    if (ck_.ambiguous_classes_.count(lower(cn))) return nullptr;
    const ClassInfo *c = ck_.find_class(cn);
    const Fn *f = ck_.find_method(c, lower(n.str("method")));
    if (f && recv) *recv = Ty::object(r.classes[0].name, r.classes[0].exact);
    return f;
  }
  if (n.is("STATIC_CALL") || n.is("NEW")) {
    const Node *cn = N(n.get("class"));
    if (!cn || !cn->is("NAME")) return nullptr;
    std::string name = cn->str("name");
    std::string ln = lower(name);
    const ClassInfo *c = nullptr;
    std::string rname;
    if (ln == "self" || ln == "static") {
      c = cls_ && !cls_->trait ? cls_ : nullptr;
      rname = ln == "static" ? "static" : (c ? c->name : "");
    } else if (ln == "parent") {
      c = cls_ && !cls_->trait ? ck_.find_class(cls_->parent) : nullptr;
      rname = "static";
    } else {
      rname = resolve_class_name(ns_, name, cn);
      if (ck_.ambiguous_classes_.count(lower(rname))) return nullptr;
      c = ck_.find_class(rname);
    }
    if (!c) return nullptr;
    std::string m = n.is("NEW") ? "__construct" : (n.get("method").k == Value::Str ? lower(n.str("method")) : "");
    if (m.empty()) return nullptr;
    const Fn *f = ck_.find_method(c, m);
    if (f && recv) *recv = rname == "static" ? Ty::object("static") : Ty::object(c->name);
    return f;
  }
  return nullptr;
}

// The type of a method's return in terms of the receiver: static is the receiver's class.
Ty bind_static(const Ty &t, const Ty &recv) {
  if (!(t.bits & B_OBJECT)) return t;
  bool has_static = false;
  for (const Cls &c : t.classes)
    if (lower(c.name) == "static") has_static = true;
  if (!has_static) return t;
  Ty out = Ty::of(t.bits & ~B_OBJECT);
  out.elem = t.elem;
  for (const Cls &c : t.classes) {
    Ty o = lower(c.name) == "static" ? (recv.bits & B_OBJECT ? recv : Ty::of(B_OBJECT)) : Ty::object(c.name, c.exact);
    if (lower(c.name) == "static" && !recv.classes.empty()) {
      o = Ty::of(B_OBJECT);
      o.classes = recv.classes;
      for (Cls &x : o.classes) x.exact = false;
    }
    out = unite(out, o);
  }
  return out;
}

Ty arith(const Ty &a, const Ty &b, const std::string &op) {
  if (!a.bits || !b.bits) return Ty::of(0);
  // objects: operators of extensions (GMP, BcMath\Number)
  if ((a.bits | b.bits) & B_OBJECT) return Ty::mixed();
  if (op == "BINARY_ADD" && a.bits == B_ARRAY && b.bits == B_ARRAY) return Ty::of(B_ARRAY);
  if (op == "BINARY_ADD" && ((a.bits | b.bits) & B_ARRAY)) return Ty::of(B_ARRAY | B_INT | B_FLOAT);
  if (op == "BINARY_MOD") return Ty::of(B_INT);
  if ((a.bits == B_FLOAT && !(b.bits & ~(B_INT | B_FLOAT | B_BOOL | B_NULL))) ||
      (b.bits == B_FLOAT && !(a.bits & ~(B_INT | B_FLOAT | B_BOOL | B_NULL))))
    return Ty::of(B_FLOAT);
  return Ty::of(B_INT | B_FLOAT);
}

std::string Scope::key_of(const Value &v) {
  const Node *n = N(v);
  if (!n) return "";
  if (n->is("VAR") && n->get("name").k == Value::Str) return "$" + n->str("name");
  if (n->is("PROP") && n->get("prop").k == Value::Str && is_kind(n->get("expr"), "VAR") &&
      N(n->get("expr"))->get("name").k == Value::Str && N(n->get("expr"))->str("name") == "this")
    return "$this->" + n->str("prop");
  return "";
}

void Scope::guards(const Value &cond, std::vector<Narrow> &out) {
  const Node *n = N(cond);
  if (!n) return;
  auto null_const = [](const Value &x) {
    const Node *c = N(x);
    return c && c->is("CONST") && c->node("name") && lower(c->node("name")->str("name")) == "null";
  };
  if (n->is("BINARY_OP") && n->flag("BINARY_BOOL_AND")) {
    guards(n->get("left"), out);
    guards(n->get("right"), out);
    return;
  }
  if (n->is("CALL") && is_kind(n->get("expr"), "NAME") && n->node("args") && n->node("args")->list().size() == 1) {
    std::string fname = lower(N(n->get("expr"))->str("name"));
    if (!fname.empty() && fname[0] == '\\') fname = fname.substr(1);
    static const std::map<std::string, unsigned> is = {
        {"is_string", B_STRING}, {"is_int", B_INT}, {"is_integer", B_INT}, {"is_long", B_INT}, {"is_float", B_FLOAT},
        {"is_double", B_FLOAT}, {"is_bool", B_BOOL}, {"is_array", B_ARRAY}, {"is_object", B_OBJECT}, {"is_null", B_NULL},
        {"is_numeric", B_INT | B_FLOAT | B_STRING}, {"is_scalar", B_SCALAR}, {"is_callable", B_STRING | B_ARRAY | B_OBJECT},
        {"is_iterable", B_ARRAY | B_OBJECT}, {"is_resource", B_RESOURCE}, {"is_countable", B_ARRAY | B_OBJECT},
    };
    auto it = is.find(fname);
    const Value &a = *n->node("args")->list()[0];
    std::string k = key_of(a);
    if (it != is.end() && !k.empty()) out.push_back({k, Ty::of(it->second), 0});
    return;
  }
  if (n->is("INSTANCEOF")) {
    std::string k = key_of(n->get("expr"));
    const Node *cn = N(n->get("class"));
    if (k.empty() || !cn || !cn->is("NAME")) return;
    std::string ln = lower(cn->str("name"));
    if (ln == "self" || ln == "static" || ln == "parent") return;
    out.push_back({k, Ty::object(resolve_class_name(ns_, cn->str("name"), cn)), 0});
    return;
  }
  if (n->is("BINARY_OP") && (n->flag("BINARY_IS_NOT_IDENTICAL") || n->flag("BINARY_IS_IDENTICAL"))) {
    std::string k;
    if (null_const(n->get("right"))) k = key_of(n->get("left"));
    else if (null_const(n->get("left"))) k = key_of(n->get("right"));
    if (k.empty()) return;
    if (n->flag("BINARY_IS_NOT_IDENTICAL")) out.push_back({k, Ty(), B_NULL});
    else out.push_back({k, Ty::of(B_NULL), 0});
    return;
  }
  if (n->is("ISSET")) {
    std::string k = key_of(n->get("var"));
    if (!k.empty()) out.push_back({k, Ty(), B_NULL});
    return;
  }
  if (n->is("UNARY_OP") && n->flag("UNARY_BOOL_NOT")) {
    const Node *c = N(n->get("expr"));
    if (c && c->is("CALL") && is_kind(c->get("expr"), "NAME") && lower(N(c->get("expr"))->str("name")) == "is_null" &&
        c->node("args") && c->node("args")->list().size() == 1) {
      std::string k = key_of(*c->node("args")->list()[0]);
      if (!k.empty()) out.push_back({k, Ty(), B_NULL});
    }
    return;
  }
  std::string k = key_of(cond);
  if (!k.empty()) out.push_back({k, Ty(), B_NULL | B_FALSE});
}

Ty Scope::narrowed(const Ty &cur, const Narrow &g) const {
  if (g.remove) {
    if (cur.is_mixed()) return cur;
    Ty t = cur;
    t.bits &= ~g.remove;
    return t;
  }
  if (cur.is_mixed()) return g.ty;
  Ty t = cur;
  t.bits &= g.ty.bits;
  if (!(t.bits & B_ARRAY)) t.elem.reset();
  if ((t.bits & B_OBJECT) && !g.ty.classes.empty()) {
    if (cur.classes.empty()) {
      t.classes = g.ty.classes;
    } else {
      std::vector<Cls> keep;
      for (const Cls &gc : g.ty.classes)
        for (const Cls &cc : cur.classes)
          if (lower(cc.name) == "static" || ck_.maybe_compatible(cc, gc.name) || ck_.maybe_compatible(gc, cc.name)) {
            keep.push_back(ck_.is_sub(cc.name, gc.name) == 1 ? cc : gc);
            break;
          }
      t.classes = keep;
      if (keep.empty()) t.bits &= ~B_OBJECT;
    }
  }
  if (!(t.bits & B_OBJECT)) t.classes.clear();
  return t;
}

// The variables and properties of $this that CODE may change.
void Scope::writes(const Value &v, std::set<std::string> &out) {
  const Node *n = N(v);
  if (!n) return;
  auto target = [&](const Value &t) {
    const Node *b = N(t);
    while (b && b->is("DIM")) b = N(b->get("expr"));
    if (!b) return;
    Value bv;
    bv.k = Value::Node_;
    bv.n = std::shared_ptr<Node>(std::shared_ptr<Node>(), const_cast<Node *>(b));
    std::string k = key_of(bv);
    if (!k.empty()) out.insert(k);
    if (b->is("ARRAY"))
      for (const Value *ev : b->list())
        if (const Node *el = N(*ev)) {
          Value tv = el->get("value");
          const Node *x = N(tv);
          while (x && x->is("DIM")) x = N(x->get("expr"));
          if (x && x->is("VAR") && x->get("name").k == Value::Str) out.insert("$" + x->str("name"));
        }
  };
  const std::string &k = n->kind;
  if (k == "ASSIGN" || k == "ASSIGN_OP" || k == "ASSIGN_REF" || k == "PRE_INC" || k == "PRE_DEC" || k == "POST_INC" ||
      k == "POST_DEC" || k == "UNSET") {
    target(n->get("var"));
    if (k == "ASSIGN_REF") target(n->get("expr"));
  } else if (k == "FOREACH") {
    target(is_kind(n->get("value"), "REF") ? N(n->get("value"))->get("var") : n->get("value"));
    target(n->get("key"));
  } else if (k == "CATCH") {
    target(n->get("var"));
  } else if (k == "CALL" || k == "METHOD_CALL" || k == "NULLSAFE_METHOD_CALL" || k == "STATIC_CALL" || k == "NEW") {
    bool all = false;
    std::vector<bool> refs = byref_args(*n, all);
    std::size_t i = 0;
    if (const Node *args = n->node("args"))
      if (!args->is("CALLABLE_CONVERT"))
        for (const Value *a : args->list()) {
          const Node *an = N(*a);
          bool ref = all || (i < refs.size() && refs[i]);
          ++i;
          if (!ref) continue;
          if (an && an->is("NAMED_ARG")) target(an->get("expr"));
          else if (an && (an->is("VAR") || an->is("DIM") || an->is("PROP"))) target(*a);
        }
  } else if (k == "CLOSURE") {
    if (const Node *u = n->node("uses"))
      for (const Value *uv : u->list())
        if (N(*uv)->flag("CLOSURE_USE_REF")) out.insert("$" + N(*uv)->str("name"));
    return;
  } else if (k == "FUNC_DECL" || k == "CLASS" || k == "ARROW_FUNC") {
    return;
  } else if (k == "GLOBAL" || k == "STATIC") {
    target(n->get("var"));
  }
  for (const auto &kv : n->kids) writes(kv.second, out);
}

void Scope::walk_under(const Value &cond, const Value &code) {
  std::vector<Narrow> gs;
  guards(cond, gs);
  std::size_t mark = narrow_.size();
  auto drop = [&](const std::set<std::string> &w) {
    for (std::size_t i = narrow_.size(); i-- > mark;)
      if (w.count(narrow_[i].key)) narrow_.erase(narrow_.begin() + static_cast<long>(i));
  };
  for (Narrow &g : gs) narrow_.push_back(g);
  const Node *list = N(code);
  if (gs.empty() || !list || !list->is("STMT_LIST")) {
    std::set<std::string> w;
    if (!gs.empty()) writes(code, w);
    drop(w);
    check_walk(code);
  } else {
    // in order: a statement that changes a variable ends what the condition tells of it, after the value it assigns
    // when it is an assignment `$x = EXPR` (EXPR not changing $x)
    for (const Value *sv : list->list()) {
      std::set<std::string> w;
      writes(*sv, w);
      const Node *st = N(*sv);
      std::string k;
      if (st && (st->is("ASSIGN") || st->is("ASSIGN_OP"))) {
        k = key_of(st->get("var"));
        std::set<std::string> rw;
        writes(st->get("expr"), rw);
        if (!k.empty() && !rw.count(k)) w.erase(k);
        else k.clear();
      }
      if (st && st->is("IF") && !st->list().empty() && N(*st->list()[0])) {
        // an if's first condition runs before its statements
        const Node &first = *N(*st->list()[0]);
        check_walk(first.get("cond"));
        drop(w);
        walk_under(first.get("cond"), first.get("stmts"));
        auto elems = st->list();
        for (std::size_t i = 1; i < elems.size(); ++i) check_walk(*elems[i]);
        continue;
      }
      drop(w);
      check_walk(*sv);
      if (!k.empty()) drop({k});
    }
  }
  narrow_.resize(std::min(narrow_.size(), mark));
}

Ty Scope::type_of(const Value &v) {
  switch (v.k) {
    case Value::Null: return Ty::of(0);
    case Value::Int: return Ty::of(B_INT);
    case Value::Float: return Ty::of(B_FLOAT);
    case Value::Str: return Ty::of(B_STRING);
    default: break;
  }
  const Node &n = *v.n;
  const std::string &k = n.kind;
  if (!narrow_.empty() && (k == "VAR" || k == "PROP")) {
    std::string key = key_of(v);
    if (!key.empty()) {
      // the narrowings of KEY, applied in order to its type without them
      std::vector<const Narrow *> mine;
      for (const Narrow &g : narrow_)
        if (g.key == key) mine.push_back(&g);
      if (!mine.empty()) {
        std::vector<Narrow> save;
        save.swap(narrow_);
        Ty t = type_of(v);
        narrow_.swap(save);
        for (const Narrow *g : mine) t = narrowed(t, *g);
        return t;
      }
    }
  }
  if (k == "VAR") {
    if (n.get("name").k != Value::Str) return Ty::mixed();
    return var_type(n.str("name"));
  }
  if (k == "CONST") {
    const Node *nm = n.node("name");
    if (!nm) return Ty::mixed();
    std::string name = nm->str("name");
    std::string ln = lower(name);
    if (ln == "null") return Ty::of(B_NULL);
    if (ln == "true") return Ty::of(B_TRUE);
    if (ln == "false") return Ty::of(B_FALSE);
    if (ln == "php_int_max" || ln == "php_int_min" || ln == "php_int_size") return Ty::of(B_INT);
    std::string bare = !name.empty() && name[0] == '\\' ? name.substr(1) : name;
    auto it = ck_.constants_.find(bare);
    if (it != ck_.constants_.end() && bare.find('\\') == std::string::npos) return it->second;
    return Ty::mixed();
  }
  if (k == "MAGIC_CONST") return Ty::of(n.flag("MAGIC_LINE") ? B_INT : B_STRING);
  if (k == "CLASS_NAME") return Ty::of(B_STRING);
  if (k == "CLASS_CONST") {
    const Node *cn = N(n.get("class"));
    if (n.get("const").k == Value::Str && lower(n.str("const")) == "class") return Ty::of(B_STRING);
    if (!cn || !cn->is("NAME") || n.get("const").k != Value::Str) return Ty::mixed();
    std::string ln = lower(cn->str("name"));
    const ClassInfo *c = ln == "self" || ln == "static" ? cls_ : ck_.find_class(resolve_class_name(ns_, cn->str("name"), cn));
    if (!c || ln == "static") return Ty::mixed();
    auto it = c->consts.find(n.str("const"));
    if (it != c->consts.end() && c->final_ && !it->second.bits) return Ty::mixed();
    return it != c->consts.end() && (c->final_ || (it->second.bits & B_OBJECT)) ? it->second : Ty::mixed();
  }
  if (k == "ARRAY") {
    Ty e;
    for (const Value *ev : n.list()) {
      const Node *el = N(*ev);
      if (!el) continue;
      if (el->is("UNPACK")) return Ty::of(B_ARRAY);
      e = unite(e, type_of(el->get("value")));
    }
    return Ty::array(e);
  }
  if (k == "ENCAPS_LIST") return Ty::of(B_STRING);
  if (k == "SHELL_EXEC") return Ty::of(B_STRING | B_FALSE | B_NULL);
  if (k == "BINARY_OP") {
    std::string op = n.flag_text();
    if (op == "BINARY_CONCAT") return Ty::of(B_STRING);
    if (op == "BINARY_BOOL_AND" || op == "BINARY_BOOL_OR" || op == "BINARY_BOOL_XOR" || op.compare(0, 10, "BINARY_IS_") == 0)
      return Ty::of(B_BOOL);
    if (op == "BINARY_SPACESHIP" || op == "BINARY_SHIFT_LEFT" || op == "BINARY_SHIFT_RIGHT") return Ty::of(B_INT);
    Ty a = type_of(n.get("left")), b = type_of(n.get("right"));
    if (op == "BINARY_COALESCE") {
      Ty l = a;
      l.bits &= ~B_NULL;
      return unite(l, b);
    }
    if (op == "BINARY_BITWISE_OR" || op == "BINARY_BITWISE_AND" || op == "BINARY_BITWISE_XOR")
      return a.bits == B_STRING && b.bits == B_STRING ? Ty::of(B_STRING) : Ty::of(B_INT | ((a.bits & b.bits & B_STRING) ? unsigned(B_STRING) : 0u));
    if (op == "BINARY_ADD" || op == "BINARY_SUB" || op == "BINARY_MUL" || op == "BINARY_DIV" || op == "BINARY_MOD" ||
        op == "BINARY_POW")
      return arith(a, b, op);
    return Ty::mixed();
  }
  if (k == "UNARY_OP") {
    std::string op = n.flag_text();
    if (op == "UNARY_BOOL_NOT") return Ty::of(B_BOOL);
    Ty a = type_of(n.get("expr"));
    if (op == "UNARY_SILENCE") return a;
    if (op == "UNARY_BITWISE_NOT") return a.bits == B_STRING ? Ty::of(B_STRING) : Ty::of(unsigned(B_INT) | (a.bits & B_STRING));
    if (a.bits == B_INT && op == "UNARY_PLUS") return a;
    if (a.bits == B_FLOAT) return a;
    return Ty::of(B_INT | B_FLOAT);
  }
  if (k == "CAST") {
    std::string f = n.flag_text();
    if (f == "TYPE_NULL") return Ty::of(B_NULL);
    if (f == "TYPE_BOOL") return Ty::of(B_BOOL);
    if (f == "TYPE_LONG") return Ty::of(B_INT);
    if (f == "TYPE_DOUBLE") return Ty::of(B_FLOAT);
    if (f == "TYPE_STRING") return Ty::of(B_STRING);
    if (f == "TYPE_ARRAY") return Ty::of(B_ARRAY);
    if (f == "TYPE_OBJECT") return Ty::of(B_OBJECT);
    return Ty::mixed();
  }
  if (k == "ISSET" || k == "EMPTY" || k == "INSTANCEOF") return Ty::of(B_BOOL);
  if (k == "CONDITIONAL") {
    if (n.get("true").is_null()) {
      Ty a = type_of(n.get("cond"));
      return unite(a, type_of(n.get("false")));
    }
    return unite(type_of(n.get("true")), type_of(n.get("false")));
  }
  if (k == "MATCH") {
    Ty t;
    if (const Node *arms = n.node("stmts"))
      for (const Value *av : arms->list())
        if (const Node *a = N(*av)) t = unite(t, type_of(a->get("expr")));
    return t;
  }
  if (k == "ASSIGN") {
    auto it = var_docs_.find(&n);
    if (it != var_docs_.end()) return it->second.first;
    return type_of(n.get("expr"));
  }
  if (k == "ASSIGN_OP") {
    std::string op = n.flag_text();
    Ty a = type_of(n.get("var")), b = type_of(n.get("expr"));
    if (op == "BINARY_CONCAT") return Ty::of(B_STRING);
    if (op == "BINARY_COALESCE") return unite(a, b);
    if (op == "BINARY_ADD" || op == "BINARY_SUB" || op == "BINARY_MUL" || op == "BINARY_DIV" || op == "BINARY_MOD" ||
        op == "BINARY_POW")
      return arith(a, b, op);
    if (op == "BINARY_SHIFT_LEFT" || op == "BINARY_SHIFT_RIGHT") return Ty::of(B_INT);
    return Ty::mixed();
  }
  if (k == "PRE_INC" || k == "PRE_DEC" || k == "POST_INC" || k == "POST_DEC") {
    Ty a = type_of(n.get("var"));
    if (a.bits == B_FLOAT) return a;
    if (!(a.bits & ~(B_INT | B_FLOAT | B_NULL))) return Ty::of(B_INT | B_FLOAT);
    return Ty::mixed();
  }
  if (k == "ASSIGN_REF") return type_of(n.get("expr"));
  if (k == "CLOSURE" || k == "ARROW_FUNC") return Ty::object("Closure", true);
  if (k == "PRINT") return Ty::of(B_INT);
  if (k == "EXIT" || k == "THROW") return Ty::of(0);
  if (k == "CLONE") return type_of(n.get("expr"));
  if (k == "NEW") {
    const Node *cn = N(n.get("class"));
    if (!cn) return Ty::of(B_OBJECT);
    if (cn->is("CLASS")) return Ty::of(B_OBJECT);
    if (!cn->is("NAME")) return Ty::of(B_OBJECT);
    std::string ln = lower(cn->str("name"));
    if (ln == "static") return cls_ && !cls_->trait ? Ty::object("static") : Ty::of(B_OBJECT);
    if (ln == "self") return cls_ && !cls_->trait ? Ty::object(cls_->name, true) : Ty::of(B_OBJECT);
    if (ln == "parent") return cls_ && !cls_->parent.empty() ? Ty::object(cls_->parent, true) : Ty::of(B_OBJECT);
    std::string q = resolve_class_name(ns_, cn->str("name"), cn);
    return Ty::object(q, !ck_.ambiguous_classes_.count(lower(q)));
  }
  if (k == "CALL" || k == "METHOD_CALL" || k == "NULLSAFE_METHOD_CALL" || k == "STATIC_CALL") {
    if (const Node *args = n.node("args"); args && args->is("CALLABLE_CONVERT")) return Ty::object("Closure", true);
    Ty recv;
    const Fn *f = callee(n, &recv);
    if (!f) return Ty::mixed();
    Ty t = bind_static(f->ret, recv);
    if (k == "NULLSAFE_METHOD_CALL") t = unite(t, Ty::of(B_NULL));
    return t;
  }
  if (k == "PROP" || k == "NULLSAFE_PROP" || k == "STATIC_PROP") {
    bool is_static = k == "STATIC_PROP", nullable = false;
    if (n.get("prop").k != Value::Str) return Ty::mixed();
    const ClassInfo *c = nullptr;
    if (is_static) {
      const Node *cn = N(n.get("class"));
      if (!cn || !cn->is("NAME")) return Ty::mixed();
      std::string ln = lower(cn->str("name"));
      c = ln == "self" || ln == "static" ? cls_ : ln == "parent" ? (cls_ ? ck_.find_class(cls_->parent) : nullptr)
                                                                  : ck_.find_class(resolve_class_name(ns_, cn->str("name"), cn));
    } else {
      Ty r = type_of(n.get("expr"));
      if (!(r.bits & B_OBJECT) || r.classes.size() != 1) return Ty::mixed();
      if (r.bits != B_OBJECT) nullable = true;
      std::string cn = lower(r.classes[0].name) == "static" ? (cls_ ? cls_->name : "") : r.classes[0].name;
      if (ck_.ambiguous_classes_.count(lower(cn))) return Ty::mixed();
      c = ck_.find_class(cn);
    }
    if (!c || ck_.find_method(c, "__get")) return Ty::mixed();
    const Prop *p = ck_.find_prop(c, n.str("prop"), is_static);
    if (!p || !p->has) return Ty::mixed();
    Ty t = p->ty;
    if (k == "NULLSAFE_PROP" || nullable) t = unite(t, Ty::of(B_NULL));
    return bind_static(t, Ty::of(B_OBJECT));
  }
  if (k == "DIM") {
    Ty b = type_of(n.get("expr"));
    if (b.is_mixed()) return b;
    Ty out;
    if (b.bits & B_ARRAY) out = unite(out, b.elem ? *b.elem : Ty::mixed());
    if (b.bits & B_STRING) out = unite(out, Ty::of(B_STRING));
    if (b.bits & B_OBJECT) out = Ty::mixed();
    if (b.bits & (B_NULL | B_BOOL | B_INT | B_FLOAT | B_RESOURCE)) out = unite(out, Ty::of(B_NULL));
    return out;
  }
  if (k == "INCLUDE_OR_EVAL" || k == "YIELD" || k == "YIELD_FROM") return Ty::mixed();
  return Ty::mixed();
}

void Scope::run(const Value &body) {
  // the parameters
  if (fn_) {
    for (const Param &p : fn_->params) {
      Ty t = p.has_doc ? p.doc : p.native;
      if (p.has_doc && p.has_native) {
        // the PHPDoc must be one of the native type's values
        Ty in = ck_.pass(p.doc, p.native, Checker::Strict);
        if (!in.bits && p.doc.bits)
          ck_.error(fi_, fn_->node->line, fn_->name + "(): PHPDoc type " + p.doc_text + " of parameter $" + p.name +
                                              " is not a subtype of its native type " + p.native_text);
      }
      if (p.variadic) t = Ty::array(t);
      if (p.byref) t = Ty::mixed();
      vars_[p.name] = t;
    }
    if (fn_->node && fn_->node->is("CLOSURE"))
      if (const Node *u = fn_->node->node("uses"))
        for (const Value *uv : u->list()) {
          std::string nm = N(*uv)->str("name");
          vars_[nm] = N(*uv)->flag("CLOSURE_USE_REF") || !parent_ ? Ty::mixed() : parent_->var_type(nm);
          if (N(*uv)->flag("CLOSURE_USE_REF")) fixed_.insert(nm);
        }
  }
  if (main_ && fi_ == 0) {
    vars_["argv"] = Ty::array(Ty::of(B_STRING));
    vars_["argc"] = Ty::of(B_INT);
  }
  scan(body, false);
  // the fixpoint of the assignments (flow-insensitive: a variable is any of what is assigned to it)
  std::map<std::string, Ty> init = vars_;
  // a variable read before an assignment is null: a variable assigned only in a loop keeps null too (flow-insensitive)
  for (const Site &s : sites_)
    if (!fixed_.count(s.var) && !init.count(s.var)) vars_[s.var] = Ty::of(B_NULL);
  // the top-level code of a file other than the entry runs in the scope of the code that includes it
  if (main_ && fi_ != 0) {
    for (const Site &s : sites_) mix(s.var);
  }
  int rounds = 0;
  for (;;) {
    bool changed = false;
    std::set<std::string> moved;
    for (const Site &s : sites_) {
      if (fixed_.count(s.var)) continue;
      Ty t;
      switch (s.k) {
        case Site::Assign: {
          auto it = var_docs_.find(s.n);
          t = it != var_docs_.end() ? it->second.first : type_of(s.n->get("expr"));
          break;
        }
        case Site::AssignOp:
        case Site::IncDec: {
          Value nv;
          nv.k = Value::Node_;
          nv.n = std::shared_ptr<Node>(std::shared_ptr<Node>(), const_cast<Node *>(s.n));
          t = type_of(nv);
          break;
        }
        case Site::Dim: {
          Ty cur = vars_[s.var];
          t = Ty::of(B_ARRAY);
          if (cur.bits & B_STRING) t.bits |= B_STRING;
          if (cur.bits & B_OBJECT) {
            t.bits |= B_OBJECT;
            t.classes = cur.classes;
          }
          break;
        }
        case Site::ForeachVal: {
          auto it = var_docs_.find(s.n);
          if (it != var_docs_.end()) {
            t = it->second.first;
            break;
          }
          Ty a = type_of(s.n->get("expr"));
          t = a.bits == B_ARRAY && a.elem ? *a.elem : Ty::mixed();
          break;
        }
        case Site::ForeachKey: {
          Ty a = type_of(s.n->get("expr"));
          t = a.bits == B_ARRAY ? Ty::of(B_INT | B_STRING) : Ty::mixed();
          break;
        }
        case Site::Catch: {
          t = Ty::of(B_OBJECT);
          if (const Node *cl = s.n->node("class"))
            for (const Value *cv : cl->list()) {
              const Node *c = N(*cv);
              t.classes.push_back({resolve_class_name(ns_, c->str("name"), c), false});
            }
          break;
        }
        case Site::Unset: t = Ty::of(B_NULL); break;
        case Site::Destructure:
        case Site::Docvar: t = Ty::mixed(); break;
      }
      Ty &cur = vars_[s.var];
      Ty u = unite(cur, t);
      if (!same(u, cur)) {
        cur = u;
        changed = true;
        moved.insert(s.var);
      }
    }
    if (!changed) break;
    if (++rounds > 8) {
      for (const std::string &v : moved) mix(v);
      break;
    }
  }
  check_walk(body);
}

void Scope::check_assign_prop(const Node &assign, const Ty &val) {
  const Node *t = N(assign.get("var"));
  if (!t || t->get("prop").k != Value::Str) return;
  const ClassInfo *c = nullptr;
  bool is_static = t->is("STATIC_PROP");
  if (is_static) {
    const Node *cn = N(t->get("class"));
    if (!cn || !cn->is("NAME")) return;
    std::string ln = lower(cn->str("name"));
    c = ln == "self" || ln == "static" ? cls_ : ln == "parent" ? (cls_ ? ck_.find_class(cls_->parent) : nullptr)
                                                                : ck_.find_class(resolve_class_name(ns_, cn->str("name"), cn));
  } else if (t->is("PROP")) {
    Ty r = type_of(t->get("expr"));
    if (!(r.bits & B_OBJECT) || r.classes.size() != 1) return;
    std::string cn = lower(r.classes[0].name) == "static" ? (cls_ ? cls_->name : "") : r.classes[0].name;
    if (ck_.ambiguous_classes_.count(lower(cn))) return;
    c = ck_.find_class(cn);
  }
  if (!c || c->trait || ck_.find_method(c, "__set")) return;
  const Prop *p = ck_.find_prop(c, t->str("prop"), is_static);
  if (!p || !p->has) return;
  if (!val.bits || val.is_mixed()) return;
  std::string head = "Cannot assign " + ck_.show(val) + " to property " + c->name + "::$" + t->str("prop") + " of type ";
  // the native coercion, then the PHPDoc
  Ty r = val;
  if (p->has_native) {
    r = ck_.pass(val, p->native, strict() ? Checker::Strict : Checker::Weak);
    if (!r.bits) {
      ck_.error(fi_, assign.line, head + p->native_text);
      return;
    }
  }
  if (p->has_doc && !ck_.pass(r, p->doc, Checker::Doc_).bits) ck_.error(fi_, assign.line, head + p->doc_text + " (PHPDoc)");
}

void Scope::check_call(const Node &call, const Fn *f, const Ty *recv) {
  const Node *args = call.node("args");
  if (!args || args->is("CALLABLE_CONVERT")) return;
  // Closure::__invoke takes the closure's parameters
  if (f->builtin && lower(f->name) == "closure::__invoke") return;
  Checker::Mode mode = strict() ? Checker::Strict : (f->builtin ? Checker::WeakBuiltin : Checker::Weak);
  std::size_t npos = 0;
  bool unpack = false, named = false;
  std::vector<bool> given(f->params.size(), false);
  auto check_arg = [&](std::size_t i, const Param &p, const Value &a) {
    if (p.byref) return;
    Ty v = type_of(a);
    if (!v.bits || v.is_mixed()) return;
    std::string head = f->name + "(): Argument #" + std::to_string(i + 1) + " ($" + p.name + ") must be of type ";
    Ty e = p.native;
    if (recv) e = bind_static(e, *recv);
    Ty r = v;
    if (p.has_native) {
      r = ck_.pass(v, e, mode);
      if (!r.bits) {
        ck_.error(fi_, call.line, head + p.native_text + ", " + ck_.show(v) + " given");
        return;
      }
    }
    if (p.has_doc) {
      Ty d = recv ? bind_static(p.doc, *recv) : p.doc;
      if (!ck_.pass(r, d, Checker::Doc_).bits) ck_.error(fi_, call.line, head + p.doc_text + " (PHPDoc), " + ck_.show(v) + " given");
    }
  };
  for (const Value *a : args->list()) {
    const Node *an = N(*a);
    if (an && an->is("UNPACK")) {
      unpack = true;
      break;
    }
    if (an && an->is("NAMED_ARG")) {
      named = true;
      std::string nm = an->str("name");
      bool found = false;
      for (std::size_t i = 0; i < f->params.size(); ++i)
        if (f->params[i].name == nm && !f->params[i].variadic) {
          found = true;
          given[i] = true;
          check_arg(i, f->params[i], an->get("expr"));
        }
      bool variadic = !f->params.empty() && f->params.back().variadic;
      if (!found && !variadic) ck_.error(fi_, call.line, "Unknown named parameter $" + nm);
      continue;
    }
    if (named) break;
    if (npos < f->params.size()) {
      given[npos] = true;
      check_arg(npos, f->params[npos], *a);
    } else if (!f->params.empty() && f->params.back().variadic) {
      check_arg(f->params.size() - 1, f->params.back(), *a);
    }
    ++npos;
  }
  if (unpack) return;
  std::size_t required = 0;
  for (std::size_t i = 0; i < f->params.size(); ++i)
    if (!f->params[i].optional) required = i + 1;
  bool missing = false;
  for (std::size_t i = 0; i < required; ++i)
    if (!given[i] && !f->params[i].optional) missing = true;
  if (missing) {
    bool exact = true;
    for (const Param &p : f->params)
      if (p.optional) exact = false;
    if (f->builtin)
      ck_.error(fi_, call.line, f->name + "() expects " + (exact ? "exactly " : "at least ") + std::to_string(required) +
                                    " argument" + (required == 1 ? "" : "s") + ", " + std::to_string(npos) + " given");
    else
      ck_.error(fi_, call.line, "Too few arguments to function " + f->name + "(), " + std::to_string(npos) + " passed and " +
                                    (exact ? "exactly " : "at least ") + std::to_string(required) + " expected");
  }
  bool variadic = !f->params.empty() && f->params.back().variadic;
  if (f->builtin && !variadic && npos > f->params.size()) {
    bool exact = true;
    for (const Param &p : f->params)
      if (p.optional) exact = false;
    ck_.error(fi_, call.line, f->name + "() expects " + (exact ? "exactly " : "at most ") + std::to_string(f->params.size()) +
                                  " argument" + (f->params.size() == 1 ? "" : "s") + ", " + std::to_string(npos) + " given");
  }
}

void Scope::check_walk(const Value &v) {
  const Node *n = N(v);
  if (!n) return;
  const std::string &k = n->kind;
  if (k == "FUNC_DECL" || k == "CLOSURE" || k == "ARROW_FUNC") {
    const Fn *f = ck_.fn_of_.at(n);
    auto nsit = ck_.ns_of_.find(n);
    Scope s(ck_, fi_, f, f->cls, nsit != ck_.ns_of_.end() ? nsit->second : ns_, k == "FUNC_DECL" ? nullptr : this,
            false);
    s.run(n->get("stmts"));
    return;
  }
  if (k == "CLASS") {
    const ClassInfo *c = ck_.class_of_.at(n);
    check_walk(n->get("args"));
    if (const Node *st = n->node("stmts"))
      for (const Value *mv : st->list()) {
        const Node *m = N(*mv);
        if (!m || !m->is("METHOD")) continue;
        const Fn *f = ck_.fn_of_.at(m);
        Scope s(ck_, fi_, f, c, ns_, nullptr, false);
        s.run(m->get("stmts"));
      }
    return;
  }
  if (k == "NAMESPACE") {
    // the code after it (or in its braces) resolves names in it
    auto it = ck_.ns_stmt_.find(n);
    if (it != ck_.ns_stmt_.end()) {
      if (n->node("stmts")) {
        const NsCtx *save = ns_;
        ns_ = it->second;
        check_walk(n->get("stmts"));
        ns_ = save;
        return;
      }
      ns_ = it->second;
    }
  }
  if (k == "CALL" || k == "METHOD_CALL" || k == "NULLSAFE_METHOD_CALL" || k == "STATIC_CALL" || k == "NEW") {
    Ty recv;
    if (const Fn *f = callee(*n, &recv)) check_call(*n, f, recv.bits ? &recv : nullptr);
  } else if (k == "RETURN" && fn_ && !fn_->generator) {
    const Value &e = n->get("expr");
    if (!e.is_null()) {
      Ty v = type_of(e);
      if (v.bits && !v.is_mixed()) {
        Ty r = v;
        if (fn_->has_native_ret) {
          r = ck_.pass(v, fn_->native_ret, fn_->strict ? Checker::Strict : Checker::Weak);
          if (!r.bits)
            ck_.error(fi_, n->line, fn_->name + "(): Return value must be of type " + fn_->native_ret_text + ", " + ck_.show(v) +
                                        " returned");
        }
        if (r.bits && fn_->has_doc_ret && !ck_.pass(r, fn_->ret, Checker::Doc_).bits)
          ck_.error(fi_, n->line, fn_->name + "(): Return value must be of type " + fn_->doc_ret_text + " (PHPDoc), " +
                                      ck_.show(v) + " returned");
      }
    }
  } else if (k == "ASSIGN") {
    const Node *t = N(n->get("var"));
    if (t && (t->is("PROP") || t->is("STATIC_PROP"))) check_assign_prop(*n, type_of(n->get("expr")));
    auto it = var_docs_.find(n);
    if (it != var_docs_.end()) {
      Ty v = type_of(n->get("expr"));
      if (v.bits && !v.is_mixed() && !ck_.pass(v, it->second.first, Checker::Doc_).bits)
        ck_.error(fi_, n->line, ck_.show(v) + " assigned to $" + t->str("name") + " of @var type " + it->second.second);
    }
  }
  if (k == "IF_ELEM" && !n->get("cond").is_null()) {
    check_walk(n->get("cond"));
    walk_under(n->get("cond"), n->get("stmts"));
    return;
  }
  if (k == "BINARY_OP" && n->flag("BINARY_BOOL_AND")) {
    check_walk(n->get("left"));
    walk_under(n->get("left"), n->get("right"));
    return;
  }
  if (k == "CONDITIONAL" && !n->get("true").is_null()) {
    check_walk(n->get("cond"));
    walk_under(n->get("cond"), n->get("true"));
    check_walk(n->get("false"));
    return;
  }
  if (k == "ARROW_FUNC") return;
  for (const auto &kv : n->kids) check_walk(kv.second);
}

void Checker::check(int fi) {
  File &f = files[fi];
  Scope s(*this, fi, nullptr, nullptr, &f.nss.front(), nullptr, true);
  Value body;
  body.k = Value::Node_;
  body.n = f.tree;
  s.run(body);
}

// ---- main -----------------------------------------------------------------------------------------------------------

int run_dumper(const std::vector<std::string> &files, std::string &out) {
  const char *php = std::getenv("PHP");
  if (!php || !*php) php = "php";
  const char *dumper = std::getenv("PHPFE_AST_DUMP");
  if (!dumper || !*dumper) dumper = PHPFE_AST_DUMP;
  int fds[2];
  if (pipe(fds) != 0) return -1;
  pid_t pid = fork();
  if (pid < 0) return -1;
  if (pid == 0) {
    dup2(fds[1], 1);
    close(fds[0]);
    close(fds[1]);
    std::vector<char *> argv;
    argv.push_back(const_cast<char *>(php));
    argv.push_back(const_cast<char *>("-d"));
    argv.push_back(const_cast<char *>("display_errors=stderr"));
    argv.push_back(const_cast<char *>(dumper));
    argv.push_back(const_cast<char *>("--check"));
    for (const std::string &f : files) argv.push_back(const_cast<char *>(f.c_str()));
    argv.push_back(nullptr);
    execvp(php, argv.data());
    std::fprintf(stderr, "php_check: cannot run %s: %s\n", php, std::strerror(errno));
    _exit(127);
  }
  close(fds[1]);
  char buf[65536];
  ssize_t n;
  while ((n = read(fds[0], buf, sizeof buf)) > 0) out.append(buf, static_cast<std::size_t>(n));
  close(fds[0]);
  int st = 0;
  if (waitpid(pid, &st, 0) < 0) return -1;
  return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

}  // namespace
}  // namespace php

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s prog.php [lib.php ...]\n", argv[0]);
    return 2;
  }
  // --vendor: check the files of vendor/ directories too (by default they declare, as in PHPStan, where the analysed
  // paths are the program's own)
  bool vendor = false;
  int first = 1;
  if (std::strcmp(argv[1], "--vendor") == 0) {
    vendor = true;
    first = 2;
  }
  std::vector<std::string> names;
  if (argc == first + 2 && std::strcmp(argv[first], "--files") == 0) {
    FILE *in = std::fopen(argv[first + 1], "r");
    if (!in) {
      std::fprintf(stderr, "php_check: cannot read %s\n", argv[first + 1]);
      return 1;
    }
    char line[8192];
    while (std::fgets(line, sizeof line, in)) {
      std::string l(line);
      while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
      if (!l.empty()) names.push_back(l);
    }
    std::fclose(in);
  } else {
    names.assign(argv + first, argv + argc);
  }
  if (names.empty()) {
    std::fprintf(stderr, "usage: %s [--vendor] prog.php [lib.php ...] | [--vendor] --files LIST\n", argv[0]);
    return 2;
  }
  php::Checker ck;
  try {
    for (std::size_t b = 0; b < names.size(); b += 400) {
      std::vector<std::string> batch(names.begin() + static_cast<long>(b),
                                     names.begin() + static_cast<long>(std::min(names.size(), b + 400)));
      std::string text;
      int st = php::run_dumper(batch, text);
      if (st != 0 && st != 1) {
        std::fprintf(stderr, "php_check: no PHP parser (php with the php-ast extension, see php_ast_dump.php)\n");
        return 1;
      }
      // a file PHP does not parse: its message is on stderr, and the compilation of the program reports it
      std::vector<php::Value> vals = php::read_values(text);
      for (std::size_t i = 0; i + 2 < vals.size(); i += 3) {
        if (!vals[i + 1].is_node()) continue;
        php::File f;
        f.name = vals[i].s;
        f.tree = vals[i + 1].n;
        if (vals[i + 2].is_node())
          for (const auto &kv : vals[i + 2].n->kids) {
            if (!kv.second.is_node()) continue;
            const php::Node &d = *kv.second.n;
            const std::string &text = d.get("text").s;
            if (d.is("DOC")) {
              f.docs[d.line].push_back(text);
            } else if (text.find("@phpstan-ignore-next-line") != std::string::npos) {
              f.ignored.insert(d.line + 1);
            } else if (text.find("@phpstan-ignore-line") != std::string::npos) {
              f.ignored.insert(d.line);
            } else {
              // @phpstan-ignore ID: its line, or the next when the comment is on a line of its own
              f.ignored.insert(d.get("own").i ? d.line + 1 : d.line);
            }
          }
        ck.files.push_back(std::move(f));
      }
    }
    ck.load_builtins();
    for (std::size_t i = 0; i < ck.files.size(); ++i) ck.collect(static_cast<int>(i));
    ck.finalize();
    for (std::size_t i = 0; i < ck.files.size(); ++i)
      if (vendor || ck.files[i].name.find("/vendor/") == std::string::npos) ck.check(static_cast<int>(i));
  } catch (const std::exception &e) {
    std::fprintf(stderr, "php_check: %s\n", e.what());
    return 1;
  }
  std::stable_sort(ck.errors.begin(), ck.errors.end(), [](const php::Error &a, const php::Error &b) {
    return a.file != b.file ? a.file < b.file : a.line < b.line;
  });
  std::set<std::string> seen;
  ck.errors.erase(std::remove_if(ck.errors.begin(), ck.errors.end(),
                                 [&](const php::Error &e) { return ck.files[e.file].ignored.count(e.line) > 0; }),
                  ck.errors.end());
  for (const php::Error &e : ck.errors) {
    std::string line = ck.files[e.file].name + ":" + std::to_string(e.line) + ": type error: " + e.msg;
    if (seen.insert(line).second) std::fprintf(stderr, "%s\n", line.c_str());
  }
  if (!ck.errors.empty()) return 4;
  return 0;
}
