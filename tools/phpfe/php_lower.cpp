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

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <stdexcept>
#include <map>
#include <memory>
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
  int64_t byref;  // bit I: argument I by reference
};

const std::map<std::string, BuiltinInfo> &builtins() {
  static const std::map<std::string, BuiltinInfo> table = [] {
    std::map<std::string, BuiltinInfo> t;
    int id = 0;
#define BUILTIN(ID, name, mn, mx, br) t[name] = BuiltinInfo{id++, mn, mx, br};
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
// A variable the function holds in its frame ($x; not $$x or $GLOBALS).
bool is_cv(const Value &v) {
  return is_kind(v, "VAR") && v.n->get("name").k == Value::Str && v.n->get("name").s != "GLOBALS";
}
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

// PHP's predefined constants (php_constants.inc), folded where they are named.
struct PhpConst {
  const char *name;
  char kind;  // L D S B N
  long long l;
  double d;
  const char *s;
  std::size_t len;
};
const PhpConst *php_constant(const std::string &name) {
  static const std::map<std::string, PhpConst> table = [] {
    std::map<std::string, PhpConst> t;
#define L(v) 'L', (v), 0.0, "", 0
#define D(v) 'D', 0, (v), "", 0
#define S(v) 'S', 0, 0.0, v, sizeof(v) - 1
#define B(v) 'B', (v), 0.0, "", 0
#define N(v) 'N', 0, 0.0, "", 0
#define CONST(name, kind, v) t[name] = PhpConst{name, kind(v)};
#include "php_constants.inc"
#undef CONST
#undef L
#undef D
#undef S
#undef B
#undef N
    return t;
  }();
  // PHP_SAPI is "cli-server" in a program run with --serve: looked up when the program runs
  if (name == "PHP_SAPI") return nullptr;
  auto it = table.find(name);
  return it == table.end() ? nullptr : &it->second;
}

const char *kPtr = "(ptr char)";
const std::string kNullPtr = "(null (ptr char))";
const std::string kNullStr = "(null (ptr (const char)))";

struct ClassDecl;

// The namespace of a part of the file and its `use` imports: how a name written there resolves.
struct NsCtx {
  std::string ns;                                  // "" or App\Models
  std::map<std::string, std::string> classes;      // lowercased alias -> qualified name
  std::map<std::string, std::string> functions;    // lowercased alias -> qualified name
  std::map<std::string, std::string> consts;       // alias -> qualified name
};

bool is_special_class(const std::string &ln) { return ln == "self" || ln == "parent" || ln == "static"; }

// A class name as written (NAME node text and flags) to its qualified name.
std::string resolve_class_name(const NsCtx *ns, const std::string &name, const Node *nn) {
  if (nn && nn->flag("NAME_FQ")) return name;
  if (nn && nn->flag("NAME_RELATIVE")) return ns && !ns->ns.empty() ? ns->ns + "\\" + name : name;
  std::string ln = lower_ascii(name);
  if (is_special_class(ln)) return name;
  if (!ns) return name;
  std::size_t sl = name.find('\\');
  std::string first = lower_ascii(name.substr(0, sl));
  auto it = ns->classes.find(first);
  if (it != ns->classes.end()) return sl == std::string::npos ? it->second : it->second + name.substr(sl);
  return ns->ns.empty() ? name : ns->ns + "\\" + name;
}

// A function or constant name: the qualified name, and the global fallback of an unqualified name in a namespace ("" when
// there is none).
std::pair<std::string, std::string> resolve_fn_name(const NsCtx *ns, const std::string &name, const Node *nn, bool is_const) {
  if (nn && nn->flag("NAME_FQ")) return {name, ""};
  if (nn && nn->flag("NAME_RELATIVE")) return {ns && !ns->ns.empty() ? ns->ns + "\\" + name : name, ""};
  if (!ns) return {name, ""};
  std::size_t sl = name.find('\\');
  if (sl != std::string::npos) {
    std::string first = lower_ascii(name.substr(0, sl));
    auto it = ns->classes.find(first);
    if (it != ns->classes.end()) return {it->second + name.substr(sl), ""};
    return {ns->ns.empty() ? name : ns->ns + "\\" + name, ""};
  }
  const auto &m = is_const ? ns->consts : ns->functions;
  auto it = m.find(is_const ? name : lower_ascii(name));
  if (it != m.end()) return {it->second, ""};
  if (ns->ns.empty()) return {name, ""};
  return {ns->ns + "\\" + name, name};
}

// A function the module defines: a PHP function, a method, a closure's body, or the top-level code.
struct FnDecl {
  enum Kind { Function, Method, Closure, Main } kind = Function;
  std::string name;   // as php names it in messages: f, Foo::bar, {closure}, {main}
  std::string fname;  // __FUNCTION__
  std::string lname;  // a function's lowercased name
  std::string ir;     // the IR function
  const Node *params = nullptr;
  Value stmts;        // a STMT_LIST (an arrow function's is its RETURN)
  Value ret_type;
  int line = 0;
  const ClassDecl *cls = nullptr;  // the class of the code (methods, and closures written in them)
  bool is_static = false;          // a static method or closure: no $this
  bool is_ctor = false;
  bool generator = false;          // its body has yield: a call makes a Generator, which runs the body
  bool returns_ref = false;        // function &f(): a reference to what it returns, when the caller binds one
  struct Use {
    std::string name;
    bool byref;
  };
  std::vector<Use> uses;           // a closure's bound variables
  int64_t byref = 0;               // bit I: parameter I by reference
  int flags = 0;                   // a method's PHPM_*
  bool abstract = false;
  bool hoist = false;              // a function at the top of the file: declared when the file starts, called directly
  bool in_trait = false;           // a trait's method: its class is the one using the trait, found at run time
  const Node *node = nullptr;      // the FUNC_DECL
  const NsCtx *ns = nullptr;
};

struct ClassDecl {
  std::string name, lname;
  int idx = 0;
  const Node *node = nullptr;
  std::string parent;
  std::vector<std::string> ifaces;
  std::vector<const Node *> uses;     // USE_TRAIT
  int flags = 0;  // PHPCLASS_*
  bool backed = false;
  bool hoist = false;                 // declared when the file starts (else when its statement runs)
  bool anonymous = false;             // new class {...}: declared the first time the new runs
  std::string init_ir;                // the IR function of its constant expressions, run on first use (empty: none)
  std::vector<const Node *> members;  // METHOD, PROP_GROUP, CLASS_CONST_GROUP, ENUM_CASE
  std::vector<FnDecl *> methods;
  const NsCtx *ns = nullptr;
};

// What the whole module shares: the functions and classes, the string data items, the module's globals, and the
// closure bodies still to lower.
class Module {
 public:
  bool strict_types = false;
  bool uses_global = false;
  std::string file;  // __FILE__
  std::string id;    // the file's IR names: php_file_ID, and pID_ before the module's own functions
  std::map<const Node *, FnDecl *> fn_of_node;
  std::map<const Node *, ClassDecl *> class_of_node;
  std::map<std::string, std::string> class_slots;  // lowercased class name -> the module's PClass * slot
  std::deque<NsCtx> nss;
  std::map<const Node *, const NsCtx *> ns_of_node;  // NAMESPACE statements

  // The module's cache of the class NAME (phprt_class_cached).
  std::string class_slot(const std::string &name) {
    std::string ln = lower_ascii(name);
    auto it = class_slots.find(ln);
    if (it != class_slots.end()) return it->second;
    std::string g = "phpc_" + std::to_string(class_slots.size());
    class_slots[ln] = g;
    return g;
  }
  std::string ir_name(const std::string &base) const { return "p" + id + "_" + base; }
  std::deque<FnDecl> decls;
  std::map<std::string, FnDecl *> fns;
  std::deque<ClassDecl> classes;
  std::map<std::string, ClassDecl *> class_by_name;
  std::deque<FnDecl> closures;
  std::deque<FnDecl> methods;
  std::vector<std::string> statics;
  std::vector<ClassDecl *> hoisted_classes;  // in declaration order

  // The functions called directly: those declared at the top of the file.
  void index() {
    for (FnDecl &f : decls) {
      if (f.hoist && builtins().count(f.lname)) refuse("redeclaring the builtin " + f.name + "()", f.line);
      if (f.hoist && !fns.emplace(f.lname, &f).second) refuse("redeclaring " + f.name + "()", f.line);
    }
  }

  const ClassDecl *find_class(const std::string &name) const {
    std::string n = lower_ascii(name[0] == '\\' ? name.substr(1) : name);
    auto it = class_by_name.find(n);
    return it == class_by_name.end() ? nullptr : it->second;
  }

  std::string str_name(const std::string &bytes) {
    auto it = names_.find(bytes);
    if (it != names_.end()) return it->second;
    std::string name = "phps_" + std::to_string(names_.size());
    names_[bytes] = name;
    // printable ASCII as itself (a quarter of the escaped size: the emitter reads less), the other bytes in octal
    std::ostringstream esc;
    for (unsigned char c : bytes) {
      if (c == '"' || c == '\\') {
        esc << '\\' << c;
      } else if (c >= 32 && c < 127) {
        esc << c;
      } else {
        char buf[8];
        std::snprintf(buf, sizeof buf, "\\%03o", static_cast<unsigned>(c));
        esc << buf;
      }
    }
    esc << "\\000";
    data_ << "(data \"" << name << "\" (array " << bytes.size() + 1 << " (const char)) (string \"" << esc.str()
          << "\"))\n";
    return name;
  }

  std::string new_static() {
    statics.push_back("phpst_" + std::to_string(statics.size()));
    return statics.back();
  }

  std::string data_text() const { return data_.str(); }

 private:
  std::map<std::string, std::string> names_;
  std::ostringstream data_;
};

// A declared type: the runtime's PHPTYPE_* for the simple ones, else its text for phprt_coerce_t.
struct TypeDecl {
  int type = 0;  // 0: none (or TEXT)
  bool nullable = false;
  std::string text;  // a type phprt_coerce does not take: ?Foo, int|string, ...
  bool none() const { return type == 0 && text.empty(); }
};

// The namespace of the code being lowered (Fn sets it), for the types of functions outside classes.
const NsCtx *current_ns = nullptr;

}  // namespace

bool defer_missing = false;
bool unbox = false;

namespace {

std::string type_text(const Value &tv, const ClassDecl *cls, int line) {
  const Node *t = N(tv);
  if (!t) refuse("this type", line);
  if (t->is("NULLABLE_TYPE")) return "?" + type_text(t->get("type"), cls, line);
  const NsCtx *ns = cls ? cls->ns : current_ns;
  if (t->is("TYPE_UNION") || t->is("TYPE_INTERSECTION")) {
    std::string out;
    for (const Value *m : t->list()) {
      if (!out.empty()) out += t->is("TYPE_UNION") ? "|" : "&";
      out += type_text(*m, cls, line);
    }
    return out;
  }
  if (t->is("NAME")) {
    std::string n = t->str("name");
    if (!n.empty() && n[0] == '\\') n = n.substr(1);
    std::string ln = lower_ascii(n);
    if (ln == "self" || ln == "parent") {
      if (!cls) refuse("the type " + n + " outside a class", t->line);
      if (cls->flags & PHPCLASS_TRAIT) return ln;  // the using class, at run time
      if (ln == "self") return cls->name;
      if (cls->parent.empty()) refuse("the type parent in a class without a parent", t->line);
      return cls->parent;
    }
    if (ln == "static") return n;
    return resolve_class_name(ns, n, t);
  }
  if (t->is("TYPE")) {
    static const std::map<std::string, std::string> names = {
        {"TYPE_LONG", "int"},       {"TYPE_DOUBLE", "float"},     {"TYPE_STRING", "string"},
        {"TYPE_BOOL", "bool"},      {"TYPE_ARRAY", "array"},      {"TYPE_MIXED", "mixed"},
        {"TYPE_VOID", "void"},      {"TYPE_NULL", "null"},        {"TYPE_FALSE", "false"},
        {"TYPE_TRUE", "true"},      {"TYPE_ITERABLE", "iterable"}, {"TYPE_CALLABLE", "callable"},
        {"TYPE_OBJECT", "object"},  {"TYPE_STATIC", "static"},    {"TYPE_NEVER", "never"},
    };
    auto it = names.find(t->flag_text());
    if (it == names.end()) refuse("the type " + t->flag_text(), t->line);
    return it->second;
  }
  refuse("this type", t->line);
}

TypeDecl parse_type(const Value &tv, int line, bool is_return, const ClassDecl *cls) {
  TypeDecl d;
  if (tv.is_null()) return d;
  const Node *t = N(tv);
  if (!t) refuse("this type", line);
  const Node *inner = t;
  if (t->is("NULLABLE_TYPE")) {
    d.nullable = true;
    inner = t->node("type");
  }
  if (inner && inner->is("TYPE")) {
    const std::string f = inner->flag_text();
    if (f == "TYPE_LONG") d.type = PHPTYPE_INT;
    else if (f == "TYPE_DOUBLE") d.type = PHPTYPE_FLOAT;
    else if (f == "TYPE_STRING") d.type = PHPTYPE_STRING;
    else if (f == "TYPE_BOOL") d.type = PHPTYPE_BOOL;
    else if (f == "TYPE_ARRAY") d.type = PHPTYPE_ARRAY;
    else if (f == "TYPE_MIXED") d.type = PHPTYPE_MIXED;
    else if (f == "TYPE_VOID" && is_return) d.type = PHPTYPE_VOID;
    else if (f == "TYPE_NULL") d.type = PHPTYPE_NULL;
    if (d.type) return d;
  }
  d.nullable = false;
  d.text = type_text(tv, cls, line);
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

// The variables PHP fills itself: refused (the runtime has no request and no $argv).
bool is_superglobal(const std::string &name) {
  static const std::set<std::string> super = {"GLOBALS", "_GET",     "_POST",    "_SERVER", "_ENV",
                                              "_COOKIE", "_FILES",   "_REQUEST", "_SESSION", "argv",
                                              "argc"};
  return super.count(name) != 0;
}

int modifier_flags(const Node &n) {
  int f = 0;
  if (n.flag("MODIFIER_PUBLIC")) f |= PHPM_PUBLIC;
  if (n.flag("MODIFIER_PROTECTED")) f |= PHPM_PROTECTED;
  if (n.flag("MODIFIER_PRIVATE")) f |= PHPM_PRIVATE;
  if (!(f & (PHPM_PROTECTED | PHPM_PRIVATE))) f |= PHPM_PUBLIC;
  if (n.flag("MODIFIER_STATIC")) f |= PHPM_STATIC;
  if (n.flag("MODIFIER_ABSTRACT")) f |= PHPM_ABSTRACT;
  if (n.flag("MODIFIER_FINAL")) f |= PHPM_FINAL;
  if (n.flag("MODIFIER_READONLY")) f |= PHPM_READONLY;
  return f;
}

// The variables an arrow function takes from the code around it: those its body uses (nested arrow functions'
// included) that are not its parameters.
void arrow_free_vars(const Node &fn, std::vector<std::string> &out);

void collect_vars(const Value &v, std::vector<std::string> &out) {
  const Node *n = N(v);
  if (!n) return;
  if (n->is("VAR")) {
    const Value &name = n->get("name");
    if (name.k == Value::Str && name.s != "this") {
      for (const std::string &x : out)
        if (x == name.s) return;
      out.push_back(name.s);
    }
  }
  if (n->is("CLOSURE")) {
    if (const Node *uses = n->node("uses"))
      for (const Value *u : uses->list()) {
        const std::string &name = N(*u)->str("name");
        bool seen = false;
        for (const std::string &x : out) seen |= x == name;
        if (!seen) out.push_back(name);
      }
    return;
  }
  if (n->is("ARROW_FUNC")) {
    std::vector<std::string> inner;
    arrow_free_vars(*n, inner);
    for (const std::string &name : inner) {
      bool seen = false;
      for (const std::string &x : out) seen |= x == name;
      if (!seen) out.push_back(name);
    }
    return;
  }
  if (n->is("FUNC_DECL") || n->is("CLASS")) return;
  for (const auto &kv : n->kids) collect_vars(kv.second, out);
}

void arrow_free_vars(const Node &fn, std::vector<std::string> &out) {
  std::vector<std::string> all;
  collect_vars(fn.get("stmts"), all);
  std::set<std::string> params;
  if (const Node *pl = fn.node("params"))
    for (const Value *p : pl->list()) params.insert(N(*p)->str("name"));
  for (const std::string &v : all)
    if (!params.count(v) && !is_superglobal(v)) out.push_back(v);
}

bool is_php_internal(const std::string &lname) {
  static const std::set<std::string> names = {
#include "php_internal_functions.inc"
  };
  // These functions are registered by the PHP runtime preludes.
  static const std::set<std::string> prelude = {"date_create", "date_create_immutable", "date_create_from_format",
      "date_create_immutable_from_format", "date_diff", "date_format", "date_timestamp_get", "date_interval_format",
      "timezone_open", "timezone_identifiers_list",
      "gd_info", "imagetypes", "imagecreate", "imagecreatetruecolor", "imagecreatefromstring", "imagecreatefromgif",
      "imagecreatefromjpeg", "imagecreatefrompng", "imagecreatefromwebp", "imagesx",
      "imagesy", "imageistruecolor", "imagecolorstotal", "imagedestroy",
      "imagetruecolortopalette", "imagepalettetotruecolor", "imagecolortransparent",
      "imagealphablending", "imagesavealpha", "imageinterlace", "imagecolorallocatealpha",
      "imagecolorallocate", "imagefilledrectangle", "imagecolorat", "imageflip", "imagerotate", "imagecopyresampled", "imagegif",
      "imagejpeg", "imagepng", "imagewebp", "getimagesizefromstring",
      "getimagesize",
      "finfo_open", "finfo_close", "finfo_file", "finfo_buffer", "finfo_set_flags", "mime_content_type",
      "curl_init", "curl_setopt", "curl_setopt_array", "curl_exec", "curl_getinfo",
      "curl_errno", "curl_error", "curl_close", "curl_reset", "curl_version",
      "mysqli_init", "mysqli_report", "mysqli_connect",
      "mysqli_real_connect", "mysqli_connect_errno", "mysqli_connect_error",
      "mysqli_close", "mysqli_query", "mysqli_set_charset",
      "mysqli_autocommit", "mysqli_begin_transaction", "mysqli_commit",
      "mysqli_rollback", "mysqli_savepoint", "mysqli_release_savepoint",
      "mysqli_select_db", "mysqli_real_escape_string", "mysqli_character_set_name",
      "mysqli_get_server_info", "mysqli_errno", "mysqli_error",
      "mysqli_sqlstate", "mysqli_affected_rows", "mysqli_insert_id",
      "mysqli_more_results", "mysqli_next_result", "mysqli_store_result", "mysqli_free_result",
      "mysqli_num_fields", "mysqli_num_rows", "mysqli_fetch_array",
      "mysqli_fetch_assoc", "mysqli_fetch_row", "mysqli_fetch_object",
      "mysqli_fetch_all", "mysqli_fetch_column", "mysqli_fetch_field_direct",
      "mysqli_fetch_field", "mysqli_fetch_fields", "mysqli_fetch_lengths",
      "mysqli_field_tell", "mysqli_data_seek", "mysqli_field_seek",
  };
  return names.count(lname) != 0 && !prelude.count(lname);
}

// declare(...) with strict_types only.
bool strict_types_ok(const Node &d) {
  const Node *decls = d.node("declares");
  if (!decls) return false;
  for (const Value *ev : decls->list())
    if (!N(*ev) || lower_ascii(N(*ev)->str("name")) != "strict_types") return false;
  return true;
}

// phprt_closure_new's INFO: the bound variables, '|', the parameters as var_dump shows them.
std::string fn_info(const FnDecl &f) {
  std::string out;
  for (const FnDecl::Use &u : f.uses) {
    if (!out.empty()) out += " ";
    out += u.name;
  }
  out += "|";
  bool first = true;
  if (f.params)
    for (const Value *pv : f.params->list()) {
      const Node &p = *N(*pv);
      if (!first) out += " ";
      first = false;
      if (p.flag("PARAM_REF")) out += "&";
      if (p.flag("PARAM_VARIADIC")) out += "...";
      out += "$" + p.str("name");
      if (!p.get("default").is_null() || p.flag("PARAM_VARIADIC")) out += "?";
    }
  return out;
}

// ---------------------------------------------------------------- Reflection
// What Reflection needs of a function, a method or a class (runtime/reflection.php reads it): a PHP array in
// serialize()'s format, kept with the function (phprt_fn_reflect), the method (phprt_method_reflect) or the class
// (phprt_class_reflect). A default value or an attribute argument that is a literal is the value; a constant is named
// ('dc'), for the runtime to look up; anything else is not available.
struct Ser {
  std::string s;
  int n = 0;  // the entries of the array being written
  void null() { s += "N;"; }
  void b(bool v) { s += v ? "b:1;" : "b:0;"; }
  void i(long long v) { s += "i:" + std::to_string(v) + ";"; }
  void d(double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.17g", v);
    std::string t = buf;
    if (t == "inf") t = "INF";
    else if (t == "-inf") t = "-INF";
    else if (t == "nan" || t == "-nan") t = "NAN";
    s += "d:" + t + ";";
  }
  void str(const std::string &v) { s += "s:" + std::to_string(v.size()) + ":\"" + v + "\";"; }
  void key(const std::string &k) { str(k); }
};

// A literal (a scalar, true/false/null, -number, an array of literals) as serialize() writes it.
bool ser_literal(const Value &v, std::string &out) {
  Ser w;
  switch (v.k) {
    case Value::Null: return false;
    case Value::Int: w.i(v.i); out += w.s; return true;
    case Value::Float: w.d(v.d); out += w.s; return true;
    case Value::Str: w.str(v.s); out += w.s; return true;
    default: break;
  }
  const Node *n = N(v);
  if (n->is("CONST")) {
    std::string nm = lower_ascii(N(n->get("name"))->str("name"));
    if (!nm.empty() && nm[0] == '\\') nm = nm.substr(1);
    if (nm == "null") w.null();
    else if (nm == "true") w.b(true);
    else if (nm == "false") w.b(false);
    else return false;
    out += w.s;
    return true;
  }
  if (n->is("UNARY_OP") && n->flag("UNARY_MINUS")) {
    const Value &e = n->get("expr");
    if (e.k == Value::Int) { w.i(-e.i); out += w.s; return true; }
    if (e.k == Value::Float) { w.d(-e.d); out += w.s; return true; }
    return false;
  }
  if (n->is("ARRAY")) {
    std::string body;
    long long next = 0;
    int count = 0;
    for (const Value *ev : n->list()) {
      const Node *el = N(*ev);
      if (!el || !el->is("ARRAY_ELEM") || el->flag("ARRAY_ELEM_REF")) return false;
      const Value &k = el->get("key");
      Ser kw;
      if (k.is_null()) kw.i(next++);
      else if (k.k == Value::Int) { kw.i(k.i); if (k.i >= next) next = k.i + 1; }
      else if (k.k == Value::Str) {
        // "5" is the integer key 5, as php's
        bool digits = !k.s.empty() && k.s.size() < 19 && (k.s == "0" || k.s[0] != '0');
        for (char c : k.s) if (c < '0' || c > '9') digits = false;
        if (digits) { long long x = std::stoll(k.s); kw.i(x); if (x >= next) next = x + 1; }
        else kw.str(k.s);
      } else return false;
      body += kw.s;
      if (!ser_literal(el->get("value"), body)) return false;
      ++count;
    }
    out += "a:" + std::to_string(count) + ":{" + body + "}";
    return true;
  }
  return false;
}

// A constant's name for the runtime: "C" (global), "ns\C|C" (namespaced, then global), "Class::C".
std::string const_ref(const Value &v, const NsCtx *ns, const ClassDecl *cls) {
  const Node *n = N(v);
  if (!n) return "";
  if (n->is("CONST")) {
    const Node *nm = n->node("name");
    std::string name = nm->str("name");
    if (!name.empty() && name[0] == '\\') return name.substr(1);
    if (name.find('\\') != std::string::npos || (ns && !ns->ns.empty())) {
      auto r = resolve_fn_name(ns, name, nm, true);
      return r.second.empty() ? r.first : r.first + "|" + r.second;
    }
    return name;
  }
  if (n->is("CLASS_CONST") && N(n->get("class")) && N(n->get("class"))->is("NAME") && n->get("const").k == Value::Str) {
    std::string c = N(n->get("class"))->str("name"), lc = lower_ascii(c);
    if (lc == "self" || lc == "static") {
      if (!cls) return "";
      c = cls->name;
    } else if (lc == "parent") {
      if (!cls || cls->parent.empty()) return "";
      c = cls->parent;
    } else {
      c = resolve_class_name(ns, c, N(n->get("class")));
    }
    return c + "::" + n->str("const");
  }
  return "";
}

// A value for Reflection: 'k' 1 the literal 'v', 2 the constant 'dc', 3 not available. Returns the entries written.
int ser_value(Ser &w, const Value &v, const NsCtx *ns, const ClassDecl *cls) {
  std::string lit;
  if (ser_literal(v, lit)) {
    w.key("k"); w.i(1); w.key("v"); w.s += lit;
    return 2;
  }
  std::string c = const_ref(v, ns, cls);
  if (!c.empty()) {
    w.key("k"); w.i(2); w.key("dc"); w.str(c);
    return 2;
  }
  w.key("k"); w.i(3);
  return 1;
}

// #[A(1, x: 2)] ...: a list of ['name' => 'A', 'args' => [['n' => null|'x', 'k' => ..., ...], ...]]
void ser_attrs(Ser &w, const Value &attrs, const NsCtx *ns, const ClassDecl *cls) {
  std::string body;
  int count = 0;
  if (const Node *list = N(attrs))
    for (const Value *gv : list->list())
      for (const Value *av : N(*gv)->list()) {
        const Node &a = *N(*av);
        Ser e;
        e.key("name");
        e.str(resolve_class_name(ns, N(a.get("class"))->str("name"), N(a.get("class"))));
        e.key("args");
        std::string args;
        int nargs = 0;
        if (const Node *al = a.node("args"))
          for (const Value *xv : al->list()) {
            Ser x;
            const Node *xn = N(*xv);
            bool named = xn && xn->is("NAMED_ARG");
            x.key("n");
            if (named) x.str(xn->str("name"));
            else x.null();
            int m = 1 + ser_value(x, named ? xn->get("expr") : *xv, ns, cls);
            args += "i:" + std::to_string(nargs++) + ";a:" + std::to_string(m) + ":{" + x.s + "}";
          }
        e.s += "a:" + std::to_string(nargs) + ":{" + args + "}";
        body += "i:" + std::to_string(count++) + ";a:2:{" + e.s + "}";
      }
  w.s += "a:" + std::to_string(count) + ":{" + body + "}";
}

std::string doc_of(const Node *n) {
  if (!n) return "";
  const Value &d = n->get("docComment");
  return d.k == Value::Str ? d.s : "";
}

// The array of a function, a method or a closure.
std::string reflect_fn(const FnDecl &f, const std::string &file) {
  const NsCtx *save = current_ns;
  current_ns = f.ns;
  Ser w;
  int n = 0;
  auto kv = [&](const char *k) { w.key(k); ++n; };
  kv("file"); w.str(file);
  kv("line"); w.i(f.line);
  const Node *node = f.node;
  kv("end");
  if (node && node->get("endLineno").k == Value::Int) w.i(node->get("endLineno").i);
  else w.i(f.line);
  kv("doc");
  std::string doc = doc_of(node);
  if (doc.empty()) w.b(false);
  else w.str(doc);
  kv("ret");
  if (f.ret_type.is_null()) w.null();
  else w.str(type_text(f.ret_type, f.cls, f.line));
  kv("ref"); w.b(f.returns_ref);
  kv("gen"); w.b(f.generator);
  kv("static"); w.b(f.is_static);
  kv("attrs");
  if (node) ser_attrs(w, node->get("attributes"), f.ns, f.cls);
  else w.s += "a:0:{}";
  kv("params");
  std::string ps;
  int np = 0;
  if (f.params)
    for (const Value *pv : f.params->list()) {
      const Node &p = *N(*pv);
      Ser x;
      int m = 0;
      auto pk = [&](const char *k) { x.key(k); ++m; };
      pk("name"); x.str(p.str("name"));
      pk("type");
      if (p.get("type").is_null()) x.null();
      else x.str(type_text(p.get("type"), f.cls, p.line));
      pk("ref"); x.b(p.flag("PARAM_REF"));
      pk("variadic"); x.b(p.flag("PARAM_VARIADIC"));
      pk("promoted");
      x.b(p.flag("PARAM_MODIFIER_PUBLIC") || p.flag("PARAM_MODIFIER_PROTECTED") || p.flag("PARAM_MODIFIER_PRIVATE") ||
          p.flag("PARAM_MODIFIER_READONLY"));
      pk("attrs"); ser_attrs(x, p.get("attributes"), f.ns, f.cls);
      pk("default");
      {
        Ser dv;
        int nd = 1;
        if (p.get("default").is_null()) { dv.key("k"); dv.i(0); }
        else nd = ser_value(dv, p.get("default"), f.ns, f.cls);
        x.s += "a:" + std::to_string(nd) + ":{" + dv.s + "}";
      }
      ps += "i:" + std::to_string(np++) + ";a:" + std::to_string(m) + ":{" + x.s + "}";
    }
  w.s += "a:" + std::to_string(np) + ":{" + ps + "}";
  current_ns = save;
  return "a:" + std::to_string(n) + ":{" + w.s + "}";
}

// The array of a class: where it is, its doc comment and attributes, its traits, and its properties' and constants'
// doc comments and attributes.
std::string reflect_class(const ClassDecl &c, const std::string &file) {
  const NsCtx *save = current_ns;
  current_ns = c.ns;
  Ser w;
  int n = 0;
  auto kv = [&](const char *k) { w.key(k); ++n; };
  kv("file"); w.str(file);
  kv("line"); w.i(c.node->line);
  kv("end");
  if (c.node->get("endLineno").k == Value::Int) w.i(c.node->get("endLineno").i);
  else w.i(c.node->line);
  kv("doc");
  std::string doc = doc_of(c.node);
  if (doc.empty()) w.b(false);
  else w.str(doc);
  kv("attrs"); ser_attrs(w, c.node->get("attributes"), c.ns, &c);
  kv("traits");
  {
    std::string body;
    int k = 0;
    for (const Node *u : c.uses)
      for (const Value *tv : N(u->get("traits"))->list()) {
        Ser t;
        t.str(resolve_class_name(c.ns, N(*tv)->str("name"), N(*tv)));
        body += "i:" + std::to_string(k++) + ";" + t.s;
      }
    w.s += "a:" + std::to_string(k) + ":{" + body + "}";
  }
  kv("members");  // name => ['doc' => ..., 'attrs' => [...]] for properties ($name) and constants (name)
  {
    std::string body;
    int k = 0;
    auto member = [&](const std::string &name, const Node *el, const Value &attrs) {
      Ser m;
      m.key(name);
      m.s += "a:2:{";
      m.key("doc");
      std::string d = doc_of(el);
      if (d.empty()) m.b(false);
      else m.str(d);
      m.key("attrs");
      ser_attrs(m, attrs, c.ns, &c);
      m.s += "}";
      body += m.s;
      ++k;
    };
    for (const Node *mn : c.members) {
      if (mn->is("PROP_GROUP"))
        for (const Value *e : N(mn->get("props"))->list()) member("$" + N(*e)->str("name"), N(*e), mn->get("attributes"));
      else if (mn->is("CLASS_CONST_GROUP"))
        for (const Value *e : N(mn->get("const"))->list()) member(N(*e)->str("name"), N(*e), mn->get("attributes"));
      else if (mn->is("ENUM_CASE"))
        member(mn->str("name"), mn, mn->get("attributes"));
    }
    w.s += "a:" + std::to_string(k) + ":{" + body + "}";
  }
  current_ns = save;
  return "a:" + std::to_string(n) + ":{" + w.s + "}";
}

class Fn {
 public:
  Fn(Module &mod, const FnDecl *d) : mod_(mod), d_(d), cur_ns_(d->ns) { current_ns = cur_ns_; }

  // MAIN_PROLOGUE: the start-up of the top-level code (class and function declarations), written by lower_module.
  // BODY_FN: code of the body before BODY's statements (a class's initializer).
  std::string lower(const std::vector<const Value *> &body, const std::function<void(Fn &)> &main_prologue = {},
                    const std::function<void(Fn &)> &body_fn = {}) {
    has_this_ = (d_->kind == FnDecl::Method || d_->kind == FnDecl::Closure) && !d_->is_static && d_->cls;
    if (d_->kind == FnDecl::Closure && !d_->is_static) has_this_ = true;
    // The variables: $this, the parameters, a closure's bound variables, then every $name of the body, in order.
    if (has_this_) cv("this");
    if (d_->params)
      for (const Value *p : d_->params->list()) cv(N(*p)->str("name"));
    for (const FnDecl::Use &u : d_->uses) cv(u.name);
    for (const Value *s : body) scan(*s);
    {
      std::vector<const Value *> path;
      for (const Value *s : body) scan_labels(*s, path, false);
    }
    if (d_->kind == FnDecl::Main && cv_.count("this")) has_this_ = true;  // a file included by a method
    if (needs_symtab_) symtab_ = cv("\1symtab");
    scanning_ = false;
    ntmp_cur_ = ntmp_max_ = 0;
    unbox_vars(body, unbox);

    // the file and its strict_types, for errors and the builtins
    at_file();
    if (main_prologue) main_prologue(*this);
    prologue();
    if (d_->generator) {
      // a call (the arguments checked and bound) makes the Generator; the runtime calls again to run the body, on the
      // generator's own stack, where phprt_gen_starting is true. Its return value is getReturn()'s: no return type.
      std::string lbody = label();
      branch(call_int("phprt_gen_starting", {"%1"}), false, lbody);
      call("phprt_gen_new", {"%0", "&\"" + d_->ir + "\"", "%1", "%2", "%3", "%4"});
      epilogue();
      put_label(lbody);
      ret_ = TypeDecl();
    }
    if (body_fn) body_fn(*this);
    for (const Value *s : body) stmt(*s);
    // Falling off the end returns null (a void function, or the top-level code).
    if (d_->kind != FnDecl::Main && ret_.type != 0 && ret_.type != PHPTYPE_VOID && !ret_.nullable &&
        ret_.type != PHPTYPE_MIXED && ret_.type != PHPTYPE_NULL) {
      // PHP raises "none returned" here; the coercion of null raises the TypeError.
      call("phprt_coerce", {"%0", c_int(ret_.type), c_int(0), c_int(mod_.strict_types), fname_ptr(), c_int(0), kNullStr});
    } else if (d_->kind != FnDecl::Main && !ret_.text.empty() && ret_.text != "void") {
      call("phprt_set_null", {"%0"});
      coerce_t({"%0", cstr_ptr(ret_.text), c_int(mod_.strict_types), fname_ptr(), c_int(0), kNullStr});
    }
    if (d_->kind == FnDecl::Main) call("phprt_set_long", {"%0", c_long(1)});  // include gives 1
    else call("phprt_set_null", {"%0"});
    epilogue();

    int n = ncv_ + ntmp_max_;
    if (n == 0) n = 1;
    std::ostringstream out;
    out << "(function \"" << d_->ir << "\" (ret void) (params (param %0 \"ret\" " << kPV << ") (param %1 \"args\" "
        << kPV << ") (param %2 \"nargs\" int) (param %3 \"self\" " << kPtr << ") (param %4 \"called\" " << kPtr
        << "))" << (d_->kind == FnDecl::Main ? "" : " (static)") << "\n";
    out << "  (slot \"frame\" (array " << n << " (struct \"PV\")) " << n * 16 << " 8)\n";
    if (ncall_max_)
      out << "  (slot \"calls\" (array " << ncall_max_ << " (struct \"PV\")) " << ncall_max_ * 16 << " 8)\n";
    if (ub_scratch_)
      out << "  (slot \"ubscratch\" (array " << ub_scratch_ << " (struct \"PV\")) " << ub_scratch_ * 16 << " 8)\n";
    if (n <= kInlineFrameInitMax) {
      // a small frame is zeroed by stores (its two words per slot): no call
      for (int i = 0; i < n; ++i)
        for (int w = 0; w < 2; ++w) {
          std::string a = reg();
          out << "  (let " << a << " (ptr long) (offset $\"frame\" " << i * 16 + w * 8 << "))\n";
          out << "  (store long " << a << " (const long 0))\n";
        }
    } else {
      out << "  (eval (call void &\"phprt_frame_init\" $\"frame\" " << c_int(n) << "))\n";
    }
    std::string text = body_.str();
    const std::string fn = c_int(n);
    for (size_t at = text.find(kFrameN); at != std::string::npos; at = text.find(kFrameN, at + fn.size()))
      text.replace(at, std::strlen(kFrameN), fn);
    const std::string nt = c_int(ntmp_max_);
    for (size_t at = text.find(kTempsN); at != std::string::npos; at = text.find(kTempsN, at + nt.size()))
      text.replace(at, std::strlen(kTempsN), nt);
    out << text << ")\n";
    return out.str();
  }

  // ---------------------------------------------------------------- declarations

  // The class C's PClass *, from the module's slot (set by its declaration, or found by name and cached).
  std::string class_global_load(const ClassDecl &c) { return class_by_name(c.name); }
  std::string class_by_name(const std::string &name) {
    return call_ret(kPtr, "phprt_class_cached", {"@\"" + mod_.class_slot(name) + "\"", cstr_ptr(name)});
  }

  // The start of a file's code: its variables bound to the current symbol table, its top-level functions and the
  // classes that need nothing from other files declared.
  void file_prologue() {
    for (const auto &kv : cv_) {
      if (kv.first == "this" || kv.first[0] == '\1' || is_superglobal(kv.first)) continue;
      call("phprt_global_var", {cstr_ptr(kv.first), P(kv.second)});
    }
    for (const FnDecl &f : mod_.decls)
      if (f.hoist) declare_fn(f);
    call(mod_.ir_name("reflect"), {});  // the closures' Reflection arrays (lower_module writes it last)
    for (const ClassDecl *c : mod_.hoisted_classes) emit_class(*c);
  }

  void declare_fn(const FnDecl &f) {
    call("phprt_reg_fn", {cstr_ptr(f.name), "&\"" + f.ir + "\"", c_long(f.byref), cstr_ptr(fn_info(f))});
    call("phprt_fn_reflect", {"&\"" + f.ir + "\"", cstr_ptr(reflect_fn(f, mod_.file))});
  }

  // The declaration of class C: phprt_class_begin ... phprt_class_end, then its constant expressions.
  void emit_class(const ClassDecl &c) {
    const NsCtx *save_ns = cur_ns_;
    cur_ns_ = current_ns = c.ns;
    at_line(c.node->line);
    emit_class_body(c);
    cur_ns_ = current_ns = save_ns;
  }
  void emit_class_body(const ClassDecl &c) {
    std::string r = call_ret(kPtr, "phprt_class_begin",
                             {cstr_ptr(c.name), c.parent.empty() ? kNullStr : cstr_ptr(c.parent), c_int(c.flags)});
    line("(store " + std::string(kPtr) + " @\"" + mod_.class_slot(c.name) + "\" " + r + ")");
    for (const Node *u : c.uses) {
      for (const Value *tv : N(u->get("traits"))->list()) call("phprt_class_use", {r, cstr_ptr(resolve_class(*N(*tv)))});
      if (const Node *ad = u->node("adaptations"))
        for (const Value *av : ad->list()) trait_adaptation(r, *N(*av));
    }
    for (const std::string &i : c.ifaces) call("phprt_class_iface", {r, cstr_ptr(i)});
    if (c.flags & PHPCLASS_ENUM) call("phprt_class_iface", {r, cstr_ptr(c.backed ? "BackedEnum" : "UnitEnum")});
    for (const Node *m : c.members) {
      if (m->is("CLASS_CONST_GROUP")) {
        int fl = modifier_flags(*m);
        for (const Value *e : N(m->get("const"))->list())
          call("phprt_class_const", {r, cstr_ptr(N(*e)->str("name")), c_int(fl)});
      } else if (m->is("PROP_GROUP")) {
        int fl = modifier_flags(*m);
        if (c.node->flag("CLASS_READONLY")) fl |= PHPM_READONLY;
        const Value &tv = m->get("type");
        std::string ty = tv.is_null() ? kNullStr : cstr_ptr(type_text(tv, &c, m->line));
        for (const Value *e : N(m->get("props"))->list())
          call("phprt_class_prop", {r, cstr_ptr(N(*e)->str("name")), c_int(fl), ty});
      } else if (m->is("ENUM_CASE")) {
        call("phprt_class_case", {r, cstr_ptr(m->str("name"))});
      }
    }
    for (const FnDecl *f : c.methods) {
      // promoted constructor parameters are properties
      if (f->is_ctor)
        for (const Value *pv : f->params->list()) {
          const Node &p = *N(*pv);
          int fl = 0;
          if (p.flag("PARAM_MODIFIER_PUBLIC")) fl |= PHPM_PUBLIC;
          if (p.flag("PARAM_MODIFIER_PROTECTED")) fl |= PHPM_PROTECTED;
          if (p.flag("PARAM_MODIFIER_PRIVATE")) fl |= PHPM_PRIVATE;
          if (p.flag("PARAM_MODIFIER_READONLY")) fl |= PHPM_READONLY | (fl ? 0 : PHPM_PUBLIC);
          if (!fl) continue;
          if (c.node->flag("CLASS_READONLY")) fl |= PHPM_READONLY;
          const Value &tv = p.get("type");
          call("phprt_class_prop", {r, cstr_ptr(p.str("name")), c_int(fl),
                                    tv.is_null() ? kNullStr : cstr_ptr(type_text(tv, &c, p.line))});
        }
      std::string fn = f->abstract ? kNullPtr : "&\"" + f->ir + "\"";
      call("phprt_class_method", {r, cstr_ptr(f->fname), fn, c_int(f->flags), c_long(f->byref), cstr_ptr(fn_info(*f))});
      call("phprt_method_reflect", {r, cstr_ptr(f->fname), cstr_ptr(reflect_fn(*f, mod_.file))});
    }
    call("phprt_class_reflect", {r, cstr_ptr(reflect_class(c, mod_.file))});
    if (c.flags & PHPCLASS_ENUM) call("phprt_enum_methods", {r, c_int(c.backed)});
    call("phprt_class_end", {r});
    // the constant expressions: run when the class is first used (as php's), or now when they are all literals
    if (!c.init_ir.empty()) {
      call("phprt_class_init", {r, "&\"" + c.init_ir + "\""});
      class_member_exprs(c, r, 1);  // an enum's case values: now (the case objects are reached without the class)
    } else {
      class_member_exprs(c, r, 0);
    }
  }

  // The constant expressions of class C (constants, property defaults, backed enum cases), in the class's scope, set on
  // the class R. MODE 0: all of them, 1: only enum cases, 2: all but enum cases.
  void class_member_exprs(const ClassDecl &c, const std::string &r, int mode) {
    const ClassDecl *save_cls = cls_override_;
    cls_override_ = &c;
    for (const Node *m : c.members) {
      int save = ntmp_cur_;
      if (m->is("ENUM_CASE") ? mode == 2 : mode == 1) continue;
      if (m->is("CLASS_CONST_GROUP")) {
        for (const Value *e : N(m->get("const"))->list()) {
          int v = expr(N(*e)->get("value"));
          call("phprt_class_const_set", {r, cstr_ptr(N(*e)->str("name")), P(v)});
          ntmp_cur_ = save;
        }
      } else if (m->is("PROP_GROUP")) {
        for (const Value *e : N(m->get("props"))->list()) {
          const Value &dv = N(*e)->get("default");
          if (dv.is_null()) continue;
          int v = expr(dv);
          call("phprt_class_prop_default", {r, cstr_ptr(N(*e)->str("name")), P(v)});
          ntmp_cur_ = save;
        }
      } else if (m->is("ENUM_CASE") && c.backed) {
        if (m->get("expr").is_null()) refuse("a backed enum case without a value", m->line);
        int v = expr(m->get("expr"));
        call("phprt_class_case_set", {r, cstr_ptr(m->str("name")), P(v)});
      }
      ntmp_cur_ = save;
    }
    cls_override_ = save_cls;
  }

  // `T::m insteadof U;` and `m as [visibility] [alias];` of a `use T` block.
  void trait_adaptation(const std::string &r, const Node &a) {
    const Node *ref = a.node("method");
    if (!ref) refuse("this trait adaptation", a.line);
    std::string trait = ref->get("class").is_null() ? "" : resolve_class(*N(ref->get("class")));
    std::string method = ref->str("method");
    if (a.is("TRAIT_PRECEDENCE")) {
      for (const Value *iv : N(a.get("insteadof"))->list())
        call("phprt_class_trait_exclude", {r, cstr_ptr(resolve_class(*N(*iv))), cstr_ptr(method)});
      return;
    }
    if (a.is("TRAIT_ALIAS")) {
      int fl = 0;
      if (a.flag("MODIFIER_PUBLIC")) fl |= PHPM_PUBLIC;
      if (a.flag("MODIFIER_PROTECTED")) fl |= PHPM_PROTECTED;
      if (a.flag("MODIFIER_PRIVATE")) fl |= PHPM_PRIVATE;
      const Value &alias = a.get("alias");
      call("phprt_class_trait_alias", {r, trait.empty() ? kNullStr : cstr_ptr(trait), cstr_ptr(method),
                                       alias.is_null() ? kNullStr : cstr_ptr(alias.s), c_int(fl)});
      return;
    }
    refuse("this trait adaptation", a.line);
  }

 private:
  Module &mod_;
  const FnDecl *d_;
  std::ostringstream body_;
  int next_reg_ = 5;  // %0 ret, %1 args, %2 nargs, %3 self, %4 called
  std::map<std::string, int> cv_;
  int ncv_ = 0;
  static constexpr const char *kFrameN = "@FRAME_N@";
  static constexpr int kInlineFrameInitMax = 8;  // frames up to this many slots are zeroed inline
  static constexpr const char *kTempsN = "@TEMPS_N@";  // the temporaries of the frame, when the variables need no release
  int ntmp_cur_ = 0, ntmp_max_ = 0;
  int ntmp_hw_ = 0;  // the temporaries an expression statement used: [its start, ntmp_hw_)
  int labels_ = 0;
  struct Loop {
    std::string brk, cont;
    std::size_t tries;
  };
  std::vector<Loop> loops_;
  // The try blocks around the code being lowered: whether a handler is pushed (try_pop on the way out) and the
  // finally block that runs on the way out.
  struct TryCtx {
    bool handler;
    const Value *finally;
    const Value *id = nullptr;  // the try or catch body: the place of goto labels
  };
  // goto labels of the function: its IR label and the try and catch bodies around it, outermost first
  struct GotoLabel {
    std::string ir;
    std::vector<const Value *> path;
    bool in_finally = false;
    bool placed = false;
  };
  std::map<std::string, GotoLabel> goto_labels_;
  std::vector<TryCtx> tries_;
  TypeDecl ret_;
  bool scanning_ = true;
  bool has_this_ = false;
  const ClassDecl *cls_override_ = nullptr;
  const NsCtx *cur_ns_;
  bool needs_symtab_ = false;  // include, extract, compact, get_defined_vars, $$name: the variables by name
  std::string keep_ref_;                  // function &f(): the register of phprt_keep_ref read at its start
  const Node *keep_ref_node_ = nullptr;   // $x = &CALL: that call asks for a reference
  bool keep_now_ = false;                 // the next call emitted is that call (args_into clears it first)
  // A call's start: whether it is the one $x = &... asks a reference of
  bool take_keep(const Node &e) {
    bool k = keep_ref_node_ == &e;
    if (k) keep_ref_node_ = nullptr;
    return k;
  }
  void store_keep(bool k) {
    if (k) line("(store int @\"phprt_keep_ref\" (const int 1))");
  }
  int symtab_ = -1;            // the frame value holding the function's symbol table
  std::string trait_scope_;    // a trait method's class (phprt_method_scope), computed at its start
  // A ?-> chain being lowered: where a null short-circuits to, and the value of the whole chain.
  std::string ns_end_;
  int ns_res_ = -1;
  int cur_line_ = -1;

  // ---------------------------------------------------------------- emission helpers

  void line(const std::string &s) {
    if (!ub_.empty() && s.find("#U") != std::string::npos) return ub_line(s);
    body_ << "  " << s << "\n";
  }
  std::string reg() { return "%" + std::to_string(next_reg_++); }
  std::string label() { return "L" + std::to_string(labels_++); }
  void put_label(const std::string &l) {
    line("(label \"" + l + "\")");
    cur_line_ = -1;  // control joins here: the line stored is not known
  }
  // phprt_line, the line errors and new exceptions name, follows the code being run.
  void at_line(int l) {
    if (l <= 0 || l == cur_line_) return;
    line("(store int @\"phprt_line\" " + c_int(l) + ")");
    cur_line_ = l;
  }
  // After a call of PHP code: the callee stored its own lines.
  void after_call() {
    int l = cur_line_;
    cur_line_ = -1;
    at_file();  // the callee may be another file's
    at_line(l);
  }
  void jump(const std::string &l) { line("(goto \"" + l + "\")"); }


  // ---------------------------------------------------------------- inline fast paths
  //
  // An operator on two integers (the common case of loops and counters) runs inline: the tags are checked, the
  // operation is done on the payloads, and any other case (another type, a reference, an overflow that PHP turns into
  // a float) calls the runtime as before. The results are the runtime's, so this changes no behaviour.

  // A label that is not a join of PHP lines (both paths reach it with the same phprt_line).
  void raw_label(const std::string &l) { line("(label \"" + l + "\")"); }
  std::string tag_at(const std::string &p) {
    std::string r = reg();
    if (const Unboxed *u = ub_of(p)) line("(let " + r + " int " + u->t + ")");
    else line("(let " + r + " int (load int " + p + "))");
    return r;
  }
  std::string long_at(const std::string &p) {
    if (const Unboxed *u = ub_of(p)) {
      std::string r = reg();
      line("(let " + r + " long " + u->v + ")");
      return r;
    }
    std::string a = reg(), r = reg();
    line("(let " + a + " (ptr long) (offset " + p + " 8))");
    line("(let " + r + " long (load long " + a + "))");
    return r;
  }
  // goto L unless the value at P has tag TAG.
  void guard_tag(const std::string &p, unsigned tag, const std::string &l) {
    std::string t = tag_at(p), c = reg();
    line("(let " + c + " bool (ne int " + t + " " + c_int(static_cast<long long>(tag)) + "))");
    line("(if " + c + " (then (goto \"" + l + "\")))");
  }
  void goto_if(const std::string &cond, const std::string &l) { line("(if " + cond + " (then (goto \"" + l + "\")))"); }
  std::string op2(const char *o, const char *type, const std::string &a, const std::string &b, const char *rt = nullptr) {
    std::string r = reg();
    line("(let " + r + " " + (rt ? rt : type) + " (" + o + " " + type + " " + a + " " + b + "))");
    return r;
  }
  void put_long(const std::string &p, const std::string &v) {
    if (const Unboxed *u = ub_dst(p)) {
      line("(set " + u->t + " " + c_int(PHP_LONG) + ")");
      line("(set " + u->v + " " + v + ")");
      return;
    }
    line("(store long " + p + " " + c_long(PHP_LONG) + ")");
    std::string a = reg();
    line("(let " + a + " (ptr long) (offset " + p + " 8))");
    line("(store long " + a + " " + v + ")");
  }
  void put_bool(const std::string &p, const std::string &b) {
    if (const Unboxed *u = ub_dst(p)) {
      std::string w = reg(), t = reg();
      line("(let " + w + " int (iconv int " + b + "))");
      line("(let " + t + " int (wadd int " + w + " " + c_int(PHP_FALSE) + "))");
      line("(set " + u->t + " " + t + ")");
      return;
    }
    std::string w = reg(), t = reg();
    line("(let " + w + " long (iconv long " + b + "))");
    line("(let " + t + " long (wadd long " + w + " " + c_long(PHP_FALSE) + "))");
    line("(store long " + p + " " + t + ")");
  }
  // goto L when the long X is outside [-2^31, 2^31) (a product of two such values cannot overflow).
  void guard_half(const std::string &x, const std::string &l) {
    std::string s = op2("wadd", "long", x, c_long(2147483648LL));
    goto_if(op2("le.u", "long", c_long(4294967296LL), s, "bool"), l);
  }

  // The value at P as a double register: an integer is converted; goto L for any other type.
  std::string num_at(const std::string &p, const std::string &l) {
    std::string pa = reg(), r = reg(), lend = label(), lint = label();
    if (const Unboxed *u = ub_of(p)) {
      line("(let " + r + " double " + u->f + ")");
    } else {
      line("(let " + pa + " (ptr double) (offset " + p + " 8))");
      line("(let " + r + " double (load double " + pa + "))");
    }
    std::string t = tag_at(p);
    goto_if(op2("eq", "int", t, c_int(PHP_DOUBLE), "bool"), lend);
    goto_if(op2("ne", "int", t, c_int(PHP_LONG), "bool"), l);
    std::string x = long_at(p), f = reg();
    line("(let " + f + " double (i2f double " + x + "))");
    line("(set " + r + " " + f + ")");
    raw_label(lend);
    (void)lint;
    return r;
  }
  void put_double(const std::string &p, const std::string &v) {
    if (const Unboxed *u = ub_dst(p)) {
      line("(set " + u->t + " " + c_int(PHP_DOUBLE) + ")");
      line("(set " + u->f + " " + v + ")");
      return;
    }
    line("(store long " + p + " " + c_long(PHP_DOUBLE) + ")");
    std::string a = reg();
    line("(let " + a + " (ptr double) (offset " + p + " 8))");
    line("(store double " + a + " " + v + ")");
  }
  std::string not_bool(const std::string &b) {
    std::string i = reg(), r = reg();
    line("(let " + i + " int (iconv int " + b + "))");
    line("(let " + r + " bool (eq int " + i + " (const int 0)))");
    return r;
  }

  // The PV a place names, for the inline paths: the place itself, or, for a reference (the variables of top-level code
  // are references to the globals), the value it refers to, read through inline (a reference never holds another).
  // An unboxed variable keeps its token. The runtime's calls keep the place and resolve it themselves.
  std::string deref_at(const std::string &p) {
    if (ub_of(p)) return p;
    std::string q = reg(), t = reg(), c = reg(), lend = label();
    line("(let " + q + " " + kPV + " (offset " + p + " 0))");
    line("(let " + t + " int (load int " + p + "))");
    line("(let " + c + " bool (ne int " + t + " " + c_int(PHP_REFERENCE) + "))");
    goto_if(c, lend);
    std::string a = reg(), rv = reg();
    line("(let " + a + " " + kPtr + " (offset " + p + " 8))");
    line("(let " + rv + " " + kPtr + " (load " + kPtr + " " + a + "))");
    line("(set " + q + " (offset " + rv + " 8))");
    raw_label(lend);
    return q;
  }

  // DST = A op B, with an inline path when both are integers (and for arithmetic and comparisons, numbers).
  void binop_at(int op, const std::string &dst, const std::string &a, const std::string &b) {
    bool arith = op == PHPOP_ADD || op == PHPOP_SUB || op == PHPOP_MUL;
    bool bits = op == PHPOP_BAND || op == PHPOP_BOR || op == PHPOP_BXOR;
    bool ident = op == PHPOP_IDENTICAL || op == PHPOP_NOT_IDENTICAL;
    bool cmp = op == PHPOP_EQ || op == PHPOP_NE || ident || op == PHPOP_LT || op == PHPOP_LE || op == PHPOP_GT ||
               op == PHPOP_GE;
    bool div = op == PHPOP_DIV, mod = op == PHPOP_MOD;
    bool order = op == PHPOP_LT || op == PHPOP_LE || op == PHPOP_GT || op == PHPOP_GE;
    // outside loops (code run once is most of a program) only the integer path of arithmetic and ordering
    if ((!arith && !bits && !cmp && !div && !mod) || no_inline_ || (hot_ == 0 && !arith && !order)) {
      call_out("phprt_binop", {c_int(op), dst, a, b});
      return;
    }
    std::string ai = deref_at(a), bi = deref_at(b), di = deref_at(dst);
    bool flt = hot_ > 0 && (arith || div || (cmp && !ident));  // a float path
    std::string lslow = label(), ldone = label(), lflt = label();
    std::string miss = flt ? lflt : lslow;
    if (!div) {
      guard_tag(ai, PHP_LONG, miss);
      guard_tag(bi, PHP_LONG, miss);
      std::string x = long_at(ai), y = long_at(bi);
      if (arith) {
        std::string r;
        if (op == PHPOP_MUL) {
          guard_half(x, lslow);
          guard_half(y, lslow);
          r = op2("wmul", "long", x, y);
        } else {
          r = op2(op == PHPOP_ADD ? "wadd" : "wsub", "long", x, y);
          // add: overflow when both operands differ in sign from the result; sub: when x, y differ and x, r differ
          std::string m = op == PHPOP_ADD ? op2("and", "long", op2("xor", "long", x, r), op2("xor", "long", y, r))
                                          : op2("and", "long", op2("xor", "long", x, y), op2("xor", "long", x, r));
          goto_if(op2("lt.s", "long", m, c_long(0), "bool"), lslow);
        }
        put_long(di, r);
      } else if (mod) {
        // % 0 throws, % -1 is 0 (and INT64_MIN % -1 would trap): the runtime's
        goto_if(op2("le.u", "long", op2("wadd", "long", y, c_long(1)), c_long(1), "bool"), lslow);
        put_long(di, op2("crem", "long", x, y));
      } else if (bits) {
        put_long(di, op2(op == PHPOP_BAND ? "and" : op == PHPOP_BOR ? "or" : "xor", "long", x, y));
      } else {
        std::string c;
        switch (op) {
          case PHPOP_EQ: case PHPOP_IDENTICAL: c = op2("eq", "long", x, y, "bool"); break;
          case PHPOP_NE: case PHPOP_NOT_IDENTICAL: c = op2("ne", "long", x, y, "bool"); break;
          case PHPOP_LT: c = op2("lt.s", "long", x, y, "bool"); break;
          case PHPOP_LE: c = op2("le.s", "long", x, y, "bool"); break;
          case PHPOP_GT: c = op2("lt.s", "long", y, x, "bool"); break;
          default: c = op2("le.s", "long", y, x, "bool"); break;
        }
        put_bool(di, c);
      }
      jump(ldone);
    }
    if (flt) {
      raw_label(lflt);
      if (div) {
        // an integer quotient is the runtime's (int when exact): one operand must be a float here
        std::string ta = tag_at(ai), tb = tag_at(bi);
        std::string bothint = op2("and", "bool", op2("eq", "int", ta, c_int(PHP_LONG), "bool"),
                                  op2("eq", "int", tb, c_int(PHP_LONG), "bool"));
        goto_if(bothint, lslow);
      }
      std::string x = num_at(ai, lslow), y = num_at(bi, lslow);
      if (arith || div) {
        if (div) goto_if(op2("eq", "double", y, "(const double 0)", "bool"), lslow);
        const char *o = op == PHPOP_ADD ? "fadd" : op == PHPOP_SUB ? "fsub" : op == PHPOP_MUL ? "fmul" : "fdiv";
        put_double(di, op2(o, "double", x, y));
      } else {
        // IEEE comparisons are PHP's for floats: NAN compares false, and != is the negation of ==
        std::string c;
        switch (op) {
          case PHPOP_EQ: c = op2("eq", "double", x, y, "bool"); break;
          case PHPOP_NE: c = not_bool(op2("eq", "double", x, y, "bool")); break;
          case PHPOP_LT: c = op2("lt.f", "double", x, y, "bool"); break;
          case PHPOP_LE: c = op2("le.f", "double", x, y, "bool"); break;
          case PHPOP_GT: c = op2("lt.f", "double", y, x, "bool"); break;
          default: c = op2("le.f", "double", y, x, "bool"); break;
        }
        put_bool(di, c);
      }
      jump(ldone);
    }
    raw_label(lslow);
    call_out("phprt_binop", {c_int(op), dst, a, b});
    raw_label(ldone);
  }

  // ++/-- of the value at P (DST: the result, or the null PV for none), inline for an integer not at its limit.
  void incdec_at(int op, const std::string &p, const std::string &dst) {
    std::string lslow = label(), ldone = label();
    bool inc = op == PHPOP_PRE_INC || op == PHPOP_POST_INC;
    std::string pi = deref_at(p);
    guard_tag(pi, PHP_LONG, lslow);
    std::string x = long_at(pi);
    goto_if(op2("eq", "long", x, inc ? "(const long 9223372036854775807)" : "(const long -9223372036854775808)", "bool"),
            lslow);
    std::string n = op2(inc ? "wadd" : "wsub", "long", x, c_long(1));
    put_long(pi, n);
    if (dst != kNullPV) put_long(dst, op == PHPOP_PRE_INC || op == PHPOP_PRE_DEC ? n : x);
    jump(ldone);
    raw_label(lslow);
    call("phprt_incdec", {c_int(op), p, dst});
    raw_label(ldone);
  }

  // Runtime calls with an inline path for scalars: the fast case is spelled in IR, the rest calls the runtime.
  bool inline_call(const std::string &fn, const std::vector<std::string> &args) {
    if (no_inline_) return false;
    if (fn != "phprt_coerce" && hot_ == 0) return false;  // outside loops: the smaller call
    if (fn == "phprt_set_long" && args.size() == 2) {
      // the destination may be a reference (set_long writes through it)
      std::string lslow = label(), ldone = label();
      std::string t = tag_at(args[0]);
      goto_if(op2("eq", "int", t, c_int(PHP_REFERENCE), "bool"), lslow);
      put_long(args[0], args[1]);
      jump(ldone);
      raw_label(lslow);
      call_out(fn, args);
      raw_label(ldone);
      return true;
    }
    if ((fn == "phprt_copy" || fn == "phprt_assign") && args.size() == 2) {
      // a scalar source (undef, null, bool, int, float) is its 16 bytes; phprt_assign also writes through a reference
      std::string lslow = label(), ldone = label();
      std::string ts = tag_at(args[1]);
      goto_if(op2("lt.u", "int", c_int(PHP_DOUBLE), ts, "bool"), lslow);
      if (fn == "phprt_assign") goto_if(op2("eq", "int", tag_at(args[0]), c_int(PHP_REFERENCE), "bool"), lslow);
      const Unboxed *us = ub_of(args[1]), *ud = ub_dst(args[0]);
      std::string v = reg(), f = reg();
      if (us) {
        line("(let " + v + " long " + us->v + ")");
        line("(let " + f + " double " + us->f + ")");
      } else {
        std::string ps = reg(), pf = reg();
        line("(let " + ps + " (ptr long) (offset " + args[1] + " 8))");
        line("(let " + v + " long (load long " + ps + "))");
        if (ud) {
          line("(let " + pf + " (ptr double) (offset " + args[1] + " 8))");
          line("(let " + f + " double (load double " + pf + "))");
        }
      }
      if (ud) {
        line("(set " + ud->t + " " + ts + ")");
        line("(set " + ud->v + " " + v + ")");
        line("(set " + ud->f + " " + f + ")");
      } else {
        std::string pd = reg(), tl = reg();
        line("(let " + pd + " (ptr long) (offset " + args[0] + " 8))");
        line("(let " + tl + " long (iconv long " + ts + "))");
        line("(store long " + args[0] + " " + tl + ")");
        line("(store long " + pd + " " + v + ")");
        if (us) {
          std::string c = reg(), pf = reg();
          line("(let " + c + " bool (eq int " + ts + " " + c_int(PHP_DOUBLE) + "))");
          line("(let " + pf + " (ptr double) (offset " + args[0] + " 8))");
          line("(if " + c + " (then (store double " + pf + " " + f + ")))");
        }
      }
      jump(ldone);
      raw_label(lslow);
      call_out(fn, args);
      raw_label(ldone);
      return true;
    }
    if (fn == "phprt_coerce" && args.size() == 7) {
      unsigned tag = args[1] == c_int(PHPTYPE_INT) ? PHP_LONG : args[1] == c_int(PHPTYPE_FLOAT) ? PHP_DOUBLE
                     : args[1] == c_int(PHPTYPE_STRING) ? PHP_STRING : args[1] == c_int(PHPTYPE_ARRAY) ? PHP_ARRAY : 0;
      if (!tag) return false;
      std::string ldone = label();
      goto_if(op2("eq", "int", tag_at(args[0]), c_int(static_cast<long long>(tag)), "bool"), ldone);
      call_out(fn, args);
      raw_label(ldone);
      return true;
    }
    return false;
  }
  bool no_inline_ = false;
  bool own_args_ = false;  // this call hands its arguments over (phprt_args_owned): see prologue
  std::string owned_;     // the register holding that flag
  int hot_ = 0;  // loops being lowered

  // The truth of the value at P as an int register, inline for booleans and integers.
  std::string truthy_at(const std::string &p) {
    if (hot_ == 0 || no_inline_) return call_int("phprt_truthy", {p});
    std::string r = reg(), lslow = label(), ldone = label(), lint = label();
    line("(let " + r + " int (const int 0))");
    std::string t = tag_at(p);
    std::string lt = reg();
    line("(let " + lt + " bool (ne int " + t + " " + c_int(PHP_LONG) + "))");
    // a boolean: tag - FALSE
    std::string u = op2("wsub", "int", t, c_int(PHP_FALSE));
    goto_if(op2("le.u", "int", u, c_int(1), "bool"), lint);
    goto_if(lt, lslow);
    std::string x = long_at(p);
    std::string nz = op2("ne", "long", x, c_long(0), "bool");
    std::string zi = reg();
    line("(let " + zi + " int (iconv int " + nz + "))");
    line("(set " + r + " " + zi + ")");
    jump(ldone);
    raw_label(lint);
    line("(set " + r + " " + u + ")");
    jump(ldone);
    raw_label(lslow);
    std::string s = call_int("phprt_truthy", {p});
    line("(set " + r + " " + s + ")");
    raw_label(ldone);
    return r;
  }

  // The address of value I of the frame. An unboxed variable's is a token that line() replaces (ub_line).
  std::string P(int i) {
    if (i >= kCallBase && !ub_.count(i)) {  // a PCall: kept out of the frame, whose places are all values (phprt_frame_release)
      std::string r = reg();
      line("(let " + r + " " + kPV + " (offset $\"calls\" " + std::to_string((i - kCallBase) * 16) + "))");
      return r;
    }
    if (!ub_.empty() && ub_.count(i)) return "#U" + std::to_string(i) + "#";
    std::string r = reg();
    line("(let " + r + " " + kPV + " (offset $\"frame\" " + std::to_string(i * 16) + "))");
    return r;
  }

  void call(const std::string &fn, const std::vector<std::string> &args) {
    if (inline_call(fn, args)) return;
    call_out(fn, args);
  }
  void call_out(const std::string &fn, const std::vector<std::string> &args) {
    std::string s = "(eval (call void &\"" + fn + "\"";
    for (const std::string &a : args) s += " " + a;
    line(s + "))");
  }
  std::string call_ret(const std::string &type, const std::string &fn, const std::vector<std::string> &args) {
    std::string r = reg();
    std::string s = "(let " + r + " " + type + " (call " + type + " &\"" + fn + "\"";
    for (const std::string &a : args) s += " " + a;
    line(s + "))");
    return r;
  }
  std::string call_int(const std::string &fn, const std::vector<std::string> &args) { return call_ret("int", fn, args); }
  std::string call_ptr(const std::string &fn, const std::vector<std::string> &args) { return call_ret(kPV, fn, args); }
  // goto L when the int register R is zero (WHEN_ZERO) or not zero.
  void branch(const std::string &r, bool when_zero, const std::string &l) {
    std::string b = reg();
    line("(let " + b + " bool (" + (when_zero ? "eq" : "ne") + " int " + r + " (const int 0)))");
    line("(if " + b + " (then (goto \"" + l + "\")))");
  }

  std::string fname_ptr() { return cstr_ptr(d_->name); }
  std::string cstr_ptr(const std::string &s) { return "@\"" + mod_.str_name(s) + "\""; }
  // A member name: a literal, or the string value of an expression ($o->$name, $o->{'a b'}, Cls::$m()).
  std::string name_op(const Value &v) {
    if (v.k == Value::Str) return cstr_ptr(v.s);
    int x = fresh(v);
    return call_ret(kPtr, "phprt_name", {P(x)});
  }

  int tmp() {
    int i = ncv_ + ntmp_cur_++;
    if (ntmp_cur_ > ntmp_max_) ntmp_max_ = ntmp_cur_;
    if (ntmp_cur_ > ntmp_hw_) ntmp_hw_ = ntmp_cur_;
    return i;
  }
  // The place of a PCall (PHPRT_CALL_SLOTS values' worth), in the function's "calls" memory: given back at the end of
  // the statement that took it.
  static constexpr int kCallBase = 1 << 28;  // above the unboxed pseudo indices (ub_next_)
  int ncall_cur_ = 0, ncall_max_ = 0;
  int call_slots() {
    int i = kCallBase + ncall_cur_;
    ncall_cur_ += PHPRT_CALL_SLOTS;
    if (ncall_cur_ > ncall_max_) ncall_max_ = ncall_cur_;
    return i;
  }
  int tmp_n(int n) {
    int base = tmp();
    for (int i = 1; i < n; ++i) tmp();
    return base;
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
    if (v.get("name").k != Value::Str) refuse("variable variables here", v.line);
    return cv_.at(v.str("name"));
  }

  // ---------------------------------------------------------------- the class context

  const ClassDecl *lex_class() const { return cls_override_ ? cls_override_ : d_->cls; }

  // $this as a PObj* register (null when the code has none).
  std::string this_obj() {
    if (cls_override_ || !has_this_) return kNullPtr;
    if (d_->kind == FnDecl::Method || d_->kind == FnDecl::Main) return "%3";
    return call_ret(kPtr, "phprt_closure_this", {"%3"});
  }
  // The class of the code (self::, visibility), as a PClass* register.
  std::string scope_cls() {
    if (cls_override_) return class_global_load(*cls_override_);
    if (d_->kind == FnDecl::Method) return d_->in_trait ? trait_scope_ : class_global_load(*d_->cls);
    if (d_->kind == FnDecl::Closure) return call_ret(kPtr, "phprt_closure_scope", {"%3"});
    if (d_->kind == FnDecl::Main) return "%4";  // an included file runs in the scope of its includer
    return kNullPtr;
  }
  // The class static:: names.
  std::string called_cls() {
    if (cls_override_) return class_global_load(*cls_override_);
    if (d_->kind == FnDecl::Method) return "%4";
    if (d_->kind == FnDecl::Closure) return call_ret(kPtr, "phprt_closure_called", {"%3"});
    if (d_->kind == FnDecl::Main) return "%4";
    return kNullPtr;
  }
  bool in_trait() const { return lex_class() && (lex_class()->flags & PHPCLASS_TRAIT); }

  std::string resolve_class(const Node &n) { return resolve_class_name(cur_ns_, n.str("name"), &n); }

  // The class a NAME node names: KIND 0 a class, 1 self, 2 parent, 3 static.
  std::string class_ref(const Value &cv, int &kind) {
    const Node *n = N(cv);
    if (!n || !n->is("NAME")) {
      // $obj::m(), $name::CONST
      kind = 0;
      int v = expr(cv);
      return call_ret(kPtr, "phprt_class_of", {P(v)});
    }
    std::string ln = lower_ascii(n->str("name"));
    if (ln == "self") {
      kind = 1;
      if (lex_class() && !in_trait()) return class_global_load(*lex_class());
      if (lex_class() || d_->kind == FnDecl::Closure || d_->kind == FnDecl::Main) return scope_cls();
      refuse("self:: outside a class", n->line);
    }
    if (ln == "parent") {
      kind = 2;
      if (!lex_class() && d_->kind != FnDecl::Closure && d_->kind != FnDecl::Main)
        refuse("parent:: outside a class", n->line);
      return call_ret(kPtr, "phprt_class_parent", {lex_class() && !in_trait() ? class_global_load(*lex_class()) : scope_cls()});
    }
    if (ln == "static") {
      kind = 3;
      if (!lex_class() && d_->kind != FnDecl::Closure && d_->kind != FnDecl::Main)
        refuse("static:: outside a class", n->line);
      return called_cls();
    }
    kind = 0;
    return class_by_name(resolve_class(*n));
  }

  // ---------------------------------------------------------------- unboxed variables (--unbox)
  //
  // A local variable whose every value is null, a bool, an int or a float (by the native types of the code: parameter
  // types, literals, operators, casts and the return types of functions; PHPDoc is not trusted here) and whose address
  // never leaves the function (no reference, global, static, closure use, symbol table, try) lives in two registers,
  // its tag and its payload, which QBE keeps in machine registers. P() gives such a variable as a token: the inline
  // paths read and write the registers, and any other line using it (a runtime call) gets the variable's frame value
  // written from the registers before it and the registers read back after it, so the runtime sees what it always did.
  //
  // Two more kinds of value use the same tokens: a constant operand (an integer or float literal of an operator), whose
  // registers are constants, and the result of an operator on such values (a scalar), which has registers of its own.
  // Their memory, for a line that needs one, is a scratch value of the function (\"ubscratch\") holding it for that
  // line only.
  struct Unboxed {
    // the tag (int), the payload of a non-float (long) and of a float (double): registers, or constants
    std::string t, v, f;
    int kind = 0;  // 0: a variable (its frame value is its memory), 1: a temporary, 2: a constant
  };
  std::map<int, Unboxed> ub_;
  bool ub_active_ = false;  // the function's code may use unboxed values
  bool scalar_only_ = false;  // every variable of the function holds a scalar (see unbox_vars)
  int ub_next_ = 1 << 24;   // the pseudo frame indices of temporaries and constants
  int ub_scratch_ = 0;      // scratch values a line needs at most

  const Unboxed *ub_of(const std::string &p) const {
    if (ub_.empty() || p.size() < 4 || p[0] != '#' || p[1] != 'U') return nullptr;
    auto it = ub_.find(std::atoi(p.c_str() + 2));
    return it == ub_.end() ? nullptr : &it->second;
  }
  // A constant operand: tag TAG, payload BITS.
  int ub_const(unsigned tag, long long bits) {
    int i = ub_next_++;
    double d = 0;
    if (tag == PHP_DOUBLE) std::memcpy(&d, &bits, sizeof d);
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.17g", d);
    ub_[i] = Unboxed{c_int(tag), c_long(bits), std::string("(const double ") + buf + ")", 2};
    return i;
  }
  void ub_decl_regs(const Unboxed &u) {
    line("(let " + u.t + " int " + c_int(PHP_UNDEF) + ")");
    line("(let " + u.v + " long " + c_long(0) + ")");
    line("(let " + u.f + " double (const double 0))");
  }
  // A temporary in registers (for a scalar result).
  int ub_temp() {
    int i = ub_next_++;
    Unboxed u{reg(), reg(), reg(), 1};
    ub_decl_regs(u);
    ub_[i] = u;
    return i;
  }

  void ub_line(std::string s) {
    std::set<int> ids;
    for (std::size_t pos = s.find("#U"); pos != std::string::npos; pos = s.find("#U", pos + 2))
      ids.insert(std::atoi(s.c_str() + pos + 2));
    // the address must not outlive the line (the registers would miss a write through it)
    if (s.find("(offset ") != std::string::npos) throw std::logic_error("an unboxed value's address kept: " + s);
    std::vector<std::pair<std::string, std::string>> homes;
    int scratch = 0;
    for (int i : ids) {
      const Unboxed &u = ub_.at(i);
      std::string h = reg(), a = reg(), w = reg();
      if (u.kind == 0) body_ << "  (let " << h << " " << kPV << " (offset $\"frame\" " << i * 16 << "))\n";
      else body_ << "  (let " << h << " " << kPV << " (offset $\"ubscratch\" " << 16 * scratch++ << "))\n";
      body_ << "  (let " << a << " (ptr long) (offset " << h << " 8))\n";
      body_ << "  (let " << w << " long (iconv long " << u.t << "))\n";
      body_ << "  (store long " << h << " " << w << ")\n";
      ub_store_payload(u.t, u, a);
      std::string tok = "#U" + std::to_string(i) + "#";
      for (std::size_t pos; (pos = s.find(tok)) != std::string::npos;) s.replace(pos, tok.size(), h);
      homes.push_back({h, a});
    }
    if (scratch > ub_scratch_) ub_scratch_ = scratch;
    body_ << "  " << s << "\n";
    std::size_t k = 0;
    for (int i : ids) {
      const Unboxed &u = ub_.at(i);
      if (u.kind != 2) {
        std::string x = reg(), y = reg(), d = reg(), z = reg();
        body_ << "  (let " << x << " int (load int " << homes[k].first << "))\n";
        body_ << "  (set " << u.t << " " << x << ")\n";
        body_ << "  (let " << y << " long (load long " << homes[k].second << "))\n";
        body_ << "  (set " << u.v << " " << y << ")\n";
        body_ << "  (let " << d << " (ptr double) (offset " << homes[k].second << " 0))\n";
        body_ << "  (let " << z << " double (load double " << d << "))\n";
        body_ << "  (set " << u.f << " " << z << ")\n";
      }
      ++k;
    }
  }
  // The payload of U (tag TAG, a register) stored at A (a long *): the float register for a float.
  void ub_store_payload(const std::string &tag, const Unboxed &u, const std::string &a) {
    std::string c = reg(), d = reg();
    body_ << "  (store long " << a << " " << u.v << ")\n";
    body_ << "  (let " << c << " bool (eq int " << tag << " " << c_int(PHP_DOUBLE) << "))\n";
    body_ << "  (let " << d << " (ptr double) (offset " << a << " 0))\n";
    body_ << "  (if " << c << " (then (store double " << d << " " << u.f << ")))\n";
  }
  // A write of the registers of P: not of a constant.
  const Unboxed *ub_dst(const std::string &p) const {
    const Unboxed *u = ub_of(p);
    if (u && u->kind == 2) throw std::logic_error("a write of a constant operand");
    return u;
  }
  // The value of an operand of an operator: an integer or float literal is a constant when unboxing.
  int operand(const Value &v) {
    if (ub_active_ && v.k == Value::Int) return ub_const(PHP_LONG, v.i);
    if (ub_active_ && v.k == Value::Float) {
      long long bits;
      std::memcpy(&bits, &v.d, sizeof bits);
      return ub_const(PHP_DOUBLE, bits);
    }
    return expr(v);
  }
  // Whether an operator on A and B (expressions) gives a scalar that a temporary in registers can hold.
  bool ub_scalar_op(int op, const Value &a, const Value &b) {
    if (!ub_active_) return false;
    unsigned t = ub_op(op, ub_type(a), ub_type(b));
    bool cmp = op == PHPOP_EQ || op == PHPOP_NE || op == PHPOP_IDENTICAL || op == PHPOP_NOT_IDENTICAL ||
               op == PHPOP_LT || op == PHPOP_LE || op == PHPOP_GT || op == PHPOP_GE;
    return cmp || op == PHPOP_SPACESHIP || !(t & U_ANY);  // a comparison is a bool (<=> an int) of any operands
  }

  // The types of the analysis: a set of PHP types; U_ANY is any other value (the variable stays in the frame).
  enum : unsigned { U_NULL = 1, U_FALSE = 2, U_TRUE = 4, U_INT = 8, U_FLOAT = 16, U_ANY = 32 };
  static constexpr unsigned U_BOOL = U_FALSE | U_TRUE, U_NUM = U_INT | U_FLOAT;
  struct UbWrite {
    std::string var;
    const Value *rhs;  // null for ++/--
    int op;            // 0: =, else the operator of op=
  };
  bool ub_ok_ = true;
  std::set<std::string> ub_bad_;
  std::map<std::string, unsigned> ub_ty_;
  std::vector<UbWrite> ub_writes_;

  static unsigned ub_type_text(const std::string &text) {
    unsigned m = 0;
    std::string t = text;
    if (!t.empty() && t[0] == '?') {
      m |= U_NULL;
      t = t.substr(1);
    }
    std::size_t b = 0;
    while (b <= t.size()) {
      std::size_t e = t.find('|', b);
      if (e == std::string::npos) e = t.size();
      std::string p = lower_ascii(t.substr(b, e - b));
      if (p == "int") m |= U_INT;
      else if (p == "float") m |= U_FLOAT;
      else if (p == "bool") m |= U_BOOL;
      else if (p == "false") m |= U_FALSE;
      else if (p == "true") m |= U_TRUE;
      else if (p == "null" || p == "void") m |= U_NULL;
      else if (p == "never") {
      } else return U_ANY;
      b = e + 1;
    }
    return m;
  }
  unsigned ub_decl(const TypeDecl &td) {
    switch (td.type) {
      case PHPTYPE_INT: return U_INT | (td.nullable ? U_NULL : 0);
      case PHPTYPE_FLOAT: return U_FLOAT | (td.nullable ? U_NULL : 0);
      case PHPTYPE_BOOL: return U_BOOL | (td.nullable ? U_NULL : 0);
      case PHPTYPE_NULL: return U_NULL;
      case 0: return td.text.empty() ? U_ANY : ub_type_text(td.text);
      default: return U_ANY;
    }
  }
  // The return types of the builtins (php_types.inc, from php's reflection).
  static const std::map<std::string, std::string> &builtin_returns() {
    static const std::map<std::string, std::string> t = [] {
      std::map<std::string, std::string> m;
#define FN(name, ret, params) m[name] = ret;
#define CLS(...)
#define METH(...)
#include "php_types.inc"
#undef FN
#undef CLS
#undef METH
      return m;
    }();
    return t;
  }

  void ub_bad_all(const Value &v) {
    const Node *n = N(v);
    if (!n) return;
    if (n->is("VAR") && n->get("name").k == Value::Str) ub_bad_.insert(n->str("name"));
    for (const auto &kv : n->kids) ub_bad_all(kv.second);
  }
  // A place written (or bound by reference): a variable there stays in the frame; its offsets are read.
  void ub_target(const Value &v) {
    const Node *n = N(v);
    if (!n) return;
    if (n->is("DIM")) {
      ub_target(n->get("expr"));
      ub_walk(n->get("dim"));
    } else if (n->is("PROP") || n->is("NULLSAFE_PROP")) {
      ub_target(n->get("expr"));
      ub_walk(n->get("prop"));
    } else if (n->is("STATIC_PROP")) {
      ub_walk(n->get("class"));
      ub_walk(n->get("prop"));
    } else if (n->is("ARRAY")) {
      for (const Value *iv : n->list())
        if (const Node *item = N(*iv)) {
          ub_walk(item->get("key"));
          ub_target(item->get("value"));
        }
    } else {
      ub_bad_all(v);
    }
  }
  // The arguments of a call: a variable passed (perhaps) by reference stays in the frame.
  void ub_args(const Value &argsv, bool known, int64_t byref) {
    const Node *al = N(argsv);
    if (!al) return;
    int i = 0;
    for (const Value *a : al->list()) {
      const Node *an = N(*a);
      bool r = !known || (i < 63 && ((byref >> i) & 1));
      if (an && an->is("NAMED_ARG")) {
        if (!known || byref) ub_target(an->get("expr"));
        else ub_walk(an->get("expr"));
      } else if (an && an->is("UNPACK")) {
        ub_bad_all(*a);
      } else if (r && an && an->is("VAR")) {
        ub_bad_all(*a);
      } else if (r && is_place(*a)) {
        ub_target(*a);
      } else {
        ub_walk(*a);
      }
      ++i;
    }
  }
  void ub_walk(const Value &v) {
    const Node *n = N(v);
    if (!n) return;
    if (n->is("FUNC_DECL") || n->is("CLASS")) return;
    if (n->is("CLOSURE")) {
      if (const Node *uses = n->node("uses"))
        for (const Value *u : uses->list()) ub_bad_.insert(N(*u)->str("name"));
      return;
    }
    if (n->is("ARROW_FUNC")) {
      std::vector<std::string> free;
      arrow_free_vars(*n, free);
      for (const std::string &name : free) ub_bad_.insert(name);
      return;
    }
    if (n->is("TRY") || n->is("YIELD") || n->is("YIELD_FROM") || n->is("INCLUDE_OR_EVAL")) ub_ok_ = false;
    if (n->is("VAR")) {
      if (n->get("name").k != Value::Str) ub_ok_ = false;
      return;
    }
    auto is_var = [](const Value &x) { return is_kind(x, "VAR") && N(x)->get("name").k == Value::Str; };
    if (n->is("ASSIGN")) {
      if (is_var(n->get("var"))) ub_writes_.push_back({N(n->get("var"))->str("name"), &n->get("expr"), 0});
      else ub_target(n->get("var"));
      ub_walk(n->get("expr"));
      return;
    }
    if (n->is("ASSIGN_OP")) {
      if (is_var(n->get("var")) && n->flag_text() != "BINARY_COALESCE")
        ub_writes_.push_back({N(n->get("var"))->str("name"), &n->get("expr"), binop_of(*n)});
      else ub_target(n->get("var"));
      ub_walk(n->get("expr"));
      return;
    }
    if (n->is("PRE_INC") || n->is("PRE_DEC") || n->is("POST_INC") || n->is("POST_DEC")) {
      if (is_var(n->get("var"))) ub_writes_.push_back({N(n->get("var"))->str("name"), nullptr, 0});
      else ub_target(n->get("var"));
      return;
    }
    if (n->is("ASSIGN_REF") || n->is("ISSET") || n->is("EMPTY") || n->is("UNSET") || n->is("GLOBAL") ||
        n->is("STATIC") || n->is("CATCH")) {
      ub_bad_all(v);
      return;
    }
    if (n->is("FOREACH")) {
      ub_walk(n->get("expr"));
      ub_target(n->get("value"));
      ub_target(n->get("key"));
      ub_walk(n->get("stmts"));
      return;
    }
    if (n->is("ARRAY_ELEM") && n->flag("ARRAY_ELEM_REF")) {
      ub_bad_all(v);
      return;
    }
    if (n->is("CALL")) {
      const Node *callee = n->node("expr");
      bool known = false;
      int64_t byref = 0;
      if (callee && callee->is("NAME")) {
        auto qn = resolve_fn_name(cur_ns_, callee->str("name"), callee, false);
        std::string name = lower_ascii(qn.second.empty() ? qn.first : qn.second);
        auto fit = mod_.fns.find(lower_ascii(qn.first));
        auto bit = builtins().find(name);
        if (fit != mod_.fns.end()) known = true, byref = fit->second->byref;
        else if (bit != builtins().end()) known = true, byref = bit->second.byref;
      } else {
        ub_walk(n->get("expr"));
      }
      ub_args(n->get("args"), known, byref);
      return;
    }
    if (n->is("METHOD_CALL") || n->is("NULLSAFE_METHOD_CALL") || n->is("STATIC_CALL") || n->is("NEW")) {
      for (const auto &kv : n->kids)
        if (kv.first != "args") ub_walk(kv.second);
      ub_args(n->get("args"), false, 0);
      return;
    }
    for (const auto &kv : n->kids) ub_walk(kv.second);
  }

  unsigned ub_var(const std::string &name) {
    if (ub_bad_.count(name)) return U_ANY;
    auto it = ub_ty_.find(name);
    return it == ub_ty_.end() ? U_ANY : it->second;
  }
  static unsigned ub_op(int op, unsigned a, unsigned b) {
    if ((a | b) & U_ANY) return U_ANY;
    switch (op) {
      case PHPOP_ADD: case PHPOP_SUB: case PHPOP_MUL: case PHPOP_DIV: case PHPOP_POW: return U_NUM;
      case PHPOP_MOD: case PHPOP_SL: case PHPOP_SR: case PHPOP_BAND: case PHPOP_BOR: case PHPOP_BXOR: return U_INT;
      default: return U_ANY;
    }
  }
  unsigned ub_type(const Value &v) {
    if (v.k == Value::Int) return U_INT;
    if (v.k == Value::Float) return U_FLOAT;
    return ub_type_n(N(v));
  }
  unsigned ub_type_n(const Node *n) {
    if (!n) return U_ANY;
    if (n->is("VAR")) return n->get("name").k == Value::Str ? ub_var(n->str("name")) : U_ANY;
    if (n->is("CONST")) {
      const Node *nm = n->node("name");
      if (!nm) return U_ANY;
      std::string s = nm->str("name");
      if (!s.empty() && s[0] == '\\') s = s.substr(1);
      if (s.find('\\') != std::string::npos || (cur_ns_ && !cur_ns_->ns.empty() && cur_ns_->consts.count(s)))
        return U_ANY;
      std::string l = lower_ascii(s);
      if (l == "true") return U_TRUE;
      if (l == "false") return U_FALSE;
      if (l == "null") return U_NULL;
      if (const PhpConst *pc = php_constant(s)) return pc->kind == 'L' ? U_INT : pc->kind == 'D' ? U_FLOAT : U_ANY;
      return U_ANY;
    }
    if (n->is("BINARY_OP")) {
      const std::string f = n->flag_text();
      static const std::set<std::string> boolean = {
          "BINARY_BOOL_AND", "BINARY_BOOL_OR", "BINARY_BOOL_XOR", "BINARY_IS_IDENTICAL", "BINARY_IS_NOT_IDENTICAL",
          "BINARY_IS_EQUAL", "BINARY_IS_NOT_EQUAL", "BINARY_IS_SMALLER", "BINARY_IS_SMALLER_OR_EQUAL",
          "BINARY_IS_GREATER", "BINARY_IS_GREATER_OR_EQUAL"};
      if (boolean.count(f)) return U_BOOL;
      if (f == "BINARY_SPACESHIP") return U_INT;
      if (f == "BINARY_COALESCE") {
        unsigned a = ub_type(n->get("left"));
        return a & U_ANY ? U_ANY : (a & ~U_NULL) | ub_type(n->get("right"));
      }
      return ub_op(binop_of(*n), ub_type(n->get("left")), ub_type(n->get("right")));
    }
    if (n->is("UNARY_OP")) {
      const std::string f = n->flag_text();
      if (f == "UNARY_BOOL_NOT") return U_BOOL;
      unsigned a = ub_type(n->get("expr"));
      if (f == "UNARY_SILENCE") return a;
      if (a & U_ANY) return U_ANY;
      if (f == "UNARY_MINUS" || f == "UNARY_PLUS") return U_NUM;
      if (f == "UNARY_BITWISE_NOT") return U_INT;
      return U_ANY;
    }
    if (n->is("CAST")) {
      const std::string f = n->flag_text();
      return f == "TYPE_LONG" ? U_INT : f == "TYPE_DOUBLE" ? U_FLOAT : f == "TYPE_BOOL" ? U_BOOL : U_ANY;
    }
    if (n->is("ISSET") || n->is("EMPTY") || n->is("INSTANCEOF")) return U_BOOL;
    if (n->is("CONDITIONAL")) {
      const Value &t = n->get("true");
      return (t.is_null() ? ub_type(n->get("cond")) : ub_type(t)) | ub_type(n->get("false"));
    }
    if (n->is("ASSIGN")) return ub_type(n->get("expr"));
    if (n->is("ASSIGN_OP") && is_kind(n->get("var"), "VAR") && n->flag_text() != "BINARY_COALESCE")
      return ub_op(binop_of(*n), ub_type(n->get("var")), ub_type(n->get("expr")));
    if (n->is("PRE_INC") || n->is("PRE_DEC") || n->is("POST_INC") || n->is("POST_DEC")) {
      unsigned a = ub_type(n->get("var"));
      return a & U_ANY ? U_ANY : a | U_NUM;
    }
    if (n->is("CALL")) {
      const Node *callee = n->node("expr");
      if (!callee || !callee->is("NAME")) return U_ANY;
      auto qn = resolve_fn_name(cur_ns_, callee->str("name"), callee, false);
      std::string name = lower_ascii(qn.second.empty() ? qn.first : qn.second);
      auto fit = mod_.fns.find(lower_ascii(qn.first));
      if (fit != mod_.fns.end()) {
        const FnDecl &f = *fit->second;
        if (f.generator || f.returns_ref) return U_ANY;
        return ub_decl(parse_type(f.ret_type, f.line, true, f.cls));
      }
      if (builtins().count(name)) {
        auto it = builtin_returns().find(name);
        if (it != builtin_returns().end()) return ub_type_text(it->second);
      }
      return U_ANY;
    }
    return U_ANY;
  }

  // The analysis runs for every function (scalar_only_ needs it); the registers are made only when regs (--unbox).
  void unbox_vars(const std::vector<const Value *> &body, bool regs) {
    scalar_only_ = false;
    if (d_->kind == FnDecl::Main || d_->generator || needs_symtab_) return;
    for (const Value *s : body) ub_walk(*s);
    if (!ub_ok_) return;
    for (const FnDecl::Use &u : d_->uses) ub_bad_.insert(u.name);
    ub_bad_.insert("this");
    if (d_->params)
      for (const Value *pv : d_->params->list()) {
        const Node &p = *N(*pv);
        std::string name = p.str("name");
        if (p.flag("PARAM_REF") || p.flag("PARAM_VARIADIC")) {
          ub_bad_.insert(name);
          continue;
        }
        unsigned t = ub_decl(parse_type(p.get("type"), p.line, false, d_->cls));
        if (!p.get("default").is_null()) t |= ub_type(p.get("default"));
        if (t & U_ANY) ub_bad_.insert(name);
        else ub_ty_[name] |= t;
      }
    for (const auto &kv : cv_)
      if (kv.first[0] == '\1' || is_superglobal(kv.first)) ub_bad_.insert(kv.first);
    for (const auto &kv : cv_)
      if (!ub_bad_.count(kv.first)) ub_ty_[kv.first] |= 0;
    for (bool changed = true; changed;) {
      changed = false;
      for (const UbWrite &w : ub_writes_) {
        if (ub_bad_.count(w.var)) continue;
        unsigned t = !w.rhs ? (ub_var(w.var) & U_ANY ? U_ANY : ub_var(w.var) | U_NUM)
                     : w.op ? ub_op(w.op, ub_var(w.var), ub_type(*w.rhs)) : ub_type(*w.rhs);
        if (t & U_ANY) {
          ub_bad_.insert(w.var);
          changed = true;
        } else if ((ub_ty_[w.var] | t) != ub_ty_[w.var]) {
          ub_ty_[w.var] |= t;
          changed = true;
        }
      }
    }
    // every variable holds a scalar (or nothing): a function's return releases only its temporaries
    scalar_only_ = !names_func_args(d_->stmts);
    for (const auto &kv : cv_)
      if (ub_bad_.count(kv.first)) scalar_only_ = false;
    if (!regs) return;
    ub_active_ = true;
    for (const auto &kv : cv_) {
      if (ub_bad_.count(kv.first)) continue;
      Unboxed u{reg(), reg(), reg(), 0};
      ub_decl_regs(u);
      ub_[kv.second] = u;
    }
  }

  // ---------------------------------------------------------------- the variable scan

  void scan(const Value &v) {
    const Node *n = N(v);
    if (!n) return;
    if (n->is("FUNC_DECL") || n->is("CLASS")) return;
    if (n->is("CLOSURE")) {
      if (const Node *uses = n->node("uses"))
        for (const Value *u : uses->list()) cv(N(*u)->str("name"));
      return;
    }
    if (n->is("ARROW_FUNC")) {
      std::vector<std::string> free;
      arrow_free_vars(*n, free);
      for (const std::string &name : free) cv(name);
      return;
    }
    if (n->is("VAR")) {
      const Value &name = n->get("name");
      if (name.k == Value::Str) cv(name.s);
      else needs_symtab_ = true;  // $$name
    }
    if (n->is("INCLUDE_OR_EVAL")) needs_symtab_ = true;
    if (n->is("CALL")) {
      const Node *callee = n->node("expr");
      if (callee && callee->is("NAME")) {
        static const std::set<std::string> by_name = {"extract", "compact", "get_defined_vars"};
        if (by_name.count(lower_ascii(callee->str("name")))) needs_symtab_ = true;
      }
    }
    for (const auto &kv : n->kids) scan(kv.second);
  }

  // The goto labels of the function, with the try and catch bodies they are in.
  void scan_labels(const Value &v, std::vector<const Value *> &path, bool in_finally) {
    const Node *n = N(v);
    if (!n) return;
    if (n->is("FUNC_DECL") || n->is("CLASS") || n->is("CLOSURE") || n->is("ARROW_FUNC")) return;
    if (n->is("LABEL")) {
      GotoLabel &l = goto_labels_[n->str("name")];
      l.ir = label();
      l.path = path;
      l.in_finally = in_finally;
      return;
    }
    if (n->is("TRY")) {
      path.push_back(&n->get("try"));
      scan_labels(n->get("try"), path, in_finally);
      path.pop_back();
      for (const Value *cv : exprs_of(n->get("catches"))) {
        const Value &body = N(*cv)->get("stmts");
        path.push_back(&body);
        scan_labels(body, path, in_finally);
        path.pop_back();
      }
      scan_labels(n->get("finally"), path, true);
      return;
    }
    for (const auto &kv : n->kids) scan_labels(kv.second, path, in_finally);
  }

  void goto_stmt(const Node &s) {
    std::string name = s.str("label");
    auto it = goto_labels_.find(name);
    if (it == goto_labels_.end()) refuse("'goto' to undefined label '" + name + "'", s.line);
    const GotoLabel &l = it->second;
    if (l.in_finally) refuse("goto into a finally block", s.line);
    // the label's try and catch bodies must be around the goto too: php refuses a jump into one
    if (l.path.size() > tries_.size()) refuse("goto into a try block", s.line);
    for (std::size_t i = 0; i < l.path.size(); ++i)
      if (tries_[i].id != l.path[i]) refuse("goto into a try block", s.line);
    for (std::size_t i = 0; i < tries_.size(); ++i)
      if (!tries_[i].id) refuse("goto out of a finally block", s.line);
    unwind_to(l.path.size());
    jump(l.ir);
  }

  // ---------------------------------------------------------------- functions

  // A parameter bound to its argument: a by-value one takes it over when the call handed its arguments over (see
  // prologue), else assigns a copy, as before.
  void bind_arg(const char *bind, const std::string &slot, const std::string &arg) {
    // (an unboxed parameter is a register: the assignment the runtime path does for it stays)
    if (std::strcmp(bind, "phprt_assign") != 0 || !own_args_ || ub_of(slot)) {
      call(bind, {slot, arg});
      return;
    }
    // the argument's two words move into the parameter, which is empty (a fresh frame), and the argument is emptied: no
    // reference count changes. An undefined or a reference argument goes the way of phprt_assign.
    std::string lassign = label(), lend = label();
    branch(owned_, true, lassign);
    std::string t = tag_at(arg);
    goto_if(op2("eq", "int", t, c_int(PHP_UNDEF), "bool"), lassign);
    goto_if(op2("eq", "int", t, c_int(PHP_REFERENCE), "bool"), lassign);
    std::string a0 = reg(), a1 = reg(), d1 = reg(), s1 = reg();
    line("(let " + a0 + " long (load long " + arg + "))");
    line("(let " + a1 + " (ptr long) (offset " + arg + " 8))");
    line("(let " + s1 + " long (load long " + a1 + "))");
    line("(let " + d1 + " (ptr long) (offset " + slot + " 8))");
    line("(store long " + slot + " " + a0 + ")");
    line("(store long " + d1 + " " + s1 + ")");
    line("(store long " + arg + " (const long 0))");
    line("(store long " + a1 + " (const long 0))");
    jump(lend);
    put_label(lassign);
    call("phprt_assign", {slot, arg});
    put_label(lend);
  }
  // Whether a direct call handed over its arguments (phprt_args_owned, set just before the call and cleared here, first
  // of all). Then a by-value parameter takes the argument's value (bind_arg). A function that reads its arguments as an
  // array (func_get_args reads them after the parameters are bound), and a generator, keeps copying.
  static bool names_func_args(const Value &v) {
    if (v.k == Value::Str) {
      std::string l = lower_ascii(v.s);
      return l == "func_get_args" || l == "func_get_arg";
    }
    if (!v.is_node()) return false;
    for (const auto &kv : v.n->kids)
      if (names_func_args(kv.second)) return true;
    return false;
  }
  void prologue() {
    // a generator keeps its arguments for the body it runs later (phprt_gen_new copies them), so it copies too
    own_args_ = d_->kind != FnDecl::Main && !d_->generator && !names_func_args(d_->stmts);
    owned_ = reg();
    line("(let " + owned_ + " int " + (own_args_ ? std::string("(load int @\"phprt_args_owned\")") : std::string("(const int 0)")) + ")");
    line("(store int @\"phprt_args_owned\" (const int 0))");
    if (has_this_) {
      if (d_->kind == FnDecl::Method || d_->kind == FnDecl::Main) call("phprt_set_obj", {P(cv_.at("this")), "%3"});
      else call("phprt_set_obj", {P(cv_.at("this")), call_ret(kPtr, "phprt_closure_this", {"%3"})});
    }
    // the superglobals are the global variables of that name, in every scope ($GLOBALS is read apart)
    for (const auto &kv : cv_)
      if (is_superglobal(kv.first) && kv.first != "GLOBALS")
        call("phprt_bind_global", {P(kv.second), cstr_ptr(kv.first)});
    if (d_->kind == FnDecl::Method && d_->in_trait)
      trait_scope_ = call_ret(kPtr, "phprt_method_scope", {"%4", "%3", cstr_ptr(lower_ascii(d_->fname)), "&\"" + d_->ir + "\""});
    if (d_->kind == FnDecl::Main) return;
    // $x = &f() asks the callee for a reference (phprt_keep_ref, set just before the call); any other callee clears it
    if (d_->returns_ref) {
      keep_ref_ = reg();
      line("(let " + keep_ref_ + " int (load int @\"phprt_keep_ref\"))");
    }
    line("(store int @\"phprt_keep_ref\" (const int 0))");
    struct SymtabAtEnd {
      Fn &f;
      ~SymtabAtEnd() { f.bind_symtab(); }
    } at_end{*this};
    ret_ = parse_type(d_->ret_type, d_->line, true, d_->cls);
    std::vector<const Value *> params;
    if (d_->params) params = d_->params->list();
    int required = 0;
    bool variadic = false;
    // a function declared with int or float types is numeric code: all of it gets the inline paths
    auto numeric = [](const TypeDecl &t) { return t.type == PHPTYPE_INT || t.type == PHPTYPE_FLOAT; };
    if (numeric(ret_)) hot_ = 1;
    for (std::size_t i = 0; i < params.size(); ++i) {
      const Node &p = *N(*params[i]);
      if (numeric(parse_type(p.get("type"), p.line, false, d_->cls))) hot_ = 1;
      if (p.flag("PARAM_VARIADIC")) variadic = true;
      else if (p.get("default").is_null()) required = static_cast<int>(i) + 1;
    }
    {
      std::string cl = reg();
      line("(let " + cl + " int (load int @\"phprt_line\"))");
      line("(store int @\"phprt_caller_line\" " + cl + ")");
    }
    at_line(d_->line);
    call("phprt_check_args", {fname_ptr(), "%2", c_int(required),
                              c_int(variadic ? -1 : static_cast<long long>(params.size()))});
    for (std::size_t i = 0; i < params.size(); ++i) {
      const Node &p = *N(*params[i]);
      TypeDecl td = parse_type(p.get("type"), p.line, false, d_->cls);
      int slot = cv_.at(p.str("name"));
      if (p.flag("PARAM_VARIADIC")) {
        call("phprt_variadic", {P(slot), "%1", "%2", c_int(static_cast<long long>(i))});
        if (!td.none()) {
          // each element is checked
          refuse_if(td.type == 0 && !td.text.empty() && false, p.line);
        }
        continue;
      }
      std::string arg = reg();
      line("(let " + arg + " " + kPV + " (offset %1 " + std::to_string(i * 16) + "))");
      const char *bind = p.flag("PARAM_REF") ? "phprt_bind_param" : "phprt_assign";
      if (static_cast<int>(i) < required) {
        bind_arg(bind, P(slot), arg);
      } else {
        std::string lskip = label(), lend = label();
        // given, unless a named call skipped it
        branch(call_int("phprt_arg_given", {"%1", "%2", c_int(static_cast<long long>(i))}), false, lskip);
        int save = ntmp_cur_;
        int v = expr(p.get("default"));
        call("phprt_assign", {P(slot), P(v)});
        ntmp_cur_ = save;
        jump(lend);
        put_label(lskip);
        bind_arg(bind, P(slot), arg);
        put_label(lend);
      }
      coerce_param(td, slot, static_cast<int>(i + 1), p.str("name"));
    }
    // a closure's bound variables
    for (std::size_t i = 0; i < d_->uses.size(); ++i)
      call("phprt_closure_use", {"%3", c_int(static_cast<long long>(i)), P(cv_.at(d_->uses[i].name))});
    // promoted constructor parameters
    if (d_->is_ctor)
      for (const Value *pv : params) {
        const Node &p = *N(*pv);
        if (!p.flag("PARAM_MODIFIER_PUBLIC") && !p.flag("PARAM_MODIFIER_PROTECTED") &&
            !p.flag("PARAM_MODIFIER_PRIVATE") && !p.flag("PARAM_MODIFIER_READONLY"))
          continue;
        call("phprt_prop_assign", {kNullPV, P(cv_.at("this")), cstr_ptr(p.str("name")), P(cv_.at(p.str("name"))),
                                   scope_cls()});
      }
  }

  // phprt_coerce_t: phprt_scope says the class `static` (the called class) and `callable` (visibility) are checked from.
  void coerce_t(const std::vector<std::string> &args) {
    if (d_->kind != FnDecl::Main) {
      std::string c = d_->kind == FnDecl::Method || d_->kind == FnDecl::Closure ? called_cls() : kNullPtr;
      line("(store " + std::string(kPtr) + " @\"phprt_scope\" " + c + ")");
    }
    call("phprt_coerce_t", args);
  }

  // A function that uses its variables by name: they all go into one symbol table (at the end of its prologue).
  void bind_symtab() {
    if (!needs_symtab_ || d_->kind == FnDecl::Main) return;
    call("phprt_new_array", {P(symtab_)});
    for (const auto &kv : cv_) {
      if (kv.first == "this" || kv.first[0] == '\1' || is_superglobal(kv.first)) continue;
      call("phprt_symtab_add", {P(symtab_), cstr_ptr(kv.first), P(kv.second)});
    }
  }
  // A variable bound to another reference (global, static, =&, foreach by reference): its entry in the function's
  // symbol table follows, or compact() and the like would see the variable it was before.
  void rebound(const Value &v) {
    if (!needs_symtab_ || d_->kind == FnDecl::Main || !is_cv(v)) return;
    const std::string name = N(v)->str("name");
    if (name == "this" || is_superglobal(name)) return;
    call("phprt_symtab_add", {P(symtab_), cstr_ptr(name), P(var(*N(v)))});
  }
  // The symbol table of the code, as a PV * (NULL: the file's, the runtime's current one).
  std::string symtab_ptr() { return d_->kind == FnDecl::Main ? kNullPV : P(symtab_); }

  void at_file() {
    line("(store " + std::string(kPtr) + " @\"phprt_file\" @\"" + mod_.str_name(mod_.file) + "\")");
    line("(store int @\"phprt_strict\" " + c_int(mod_.strict_types) + ")");
  }

  static void refuse_if(bool c, int line) {
    if (c) refuse("this parameter", line);
  }

  void coerce_param(const TypeDecl &td, int slot, int argno, const std::string &pname) {
    if (td.type != 0) {
      if (td.type == PHPTYPE_MIXED) return;
      call("phprt_coerce", {P(slot), c_int(td.type), c_int(td.nullable), c_int(mod_.strict_types), fname_ptr(),
                            c_int(argno), cstr_ptr(pname)});
    } else if (!td.text.empty()) {
      coerce_t({P(slot), cstr_ptr(td.text), c_int(mod_.strict_types), fname_ptr(), c_int(argno),
                              cstr_ptr(pname)});
    }
  }

  // The way out of the function: what the frame's variables and temporaries hold is released (not for the top-level
  // code, whose variables are the globals), then return. The frame's size is known once the body is done: the
  // placeholder is replaced then.
  // The release of a few temporaries at the end of a statement: the tag is tested inline, and phprt_release is called only
  // for an array or a reference (the others need nothing).
  static constexpr int kInlineReleaseMax = 4;
  void release_temp_inline(int i) {
    std::string p = P(i);
    std::string t = tag_at(p);
    std::string lrel = label(), lnext = label();
    goto_if(op2("eq", "int", t, c_int(PHP_ARRAY), "bool"), lrel);
    goto_if(op2("eq", "int", t, c_int(PHP_REFERENCE), "bool"), lrel);
    jump(lnext);
    put_label(lrel);
    call("phprt_release", {p});
    put_label(lnext);
  }

  void epilogue() {
    if (d_->kind != FnDecl::Main) {
      if (scalar_only_) {  // the variables are scalars: only the temporaries (after the variables) can hold arrays and references
        std::string r = reg();
        line("(let " + r + " " + kPV + " (offset $\"frame\" " + std::to_string(ncv_ * 16) + "))");
        call("phprt_frame_release", {r, kTempsN});
      } else
        line("(eval (call void &\"phprt_frame_release\" $\"frame\" " + std::string(kFrameN) + "))");
    }
    line("(return)");
  }

  // Leaves the try blocks above DEPTH: their handlers are popped and their finally blocks run.
  void unwind_to(std::size_t depth) {
    std::vector<TryCtx> saved = tries_;
    for (std::size_t k = saved.size(); k-- > depth;) {
      tries_.resize(k);
      if (saved[k].handler) call("phprt_try_pop", {});
      if (saved[k].finally) stmts(*saved[k].finally);
    }
    tries_ = saved;
  }

  // ---------------------------------------------------------------- statements

  void stmts(const Value &v) {
    const Node *n = N(v);
    if (!n) return;
    if (n->is("STMT_LIST")) {
      for (const Value *s : n->list()) stmt(*s);
    } else {
      stmt(v);
    }
  }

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
    struct CallsBack {
      int &n, at;
      ~CallsBack() { n = at; }
    } calls_back{ncall_cur_, ncall_cur_};
    at_line(s.line);
    // the statements of a loop are where the inline copies pay for their size
    struct Hot {
      int &n;
      bool on;
      ~Hot() { if (on) --n; }
    } hot{hot_, s.is("WHILE") || s.is("DO_WHILE") || s.is("FOR") || s.is("FOREACH")};
    if (hot.on) ++hot_;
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
      loops_.push_back({lend, ltop, tries_.size()});
      stmts(s.get("stmts"));
      loops_.pop_back();
      jump(ltop);
      put_label(lend);
    } else if (s.is("DO_WHILE")) {
      std::string ltop = label(), lcont = label(), lend = label();
      put_label(ltop);
      loops_.push_back({lend, lcont, tries_.size()});
      stmts(s.get("stmts"));
      loops_.pop_back();
      put_label(lcont);
      int v = expr(s.get("cond"));
      branch(truthy_at(P(v)), false, ltop);
      put_label(lend);
    } else if (s.is("FOR")) {
      std::string ltop = label(), lcont = label(), lend = label();
      for (const Value *e : exprs_of(s.get("init"))) {
        expr(*e, true);
        ntmp_cur_ = save;
      }
      put_label(ltop);
      std::vector<const Value *> conds = exprs_of(s.get("cond"));
      for (std::size_t i = 0; i < conds.size(); ++i) {
        if (i + 1 == conds.size()) cond_false(*conds[i], lend);
        else expr(*conds[i], true);
        ntmp_cur_ = save;
      }
      loops_.push_back({lend, lcont, tries_.size()});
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
      foreach_stmt(s);
    } else if (s.is("SWITCH")) {
      int subj = expr(s.get("cond"));
      int t = tmp();
      call("phprt_copy", {P(t), P(subj)});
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
        branch(truthy_at(P(r)), false, labels.back());
        ntmp_cur_ = case_save;
      }
      jump(ldefault.empty() ? lend : ldefault);
      // `continue` inside a switch acts as `break` (PHP's rule), so both leave the switch.
      loops_.push_back({lend, lend, tries_.size()});
      for (std::size_t i = 0; i < cases.size(); ++i) {
        put_label(labels[i]);
        stmts(N(*cases[i])->get("stmts"));
      }
      loops_.pop_back();
      put_label(lend);
    } else if (s.is("GOTO")) {
      goto_stmt(s);
    } else if (s.is("LABEL")) {
      GotoLabel &l = goto_labels_[s.str("name")];
      // a finally block is lowered once per way out: only gotos are refused into it, so its copies need no label
      put_label(l.placed ? label() : l.ir);
      l.placed = true;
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
      unwind_to(l.tries);
      jump(brk ? l.brk : l.cont);
    } else if (s.is("RETURN") && !keep_ref_.empty() && is_place(s.get("expr")) &&
               !(is_kind(s.get("expr"), "VAR") && N(s.get("expr"))->get("name").k == Value::Str &&
                 N(s.get("expr"))->str("name") == "this")) {
      // function &f(): a reference to the place when the caller binds one, else its value
      const Value &e = s.get("expr");
      std::string lval = label(), lend = label();
      branch(keep_ref_, true, lval);
      {
        int save = ntmp_cur_;
        Target t = target(e);
        call("phprt_make_ref", {"%0", ptr(t)});
        ntmp_cur_ = save;
      }
      jump(lend);
      put_label(lval);
      {
        int save = ntmp_cur_;
        int v = expr(e);
        call("phprt_copy", {"%0", P(v)});
        ntmp_cur_ = save;
      }
      put_label(lend);
      unwind_to(0);
      epilogue();
    } else if (s.is("RETURN")) {
      const Value &e = s.get("expr");
      if (e.is_null()) {
        call("phprt_set_null", {"%0"});
      } else {
        int v = expr(e);
        call("phprt_copy", {"%0", P(v)});
      }
      if (d_->kind != FnDecl::Main) {
        if (ret_.type != 0 && ret_.type != PHPTYPE_MIXED)
          call("phprt_coerce", {"%0", c_int(ret_.type), c_int(ret_.nullable), c_int(mod_.strict_types), fname_ptr(),
                                c_int(0), kNullStr});
        else if (!ret_.text.empty())
          coerce_t({"%0", cstr_ptr(ret_.text), c_int(mod_.strict_types), fname_ptr(), c_int(0), kNullStr});
      }
      unwind_to(0);
      epilogue();
    } else if (s.is("UNSET")) {
      unset_target(s.get("var"), s.line);
    } else if (s.is("TRY")) {
      try_stmt(s);
    } else if (s.is("GLOBAL")) {
      const Node *v = s.node("var");
      if (!v || !v->is("VAR") || v->get("name").k != Value::Str) refuse("global of this expression", s.line);
      call("phprt_bind_global", {P(var(*v)), cstr_ptr(v->str("name"))});
      rebound(s.get("var"));
    } else if (s.is("STATIC")) {
      const Node *v = s.node("var");
      if (!v || !v->is("VAR")) refuse("static of this expression", s.line);
      std::string g = "@\"" + mod_.new_static() + "\"";
      std::string lskip = label();
      branch(call_int("phprt_static_fresh", {g}), true, lskip);
      const Value &dv = s.get("default");
      if (dv.is_null()) {
        call("phprt_set_null", {g});
      } else {
        int x = expr(dv);
        call("phprt_assign", {g, P(x)});
      }
      put_label(lskip);
      call("phprt_assign_ref", {P(var(*v)), g});
      rebound(s.get("var"));
    } else if (s.is("CONST_DECL")) {
      for (const Value *ev : s.list()) {
        const Node &el = *N(*ev);
        int x = expr(el.get("value"));
        std::string name = cur_ns_ && !cur_ns_->ns.empty() ? cur_ns_->ns + "\\" + el.str("name") : el.str("name");
        call("phprt_define", {cstr_ptr(name), P(x)});
        ntmp_cur_ = save;
      }
    } else if (s.is("FUNC_DECL")) {
      // a function declared where its statement runs (one at the top of the file is declared when the file starts)
      const FnDecl *f = mod_.fn_of_node.at(&s);
      if (!f->hoist) declare_fn(*f);
    } else if (s.is("CLASS")) {
      const ClassDecl *c = mod_.class_of_node.at(&s);
      if (!c->hoist) emit_class(*c);
    } else if (s.is("NAMESPACE")) {
      // namespace X; changes the resolution of the statements after it; namespace X { } of its block
      const NsCtx *ns = mod_.ns_of_node.at(&s);
      if (s.get("stmts").is_null()) {
        cur_ns_ = current_ns = ns;
      } else {
        const NsCtx *save_ns = cur_ns_;
        cur_ns_ = current_ns = ns;
        stmts(s.get("stmts"));
        cur_ns_ = current_ns = save_ns;
      }
    } else if (s.is("USE") || s.is("GROUP_USE")) {
      // the imports were read before lowering (lower_module)
    } else if (s.is("DECLARE")) {
      if (!N(s.get("stmts")) && strict_types_ok(s)) {
        // declare(strict_types=...) at the top of the file: read before lowering
      } else {
        refuse("declare other than strict_types at the top of the file", s.line);
      }
    } else if (is_statement_only(s)) {
      refuse_node(s);
    } else {
      // an expression statement; the arrays and references its temporaries hold are given up after it (php frees
      // them there), so that a copy of an array sharing a reference with a dead one does not keep it a reference
      int hw = ntmp_hw_;
      ntmp_hw_ = save;
      expr(sv, true);
      if (ntmp_hw_ > save) {
        if (ntmp_hw_ - save <= kInlineReleaseMax) {
          for (int k = save; k < ntmp_hw_; ++k) release_temp_inline(ncv_ + k);
        } else {
          std::string r = reg();
          line("(let " + r + " " + kPV + " (offset $\"frame\" " + std::to_string((ncv_ + save) * 16) + "))");
          call("phprt_frame_release", {r, c_int(ntmp_hw_ - save)});
        }
      }
      if (hw > ntmp_hw_) ntmp_hw_ = hw;
    }
    ntmp_cur_ = save;
  }

  static bool is_statement_only(const Node &s) {
    static const std::set<std::string> kinds = {"HALT_COMPILER", "USE_TRAIT"};
    return kinds.count(s.kind) != 0;
  }

  void foreach_stmt(const Node &s) {
    const Value &val = s.get("value");
    const Value &key = s.get("key");
    bool byref = is_kind(val, "REF");
    const Value &target_v = byref ? N(val)->get("var") : val;
    if (!is_kind(target_v, "VAR") && !is_kind(target_v, "ARRAY") && !is_kind(target_v, "PROP") &&
        !is_kind(target_v, "DIM"))
      refuse("a foreach value target of this kind", s.line);
    if (byref && !is_kind(target_v, "VAR")) refuse("foreach by reference into this target", s.line);
    bool key_place = !key.is_null() && !is_kind(key, "VAR");
    if (key_place && !is_kind(key, "PROP") && !is_kind(key, "DIM") && !is_kind(key, "STATIC_PROP"))
      refuse("a foreach key target of this kind", s.line);
    if (key_place && byref) refuse("foreach by reference with this key target", s.line);
    int iter = tmp(), pos = tmp();
    if (byref) {
      const Value &subj = s.get("expr");
      if (is_place(subj)) {
        Target t = target(subj);
        call("phprt_fe_reset_ref", {P(iter), P(pos), ptr(t)});
      } else {
        int v = expr(subj);
        int c = tmp();
        call("phprt_copy", {P(c), P(v)});
        call("phprt_fe_reset_ref", {P(iter), P(pos), P(c)});
      }
    } else {
      int subj = expr(s.get("expr"));
      call("phprt_fe_reset", {P(iter), P(pos), P(subj)});
    }
    int body_save = ntmp_cur_;
    std::string ltop = label(), lend = label();
    put_label(ltop);
    // a key into a property or an element: fetched into a temporary, assigned after the value (as php does)
    int ktmp = key_place ? tmp() : -1;
    std::string kp = key.is_null() ? kNullPV : key_place ? P(ktmp) : P(var(*N(key)));
    if (byref) {
      branch(call_int("phprt_fe_fetch_ref", {P(iter), P(pos), kp, P(var(*N(target_v)))}), true, lend);
      rebound(target_v);
    } else if (is_kind(target_v, "VAR")) {
      branch(call_int("phprt_fe_fetch", {P(iter), P(pos), kp, P(var(*N(target_v)))}), true, lend);
      if (key_place) assign_to(key, ktmp);
    } else {
      int t = tmp();
      branch(call_int("phprt_fe_fetch", {P(iter), P(pos), kp, P(t)}), true, lend);
      if (is_kind(target_v, "ARRAY")) destructure(*N(target_v), t);
      else assign_to(target_v, t);
      if (key_place) assign_to(key, ktmp);
      ntmp_cur_ = body_save;
    }
    loops_.push_back({lend, ltop, tries_.size()});
    stmts(s.get("stmts"));
    loops_.pop_back();
    jump(ltop);
    put_label(lend);
  }

  // try { } catch (...) { } finally { }: _setjmp on a handler the runtime keeps; a throw returns there with 1.
  void try_stmt(const Node &s) {
    const Value &fin = s.get("finally");
    const Value *finally = N(fin) && !N(fin)->list().empty() ? &fin : nullptr;
    std::string lcatch = label(), lnormal = label(), lfin_exc = label();
    std::string buf = call_ret(kPtr, "phprt_try_push", {});
    branch(call_int("_setjmp", {buf}), false, lcatch);
    tries_.push_back({true, finally, &s.get("try")});
    stmts(s.get("try"));
    tries_.pop_back();
    call("phprt_try_pop", {});
    jump(lnormal);
    put_label(lcatch);
    // a throw from another file's code lands here: this file again, and the next statement stores its line
    cur_line_ = -1;
    at_file();
    std::vector<const Value *> catches = exprs_of(s.get("catches"));
    std::vector<std::string> clause_labels;
    for (const Value *cv : catches) {
      const Node &c = *N(*cv);
      clause_labels.push_back(label());
      for (const Value *nv : N(c.get("class"))->list()) {
        std::string name = resolve_class(*N(*nv));
        branch(call_int("phprt_exc_is", {cstr_ptr(name)}), false, clause_labels.back());
      }
    }
    jump(lfin_exc);
    for (std::size_t i = 0; i < catches.size(); ++i) {
      const Node &c = *N(*catches[i]);
      put_label(clause_labels[i]);
      int save = ntmp_cur_;
      const Value &v = c.get("var");
      if (v.is_null()) {
        int t = tmp();
        call("phprt_exc_take", {P(t)});
      } else {
        call("phprt_exc_take", {P(var(*N(v)))});
      }
      ntmp_cur_ = save;
      if (finally) {
        // an exception or a return in the catch block still runs the finally block
        std::string b2 = call_ret(kPtr, "phprt_try_push", {});
        branch(call_int("_setjmp", {b2}), false, lfin_exc);
      }
      tries_.push_back({finally != nullptr, finally, &c.get("stmts")});
      stmts(c.get("stmts"));
      tries_.pop_back();
      if (finally) call("phprt_try_pop", {});
      jump(lnormal);
    }
    put_label(lfin_exc);
    cur_line_ = -1;
    at_file();
    {
      int save = ntmp_cur_;
      int t = tmp();
      call("phprt_exc_take", {P(t)});
      if (finally) stmts(*finally);
      call("phprt_rethrow", {P(t)});
      ntmp_cur_ = save;
    }
    put_label(lnormal);
    if (finally) stmts(*finally);
  }

  // goto L when E is falsy.
  void cond_false(const Value &e, const std::string &l) {
    const Node *n = N(e);
    if (n && n->is("BINARY_OP") && !no_inline_) {
      const std::string f = n->flag_text();
      int op = f == "BINARY_IS_SMALLER" ? PHPOP_LT : f == "BINARY_IS_SMALLER_OR_EQUAL" ? PHPOP_LE
               : f == "BINARY_IS_GREATER" ? PHPOP_GT : f == "BINARY_IS_GREATER_OR_EQUAL" ? PHPOP_GE : 0;
      if (op) {
        // an ordering of two integers branches on the comparison itself
        int a = operand(n->get("left"));
        int b = operand(n->get("right"));
        std::string pa = P(a), pb = P(b), lslow = label(), lcont = label();
        guard_tag(pa, PHP_LONG, lslow);
        guard_tag(pb, PHP_LONG, lslow);
        std::string x = long_at(pa), y = long_at(pb), c;
        if (op == PHPOP_LT) c = op2("lt.s", "long", x, y, "bool");
        else if (op == PHPOP_LE) c = op2("le.s", "long", x, y, "bool");
        else if (op == PHPOP_GT) c = op2("lt.s", "long", y, x, "bool");
        else c = op2("le.s", "long", y, x, "bool");
        goto_if(not_bool(c), l);
        jump(lcont);
        raw_label(lslow);
        int t = tmp();
        std::string pt = P(t);
        binop_at(op, pt, pa, pb);
        branch(call_int("phprt_truthy", {pt}), true, l);
        raw_label(lcont);
        return;
      }
    }
    int v = expr(e);
    branch(truthy_at(P(v)), true, l);
  }

  void unset_target(const Value &tv, int ln) {
    const Node *t = N(tv);
    if (t && t->is("VAR") && t->get("name").k != Value::Str) {
      // unset($$name): the variable of the symbol table
      int x = expr(t->get("name"));
      call("phprt_symtab_unset", {symtab_ptr(), P(x)});
    } else if (t && t->is("VAR")) {
      call("phprt_unset_var", {P(var(*t))});
    } else if (t && t->is("DIM") && !t->get("dim").is_null() && is_kind(t->get("expr"), "VAR") &&
               N(t->get("expr"))->get("name").k == Value::Str && N(t->get("expr"))->str("name") == "GLOBALS") {
      call("phprt_unset_global", {P(expr(t->get("dim")))});
    } else if (t && t->is("DIM") && !t->get("dim").is_null()) {
      Target base = target_dim_base(t->get("expr"));
      int k = expr(t->get("dim"));
      call("phprt_unset_dim", {ptr(base, static_cast<std::size_t>(-1), true), P(k)});
    } else if (t && t->is("PROP")) {
      Target base = target_obj(t->get("expr"));
      std::string nm = name_op(t->get("prop"));
      call("phprt_unset_prop", {ptr(base), nm, scope_cls()});
    } else {
      refuse("unset() of this expression", ln);
    }
  }

  // ---------------------------------------------------------------- lvalues

  [[noreturn]] void refuse_target(const Value &v) {
    const Node *n = N(v);
    int ln = n ? n->line : 0;
    if (n && (n->is("CALL") || n->is("METHOD_CALL") || n->is("STATIC_CALL")))
      refuse("writing to the result of a call", ln);
    if (n && (n->is("NULLSAFE_PROP") || n->is("NULLSAFE_METHOD_CALL"))) refuse("?-> in a write context", ln);
    refuse("an assignment to this expression", ln);
  }

  static bool is_place(const Value &v) {
    const Node *n = N(v);
    return n && (n->is("VAR") || n->is("DIM") || n->is("PROP") || n->is("STATIC_PROP"));
  }

  // An assignment target with its offsets evaluated into values, in source order; ptr() fetches it for writing.
  struct Step {
    bool prop;
    int key;           // dim: the offset value, -1 for [] (append)
    std::string name;  // prop
  };
  struct Target {
    enum { Var, Temp, SProp, VarVar, Global } base = Var;  // VarVar: $$name (temp: the name); Global: $GLOBALS[key]
    const Node *var = nullptr;
    int temp = -1;
    std::string cls, name;  // SProp: the class register and the property
    std::vector<Step> steps;
  };

  Target target(const Value &v) {
    const Node *n = N(v);
    if (n && n->is("VAR") && n->get("name").k != Value::Str) {
      Target t;
      t.base = Target::VarVar;
      int x = expr(n->get("name"));
      t.temp = tmp();
      call("phprt_copy", {P(t.temp), P(x)});
      return t;
    }
    if (n && n->is("DIM") && is_kind(n->get("expr"), "VAR") && N(n->get("expr"))->get("name").k == Value::Str &&
        N(n->get("expr"))->str("name") == "GLOBALS") {
      // $GLOBALS['x'] = ...: the global variable x
      if (n->get("dim").is_null()) refuse("$GLOBALS[] = ...", n->line);
      Target t;
      t.base = Target::Global;
      int x = expr(n->get("dim"));
      t.temp = tmp();
      call("phprt_copy", {P(t.temp), P(x)});
      return t;
    }
    if (n && n->is("VAR")) {
      if (n->str("name") == "GLOBALS") refuse("writing $GLOBALS as a whole", n->line);
      var(*n);
      if (n->str("name") == "this") refuse("assigning to $this", n->line);
      Target t;
      t.var = n;
      return t;
    }
    if (n && n->is("DIM")) {
      Target t = target_dim_base(n->get("expr"));
      const Value &dim = n->get("dim");
      if (!dim.is_null()) {
        int k = expr(dim);
        // A variable used as an offset is read now (its later changes do not move the target).
        if (is_kind(dim, "VAR")) {
          int c = tmp();
          call("phprt_copy", {P(c), P(k)});
          k = c;
        }
        t.steps.push_back({false, k, ""});
      } else {
        t.steps.push_back({false, -1, ""});
      }
      return t;
    }
    if (n && n->is("PROP")) {
      Target t = target_obj(n->get("expr"));
      t.steps.push_back({true, 0, name_op(n->get("prop"))});
      return t;
    }
    if (n && n->is("STATIC_PROP")) {
      int kind;
      Target t;
      t.base = Target::SProp;
      t.cls = class_ref(n->get("class"), kind);
      t.name = name_op(n->get("prop"));
      return t;
    }
    if (n && (n->is("CALL") || n->is("METHOD_CALL") || n->is("STATIC_CALL") || n->is("NULLSAFE_METHOD_CALL"))) {
      // f()[k] = v: the write goes to the value the call returns (an object's offsetSet, or a copy of an array, as
      // php's temporary)
      Target t;
      t.base = Target::Temp;
      int x = expr(v);
      t.temp = tmp();
      call("phprt_copy", {P(t.temp), P(x)});
      return t;
    }
    refuse_target(v);
  }

  // The base of a dimension written: a place, or the value of $this (ArrayAccess) or of an expression that is no place
  // (self::C[k], [..][k], ((array) $x)[k], met as a by-reference argument or in isset): a write goes to a temporary.
  Target target_dim_base(const Value &bv) {
    bool on_value = (is_kind(bv, "VAR") && N(bv)->get("name").k == Value::Str && N(bv)->str("name") == "this") ||
                    !(is_place(bv) || is_kind(bv, "CALL") || is_kind(bv, "METHOD_CALL") ||
                      is_kind(bv, "STATIC_CALL") || is_kind(bv, "NULLSAFE_METHOD_CALL"));
    if (!on_value) return target(bv);
    Target t;
    t.base = Target::Temp;
    int x = expr(bv);
    t.temp = tmp();
    call("phprt_copy", {P(t.temp), P(x)});
    return t;
  }

  // The object a property access is on: a place, or the value of an expression (an object is a handle, so a write
  // through a temporary copy reaches it).
  Target target_obj(const Value &v) {
    if (is_place(v) && !(is_kind(v, "VAR") && N(v)->str("name") == "this")) return target(v);
    Target t;
    t.base = Target::Temp;
    int x = expr(v);
    t.temp = tmp();
    call("phprt_copy", {P(t.temp), P(x)});
    return t;
  }

  std::string base_ptr(const Target &t) {
    if (t.base == Target::Temp) return P(t.temp);
    if (t.base == Target::VarVar) return call_ptr("phprt_symtab_place", {symtab_ptr(), P(t.temp)});
    if (t.base == Target::Global) return call_ptr("phprt_global_place", {P(t.temp)});
    // a place (written, or read by isset and ??): an uninitialized typed property is no error here
    if (t.base == Target::SProp) return call_ptr("phprt_sprop_w", {t.cls, t.name, scope_cls()});
    return P(var(*t.var));
  }

  // UNSET: the place an unset() reaches, whose missing elements are not created (phprt_dim_u).
  std::string ptr(const Target &t, std::size_t nsteps = static_cast<std::size_t>(-1), bool unset = false) {
    std::string p = base_ptr(t);
    for (std::size_t i = 0; i < t.steps.size() && i < nsteps; ++i) {
      const Step &s = t.steps[i];
      if (s.prop) p = call_ptr("phprt_prop_w", {p, s.name, scope_cls()});
      else if (unset && s.key >= 0) p = call_ptr("phprt_dim_u", {p, P(s.key)});
      else p = call_ptr("phprt_dim_w", {p, s.key < 0 ? kNullPV : P(s.key)});
    }
    return p;
  }

  // TARGET = the value V (a value already evaluated); returns the value written.
  int store(const Target &t, int v) {
    if (!t.steps.empty() && t.steps.back().prop) {
      std::string obj = ptr(t, t.steps.size() - 1);
      int r = tmp();
      call("phprt_prop_assign", {P(r), obj, t.steps.back().name, P(v), scope_cls()});
      return r;
    }
    if (!t.steps.empty()) {
      // the last offset: phprt_dim_assign (an ArrayAccess object's offsetSet)
      const Step &last = t.steps.back();
      std::string c = ptr(t, t.steps.size() - 1);
      call("phprt_dim_assign", {c, last.key < 0 ? kNullPV : P(last.key), P(v)});
      return v;
    }
    call("phprt_assign", {ptr(t), P(v)});
    return v;
  }

  void assign_to(const Value &target_v, int v) {
    Target t = target(target_v);
    store(t, v);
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
      int key = tmp();
      const Value &kv = item->get("key");
      if (!kv.is_null()) {
        int k = expr(kv);
        call("phprt_copy", {P(key), P(k)});
      } else {
        call("phprt_set_long", {P(key), c_long(next++)});
      }
      const Value &target_v = item->get("value");
      if (item->flag("ARRAY_ELEM_REF")) {
        // [&$a] = $arr: $a refers to the element (the source must be a place; refused otherwise)
        refuse("references in a list", item->line);
      }
      int elem = tmp();
      call("phprt_dim_r", {P(elem), P(v), P(key), c_int(0)});
      if (is_kind(target_v, "ARRAY")) {
        destructure(*N(target_v), elem);
      } else {
        assign_to(target_v, elem);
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
  int null_value() {
    int t = tmp();
    call("phprt_set_null", {P(t)});
    return t;
  }

  int constant(const Node &e) {
    const Node *nm = e.node("name");
    if (!nm) refuse("this constant", e.line);
    std::string n = nm->str("name");
    if (!n.empty() && n[0] == '\\') n = n.substr(1);
    std::string ln = lower_ascii(n);
    int t;
    if (n.find('\\') != std::string::npos || (cur_ns_ && !cur_ns_->ns.empty() && cur_ns_->consts.count(n))) {
      auto r = resolve_fn_name(cur_ns_, n, nm, true);
      t = tmp();
      call("phprt_constant", {P(t), cstr_ptr(r.first)});
    } else if (ln == "true" || ln == "false") {
      t = tmp();
      call("phprt_set_bool", {P(t), c_int(ln == "true")});
    } else if (ln == "null") {
      t = null_value();
    } else if (const PhpConst *pc = php_constant(n)) {
      switch (pc->kind) {
        case 'L':
          t = tmp();
          call("phprt_set_long", {P(t), c_long(pc->l)});
          break;
        case 'D': t = dbl(pc->d); break;
        case 'S': t = str(std::string(pc->s, pc->len)); break;
        case 'B':
          t = tmp();
          call("phprt_set_bool", {P(t), c_int(pc->l)});
          break;
        default: t = null_value(); break;
      }
    }
    else {
      // a constant of define() or const: looked up when it runs (in a namespace, its own first)
      auto r = resolve_fn_name(cur_ns_, n, nm, true);
      t = tmp();
      if (r.second.empty()) call("phprt_constant", {P(t), cstr_ptr(r.first)});
      else call("phprt_constant_ns", {P(t), cstr_ptr(r.first), cstr_ptr(r.second)});
    }
    return t;
  }

  // Evaluates CHILD outside the ?-> chain being lowered (an argument, an offset).
  int fresh(const Value &child) {
    std::string save_end = ns_end_;
    int save_res = ns_res_;
    ns_end_.clear();
    int v = expr(child);
    ns_end_ = save_end;
    ns_res_ = save_res;
    return v;
  }

  static bool chain_has_nullsafe(const Value &v) {
    for (const Node *n = N(v); n; n = N(n->get("expr"))) {
      if (n->is("NULLSAFE_PROP") || n->is("NULLSAFE_METHOD_CALL")) return true;
      if (!n->is("PROP") && !n->is("METHOD_CALL") && !n->is("DIM")) return false;
    }
    return false;
  }

  // For ?->: goto the end of the chain with null when the object value V is null.
  void nullsafe_check(int v) {
    std::string lgo = label(), lok = label();
    branch(call_int("phprt_isset", {P(v)}), false, lok);
    call("phprt_set_null", {P(ns_res_)});
    jump(ns_end_);
    put_label(lok);
  }

  // The value of V: the index of a frame value that holds it. A variable is its own value (not copied). VOID: the value
  // is not used (an expression statement), so a post-increment needs no copy of the old value.
  int expr(const Value &v, bool void_ctx = false) {
    switch (v.k) {
      case Value::Int: return lng(v.i);
      case Value::Float: return dbl(v.d);
      case Value::Str: return str(v.s);
      case Value::Null: return null_value();
      case Value::Node_: break;
    }
    const Node &e = *v.n;
    const std::string &k = e.kind;
    // the start of a ?-> chain: its value is ns_res_, a null in the chain jumps to its end
    if (ns_end_.empty() && (k == "PROP" || k == "METHOD_CALL" || k == "DIM" || k == "NULLSAFE_PROP" ||
                            k == "NULLSAFE_METHOD_CALL") &&
        chain_has_nullsafe(v)) {
      int res = tmp();
      std::string lend = label();
      ns_end_ = lend;
      ns_res_ = res;
      int x = expr_node(e, void_ctx);
      call("phprt_copy", {P(res), P(x)});
      put_label(lend);
      ns_end_.clear();
      ns_res_ = -1;
      return res;
    }
    return expr_node(e, void_ctx);
  }

  int expr_node(const Node &e, bool void_ctx) {
    const std::string &k = e.kind;
    at_line(e.line);
    if (k == "VAR") {
      if (e.get("name").k != Value::Str) return var_var(e);
      if (e.str("name") == "GLOBALS") {
        int t = tmp();
        call("phprt_globals_copy", {P(t)});
        return t;
      }
      return var(e);
    }
    if (k == "INCLUDE_OR_EVAL") {
      const std::string f = e.flag_text();
      int kind;
      if (f == "EXEC_INCLUDE") kind = PHPRT_INCLUDE;
      else if (f == "EXEC_INCLUDE_ONCE") kind = PHPRT_INCLUDE_ONCE;
      else if (f == "EXEC_REQUIRE") kind = PHPRT_REQUIRE;
      else if (f == "EXEC_REQUIRE_ONCE") kind = PHPRT_REQUIRE_ONCE;
      else if (!defer_missing) refuse("eval()", e.line);
      else {
        // --defer-missing: the rest of the file is compiled; eval() is an error when it runs
        expr(e.get("expr"));
        at_line(e.line);
        call("phprt_fatal", {cstr_ptr("Error"), cstr_ptr("eval() is not available in compiled code")});
        return tmp();
      }
      int path = expr(e.get("expr"));
      int t = tmp();
      call("phprt_include", {P(t), P(path), c_int(kind), symtab_ptr(), this_obj(), scope_cls()});
      after_call();
      return t;
    }
    if (k == "CONST") return constant(e);
    if (k == "MAGIC_CONST") {
      const std::string f = e.flag_text();
      if (f == "MAGIC_LINE") return lng(e.line);
      if (f == "MAGIC_FUNCTION") return str(d_->kind == FnDecl::Main ? "" : d_->fname);
      if (f == "MAGIC_CLASS" && in_trait()) {
        int t = tmp();
        call("phprt_class_name", {P(t), scope_cls()});
        return t;
      }
      if (f == "MAGIC_CLASS") return str(lex_class() ? lex_class()->name : "");
      if (f == "MAGIC_TRAIT") return str(in_trait() ? lex_class()->name : "");
      if (f == "MAGIC_METHOD")
        return str(d_->kind == FnDecl::Main ? "" : d_->kind == FnDecl::Method ? d_->name : d_->fname);
      if (f == "MAGIC_FILE") return str(mod_.file);
      if (f == "MAGIC_DIR") {
        std::size_t sl = mod_.file.rfind('/');
        return str(sl == std::string::npos ? "." : sl == 0 ? "/" : mod_.file.substr(0, sl));
      }
      if (f == "MAGIC_NAMESPACE") return str(cur_ns_ ? cur_ns_->ns : "");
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
      int kk = fresh(dim);
      int t = tmp();
      call("phprt_dim_r", {P(t), P(b), P(kk), c_int(0)});
      return t;
    }
    if (k == "PROP" || k == "NULLSAFE_PROP") {
      int o = expr(e.get("expr"));
      if (k == "NULLSAFE_PROP") nullsafe_check(o);
      std::string nm = name_op(e.get("prop"));
      int t = tmp();
      call("phprt_prop_r", {P(t), P(o), nm, scope_cls(), c_int(0)});
      return t;
    }
    if (k == "STATIC_PROP") {
      int kind;
      std::string c = class_ref(e.get("class"), kind);
      std::string p = call_ptr("phprt_sprop", {c, name_op(e.get("prop")), scope_cls()});
      int t = tmp();
      call("phprt_copy", {P(t), p});
      return t;
    }
    if (k == "CLASS_CONST") {
      const Value &cv = e.get("class");
      int kind;
      std::string c = class_ref(cv, kind);
      int t = tmp();
      call("phprt_cconst", {P(t), c, cstr_ptr(e.str("const")), scope_cls()});
      return t;
    }
    if (k == "CLASS_NAME") {
      const Node *cn = e.node("class");
      if (cn && cn->is("NAME")) {
        std::string name = cn->str("name");
        std::string ln = lower_ascii(name);
        if (ln != "self" && ln != "static" && ln != "parent") return str(resolve_class(*cn));
        if (ln == "self" && lex_class() && !in_trait()) return str(lex_class()->name);
      }
      int kind;
      std::string c = class_ref(e.get("class"), kind);
      int t = tmp();
      call("phprt_class_name", {P(t), c});
      return t;
    }
    if (k == "ASSIGN") {
      const Value &lhs = e.get("var");
      const Value &rhs = e.get("expr");
      if (is_kind(lhs, "ARRAY")) {
        int val = expr(rhs);
        int t = tmp();
        call("phprt_copy", {P(t), P(val)});
        destructure(*N(lhs), t);
        return t;
      }
      if (is_cv(lhs)) {
        int val = operand(rhs);
        Target t = target(lhs);
        int c = var(*N(lhs));
        if (val != c) call("phprt_assign", {P(c), P(val)});
        return c;
      }
      Target t = target(lhs);
      int val = expr(rhs);
      if (is_kind(rhs, "VAR")) {
        // the value is read before the element is fetched (a write may copy the array the variable shares)
        int c = tmp();
        call("phprt_copy", {P(c), P(val)});
        val = c;
      }
      return store(t, val);
    }
    if (k == "ASSIGN_REF") {
      const Value &lhs = e.get("var");
      const Value &rhs = e.get("expr");
      if (is_kind(rhs, "CALL") || is_kind(rhs, "METHOD_CALL") || is_kind(rhs, "STATIC_CALL")) {
        // $x = &f(): the reference a function &f() returns (a value from any other function)
        keep_ref_node_ = N(rhs);
        int v = expr(rhs);
        keep_ref_node_ = nullptr;
        Target dst = target(lhs);
        call("phprt_assign_ref_or_value", {ptr(dst), P(v)});
        rebound(lhs);
        // the call's slot must not keep the reference (a later write of the temporary would go through it)
        int r = tmp();
        call("phprt_copy", {P(r), P(v)});
        call("phprt_release", {P(v)});
        return is_cv(lhs) ? var(*N(lhs)) : r;
      }
      if (!is_place(rhs)) refuse("assignment by reference of this expression", e.line);
      // the source becomes a reference first (a later write of the target may move its array)
      Target src = target(rhs);
      int r = tmp();
      call("phprt_make_ref", {P(r), ptr(src)});
      Target dst = target(lhs);
      if (!dst.steps.empty() && dst.steps.back().prop) {
        call("phprt_assign_ref", {ptr(dst), P(r)});
      } else {
        call("phprt_assign_ref", {ptr(dst), P(r)});
      }
      call("phprt_release", {P(r)});
      rebound(lhs);
      return is_cv(lhs) ? var(*N(lhs)) : r;
    }
    if (k == "ASSIGN_OP") {
      const Value &lhs = e.get("var");
      if (e.flag_text() == "BINARY_COALESCE") return coalesce_assign(e);
      int op = binop_of(e);
      if (is_cv(lhs)) {
        int val = operand(e.get("expr"));
        int c = var(*N(lhs));
        { std::string pc = P(c); binop_at(op, pc, pc, P(val)); }
        return c;
      }
      Target t = target(lhs);
      int val = expr(e.get("expr"));
      int rv = tmp();
      call("phprt_copy", {P(rv), P(val)});
      std::string p = ptr(t);
      binop_at(op, p, p, P(rv));
      int r = tmp();
      call("phprt_copy", {P(r), p});
      return r;
    }
    if (k == "BINARY_OP") {
      const std::string f = e.flag_text();
      if (f == "BINARY_BOOL_AND" || f == "BINARY_BOOL_OR") return short_circuit(e, f == "BINARY_BOOL_AND");
      if (f == "BINARY_BOOL_XOR") {
        int a = expr(e.get("left"));
        int ta = tmp();
        call("phprt_set_bool", {P(ta), truthy_at(P(a))});
        int b = expr(e.get("right"));
        int tb = tmp();
        call("phprt_set_bool", {P(tb), truthy_at(P(b))});
        int t = tmp();
        call("phprt_binop", {c_int(PHPOP_NOT_IDENTICAL), P(t), P(ta), P(tb)});
        return t;
      }
      if (f == "BINARY_COALESCE") {
        int t = tmp();
        std::string lend = label();
        int a = quiet(e.get("left"));
        call("phprt_copy", {P(t), P(a)});
        branch(call_int("phprt_isset", {P(t)}), false, lend);
        int b = expr(e.get("right"));
        call("phprt_copy", {P(t), P(b)});
        put_label(lend);
        return t;
      }
      int op = binop_of(e);
      int a = operand(e.get("left"));
      // A temporary left operand stays; a variable is read when the operator runs (Zend's CV operands).
      int b = operand(e.get("right"));
      int t = ub_scalar_op(op, e.get("left"), e.get("right")) ? ub_temp() : tmp();
      binop_at(op, P(t), P(a), P(b));
      return t;
    }
    if (k == "UNARY_OP") {
      const std::string f = e.flag_text();
      int op;
      if (f == "UNARY_MINUS") op = PHPOP_NEG;
      else if (f == "UNARY_PLUS") op = PHPOP_PLUS;
      else if (f == "UNARY_BITWISE_NOT") op = PHPOP_BNOT;
      else if (f == "UNARY_BOOL_NOT") op = PHPOP_NOT;
      else if (f == "UNARY_SILENCE") {
        std::string saved = call_ret("int", "phprt_silence_begin", {});
        int a = expr(e.get("expr"));
        call("phprt_silence_end", {saved});
        return a;
      }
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
      else if (f == "TYPE_OBJECT") op = PHPOP_CAST_OBJECT;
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
      if (!is_place(tv)) refuse("++/-- of this expression", e.line);
      Target tg = target(tv);
      std::string p = ptr(tg);
      if (void_ctx) {
        incdec_at(op, p, kNullPV);
        return ncv_;  // unused
      }
      int t = tmp();
      incdec_at(op, p, P(t));
      return t;
    }
    if (k == "CONDITIONAL") {
      int t = ub_active_ && !(ub_type_n(&e) & U_ANY) ? ub_temp() : tmp();
      std::string lelse = label(), lend = label();
      const Value &tv = e.get("true");
      if (tv.is_null()) {  // a ?: b
        int c = expr(e.get("cond"));
        call("phprt_copy", {P(t), P(c)});
        branch(truthy_at(P(t)), false, lend);
      } else {
        cond_false(e.get("cond"), lelse);
        int a = expr(tv);
        call("phprt_copy", {P(t), P(a)});
        jump(lend);
      }
      put_label(lelse);
      int b = expr(e.get("false"));
      call("phprt_copy", {P(t), P(b)});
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
        r = call_int("phprt_isset", {P(quiet(tv))});
      } else if (n && n->is("DIM") && !n->get("dim").is_null()) {
        int b = quiet(n->get("expr"));
        int off = expr(n->get("dim"));
        r = call_int("phprt_isset_dim", {P(b), P(off)});
      } else if (n && (n->is("PROP") || n->is("NULLSAFE_PROP"))) {
        int b = quiet(n->get("expr"));
        std::string nm = name_op(n->get("prop"));
        r = call_int("phprt_isset_prop", {P(b), nm, scope_cls()});
      } else if (n && n->is("STATIC_PROP")) {
        r = call_int("phprt_isset", {P(quiet(tv))});
      } else if (n && n->is("CLASS_CONST")) {
        int x = expr(tv);
        r = call_int("phprt_isset", {P(x)});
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
      return null_value();
    }
    if (k == "THROW") {
      int val = expr(e.get("expr"));
      line("(store int @\"phprt_line\" " + c_int(e.line) + ")");
      call("phprt_throw", {P(val)});
      return null_value();
    }
    if (k == "INSTANCEOF") {
      int val = expr(e.get("expr"));
      const Node *cn = e.node("class");
      std::string r;
      if (cn && cn->is("NAME") && !is_relative_class(cn->str("name"))) {
        // no autoload for instanceof: an undeclared class is no object's
        r = call_int("phprt_instanceof_name", {P(val), cstr_ptr(resolve_class(*cn))});
      } else if (cn && cn->is("NAME")) {
        int kind;
        std::string c = class_ref(e.get("class"), kind);
        r = call_int("phprt_instanceof", {P(val), c});
      } else {
        // $x instanceof $name: an object's class, or a class name looked up without autoloading
        int cv = expr(e.get("class"));
        r = call_int("phprt_instanceof_dyn", {P(val), P(cv)});
      }
      int t = tmp();
      call("phprt_set_bool", {P(t), r});
      return t;
    }
    if (k == "CLONE") {
      int val = expr(e.get("expr"));
      int t = tmp();
      call("phprt_clone", {P(t), P(val), scope_cls()});
      return t;
    }
    if (k == "MATCH") return match(e);
    if (k == "CLOSURE" || k == "ARROW_FUNC") return closure(e);
    if (k == "CALL") return call_expr(e);
    if (k == "METHOD_CALL" || k == "NULLSAFE_METHOD_CALL") return method_call(e);
    if (k == "STATIC_CALL") return static_call(e);
    if (k == "NEW") return new_expr(e);
    if (k == "YIELD") {
      int save = ntmp_cur_;
      int kv = e.get("key").is_null() ? -1 : expr(e.get("key"));
      int vv = e.get("value").is_null() ? -1 : expr(e.get("value"));
      (void)save;
      int t = tmp();
      at_line(e.line);
      call("phprt_yield", {P(t), kv < 0 ? kNullPV : P(kv), vv < 0 ? kNullPV : P(vv)});
      return t;
    }
    if (k == "YIELD_FROM") {
      int save = ntmp_cur_;
      int v = expr(e.get("expr"));
      (void)save;
      int t = tmp();
      at_line(e.line);
      call("phprt_yield_from", {P(t), P(v)});
      return t;
    }
    refuse_node(e);
  }

  static bool is_relative_class(const std::string &name) {
    std::string ln = lower_ascii(name);
    return ln == "self" || ln == "static" || ln == "parent";
  }

  // $$name read: the variable of that name in the symbol table.
  int var_var(const Node &e) {
    int x = expr(e.get("name"));
    int t = tmp();
    call("phprt_symtab_get", {P(t), symtab_ptr(), P(x), c_int(0)});
    return t;
  }

  int short_circuit(const Node &e, bool is_and) {
    int t = tmp();
    std::string lend = label();
    int a = expr(e.get("left"));
    std::string ra = truthy_at(P(a));
    call("phprt_set_bool", {P(t), ra});
    branch(ra, is_and, lend);
    int b = expr(e.get("right"));
    call("phprt_set_bool", {P(t), truthy_at(P(b))});
    put_label(lend);
    return t;
  }

  // A literal of literals (null, booleans, numbers, strings, such arrays) as phprt_array_const's bytes: false if E is not.
  static void put_u64(std::string &out, uint64_t v) {
    for (int i = 0; i < 8; ++i) out += static_cast<char>((v >> (8 * i)) & 0xff);
  }
  static void put_str(std::string &out, const std::string &s) {
    put_u64(out, s.size());
    out += s;
  }
  // A string known when compiling: a literal, __FILE__, __DIR__, or a concatenation of those.
  bool const_string(const Value &v, std::string &out) {
    if (v.k == Value::Str) {
      out += v.s;
      return true;
    }
    const Node *n = N(v);
    if (!n) return false;
    if (n->is("MAGIC_CONST")) {
      std::string f = n->flag_text();
      if (f == "MAGIC_FILE") {
        out += mod_.file;
        return true;
      }
      if (f == "MAGIC_DIR") {
        std::size_t sl = mod_.file.rfind('/');
        out += sl == std::string::npos ? "." : sl == 0 ? "/" : mod_.file.substr(0, sl);
        return true;
      }
      return false;
    }
    if (n->is("BINARY_OP") && n->flag_text() == "BINARY_CONCAT")
      return const_string(n->get("left"), out) && const_string(n->get("right"), out);
    return false;
  }
  bool const_scalar(const Value &v, std::string &out) {
    if (v.k == Value::Int) {
      out += 'i';
      put_u64(out, static_cast<uint64_t>(v.i));
      return true;
    }
    if (v.k == Value::Float) {
      uint64_t bits;
      std::memcpy(&bits, &v.d, 8);
      out += 'd';
      put_u64(out, bits);
      return true;
    }
    if (v.k == Value::Str) {
      out += 's';
      put_str(out, v.s);
      return true;
    }
    const Node *n = N(v);
    if (!n) return false;
    if (n->is("ARRAY")) return const_array(*n, out);
    if (n->is("MAGIC_CONST") || n->is("BINARY_OP")) {
      std::string sv;
      if (!const_string(v, sv)) return false;
      out += 's';
      put_str(out, sv);
      return true;
    }
    if (n->is("CONST") && n->node("name") && !n->node("name")->flag("NAME_RELATIVE")) {
      std::string ln = lower_ascii(n->node("name")->str("name"));
      if (!ln.empty() && ln[0] == '\\') ln = ln.substr(1);
      if (ln == "null") out += 'N';
      else if (ln == "true") out += 'T';
      else if (ln == "false") out += 'F';
      else return false;
      return true;
    }
    if (n->is("UNARY_OP") && n->flag_text() == "UNARY_MINUS") {
      const Value &x = n->get("expr");
      if (x.k == Value::Int && x.i != 0) {  // -0 is int 0, and LONG_MIN's literal is a float
        out += 'i';
        put_u64(out, static_cast<uint64_t>(-x.i));
        return true;
      }
      if (x.k == Value::Float) {
        double d = -x.d;
        uint64_t bits;
        std::memcpy(&bits, &d, 8);
        out += 'd';
        put_u64(out, bits);
        return true;
      }
    }
    return false;
  }
  bool const_array(const Node &e, std::string &out) {
    std::vector<const Value *> items = e.list();
    out += 'A';
    put_u64(out, items.size());
    for (const Value *iv : items) {
      const Node *item = N(*iv);
      if (!item || !item->is("ARRAY_ELEM") || item->flag("ARRAY_ELEM_REF")) return false;
      const Value &kv = item->get("key");
      if (kv.is_null()) out += 'n';
      else if (kv.k == Value::Int || kv.k == Value::Str) {
        if (!const_scalar(kv, out)) return false;
      } else return false;
      if (!const_scalar(item->get("value"), out)) return false;
    }
    return true;
  }

  int array(const Node &e) {
    {
      std::string bytes;
      if (!e.list().empty() && const_array(e, bytes)) {
        // built once (phprt_array_const), then shared until written
        int t = tmp();
        std::string cache = "@\"" + mod_.new_static() + "\"";
        call("phprt_array_const", {P(t), cache, "@\"" + mod_.str_name(bytes) + "\"", c_long(static_cast<long long>(bytes.size()))});
        return t;
      }
    }
    int t = tmp();
    call("phprt_new_array", {P(t)});
    for (const Value *iv : e.list()) {
      const Node *item = N(*iv);
      if (!item) refuse("an empty element in an array literal", e.line);
      int save = ntmp_cur_;
      if (item->is("UNPACK")) {
        int x = expr(item->get("expr"));
        call("phprt_array_spread", {P(t), P(x)});
        ntmp_cur_ = save;
        continue;
      }
      if (!item->is("ARRAY_ELEM")) refuse_node(*item);
      std::string key = kNullPV;
      const Value &kv = item->get("key");
      if (!kv.is_null()) {
        int kk = expr(kv);
        int kc = tmp();
        call("phprt_copy", {P(kc), P(kk)});
        key = P(kc);
      }
      // [&$this]: php 4's idiom; $this is an object handle, so its value is the same
      bool ref_this = item->flag("ARRAY_ELEM_REF") && is_kind(item->get("value"), "VAR") &&
                      N(item->get("value"))->get("name").k == Value::Str && N(item->get("value"))->str("name") == "this";
      if (item->flag("ARRAY_ELEM_REF") && !ref_this) {
        const Value &x = item->get("value");
        if (!is_place(x)) refuse("a reference to this expression in an array", item->line);
        Target tg = target(x);
        int r = tmp();
        call("phprt_make_ref", {P(r), ptr(tg)});
        call("phprt_array_add_ref", {P(t), key, P(r)});
        call("phprt_release", {P(r)});
      } else {
        int val = expr(item->get("value"));
        call("phprt_array_add", {P(t), key, P(val)});
      }
      ntmp_cur_ = save;
    }
    return t;
  }

  // The value of V for ?? and isset: no warning for an undefined variable, a missing key or a non-array.
  int quiet(const Value &v) {
    const Node *n = N(v);
    if (n && n->is("VAR") && !is_cv(v)) {
      if (n->get("name").k == Value::Str) return expr(v);  // $GLOBALS
      int x = expr(n->get("name"));
      int t = tmp();
      call("phprt_symtab_get", {P(t), symtab_ptr(), P(x), c_int(1)});
      return t;
    }
    if (n && n->is("VAR")) return var(*n);
    if (n && n->is("DIM") && !n->get("dim").is_null()) {
      int b = quiet(n->get("expr"));
      int kk = expr(n->get("dim"));
      int t = tmp();
      call("phprt_dim_r", {P(t), P(b), P(kk), c_int(1)});
      return t;
    }
    if (n && (n->is("PROP") || n->is("NULLSAFE_PROP"))) {
      int b = quiet(n->get("expr"));
      std::string nm = name_op(n->get("prop"));
      int t = tmp();
      call("phprt_prop_r", {P(t), P(b), nm, scope_cls(), c_int(1)});
      return t;
    }
    if (n && n->is("STATIC_PROP")) {
      int kind;
      std::string c = class_ref(n->get("class"), kind);
      int t = tmp();
      call("phprt_sprop_q", {P(t), c, name_op(n->get("prop")), scope_cls()});
      return t;
    }
    return expr(v);
  }

  int coalesce_assign(const Node &e) {
    const Value &lhs = e.get("var");
    if (!is_place(lhs)) refuse("?\?= of this expression", e.line);
    int t = tmp();
    std::string lend = label();
    int cur = quiet(lhs);
    call("phprt_copy", {P(t), P(cur)});
    branch(call_int("phprt_isset", {P(t)}), false, lend);
    Target tg = target(lhs);
    int val = expr(e.get("expr"));
    call("phprt_copy", {P(t), P(val)});
    store(tg, t);
    put_label(lend);
    return t;
  }

  int match(const Node &e) {
    int subj = expr(e.get("cond"));
    int t = tmp();
    call("phprt_copy", {P(t), P(subj)});
    int res = tmp();
    std::vector<const Value *> arms = exprs_of(e.get("stmts"));
    std::vector<std::string> labels;
    std::string ldefault, lend = label();
    int save = ntmp_cur_;
    for (const Value *av : arms) {
      const Node &a = *N(*av);
      labels.push_back(label());
      if (a.get("cond").is_null()) {
        ldefault = labels.back();
        continue;
      }
      for (const Value *cv : N(a.get("cond"))->list()) {
        int v = expr(*cv);
        int r = tmp();
        call("phprt_binop", {c_int(PHPOP_IDENTICAL), P(r), P(t), P(v)});
        branch(truthy_at(P(r)), false, labels.back());
        ntmp_cur_ = save;
      }
    }
    if (!ldefault.empty()) {
      jump(ldefault);
    } else {
      call("phprt_match_error", {P(t)});
    }
    for (std::size_t i = 0; i < arms.size(); ++i) {
      put_label(labels[i]);
      int v = expr(N(*arms[i])->get("expr"));
      call("phprt_copy", {P(res), P(v)});
      ntmp_cur_ = save;
      jump(lend);
    }
    put_label(lend);
    return res;
  }

  // function (...) use (...) { } and fn (...) => ...: the body is a function of its own (queued in the module); here,
  // the closure object with its bound variables.
  int closure(const Node &e) {
    mod_.closures.emplace_back();
    FnDecl &c = mod_.closures.back();
    c.kind = FnDecl::Closure;
    c.name = c.fname = "{closure}";
    c.ir = mod_.ir_name("cl_" + std::to_string(mod_.closures.size() - 1));
    c.ns = cur_ns_;
    c.params = e.node("params");
    c.ret_type = e.get("returnType");
    c.line = e.line;
    c.node = &e;  // Reflection's end line, doc comment and attributes (reflect_fn)
    c.cls = lex_class();
    c.is_static = e.flag("MODIFIER_STATIC");  // one written outside a class can still be bound to an object
    c.generator = e.flag("FUNC_GENERATOR");
    c.returns_ref = e.flag("FUNC_RETURNS_REF");
    if (e.is("ARROW_FUNC")) {
      c.stmts = e.get("stmts");
      std::vector<std::string> free;
      arrow_free_vars(e, free);
      for (const std::string &n : free) c.uses.push_back({n, false});
    } else {
      c.stmts = e.get("stmts");
      if (const Node *uses = e.node("uses"))
        for (const Value *u : uses->list()) c.uses.push_back({N(*u)->str("name"), N(*u)->flag("CLOSURE_USE_REF")});
    }
    int i = 0;
    for (const Value *p : c.params->list()) {
      if (N(*p)->flag("PARAM_REF") && i < 64) c.byref |= int64_t(1) << i;
      ++i;
    }
    int t = tmp();
    call("phprt_closure_new", {P(t), "&\"" + c.ir + "\"", c_long(c.byref), c_int(static_cast<long long>(c.uses.size())),
                               c_int(c.is_static), c.is_static ? kNullPtr : this_obj(), scope_cls(), called_cls(),
                               cstr_ptr(fn_info(c))});
    for (std::size_t u = 0; u < c.uses.size(); ++u) {
      auto it = cv_.find(c.uses[u].name);
      if (it == cv_.end() || is_superglobal(c.uses[u].name)) refuse("the variable $" + c.uses[u].name, e.line);
      call("phprt_closure_bind", {P(t), c_int(static_cast<long long>(u)), P(it->second), c_int(c.uses[u].byref)});
    }
    return t;
  }

  // ---------------------------------------------------------------- calls

  static bool is_argument_place(const Value &arg) {
    if (!is_place(arg)) return false;
    const Node *node = N(arg);
    return !node->is("VAR") || node->get("name").k != Value::Str ||
           (node->str("name") != "this" && node->str("name") != "GLOBALS");
  }

  // The arguments ARGS into the consecutive values from BASE. BYREF (when known) says which are by reference; with CS
  // (a PCall resolved at run time) the runtime says it for each argument that is a variable or an element.
  void args_into(const std::vector<const Value *> &args, int base, int64_t byref, int cs) {
    for (std::size_t i = 0; i < args.size(); ++i) {
      int save = ntmp_cur_;
      const Value &a = *args[i];
      bool place = is_argument_place(a);
      if (cs >= 0 && place) {
        std::string lval = label(), lend = label();
        branch(call_int("phprt_call_byref", {P(cs), c_int(static_cast<long long>(i))}), true, lval);
        Target t = target(a);
        call("phprt_make_ref", {P(base + static_cast<int>(i)), ptr(t)});
        ntmp_cur_ = save;
        jump(lend);
        put_label(lval);
        if (is_kind(a, "DIM") && N(a)->get("dim").is_null()) {
          // f($a[]) is a write only when the parameter is by reference
          call("phprt_fatal", {cstr_ptr("Error"), cstr_ptr("Cannot use [] for reading")});
        } else {
          int v = fresh(a);
          call("phprt_copy", {P(base + static_cast<int>(i)), P(v)});
        }
        put_label(lend);
      } else if (cs < 0 && i < 64 && (byref >> i) & 1) {
        if (!place) {
          // a value (end(explode(...))): php passes a temporary, with a notice for a call's result
          int v = fresh(a);
          int c = tmp();
          call("phprt_copy", {P(c), P(v)});
          call("phprt_make_ref", {P(base + static_cast<int>(i)), P(c)});
        } else {
          Target t = target(a);
          call("phprt_make_ref", {P(base + static_cast<int>(i)), ptr(t)});
        }
      } else {
        int v = fresh(a);
        // a temporary of the caller's frame is used once: its value moves into the argument
        if (v >= ncv_ && v < kCallBase && !ub_.count(v)) call("phprt_move", {P(base + static_cast<int>(i)), P(v)});
        else call("phprt_copy", {P(base + static_cast<int>(i)), P(v)});
      }
      ntmp_cur_ = save;
    }
  }

  // After a call: the argument slots that may hold references are emptied.
  void release_args(const std::vector<const Value *> &args, int base, int64_t byref, bool dynamic) {
    for (std::size_t i = 0; i < args.size(); ++i)
      if ((dynamic && is_argument_place(*args[i])) || (!dynamic && i < 64 && ((byref >> i) & 1)))
        call("phprt_release", {P(base + static_cast<int>(i))});
  }

  std::vector<const Value *> call_args(const Node &e, bool &callable_convert) {
    const Node *argl = e.node("args");
    callable_convert = argl && argl->is("CALLABLE_CONVERT");
    if (!argl || callable_convert) return {};
    return argl->list();
  }

  // ...$xs or name: among the arguments: the call goes through phprt_call_spread (by value).
  static bool has_unpack(const std::vector<const Value *> &args) {
    for (const Value *a : args)
      if (is_kind(*a, "UNPACK") || is_kind(*a, "NAMED_ARG")) return true;
    return false;
  }

  // A call with ...$xs among its arguments: the arguments into one array, then phprt_call_spread (values only).
  int spread_call(int cs, const std::vector<const Value *> &args) {
    bool keep = keep_now_;
    keep_now_ = false;
    int list = tmp();
    call("phprt_new_array", {P(list)});
    int pos = 0;  // the place of an argument before the first ...$xs: a by-reference parameter there gets a reference
    for (const Value *a : args) {
      int save = ntmp_cur_;
      if (is_kind(*a, "UNPACK")) {
        pos = -1;
        int v = fresh(N(*a)->get("expr"));
        call("phprt_array_spread", {P(list), P(v)});
      } else if (pos >= 0 && is_argument_place(*a)) {
        std::string lval = label(), ldone = label();
        branch(call_int("phprt_call_byref", {P(cs), c_int(pos)}), true, lval);
        Target tg = target(*a);
        int r = tmp();
        call("phprt_make_ref", {P(r), ptr(tg)});
        call("phprt_array_add_ref", {P(list), kNullPV, P(r)});
        call("phprt_release", {P(r)});
        jump(ldone);
        put_label(lval);
        int v = fresh(*a);
        call("phprt_array_add", {P(list), kNullPV, P(v)});
        put_label(ldone);
        pos++;
      } else if (is_kind(*a, "NAMED_ARG")) {
        int v = fresh(N(*a)->get("expr"));
        int k = str(N(*a)->str("name"));
        call("phprt_array_add", {P(list), P(k), P(v)});
      } else {
        int v = fresh(*a);
        call("phprt_array_add", {P(list), kNullPV, P(v)});
        if (pos >= 0) pos++;
      }
      ntmp_cur_ = save;
    }
    int ret = tmp();
    store_keep(keep);
    call("phprt_call_spread", {P(cs), P(ret), P(list)});
    after_call();
    return ret;
  }

  // A call through a PCall resolved into CS: the arguments, the call, the result.
  int dynamic_call(int cs, const std::vector<const Value *> &args, int base, int ret) {
    if (has_unpack(args)) return spread_call(cs, args);
    bool keep = keep_now_;
    keep_now_ = false;
    args_into(args, base, 0, cs);
    store_keep(keep);
    call("phprt_call", {P(cs), P(ret), P(base), c_int(static_cast<long long>(args.size()))});
    after_call();
    release_args(args, base, 0, true);
    return ret;
  }

  int call_expr(const Node &e) {
    bool keep = take_keep(e);
    bool cc;
    std::vector<const Value *> args = call_args(e, cc);
    int n = static_cast<int>(args.size());
    const Node *callee = e.node("expr");
    if (!callee || !callee->is("NAME")) {
      // $f(...), (expr)(...)
      int cs = call_slots();
      int f = fresh(e.get("expr"));
      // [$this, 'm'] sees the methods the calling code can see
      line("(store " + std::string(kPtr) + " @\"phprt_scope\" " + scope_cls() + ")");
      call("phprt_resolve_callable", {P(cs), P(f)});
      if (cc) {
        int t = tmp();
        call("phprt_closure_from_call", {P(t), P(cs)});
        return t;
      }
      int base = tmp_n(n ? n : 1);
      int ret = tmp();
      return keep_now_ = keep, dynamic_call(cs, args, base, ret);
    }
    auto qn = resolve_fn_name(cur_ns_, callee->str("name"), callee, false);
    std::string name = lower_ascii(qn.second.empty() ? qn.first : qn.second);  // the builtin it may be
    auto fit = mod_.fns.find(lower_ascii(qn.first));
    auto bit = builtins().find(name);
    if (name == "func_get_args" || name == "func_num_args" || name == "func_get_arg") {
      if (d_->kind == FnDecl::Main) refuse(name + "() outside a function", e.line);
      int t = tmp();
      if (name == "func_num_args") {
        call("phprt_func_num_args", {P(t), "%2"});
      } else if (name == "func_get_args") {
        call("phprt_func_get_args", {P(t), "%1", "%2", kNullPV});
      } else {
        if (n != 1) refuse("func_get_arg() without one argument", e.line);
        int i = fresh(*args[0]);
        call("phprt_func_get_args", {P(t), "%1", "%2", P(i)});
      }
      return t;
    }
    if ((name == "compact" || name == "extract" || name == "get_defined_vars") && fit == mod_.fns.end()) {
      // the variables of the code by name: its symbol table
      if (cc) refuse(name + "(...)", e.line);
      for (const Value *a : args)
        if (is_kind(*a, "UNPACK") || is_kind(*a, "NAMED_ARG")) refuse("this call of " + name + "()", e.line);
      int base = tmp_n(n ? n : 1);
      for (int i = 0; i < n; ++i) {
        int save = ntmp_cur_;
        int v = expr(*args[i]);
        call("phprt_copy", {P(base + i), P(v)});
        ntmp_cur_ = save;
      }
      int t = tmp();
      at_line(e.line);
      call("phprt_" + name, {P(t), symtab_ptr(), P(base), c_int(n)});
      return t;
    }
    if (fit == mod_.fns.end() && bit == builtins().end()) {
      if (!defer_missing && is_php_internal(name)) refuse("the function " + name + "() (not in the runtime)", e.line);
      // a function of another file, or declared when some code runs: found by name when the call runs
      int cs = call_slots();
      call("phprt_resolve_fn", {P(cs), cstr_ptr(qn.first), qn.second.empty() ? kNullStr : cstr_ptr(qn.second)});
      if (cc) {
        int t = tmp();
        call("phprt_closure_from_call", {P(t), P(cs)});
        return t;
      }
      int base = tmp_n(n ? n : 1);
      int ret = tmp();
      return keep_now_ = keep, dynamic_call(cs, args, base, ret);
    }
    if (cc) {
      // strlen(...): a Closure of the function
      int cs = call_slots();
      int nm = str(fit != mod_.fns.end() ? fit->second->name : name);
      call("phprt_resolve_callable", {P(cs), P(nm)});
      int t = tmp();
      call("phprt_closure_from_call", {P(t), P(cs)});
      return t;
    }
    if (has_unpack(args)) {
      int cs = call_slots();
      int nm = str(fit != mod_.fns.end() ? fit->second->name : name);
      call("phprt_resolve_callable", {P(cs), P(nm)});
      return keep_now_ = keep, spread_call(cs, args);
    }
    // The arguments: N consecutive values of the frame.
    int base = tmp_n(n ? n : 1);
    int ret = tmp();
    if (fit != mod_.fns.end()) {
      const FnDecl &f = *fit->second;
      args_into(args, base, f.byref, -1);
      store_keep(keep);
      line("(store int @\"phprt_args_owned\" (const int 1))");  // the callee takes the arguments (prologue)
      call(f.ir, {P(ret), P(base), c_int(n), kNullPtr, kNullPtr});
      after_call();
      release_args(args, base, f.byref, false);
      return ret;
    }
    const BuiltinInfo &b = bit->second;
    if (ub_active_ && name == "intdiv" && n == 2 && !is_kind(*args[0], "NAMED_ARG") && !is_kind(*args[1], "NAMED_ARG"))
      return intdiv_inline(*args[0], *args[1], b, base, ret);
    if (n < b.min || (b.max >= 0 && n > b.max)) {
      // the runtime's call raises PHP's ArgumentCountError
      int cs = call_slots();
      int nm = str(name);
      call("phprt_resolve_callable", {P(cs), P(nm)});
      return keep_now_ = keep, dynamic_call(cs, args, base, ret);
    }
    // the builtins that see the caller's class: those taking a callable (visibility of [$this, 'm']), and these
    static const std::set<std::string> scoped = [] {
      std::set<std::string> m = {"is_callable", "get_object_vars", "iterator_to_array", "constant"};
#define FN(name, ret, params) \
  if (std::string(params).find("callable") != std::string::npos) m.insert(name);
#define CLS(...)
#define METH(...)
#include "php_types.inc"
#undef FN
#undef CLS
#undef METH
      return m;
    }();
    if (scoped.count(name)) line("(store " + std::string(kPtr) + " @\"phprt_scope\" " + scope_cls() + ")");
    args_into(args, base, b.byref, -1);
    call("phprt_builtin", {c_int(b.id), P(ret), P(base), c_int(n)});
    if (scoped.count(name)) after_call();
    release_args(args, base, b.byref, false);
    return ret;
  }

  // intdiv(A, B) of two integers inline (not by -1, whose INT_MIN case is an error, nor by 0); else the builtin's call.
  int intdiv_inline(const Value &av, const Value &bv, const BuiltinInfo &b, int base, int ret) {
    int x = operand(av);
    int y = operand(bv);
    int t = ub_temp();
    std::string px = P(x), py = P(y), lslow = label(), ldone = label();
    guard_tag(px, PHP_LONG, lslow);
    guard_tag(py, PHP_LONG, lslow);
    std::string a = long_at(px), d = long_at(py);
    goto_if(op2("le.u", "long", op2("wadd", "long", d, c_long(1)), c_long(1), "bool"), lslow);
    put_long(P(t), op2("cdiv", "long", a, d));
    jump(ldone);
    raw_label(lslow);
    call("phprt_copy", {P(base), px});
    call("phprt_copy", {P(base + 1), py});
    call("phprt_builtin", {c_int(b.id), P(ret), P(base), c_int(2)});
    call("phprt_copy", {P(t), P(ret)});
    raw_label(ldone);
    return t;
  }

  int method_call(const Node &e) {
    bool keep = take_keep(e);
    bool cc;
    std::vector<const Value *> args = call_args(e, cc);
    int n = static_cast<int>(args.size());
    int o = expr(e.get("expr"));
    if (e.is("NULLSAFE_METHOD_CALL")) nullsafe_check(o);
    std::string nm = name_op(e.get("method"));
    int cs = call_slots();
    call("phprt_resolve_method", {P(cs), P(o), nm, scope_cls()});
    if (cc) {
      int t = tmp();
      call("phprt_closure_from_call", {P(t), P(cs)});
      return t;
    }
    int base = tmp_n(n ? n : 1);
    int ret = tmp();
    return keep_now_ = keep, dynamic_call(cs, args, base, ret);
  }

  int static_call(const Node &e) {
    bool keep = take_keep(e);
    bool cc;
    std::vector<const Value *> args = call_args(e, cc);
    int n = static_cast<int>(args.size());
    int cs = call_slots();
    int kind;
    std::string c = class_ref(e.get("class"), kind);
    std::string nm = name_op(e.get("method"));
    call("phprt_resolve_static", {P(cs), c, nm, this_obj(), called_cls(), scope_cls(),
                                  c_int(kind)});
    if (cc) {
      int t = tmp();
      call("phprt_closure_from_call", {P(t), P(cs)});
      return t;
    }
    int base = tmp_n(n ? n : 1);
    int ret = tmp();
    return keep_now_ = keep, dynamic_call(cs, args, base, ret);
  }

  int new_expr(const Node &e) {
    const Node *cn = e.node("class");
    const ClassDecl *anon = cn && cn->is("CLASS") ? mod_.class_of_node.at(cn) : nullptr;
    if (anon) {
      // declared once, the first time
      std::string ldone = label();
      branch(call_int("phprt_class_ready", {"@\"" + mod_.class_slot(anon->name) + "\""}), false, ldone);
      emit_class(*anon);
      put_label(ldone);
    }
    bool cc;
    std::vector<const Value *> args = call_args(e, cc);
    if (cc) refuse("new with (...)", e.line);
    int n = static_cast<int>(args.size());
    int obj = tmp();
    int cs = call_slots();
    int kind;
    std::string c = anon ? class_by_name(anon->name) : class_ref(e.get("class"), kind);
    line("(store int @\"phprt_line\" " + c_int(e.line) + ")");
    call("phprt_resolve_new", {P(cs), P(obj), c, scope_cls()});
    int base = tmp_n(n ? n : 1);
    int ret = tmp();
    dynamic_call(cs, args, base, ret);
    return obj;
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

int64_t byref_mask(const Node *params) {
  int64_t m = 0;
  int i = 0;
  for (const Value *p : params->list()) {
    if (N(*p)->flag("PARAM_REF") && i < 64) m |= int64_t(1) << i;
    ++i;
  }
  return m;
}

void check_fn_flags(const Node &) {}

// The runtime's own classes and interfaces (phprt_obj.c init_builtins): a class extending one is declared when the file
// starts.
bool is_runtime_class(const std::string &name) {
  static const std::set<std::string> names = {
      "stringable", "traversable", "iterator", "iteratoraggregate", "arrayaccess", "countable", "jsonserializable",
      "unitenum", "backedenum", "throwable", "stdclass", "closure", "exception", "error", "errorexception",
      "typeerror", "valueerror", "arithmeticerror", "divisionbyzeroerror", "argumentcounterror", "assertionerror",
      "unhandledmatcherror", "runtimeexception", "logicexception", "invalidargumentexception", "domainexception",
      "lengthexception", "outofrangeexception", "badfunctioncallexception", "badmethodcallexception",
      "outofboundsexception", "overflowexception", "rangeexception", "underflowexception",
      "unexpectedvalueexception", "jsonexception"};
  return names.count(lower_ascii(name)) != 0;
}

// An IR name piece for a PHP name (App\Foo -> App_Foo).
std::string ir_safe(const std::string &s) {
  std::string out;
  for (unsigned char c : s) out += std::isalnum(c) ? static_cast<char>(c) : '_';
  return out;
}

// The declarations of a file: every function and class (nested ones included), with the namespace each is written in.
class Collector {
 public:
  explicit Collector(Module &mod) : mod_(mod) {}

  // The file's statements; TOP: the top of the file (or of a namespace block), where declarations are hoisted.
  void top(const Node &list, NsCtx *ns) {
    for (const Value *sv : list.list()) {
      const Node *s = N(*sv);
      if (!s) continue;
      if (s->is("NAMESPACE")) {
        mod_.nss.emplace_back();
        NsCtx *n = &mod_.nss.back();
        n->ns = s->get("name").is_null() ? "" : s->str("name");
        mod_.ns_of_node[s] = n;
        if (const Node *b = s->node("stmts")) top(*b, n);
        else ns = n;
        continue;
      }
      if (s->is("USE")) {
        use(*s, *ns, "", s);
        continue;
      }
      if (s->is("GROUP_USE")) {
        std::string prefix = s->str("prefix");
        use(*N(s->get("uses")), *ns, prefix, s);
        continue;
      }
      walk(*sv, ns, true);
    }
  }

 private:
  Module &mod_;

  void use(const Node &u, NsCtx &ns, const std::string &prefix, const Node *outer) {
    for (const Value *ev : u.list()) {
      const Node &el = *N(*ev);
      std::string name = el.str("name");
      if (!prefix.empty()) name = prefix + "\\" + name;
      if (!name.empty() && name[0] == '\\') name = name.substr(1);
      std::string alias = el.get("alias").is_null() ? name.substr(name.rfind('\\') == std::string::npos ? 0 : name.rfind('\\') + 1)
                                                    : el.str("alias");
      // the kind: the element's flags in a group use, else the statement's
      const Node &kn = el.flag("USE_FUNCTION") || el.flag("USE_CONST") || el.flag("USE_NORMAL") ? el : *outer;
      if (kn.flag("USE_FUNCTION")) ns.functions[lower_ascii(alias)] = name;
      else if (kn.flag("USE_CONST")) ns.consts[alias] = name;
      else ns.classes[lower_ascii(alias)] = name;
    }
  }

  void walk(const Value &v, const NsCtx *ns, bool top) {
    const Node *n = N(v);
    if (!n) return;
    if (n->is("FUNC_DECL")) function(*n, ns, top);
    else if (n->is("CLASS")) klass(*n, ns, top && !n->flag("CLASS_ANONYMOUS"));
    for (const auto &kv : n->kids) walk(kv.second, ns, false);
  }

  void function(const Node &s, const NsCtx *ns, bool top) {
    check_fn_flags(s);
    mod_.decls.emplace_back();
    FnDecl &f = mod_.decls.back();
    f.kind = FnDecl::Function;
    f.name = ns && !ns->ns.empty() ? ns->ns + "\\" + s.str("name") : s.str("name");
    f.fname = f.name;
    f.lname = lower_ascii(f.name);
    f.ir = mod_.ir_name("fn_" + std::to_string(mod_.decls.size() - 1) + "_" + ir_safe(f.lname));
    f.params = s.node("params");
    f.stmts = s.get("stmts");
    f.ret_type = s.get("returnType");
    f.line = s.line;
    f.hoist = top;
    f.node = &s;
    f.ns = ns;
    if (!f.params) refuse("this function declaration", s.line);
    f.byref = byref_mask(f.params);
    f.generator = s.flag("FUNC_GENERATOR");
    f.returns_ref = s.flag("FUNC_RETURNS_REF");
    mod_.fn_of_node[&s] = &f;
  }

  void klass(const Node &s, const NsCtx *ns, bool top) {
    mod_.classes.emplace_back();
    ClassDecl &c = mod_.classes.back();
    auto rn = [&](const Value &v) { return resolve_class_name(ns, N(v)->str("name"), N(v)); };
    if (s.flag("CLASS_ANONYMOUS")) {
      // PHP's name, less the NUL byte after "@anonymous": the parent's or first interface's name (else "class"), the
      // file, the line and a counter
      const Node *ext = s.node("extends"), *impl = s.node("implements");
      std::string base = ext && ext->is("NAME") ? rn(s.get("extends"))
                         : impl && !impl->list().empty() ? rn(*impl->list()[0])
                                                         : "class";
      char hex[32];
      snprintf(hex, sizeof hex, "%x", static_cast<unsigned>(mod_.classes.size() - 1));
      c.name = base + "@anonymous" + mod_.file + ":" + std::to_string(s.line) + "$" + hex;
      c.anonymous = true;
    } else {
      c.name = s.str("name");
      if (ns && !ns->ns.empty()) c.name = ns->ns + "\\" + c.name;
    }
    c.lname = lower_ascii(c.name);
    c.idx = static_cast<int>(mod_.classes.size() - 1);
    c.node = &s;
    c.ns = ns;
    c.hoist = top;
    if (s.flag("CLASS_ABSTRACT")) c.flags |= PHPCLASS_ABSTRACT;
    if (s.flag("CLASS_FINAL")) c.flags |= PHPCLASS_FINAL;
    if (s.flag("CLASS_INTERFACE")) c.flags |= PHPCLASS_INTERFACE;
    if (s.flag("CLASS_TRAIT")) c.flags |= PHPCLASS_TRAIT;
    if (s.flag("CLASS_ENUM")) c.flags |= PHPCLASS_ENUM | PHPCLASS_FINAL;
    if (s.flag("CLASS_READONLY")) c.flags |= PHPCLASS_READONLY;
    if (const Node *groups = N(s.get("attributes")))
      for (const Value *gv : groups->list())
        for (const Value *av : N(*gv)->list()) {
          const Node *an = N(N(*av)->get("class"));
          if (lower_ascii(resolve_class_name(ns, an->str("name"), an)) == "allowdynamicproperties")
            c.flags |= PHPCLASS_DYNAMIC;
        }
    c.backed = !s.get("type").is_null();
    const Node *ext = s.node("extends");
    if (ext && ext->is("NAME")) {
      c.parent = rn(s.get("extends"));
    } else if (ext && ext->is("NAME_LIST")) {
      for (const Value *iv : ext->list()) c.ifaces.push_back(rn(*iv));
    }
    if (const Node *impl = s.node("implements"))
      for (const Value *iv : impl->list()) c.ifaces.push_back(rn(*iv));
    mod_.class_of_node[&s] = &c;
    if (const Node *body = s.node("stmts"))
      for (const Value *mv : body->list()) {
        const Node *m = N(*mv);
        if (!m) continue;
        if (m->is("USE_TRAIT")) c.uses.push_back(m);
        else if (m->is("METHOD") || m->is("PROP_GROUP") || m->is("CLASS_CONST_GROUP") || m->is("ENUM_CASE"))
          c.members.push_back(m);
        else refuse_node(*m);
      }
    std::set<std::string> done;
    for (const Node *m : c.members) {
      if (!m->is("METHOD")) continue;
      std::string ln = lower_ascii(m->str("name"));
      if (!done.insert(ln).second) refuse("redeclaring the method " + c.name + "::" + m->str("name"), m->line);
      check_fn_flags(*m);
      mod_.methods.emplace_back();
      FnDecl *f = &mod_.methods.back();
      f->kind = FnDecl::Method;
      f->fname = m->str("name");
      f->name = c.name + "::" + f->fname;
      f->ir = mod_.ir_name("m_" + std::to_string(c.idx) + "_" + ir_safe(ln));
      f->params = m->node("params");
      f->stmts = m->get("stmts");
      f->ret_type = m->get("returnType");
      f->line = m->line;
      f->node = m;  // Reflection's end line, doc comment and attributes (reflect_fn)
      f->cls = &c;
      f->ns = ns;
      f->in_trait = c.flags & PHPCLASS_TRAIT;
      f->flags = modifier_flags(*m);
      f->is_static = f->flags & PHPM_STATIC;
      f->is_ctor = ln == "__construct";
      f->abstract = m->get("stmts").is_null();
      if (f->abstract) f->flags |= PHPM_ABSTRACT;
      f->byref = byref_mask(f->params);
      f->generator = m->flag("FUNC_GENERATOR");
      f->returns_ref = m->flag("FUNC_RETURNS_REF");
      c.methods.push_back(f);
    }
  }
};

}  // namespace

std::string lower_module(const Node &file, const std::string &source_name, const std::string &id) {
  if (!file.is("STMT_LIST")) throw std::runtime_error("the tree is not a file (STMT_LIST)");
  Module mod;
  mod.id = id;
  {
    char buf[PATH_MAX];
    mod.file = realpath(source_name.c_str(), buf) ? std::string(buf) : source_name;
  }
  // declare(strict_types=...): only as the first statement (PHP's rule)
  {
    std::vector<const Value *> top = file.list();
    if (!top.empty() && is_kind(*top[0], "DECLARE") && strict_types_ok(*N(*top[0])))
      mod.strict_types = strict_types_of(*N(*top[0]));
  }
  mod.nss.emplace_back();
  NsCtx *file_ns = &mod.nss.back();
  Collector(mod).top(file, file_ns);
  mod.index();

  // Hoisting: a class at the top whose parent, interfaces and traits are the runtime's or other hoisted classes of the
  // file (PHP declares the others when their statement runs); in an order that has each one's dependencies first.
  std::map<std::string, ClassDecl *> top_classes;
  for (ClassDecl &c : mod.classes)
    if (c.hoist && !top_classes.emplace(c.lname, &c).second) c.hoist = false;
  auto deps_of = [](const ClassDecl &c) {
    std::vector<std::string> deps = c.ifaces;
    if (!c.parent.empty()) deps.push_back(c.parent);
    for (const Node *u : c.uses)
      for (const Value *tv : N(u->get("traits"))->list()) deps.push_back(resolve_class_name(c.ns, N(*tv)->str("name"), N(*tv)));
    return deps;
  };
  std::vector<ClassDecl *> order;
  {
    std::map<std::string, int> state;  // 1 visiting, 2 done, 3 not hoistable
    std::function<bool(ClassDecl &)> visit = [&](ClassDecl &c) -> bool {
      int &st = state[c.lname];
      if (st == 2) return true;
      if (st == 3 || st == 1) return false;
      st = 1;
      bool ok = true;
      for (const std::string &d : deps_of(c)) {
        auto it = top_classes.find(lower_ascii(d));
        if (it != top_classes.end()) ok = visit(*it->second) && ok;
        else ok = is_runtime_class(d) && ok;
      }
      state[c.lname] = ok ? 2 : 3;
      if (ok) order.push_back(&c);
      return ok;
    };
    for (ClassDecl &c : mod.classes)
      if (c.hoist) c.hoist = visit(c);
  }
  mod.hoisted_classes = order;

  // A class whose constants or defaults are not all literals evaluates them on first use, in an initializer of its own
  // (not a trait's: its members are copied into the classes using it when they are declared).
  std::vector<std::unique_ptr<FnDecl>> inits;
  for (ClassDecl &c : mod.classes) {
    if (c.flags & PHPCLASS_TRAIT) continue;
    bool literal = true;
    std::string scratch;
    for (const Node *m : c.members) {
      if (m->is("CLASS_CONST_GROUP"))
        for (const Value *e : N(m->get("const"))->list()) literal = literal && ser_literal(N(*e)->get("value"), scratch);
      if (m->is("PROP_GROUP"))
        for (const Value *e : N(m->get("props"))->list()) {
          const Value &dv = N(*e)->get("default");
          literal = literal && (dv.is_null() || ser_literal(dv, scratch));
        }
    }
    if (literal) continue;
    c.init_ir = "php_cinit_" + id + "_" + std::to_string(c.idx);
    auto f = std::make_unique<FnDecl>();
    f->kind = FnDecl::Method;
    f->name = c.name + "::{init}";
    f->fname = "{init}";
    f->ir = c.init_ir;
    f->cls = &c;
    f->is_static = true;
    f->ns = c.ns;
    inits.push_back(std::move(f));
  }
  std::ostringstream fns;
  for (auto &f : inits) {
    Fn g(mod, f.get());
    const ClassDecl *c = f->cls;
    fns << "\n" << g.lower({}, {}, [c](Fn &fn) { fn.class_member_exprs(*c, "%4", 2); });
  }
  for (FnDecl &f : mod.decls) {
    Fn g(mod, &f);
    std::vector<const Value *> body;
    if (const Node *b = N(f.stmts)) body = b->list();
    fns << "\n" << g.lower(body);
  }
  for (ClassDecl &c : mod.classes) {
    for (FnDecl *f : c.methods) {
      if (f->abstract) continue;
      Fn g(mod, f);
      std::vector<const Value *> body;
      if (const Node *b = N(f->stmts)) body = b->list();
      fns << "\n" << g.lower(body);
    }
  }
  {
    std::vector<const Value *> main_body;
    for (const Value *sv : file.list()) main_body.push_back(sv);
    // The CLI skips a #! line at the start of the script (php's tree has it as inline HTML).
    if (!main_body.empty() && is_kind(*main_body[0], "ECHO")) {
      const Value &x = N(*main_body[0])->get("expr");
      if (x.k == Value::Str && x.s.compare(0, 2, "#!") == 0 && N(*main_body[0])->line == 1) {
        std::size_t nl = x.s.find('\n');
        // (inline HTML right after the line would be printed too: not done)
        if (nl == std::string::npos || nl + 1 == x.s.size()) main_body.erase(main_body.begin());
      }
    }
    FnDecl main;
    main.kind = FnDecl::Main;
    main.name = "{main}";
    main.ir = "php_file_" + id;
    main.ns = file_ns;
    Fn g(mod, &main);
    fns << "\n" << g.lower(main_body, [](Fn &fn) { fn.file_prologue(); });
  }
  // the closures (lowering one may queue more)
  for (std::size_t i = 0; i < mod.closures.size(); ++i) {
    FnDecl &c = mod.closures[i];
    Fn g(mod, &c);
    std::vector<const Value *> body;
    const Node *b = N(c.stmts);
    if (b && b->is("STMT_LIST")) body = b->list();
    else body.push_back(&c.stmts);
    fns << "\n" << g.lower(body);
  }

  // the closures' Reflection arrays, registered when the file starts (file_prologue)
  fns << "\n(function \"" << mod.ir_name("reflect") << "\" (ret void) (params) (static)\n";
  for (const FnDecl &c : mod.closures)
    fns << "  (eval (call void &\"phprt_fn_reflect\" &\"" << c.ir << "\" @\"" << mod.str_name(reflect_fn(c, mod.file))
        << "\"))\n";
  fns << "  (return))\n";

  std::ostringstream out;
  out << "(ir-module \"" << source_name << "\" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4)"
      << " (double 8) (long_double 16)))\n";
  out << "(producer \"php\")\n";
  out << "(abi-type \"PV\" 16 8 (memory))\n";
  out << "(global \"phprt_file\" (ptr char) 8 8 (extern))\n";
  out << "(global \"phprt_strict\" int 4 4 (extern))\n";
  out << "(global \"phprt_line\" int 4 4 (extern))\n";
  out << "(global \"phprt_caller_line\" int 4 4 (extern))\n";
  out << "(global \"phprt_scope\" (ptr char) 8 8 (extern))\n";
  for (const auto &kv : mod.class_slots)
    out << "(global \"" << kv.second << "\" (ptr char) 8 8 (static) (init (zero 0 8)))\n";
  for (const std::string &s : mod.statics)
    out << "(global \"" << s << "\" (array 2 long) 16 8 (static) (init (zero 0 16)))\n";
  out << mod.data_text();
  out << fns.str();
  return out.str();
}

}  // namespace php
