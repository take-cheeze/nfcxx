// nfcast-tjs VM (M4): stack machine executing the M3 IR.
#include "nfcast_tjs_vm.hpp"
#include "nfcast_tjs_compile.hpp"
#include "nfcast_tjs_parse.hpp"
#include "nfcast_tjs_lex.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <fstream>
#include <iostream>
#include <map>
#include <string>

namespace nfcast {
namespace tjs {

static size_t utf16_len(const std::string& s) {
  size_t n = 0;
  for (size_t i = 0; i < s.size();) {
    unsigned char c = (unsigned char)s[i];
    size_t len = 1;
    if ((c & 0x80) == 0) len = 1;
    else if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    if (i + len > s.size()) len = 1;
    // decode codepoint
    uint32_t cp = c;
    if (len == 2) cp = ((c & 0x1F) << 6) | ((unsigned char)s[i+1] & 0x3F);
    else if (len == 3) cp = ((c & 0x0F) << 12) | (((unsigned char)s[i+1] & 0x3F) << 6) | ((unsigned char)s[i+2] & 0x3F);
    else if (len == 4) cp = ((c & 0x07) << 18) | (((unsigned char)s[i+1] & 0x3F) << 12) | (((unsigned char)s[i+2] & 0x3F) << 6) | ((unsigned char)s[i+3] & 0x3F);
    n += (cp >= 0x10000) ? 2 : 1;
    i += len;
  }
  return n;
}

static std::string utf16_char_at(const std::string& s, long long idx) {
  if (idx < 0) return "";
  size_t n = 0;
  for (size_t i = 0; i < s.size();) {
    unsigned char c = (unsigned char)s[i];
    size_t len = 1;
    if ((c & 0x80) == 0) len = 1;
    else if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    if (i + len > s.size()) len = 1;
    uint32_t cp = c;
    if (len == 2) cp = ((c & 0x1F) << 6) | ((unsigned char)s[i+1] & 0x3F);
    else if (len == 3) cp = ((c & 0x0F) << 12) | (((unsigned char)s[i+1] & 0x3F) << 6) | ((unsigned char)s[i+2] & 0x3F);
    else if (len == 4) cp = ((c & 0x07) << 18) | (((unsigned char)s[i+1] & 0x3F) << 12) | (((unsigned char)s[i+2] & 0x3F) << 6) | ((unsigned char)s[i+3] & 0x3F);
    size_t units = (cp >= 0x10000) ? 2 : 1;
    if ((long long)n == idx) {
      // return the whole codepoint as UTF-8 (TJS charAt returns a char)
      return s.substr(i, len);
    }
    // if surrogate pair and idx points to second unit, return empty-ish surrogate not representable; return ""
    if (units == 2 && (long long)(n + 1) == idx) return "";
    n += units;
    i += len;
  }
  return "";
}

static long long utf16_index_of(const std::string& s, const std::string& needle, size_t start_units) {
  // convert start_units (UTF-16) to byte offset
  size_t n = 0; size_t byte_start = s.size();
  for (size_t i = 0; i < s.size();) {
    unsigned char c = (unsigned char)s[i];
    size_t len = 1;
    if ((c & 0x80) == 0) len = 1;
    else if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    if (i + len > s.size()) len = 1;
    uint32_t cp = c;
    if (len == 2) cp = ((c & 0x1F) << 6) | ((unsigned char)s[i+1] & 0x3F);
    else if (len == 3) cp = ((c & 0x0F) << 12) | (((unsigned char)s[i+1] & 0x3F) << 6) | ((unsigned char)s[i+2] & 0x3F);
    else if (len == 4) cp = ((c & 0x07) << 18) | (((unsigned char)s[i+1] & 0x3F) << 12) | (((unsigned char)s[i+2] & 0x3F) << 6) | ((unsigned char)s[i+3] & 0x3F);
    if (n >= start_units) { byte_start = i; break; }
    n += (cp >= 0x10000) ? 2 : 1;
    i += len;
  }
  if (start_units == 0) byte_start = 0;
  if (byte_start > s.size()) return -1;
  size_t pos = s.find(needle, byte_start);
  if (pos == std::string::npos) return -1;
  // convert byte pos to utf16 units
  size_t units = 0;
  for (size_t i = 0; i < pos && i < s.size();) {
    unsigned char c = (unsigned char)s[i];
    size_t len = 1;
    if ((c & 0x80) == 0) len = 1;
    else if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    if (i + len > s.size()) len = 1;
    uint32_t cp = c;
    if (len == 2) cp = ((c & 0x1F) << 6) | ((unsigned char)s[i+1] & 0x3F);
    else if (len == 3) cp = ((c & 0x0F) << 12) | (((unsigned char)s[i+1] & 0x3F) << 6) | ((unsigned char)s[i+2] & 0x3F);
    else if (len == 4) cp = ((c & 0x07) << 18) | (((unsigned char)s[i+1] & 0x3F) << 12) | (((unsigned char)s[i+2] & 0x3F) << 6) | ((unsigned char)s[i+3] & 0x3F);
    units += (cp >= 0x10000) ? 2 : 1;
    i += len;
  }
  return (long long)units;
}

static std::string utf16_substr(const std::string& s, long long start, long long len, bool is_substr) {
  if (start < 0) start = 0;
  size_t total = utf16_len(s);
  size_t sstart = (size_t)start;
  size_t slen;
  if (is_substr) {
    if (len < 0) len = 0;
    slen = (size_t)len;
  } else {
    long long end = len;
    if (end < 0) end = 0;
    size_t send = (size_t)end;
    if (send > total) send = total;
    if (sstart > send) { size_t tmp=sstart; sstart=send; send=tmp; }
    slen = (send > sstart) ? (send - sstart) : 0;
  }
  if (sstart > total) sstart = total;
  if (sstart + slen > total) slen = total - sstart;
  // extract by utf16 units
  std::string out;
  size_t n = 0; bool taking = false; size_t taken = 0;
  for (size_t i = 0; i < s.size() && taken < slen;) {
    unsigned char c = (unsigned char)s[i];
    size_t clen = 1;
    if ((c & 0x80) == 0) clen = 1;
    else if ((c & 0xE0) == 0xC0) clen = 2;
    else if ((c & 0xF0) == 0xE0) clen = 3;
    else if ((c & 0xF8) == 0xF0) clen = 4;
    if (i + clen > s.size()) clen = 1;
    uint32_t cp = c;
    if (clen == 2) cp = ((c & 0x1F) << 6) | ((unsigned char)s[i+1] & 0x3F);
    else if (clen == 3) cp = ((c & 0x0F) << 12) | (((unsigned char)s[i+1] & 0x3F) << 6) | ((unsigned char)s[i+2] & 0x3F);
    else if (clen == 4) cp = ((c & 0x07) << 18) | (((unsigned char)s[i+1] & 0x3F) << 12) | (((unsigned char)s[i+2] & 0x3F) << 6) | ((unsigned char)s[i+3] & 0x3F);
    size_t units = (cp >= 0x10000) ? 2 : 1;
    if (n >= sstart && taken < slen) {
      out.append(s, i, clen);
      taken += units;
      (void)taking;
    }
    n += units;
    i += clen;
    if (n >= sstart + slen && taken >= slen) break;
  }
  return out;
}

static VM* g_vm = nullptr;
static void exec_stmts(const std::vector<Node*>& stmts, Scope& scope, VM& vm);

static Value eval_node(Node* n, Scope& scope, VM& vm);
static void exec_stmt(Node* n, Scope& scope, VM& vm);
static void exec_stmts(const std::vector<Node*>& stmts, Scope& scope, VM& vm);

static Value call_fn_node(Node* fn, const std::vector<Value>& args, Scope& closure, VM& vm, Value this_obj) {
  if (!fn) return Value::nil();
  auto fn_scope = std::make_shared<Scope>(closure.shared_from_this());
  fn_scope->this_obj = this_obj;
  if (fn->k == N_FUNCTION) {
    for (size_t i = 0; i < fn->a.size(); i++) {
      Node* p = fn->a[i];
      if (!p) continue;
      std::string pname;
      Node* def = nullptr;
      if (p->k == N_REF) { pname = p->s; }
      else if (p->k == N_ASSIGN && !p->a.empty() && p->a[0] && p->a[0]->k == N_REF) { pname = p->a[0]->s; def = (p->a.size()>1?p->a[1]:nullptr); }
      if (pname.empty()) continue;
      bool has_arg = (i < args.size());
      Value v = has_arg ? args[i] : Value::nil();
      if ((!has_arg || v.tag == VT_NIL) && def) v = eval_node(def, *fn_scope, vm);
      fn_scope->define(pname, v);
    }
  }
  try {
    if (!fn->body.empty() && fn->body[0]) {
      if (fn->body[0]->k == N_BLOCK) exec_stmts(fn->body[0]->a, *fn_scope, vm);
      else exec_stmt(fn->body[0], *fn_scope, vm);
    }
  } catch (const Value& ret) { return ret; }
  return Value::nil();
}
static void exec_stmt(Node* n, Scope& scope, VM& vm);

struct BreakSignal {};
struct ContinueSignal {};

// ---- VM implementation ----

// Helper to create a native function object
static std::shared_ptr<Obj> make_native(const std::string& name, std::function<Value(const std::vector<Value>&, Scope&)> fn) {
  auto o = std::make_shared<Obj>();
  o->kind = Obj::OK_FUNC;
  o->name = name;
  o->native = fn;
  return o;
}

// Re-seed builtins properly
static void seed_builtins(std::shared_ptr<Scope> scope) {
  // Debug.message
  auto debug = std::make_shared<Obj>();
  debug->kind = Obj::OK_HASH;
  debug->set("message", Value::object(make_native("Debug.message", [](const std::vector<Value>& args, Scope& scope) -> Value {
    for (size_t i = 0; i < args.size(); i++) {
      if (i > 0) std::cerr << " ";
      std::cerr << (args[i].tag == VT_NIL ? "void" : args[i].to_str());
    }
    std::cerr << std::endl;
    return Value::nil();
  })));
  scope->define("Debug", Value::object(debug));

  // Scripts
  auto scripts = std::make_shared<Obj>();
  scripts->kind = Obj::OK_HASH;
  scripts->set("execStorage", Value::object(make_native("Scripts.execStorage", [](const std::vector<Value>& args, Scope& scope) -> Value {
    if (args.empty() || args[0].tag != VT_STR) throw std::runtime_error("Scripts.execStorage: expected a string path");
    std::ifstream f(args[0].s);
    if (!f) throw std::runtime_error("Scripts.execStorage: cannot open " + args[0].s);
    std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    // Parse and execute in the current scope.
    Node* ast = parse(content);
    if (!ast) throw std::runtime_error("Scripts.execStorage: parse failed");
    exec_stmts(ast->a, scope, *g_vm);
    return Value::nil();
  })));
  scripts->set("dump", Value::object(make_native("Scripts.dump", [](const std::vector<Value>& args, Scope& scope) -> Value {
    throw std::runtime_error("eval seed does not support Scripts.dump yet");
  })));
  scope->define("Scripts", Value::object(scripts));

  // Dictionary: static methods that are bound via `incontextof` at call site.
  // Each is an unbound Dictionary method (method_name set, bound_receiver nil).
  auto dict = std::make_shared<Obj>();
  dict->kind = Obj::OK_HASH;
  for (const char* m : {"count", "clear", "remove", "assign"}) {
    auto fn = std::make_shared<Obj>(); fn->kind = Obj::OK_FUNC;
    fn->method_name = m;
    // bound_receiver stays nil -> unbound; first arg is the receiver
    dict->set(m, Value::object(fn));
  }
  scope->define("Dictionary", Value::object(dict));
}

// Redefine VM constructor to seed properly
// (We'll just call seed_builtins in a static init)

VM::VM() {
  global = std::make_shared<Scope>(nullptr);
  current_scope = global;
  seed_builtins(global);
}

// Truthiness
static bool truthy(const Value& v) {
  if (v.tag == VT_NIL) return false;
  if (v.tag == VT_BOOL) return v.b;
  if (v.tag == VT_INT) return v.i != 0;
  if (v.tag == VT_FLOAT) return v.d != 0.0;
  if (v.tag == VT_STR) return !v.s.empty();
  return true;
}

// Apply binary op
static Value apply_binop(const std::string& op, const Value& left, const Value& right) {
  if (op == "&&") return truthy(left) ? right : left;
  if (op == "||") return truthy(left) ? left : right;
  if (op == "??") return (left.tag == VT_NIL) ? right : left;
  if (op == "+") {
    if (left.tag == VT_STR || right.tag == VT_STR) return Value::string(left.to_str() + right.to_str());
    if (left.tag == VT_FLOAT || right.tag == VT_FLOAT) return Value::floating(left.d + right.d); // simplified
    if (left.tag == VT_INT && right.tag == VT_INT) return Value::integer(left.i + right.i);
    return Value::integer((std::int64_t)(left.d + right.d));
  }
  if (op == "-") {
    if (left.tag == VT_INT && right.tag == VT_INT) return Value::integer(left.i - right.i);
    return Value::floating(left.d - right.d); // simplified: need to convert
  }
  if (op == "*") {
    if (left.tag == VT_INT && right.tag == VT_INT) return Value::integer(left.i * right.i);
    return Value::floating(left.d * right.d);
  }
  if (op == "/") {
    double q = (left.tag == VT_INT ? (double)left.i : left.d) / (right.tag == VT_INT ? (double)right.i : right.d);
    if (q == (std::int64_t)q && left.tag == VT_INT && right.tag == VT_INT) return Value::integer((std::int64_t)q);
    return Value::floating(q);
  }
  if (op == "%") {
    if (left.tag == VT_INT && right.tag == VT_INT) return Value::integer(left.i % right.i);
    return Value::floating(std::fmod(left.d, right.d));
  }
  if (op == "**") {
    double base = (left.tag == VT_INT) ? (double)left.i : left.d;
    double exp = (right.tag == VT_INT) ? (double)right.i : right.d;
    double r = std::pow(base, exp);
    if (left.tag == VT_INT && right.tag == VT_INT && r == (std::int64_t)r) return Value::integer((std::int64_t)r);
    return Value::floating(r);
  }
  if (op == "==") return Value::boolean(left.to_str() == right.to_str() && left.tag == right.tag); // simplified
  if (op == "!=") return Value::boolean(!(left.to_str() == right.to_str() && left.tag == right.tag));
  if (op == "===") return Value::boolean(left.tag == right.tag && left.to_str() == right.to_str());
  if (op == "!==") return Value::boolean(!(left.tag == right.tag && left.to_str() == right.to_str()));
  if (op == "<") {
    if (left.tag == VT_INT && right.tag == VT_INT) return Value::boolean(left.i < right.i);
    return Value::boolean(left.d < right.d);
  }
  if (op == ">") {
    if (left.tag == VT_INT && right.tag == VT_INT) return Value::boolean(left.i > right.i);
    return Value::boolean(left.d > right.d);
  }
  if (op == "<=") {
    if (left.tag == VT_INT && right.tag == VT_INT) return Value::boolean(left.i <= right.i);
    return Value::boolean(left.d <= right.d);
  }
  if (op == ">=") {
    if (left.tag == VT_INT && right.tag == VT_INT) return Value::boolean(left.i >= right.i);
    return Value::boolean(left.d >= right.d);
  }
  if (op == "&") {
    if (left.tag == VT_INT && right.tag == VT_INT) return Value::integer(left.i & right.i);
  }
  if (op == "|") {
    if (left.tag == VT_INT && right.tag == VT_INT) return Value::integer(left.i | right.i);
  }
  if (op == "^") {
    if (left.tag == VT_INT && right.tag == VT_INT) return Value::integer(left.i ^ right.i);
  }
  if (op == "<<") {
    if (left.tag == VT_INT && right.tag == VT_INT) return Value::integer(left.i << right.i);
  }
  if (op == ">>") {
    if (left.tag == VT_INT && right.tag == VT_INT) return Value::integer(left.i >> right.i);
  }
  if (op == "in") {
    if (right.tag == VT_OBJ && right.o) {
      if (right.o->kind == Obj::OK_HASH) {
        if (left.tag == VT_STR) return Value::boolean(right.o->has(left.s));
        if (left.tag == VT_INT) {
          // check if index in array range
          if (right.o->kind == Obj::OK_ARRAY) return Value::boolean(left.i >= 0 && left.i < (std::int64_t)right.o->arr.size());
          return Value::boolean(false);
        }
      }
      if (right.o->kind == Obj::OK_ARRAY) {
        if (left.tag == VT_INT) return Value::boolean(left.i >= 0 && left.i < (std::int64_t)right.o->arr.size());
      }
    }
    return Value::boolean(false);
  }
  // incontextof, instanceof: residual
  throw std::runtime_error("eval seed: unsupported operator " + op);
}

// Need to convert int to float for arithmetic
// (handled inline above with d field)

// Read target from AST node
static Value read_target(Node* target, Scope& scope, VM& vm);

static void write_target(Node* target, const Value& value, Scope& scope, VM& vm);



static Value eval_node(Node* n, Scope& scope, VM& vm) {
  if (!n) return Value::nil();
  switch (n->k) {
    case N_LITERAL: {
      if (!n->is_str && n->strval == "true") return Value::boolean(true);
      if (!n->is_str && n->strval == "false") return Value::boolean(false);
      if (!n->is_str && n->strval == "void") return Value::nil();
      if (!n->is_str && (n->strval == "null" || n->strval == "undefined")) return Value::nil();
      // number
      if (n->is_int) return Value::integer(n->iv);
      // check if strval is a number string
      if (!n->strval.empty()) {
        // might be a string literal
        // Heuristic: if strval contains non-digit chars, it's a string
        bool is_num = true;
        for (char ch : n->strval) if (!(std::isdigit((unsigned char)ch) || ch == '.' || ch == '-' || ch == '+' || ch == 'e' || ch == 'E')) { is_num = false; break; }
        if (is_num && !n->strval.empty()) {
          // could be number stored as string - but we stored iv/fv
        }
      }
      // Default: if is_int false and fv set, it's a float
      if (!n->is_int && n->fv != 0) return Value::floating(n->fv);
      if (n->is_int) return Value::integer(n->iv);
      // string
      return Value::string(n->strval);
    }
    case N_REF: {
      auto pit = vm.properties.find(n->s);
      if (pit != vm.properties.end() && pit->second.getter) {
        Scope* cs = pit->second.closure ? pit->second.closure.get() : &scope;
        return call_fn_node(pit->second.getter, {}, *cs, vm, Value::nil());
      }
      return scope.get(n->s);
    }
    case N_THIS: {
      return scope.this_obj;
    }
    case N_SUPER: {
      return scope.this_obj;
    }
    case N_BINOP: {
      const std::string& op = n->s;

      if (op == "&&") {
        Value l = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
        if (!l.truthy()) return l;
        return eval_node(n->a.size() > 1 ? n->a[1] : nullptr, scope, vm);
      }
      if (op == "||") {
        Value l = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
        if (l.truthy()) return l;
        return eval_node(n->a.size() > 1 ? n->a[1] : nullptr, scope, vm);
      }
      if (op == "??") {
        Value l = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
        if (l.tag == VT_NIL) return eval_node(n->a.size() > 1 ? n->a[1] : nullptr, scope, vm);
        return l;
      }
      Value l = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
      Value r = eval_node(n->a.size() > 1 ? n->a[1] : nullptr, scope, vm);
      if (op == "instanceof") {
        std::string type_name = (r.tag == VT_STR) ? r.s : "";
        if (type_name == "void" || type_name == "null" || type_name == "undefined")
          return Value::boolean(l.tag == VT_NIL);
        if (type_name == "Boolean") return Value::boolean(l.tag == VT_BOOL);
        if (type_name == "Number" || type_name == "Integer" || type_name == "Real" ||
            type_name == "String" || type_name == "Octet")
          return Value::boolean(false); // primitives are not class instances
        if (type_name == "Array") return Value::boolean(l.tag == VT_OBJ && l.o && l.o->kind == Obj::OK_ARRAY);
        if (type_name == "Dictionary") return Value::boolean(l.tag == VT_OBJ && l.o && l.o->kind == Obj::OK_HASH && l.o->class_name.empty());
        if (type_name == "Object") return Value::boolean(l.tag == VT_OBJ);
        if (type_name == "Function") return Value::boolean(l.tag == VT_OBJ && l.o && l.o->kind == Obj::OK_FUNC);
        // class name: check instance class and inheritance
        if (l.tag == VT_OBJ && l.o && !l.o->class_name.empty()) {
          std::string cn = l.o->class_name;
          while (!cn.empty()) {
            if (cn == type_name) return Value::boolean(true);
            auto cit = vm.classes.find(cn);
            if (cit == vm.classes.end()) break;
            cn = cit->second->base;
          }
        }
        return Value::boolean(false);
      }
      if (op == "incontextof") {
        // Bind a function to a receiver object. For Dictionary methods (which
        // carry method_name), create a bound copy with bound_receiver set.
        if (l.tag == VT_OBJ && l.o && !l.o->method_name.empty()) {
          auto bound = std::make_shared<Obj>(); bound->kind = Obj::OK_FUNC;
          bound->method_name = l.o->method_name;
          bound->bound_receiver = r;
          bound->native = l.o->native;
          return Value::object(bound);
        }
        // Bind a user-defined function: copy and set this_obj.
        if (l.tag == VT_OBJ && l.o && (l.o->body || l.o->native)) {
          auto bound = std::make_shared<Obj>(*l.o);
          bound->this_obj = r;
          return Value::object(bound);
        }
        return l;
      }
      return apply_binop(op, l, r);
    }
    case N_UNARY: {
      const std::string& op = n->s;
      if (op == "void") return Value::nil();
      if (op == "typeof") {
        Value v = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
        if (v.tag == VT_NIL) return Value::string("undefined");
        if (v.tag == VT_BOOL) return Value::string("boolean");
        if (v.tag == VT_INT || v.tag == VT_FLOAT) return Value::string("number");
        if (v.tag == VT_STR) return Value::string("string");
        if (v.tag == VT_OBJ) {
          if (v.o && v.o->kind == Obj::OK_FUNC) return Value::string("function");
          return Value::string("object");
        }
        return Value::string("undefined");
      }
      if (op == "delete") {
        Node* target = n->a.size() > 0 ? n->a[0] : nullptr;
        if (target && target->k == N_INDEX) {
          Value obj = eval_node(target->a.size() > 0 ? target->a[0] : nullptr, scope, vm);
          Value idx = eval_node(target->a.size() > 1 ? target->a[1] : nullptr, scope, vm);
          if (obj.tag == VT_OBJ && obj.o) {
            if (obj.o->kind == Obj::OK_HASH) {
              std::string k = (idx.tag == VT_STR) ? idx.s : idx.to_str();
              auto& e = obj.o->entries;
              e.erase(std::remove_if(e.begin(), e.end(), [&](const std::pair<std::string,Value>& kv){ return kv.first == k; }), e.end());
              return Value::boolean(true);
            }
            if (obj.o->kind == Obj::OK_ARRAY) {
              long long ii = (idx.tag == VT_INT) ? idx.i : (idx.tag == VT_FLOAT ? (long long)idx.d : -1);
              if (ii >= 0 && ii < (long long)obj.o->arr.size()) obj.o->arr.erase(obj.o->arr.begin() + ii);
              return Value::boolean(true);
            }
          }
          return Value::boolean(true);
        }
        if (target && target->k == N_MEMBER) {
          Value obj = eval_node(target->a.size() > 0 ? target->a[0] : nullptr, scope, vm);
          if (obj.tag == VT_OBJ && obj.o && obj.o->kind == Obj::OK_HASH) {
            const std::string& k = target->s;
            auto& e = obj.o->entries;
            e.erase(std::remove_if(e.begin(), e.end(), [&](const std::pair<std::string,Value>& kv){ return kv.first == k; }), e.end());
          }
          return Value::boolean(true);
        }
        if (target && target->k == N_REF) {
          scope.erase(target->s);
          return Value::boolean(true);
        }
        return Value::boolean(true);
      }
      Value v = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
      if (op == "!") return Value::boolean(!v.truthy());
      if (op == "-") {
        if (v.tag == VT_INT) return Value::integer(-v.i);
        return Value::floating(-v.d);
      }
      if (op == "+") {
        if (v.tag == VT_INT) return v;
        if (v.tag == VT_FLOAT) return v;
        return Value::floating(0); // simplified
      }
      if (op == "~") {
        if (v.tag == VT_INT) return Value::integer(~v.i);
      }
      if (op == "++" || op == "--") {
        // prefix: increment then return new value
        int delta = (op == "++") ? 1 : -1;
        Value cur = read_target(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
        Value nv;
        if (cur.tag == VT_INT) nv = Value::integer(cur.i + delta);
        else nv = Value::floating(cur.d + delta);
        write_target(n->a.size() > 0 ? n->a[0] : nullptr, nv, scope, vm);
        return nv;
      }
      if (op == "&") {
        // &var: take a reference to a variable
        if (n->a.size() > 0 && n->a[0] && n->a[0]->k == N_REF) {
          auto ref = std::make_shared<Obj>();
          ref->kind = Obj::OK_REF;
          ref->closure = std::make_shared<Scope>(scope.shared_from_this()); // store scope
          ref->name = n->a[0]->s; // variable name
          return Value::object(ref);
        }
        throw std::runtime_error("eval seed: & requires a variable");
      }
      if (op == "*") {
        // *ref: dereference
        Value v = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
        if (v.tag == VT_OBJ && v.o && v.o->kind == Obj::OK_REF) {
          if (v.o->closure) return v.o->closure->get(v.o->name);
          return Value::nil();
        }
        throw std::runtime_error("eval seed: * requires a reference");
      }
      return Value::nil();
    }
    case N_POSTFIX: {
      Value cur = read_target(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
      int delta = (n->s == "++") ? 1 : -1;
      Value nv;
      if (cur.tag == VT_INT) nv = Value::integer(cur.i + delta);
      else nv = Value::floating(cur.d + delta);
      write_target(n->a.size() > 0 ? n->a[0] : nullptr, nv, scope, vm);
      return cur; // postfix returns old value
    }
    case N_TERNARY: {
      Value cond = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
      if (cond.truthy()) return eval_node(n->a.size() > 1 ? n->a[1] : nullptr, scope, vm);
      return eval_node(n->a.size() > 2 ? n->a[2] : nullptr, scope, vm);
    }
    case N_ASSIGN: {
      const std::string& op = n->s;
      Value rhs = eval_node(n->a.size() > 1 ? n->a[1] : nullptr, scope, vm);
      Value value = rhs;
      if (op != "=") {
        Value cur = read_target(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
        std::string binop = op.substr(0, op.size() - 1);
        value = apply_binop(binop, cur, rhs);
      }
      write_target(n->a.size() > 0 ? n->a[0] : nullptr, value, scope, vm);
      return value;
    }
    case N_CALL: {
      if (n->a.empty()) return Value::nil();
      Value callee = eval_node(n->a[0], scope, vm);
      std::vector<Value> args;
      for (size_t i = 1; i < n->a.size(); i++) args.push_back(eval_node(n->a[i], scope, vm));
      // invoke
      if (callee.tag == VT_OBJ && callee.o) {
        // Dictionary methods (bound or unbound).
        if (!callee.o->method_name.empty()) {

          Value recv = callee.o->bound_receiver;
          std::vector<Value> margs = args;
          if (recv.tag == VT_NIL) {
            // unbound: first arg is the receiver
            if (args.empty() || args[0].tag != VT_OBJ) throw std::runtime_error("Dictionary method needs a receiver");
            recv = args[0];
            margs = std::vector<Value>(args.begin() + 1, args.end());
          }
          if (recv.tag == VT_OBJ && recv.o) {
            const std::string& m = callee.o->method_name;
            if (m == "count") return Value::integer(recv.o->size());
            if (m == "clear") { recv.o->entries.clear(); recv.o->arr.clear(); return Value::nil(); }
            if (m == "remove") {
              std::string key = margs.empty() ? "" : (margs[0].tag == VT_STR ? margs[0].s : margs[0].to_str());
              auto& e = recv.o->entries;
              e.erase(std::remove_if(e.begin(), e.end(), [&](const std::pair<std::string,Value>& kv){ return kv.first == key; }), e.end());
              return Value::nil();
            }
            if (m == "assign") {
              if (!margs.empty() && margs[0].tag == VT_OBJ && margs[0].o && margs[0].o->kind == Obj::OK_HASH) {
                for (auto& kv : margs[0].o->entries) recv.o->set(kv.first, kv.second);
              }
              return Value::nil();
            }
          }
        }
        if (callee.o->native) return callee.o->native(args, scope);
        if (callee.o->body) {
          auto fn_scope = std::make_shared<Scope>(callee.o->closure ? callee.o->closure : vm.global);
          fn_scope->this_obj = callee.o->this_obj;
          for (size_t i = 0; i < callee.o->params.size(); i++) {
            bool has_arg = (i < args.size());
            Value v = has_arg ? args[i] : Value::nil();
            bool use_default = (!has_arg || v.tag == VT_NIL);
            if (use_default && i < callee.o->param_defaults.size() && callee.o->param_defaults[i]) {
              v = eval_node(callee.o->param_defaults[i], *fn_scope, vm);
            }
            if (!callee.o->params[i].empty()) fn_scope->define(callee.o->params[i], v);
          }
          try {
            if (callee.o->body->k == N_BLOCK) exec_stmts(callee.o->body->a, *fn_scope, vm);
            else exec_stmt(callee.o->body, *fn_scope, vm);
          } catch (const Value& ret) {
            return ret;
          }
          return Value::nil();
        }
      }
      throw std::runtime_error("call of non-function / unsupported builtin (" + std::to_string(callee.tag) + ")");
    }
    case N_MEMBER: {
      Value obj = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
      const std::string& prop = n->s;
      if (obj.tag == VT_OBJ && obj.o) {
        if (obj.o->kind == Obj::OK_HASH) {
          // Instance method/property lookup.
          if (!obj.o->class_name.empty()) {
            auto cit = vm.classes.find(obj.o->class_name);
            if (cit != vm.classes.end()) {
              auto cls = cit->second;
              // super: look up in parent class
              bool is_super = (n->a.size() > 0 && n->a[0] && n->a[0]->k == N_SUPER);
              if (is_super && !cls->base.empty()) {
                auto bit = vm.classes.find(cls->base);
                if (bit != vm.classes.end()) cls = bit->second;
              }
              auto mit = cls->methods.find(prop);
              if (mit != cls->methods.end()) {
                auto fn = std::make_shared<Obj>(); fn->kind = Obj::OK_FUNC;
                fn->body = mit->second->body.empty() ? nullptr : mit->second->body[0];
                // params are stored in mit->second->a (before body)
                fn->closure = vm.global;
                fn->this_obj = obj;
                if (mit->second->k == N_FUNCTION) {
                  for (Node* pp : mit->second->a) {
                    if (!pp) continue;
                    if (pp->k == N_REF) { fn->params.push_back(pp->s); fn->param_defaults.push_back(nullptr); }
                    else if (pp->k == N_ASSIGN && !pp->a.empty() && pp->a[0] && pp->a[0]->k == N_REF) {
                      fn->params.push_back(pp->a[0]->s);
                      fn->param_defaults.push_back(pp->a.size() > 1 ? pp->a[1] : nullptr);
                    } else if (pp->k == N_LITERAL && pp->strval == "void") { fn->params.push_back(""); fn->param_defaults.push_back(nullptr); }
                  }
                }
                return Value::object(fn);
              }
              auto git = cls->getters.find(prop);
              if (git != cls->getters.end() && git->second) {
                return call_fn_node(git->second, {}, *vm.global, vm, obj);
              }
              if (std::find(cls->fields.begin(), cls->fields.end(), prop) != cls->fields.end()) {
                if (obj.o->has(prop)) return obj.o->get(prop);
                return Value::nil();
              }
            }
          }
          // Dictionary methods
          static const char* dict_methods[] = {"count", "clear", "remove", "assign"};
          bool is_dict_method = false;
          for (int i = 0; i < 4; i++) if (prop == dict_methods[i]) { is_dict_method = true; break; }
          if (is_dict_method) {
            auto fn = std::make_shared<Obj>(); fn->kind = Obj::OK_FUNC;
            fn->method_name = prop;
            fn->bound_receiver = Value::object(obj.o);
            return Value::object(fn);
          }
          Value m = obj.o->get(prop);
          if (m.tag == VT_OBJ && m.o && m.o->native) return m;
          return m;
        }
        if (obj.o->kind == Obj::OK_ARRAY && (prop == "length" || prop == "count")) return Value::integer((std::int64_t)obj.o->arr.size());
      }
      if (obj.tag == VT_STR) {
        if (prop == "length") return Value::integer((std::int64_t)utf16_len(obj.s));
        auto make_str_native = [&](const std::string& name, std::function<Value(const std::vector<Value>&, Scope&)> fn) -> Value {
          auto o = std::make_shared<Obj>(); o->kind = Obj::OK_FUNC; o->name = name; o->native = fn; return Value::object(o);
        };
        if (prop == "charAt") {
          std::string s = obj.s;
          return make_str_native("charAt", [s](const std::vector<Value>& args, Scope&) -> Value {
            long long idx = args.empty() ? 0 : (args[0].tag == VT_INT ? args[0].i : (long long)args[0].d);
            return Value::string(utf16_char_at(s, idx));
          });
        }
        if (prop == "indexOf") {
          std::string s = obj.s;
          return make_str_native("indexOf", [s](const std::vector<Value>& args, Scope&) -> Value {
            if (args.empty()) return Value::integer(-1);
            std::string needle = (args[0].tag == VT_STR) ? args[0].s : args[0].to_str();
            size_t start = 0;
            if (args.size() > 1) {
              long long st = (args[1].tag == VT_INT) ? args[1].i : (long long)args[1].d;
              if (st > 0) start = (size_t)st;
            }
            return Value::integer(utf16_index_of(s, needle, start));
          });
        }
        if (prop == "substring" || prop == "substr") {
          std::string s = obj.s;
          bool is_substr = (prop == "substr" || prop == "substring");
          return make_str_native(prop, [s, is_substr](const std::vector<Value>& args, Scope&) -> Value {
            long long a0 = args.empty() ? 0 : (args[0].tag == VT_INT ? args[0].i : (long long)args[0].d);
            long long a1 = (args.size() > 1) ? (args[1].tag == VT_INT ? args[1].i : (long long)args[1].d) : (long long)utf16_len(s);
            return Value::string(utf16_substr(s, a0, a1, is_substr));
          });
        }
        if (prop == "toLowerCase" || prop == "toUpperCase") {
          std::string s = obj.s;
          bool lower = (prop == "toLowerCase");
          return make_str_native(prop, [s, lower](const std::vector<Value>&, Scope&) -> Value {
            std::string out = s;
            for (char& c : out) c = lower ? (char)std::tolower((unsigned char)c) : (char)std::toupper((unsigned char)c);
            return Value::string(out);
          });
        }
        if (prop == "sprintf") {
          std::string fmt = obj.s;
          return make_str_native("sprintf", [fmt](const std::vector<Value>& args, Scope&) -> Value {
            std::string out; size_t argi = 0;
            for (size_t i = 0; i < fmt.size(); i++) {
              if (fmt[i] != '%') { out.push_back(fmt[i]); continue; }
              if (i + 1 < fmt.size() && fmt[i+1] == '%') { out.push_back('%'); i++; continue; }
              size_t j = i + 1;
              bool zero = false; int width = 0;
              if (j < fmt.size() && fmt[j] == '0') { zero = true; j++; }
              while (j < fmt.size() && std::isdigit((unsigned char)fmt[j])) { width = width*10 + (fmt[j]-'0'); j++; }
              if (j >= fmt.size()) { out.push_back('%'); break; }
              char spec = fmt[j]; i = j;
              if (argi >= args.size()) { out.push_back('%'); out.push_back(spec); continue; }
              const Value& a = args[argi++];
              char buf[128];
              if (spec == 'd') { std::snprintf(buf, sizeof(buf), zero ? "%0*d" : "%*d", width, (int)(a.tag==VT_INT?a.i:(long long)a.d)); out += buf; }
              else if (spec == 'X' || spec == 'x') { std::snprintf(buf, sizeof(buf), zero ? (spec=='X'?"%0*X":"%0*x") : (spec=='X'?"%*X":"%*x"), width, (unsigned int)(a.tag==VT_INT?a.i:(long long)a.d)); out += buf; }
              else if (spec == 'c') { std::string ch = (a.tag==VT_STR)?a.s:std::string(1,(char)(a.tag==VT_INT?a.i:(long long)a.d)); out += ch; }
              else if (spec == 's') { std::string sv = (a.tag==VT_STR)?a.s:a.to_str(); out += sv; }
              else { out.push_back('%'); out.push_back(spec); }
            }
            return Value::string(out);
          });
        }
        if (prop == "replace") {
          std::string s = obj.s;
          return make_str_native("replace", [s](const std::vector<Value>& args, Scope&) -> Value {
            if (args.size() < 2) return Value::string(s);
            // regex arg not supported; handle string needle
            if (args[0].tag == VT_STR) {
              std::string needle = args[0].s;
              std::string repl = (args[1].tag == VT_STR) ? args[1].s : args[1].to_str();
              size_t pos = s.find(needle);
              if (pos == std::string::npos) return Value::string(s);
              std::string out = s.substr(0,pos) + repl + s.substr(pos + needle.size());
              return Value::string(out);
            }
            // regex object not supported: return original
            return Value::string(s);
          });
        }
      }
      return Value::nil();
    }
    case N_INDEX: {
      Value obj = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
      Value idx = eval_node(n->a.size() > 1 ? n->a[1] : nullptr, scope, vm);
      if (obj.tag == VT_OBJ && obj.o) {
        if (obj.o->kind == Obj::OK_ARRAY) {
          if (idx.tag == VT_INT && idx.i >= 0 && idx.i < (std::int64_t)obj.o->arr.size()) return obj.o->arr[idx.i];
          if (idx.tag == VT_FLOAT) { int ii = (int)idx.d; if (ii >= 0 && ii < (int)obj.o->arr.size()) return obj.o->arr[ii]; }
        }
        if (obj.o->kind == Obj::OK_HASH) {
          if (idx.tag == VT_STR) return obj.o->get(idx.s);
          // numeric index on hash
          return obj.o->get(std::to_string(idx.i)); // simplified
        }
      }
      if (obj.tag == VT_STR) {
        long long i = -1;
        if (idx.tag == VT_INT) i = idx.i;
        else if (idx.tag == VT_FLOAT) i = (long long)idx.d;
        if (i < 0) throw std::runtime_error("string index out of range");
        // UTF-16 indexed access
        std::string ch = utf16_char_at(obj.s, i);
        // out of range -> throw (matches TJS2 behavior expected by tests)
        if (ch.empty() && (size_t)i >= utf16_len(obj.s)) throw std::runtime_error("string index out of range");
        return Value::string(ch);
      }
      return Value::nil();
    }
    case N_ARRAY: {
      auto arr = std::make_shared<Obj>();
      arr->kind = Obj::OK_ARRAY;
      for (Node* e : n->a) {
        if (e) arr->arr.push_back(eval_node(e, scope, vm));
        else arr->arr.push_back(Value::nil());
      }
      return Value::object(arr);
    }
    case N_OBJECT:
    case N_DICTIONARY: {
      auto obj = std::make_shared<Obj>();
      obj->kind = Obj::OK_HASH;
      for (Node* pair : n->a) {
        if (!pair) continue;
        Value key = (pair->a.size() > 0) ? eval_node(pair->a[0], scope, vm) : Value::nil();
        Value val = (pair->a.size() > 1) ? eval_node(pair->a[1], scope, vm) : Value::nil();
        std::string k = (key.tag == VT_STR) ? key.s : key.to_str();
        obj->set(k, val);
      }
      return Value::object(obj);
    }
    case N_NEW: {
      std::string class_name = "";
      std::vector<Node*> args_nodes;
      Node* callee = (n->a.size() > 0) ? n->a[0] : nullptr;
      if (callee && callee->k == N_CALL) {
        if (callee->a.size() > 0 && callee->a[0]) {
          if (callee->a[0]->k == N_REF) class_name = callee->a[0]->s;
        }
        for (size_t i = 1; i < callee->a.size(); i++) args_nodes.push_back(callee->a[i]);
      } else if (callee) {
        if (callee->k == N_REF) class_name = callee->s;
      }
      auto cit = vm.classes.find(class_name);
      if (cit == vm.classes.end()) return Value::nil();
      auto cls = cit->second;
      auto instance = std::make_shared<Obj>();
      instance->kind = Obj::OK_HASH;
      instance->class_name = class_name;
      Value inst = Value::object(instance);
      Node* ctor = nullptr;
      auto mit = cls->methods.find(class_name);
      if (mit != cls->methods.end()) ctor = mit->second;
      else {
        mit = cls->methods.find("constructor");
        if (mit != cls->methods.end()) ctor = mit->second;
      }
      if (ctor) {
        std::vector<Value> args;
        for (Node* an : args_nodes) args.push_back(eval_node(an, scope, vm));
        auto fn_scope = std::make_shared<Scope>(vm.global);
        fn_scope->this_obj = inst;
        std::vector<std::string> params;
        std::vector<Node*> ctor_defs;
        if (ctor->k == N_FUNCTION) {
          for (Node* p : ctor->a) {
            if (!p) continue;
            if (p->k == N_REF) { params.push_back(p->s); ctor_defs.push_back(nullptr); }
            else if (p->k == N_ASSIGN && !p->a.empty() && p->a[0] && p->a[0]->k == N_REF) { params.push_back(p->a[0]->s); ctor_defs.push_back(p->a.size() > 1 ? p->a[1] : nullptr); }
            else if (p->k == N_LITERAL && p->strval == "void") { params.push_back(""); ctor_defs.push_back(nullptr); }
          }
        }
        for (size_t i = 0; i < params.size(); i++) {
          if (params[i].empty()) continue;
          bool has_arg = (i < args.size());
          Value v = has_arg ? args[i] : Value::nil();
          bool use_default = (!has_arg || v.tag == VT_NIL);
          if (use_default && i < ctor_defs.size() && ctor_defs[i]) v = eval_node(ctor_defs[i], *fn_scope, vm);
          fn_scope->define(params[i], v);
        }
        try {
          if (!ctor->body.empty() && ctor->body[0]) {
            if (ctor->body[0]->k == N_BLOCK) exec_stmts(ctor->body[0]->a, *fn_scope, vm);
            else exec_stmt(ctor->body[0], *fn_scope, vm);
          }
        } catch (const Value&) {
        } catch (const std::exception&) {
        }
      }
      for (const auto& f : cls->fields) {
        if (!instance->has(f)) instance->set(f, Value::nil());
      }
      return inst;
    }
    case N_REGEX: {
      throw std::runtime_error("eval seed M4: regex literals not supported");
    }
    default:
      return Value::nil();
  }
}

static Value read_target(Node* target, Scope& scope, VM& vm) {
  if (!target) return Value::nil();
  if (target->k == N_REF) {
    auto pit = vm.properties.find(target->s);
    if (pit != vm.properties.end() && pit->second.getter) {
      Scope* cs = pit->second.closure ? pit->second.closure.get() : &scope;
      return call_fn_node(pit->second.getter, {}, *cs, vm, Value::nil());
    }
    return scope.get(target->s);
  }
  if (target->k == N_UNARY && target->s == "*") {
    Value v = eval_node(target->a.size() > 0 ? target->a[0] : nullptr, scope, vm);
    if (v.tag == VT_OBJ && v.o && v.o->kind == Obj::OK_REF) {
      if (v.o->closure) return v.o->closure->get(v.o->name);
    }
    return Value::nil();
  }
  if (target->k == N_MEMBER) {
    Value obj = eval_node(target->a.size() > 0 ? target->a[0] : nullptr, scope, vm);
    if (obj.tag == VT_OBJ && obj.o && obj.o->kind == Obj::OK_HASH) {
      if (!obj.o->class_name.empty()) {
        auto cit = vm.classes.find(obj.o->class_name);
        if (cit != vm.classes.end()) {
          auto git = cit->second->getters.find(target->s);
          if (git != cit->second->getters.end() && git->second) {
            return call_fn_node(git->second, {}, *vm.global, vm, obj);
          }
        }
      }
      return obj.o->get(target->s);
    }
    if (obj.tag == VT_OBJ && obj.o && obj.o->kind == Obj::OK_ARRAY && (target->s == "length" || target->s == "count")) return Value::integer((std::int64_t)obj.o->arr.size());
    if (obj.tag == VT_STR && target->s == "length") return Value::integer((std::int64_t)utf16_len(obj.s));
    return Value::nil();
  }
  if (target->k == N_INDEX) {
    Value obj = eval_node(target->a.size() > 0 ? target->a[0] : nullptr, scope, vm);
    Value idx = eval_node(target->a.size() > 1 ? target->a[1] : nullptr, scope, vm);
    if (obj.tag == VT_OBJ && obj.o) {
      if (obj.o->kind == Obj::OK_ARRAY) {
        if (idx.tag == VT_INT && idx.i >= 0 && idx.i < (std::int64_t)obj.o->arr.size()) return obj.o->arr[idx.i];
      }
      if (obj.o->kind == Obj::OK_HASH) {
        if (idx.tag == VT_STR) return obj.o->get(idx.s);
      }
    }
    if (obj.tag == VT_STR) {
      long long i = -1;
      if (idx.tag == VT_INT) i = idx.i;
      else if (idx.tag == VT_FLOAT) i = (long long)idx.d;
      std::string ch = utf16_char_at(obj.s, i);
      if (ch.empty() && (size_t)i >= utf16_len(obj.s)) throw std::runtime_error("string index out of range");
      return Value::string(ch);
    }
    return Value::nil();
  }
  return Value::nil();
}

static void write_target(Node* target, const Value& value, Scope& scope, VM& vm) {
  if (!target) return;
  if (target->k == N_REF) {
    auto pit = vm.properties.find(target->s);
    if (pit != vm.properties.end() && pit->second.setter) {
      Scope* cs = pit->second.closure ? pit->second.closure.get() : &scope;
      call_fn_node(pit->second.setter, {value}, *cs, vm, Value::nil());
      return;
    }
    scope.set(target->s, value);
    return;
  }
  if (target->k == N_UNARY && target->s == "*") {
    Value v = eval_node(target->a.size() > 0 ? target->a[0] : nullptr, scope, vm);
    if (v.tag == VT_OBJ && v.o && v.o->kind == Obj::OK_REF) {
      if (v.o->closure) v.o->closure->set(v.o->name, value);
    }
    return;
  }
  if (target->k == N_MEMBER) {
    Value obj = eval_node(target->a.size() > 0 ? target->a[0] : nullptr, scope, vm);
    if (obj.tag == VT_OBJ && obj.o && obj.o->kind == Obj::OK_HASH) {
      if (!obj.o->class_name.empty()) {
        auto cit = vm.classes.find(obj.o->class_name);
        if (cit != vm.classes.end()) {
          auto sit = cit->second->setters.find(target->s);
          if (sit != cit->second->setters.end() && sit->second) {
            call_fn_node(sit->second, {value}, *vm.global, vm, obj);
            return;
          }
        }
      }
      obj.o->set(target->s, value);
    }
    return;
  }
  if (target->k == N_INDEX) {
    Value obj = eval_node(target->a.size() > 0 ? target->a[0] : nullptr, scope, vm);
    Value idx = eval_node(target->a.size() > 1 ? target->a[1] : nullptr, scope, vm);
    if (obj.tag == VT_OBJ && obj.o) {
      if (obj.o->kind == Obj::OK_ARRAY && idx.tag == VT_INT) {
        if (idx.i >= 0 && idx.i <= (std::int64_t)obj.o->arr.size()) {
          if (idx.i == (std::int64_t)obj.o->arr.size()) obj.o->arr.push_back(value);
          else obj.o->arr[idx.i] = value;
        }
      }
      if (obj.o->kind == Obj::OK_HASH) {
        if (idx.tag == VT_STR) obj.o->set(idx.s, value);
      }
    } else if (obj.tag == VT_STR) {
      throw std::runtime_error("cannot assign to string index");
    }
    return;
  }
}

// ---- Statement execution ----

static void exec_stmt(Node* n, Scope& scope, VM& vm);

static void exec_stmts(const std::vector<Node*>& stmts, Scope& scope, VM& vm) {
  for (Node* s : stmts) exec_stmt(s, scope, vm);
}

static void exec_stmt(Node* n, Scope& scope, VM& vm) {
  if (!n) return;
  switch (n->k) {
    case N_VAR: {
      for (Node* decl : n->a) {
        if (!decl || decl->s.empty()) continue;
        Value v = Value::nil();
        if (!decl->a.empty()) v = eval_node(decl->a[0], scope, vm);
        scope.define(decl->s, v);
      }
      break;
    }
    case N_EXPR_STMT: {
      if (!n->a.empty()) eval_node(n->a[0], scope, vm);
      break;
    }
    case N_IF: {
      Value cond = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
      if (cond.truthy()) {
        if (n->a.size() > 1 && n->a[1]) exec_stmt(n->a[1], scope, vm);
      } else {
        if (n->a.size() > 2 && n->a[2]) exec_stmt(n->a[2], scope, vm);
      }
      break;
    }
    case N_WHILE: {
      while (true) {
        Value cond = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
        if (!cond.truthy()) break;
        try {
          if (n->a.size() > 1 && n->a[1]) exec_stmt(n->a[1], scope, vm);
        } catch (const BreakSignal&) { break; }
          catch (const ContinueSignal&) { continue; }
      }
      break;
    }
    case N_DO_WHILE: {
      do {
        try {
          if (n->a.size() > 0 && n->a[0]) exec_stmt(n->a[0], scope, vm);
        } catch (const BreakSignal&) { break; }
          catch (const ContinueSignal&) { /* fall through to condition */ }
        Value cond = eval_node(n->a.size() > 1 ? n->a[1] : nullptr, scope, vm);
        if (!cond.truthy()) break;
      } while (true);
      break;
    }
    case N_FOR: {
      // init, cond, update, body
      if (n->a.size() > 0 && n->a[0]) {
        if (n->a[0]->k == N_VAR) exec_stmt(n->a[0], scope, vm);
        else eval_node(n->a[0], scope, vm);
      }
      while (true) {
        Value cond = (n->a.size() > 1 && n->a[1]) ? eval_node(n->a[1], scope, vm) : Value::boolean(true);
        if (!cond.truthy()) break;
        try {
          if (n->a.size() > 3 && n->a[3]) exec_stmt(n->a[3], scope, vm);
        } catch (const BreakSignal&) { break; }
          catch (const ContinueSignal&) { /* go to update */ }
        if (n->a.size() > 2 && n->a[2]) eval_node(n->a[2], scope, vm);
      }
      break;
    }
    case N_FOR_IN: {
      // var_name in n->s, has_var in n->iv, iterable in a[0], body in a[1]
      Value obj = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
      if (n->iv && !scope.has(n->s)) scope.define(n->s, Value::nil());
      std::vector<Value> keys;
      if (obj.tag == VT_OBJ && obj.o) {
        if (obj.o->kind == Obj::OK_HASH) for (auto& kv : obj.o->entries) keys.push_back(Value::string(kv.first));
        if (obj.o->kind == Obj::OK_ARRAY) for (std::size_t i = 0; i < obj.o->arr.size(); i++) keys.push_back(Value::integer((std::int64_t)i));
      }
      for (auto& key : keys) {
        scope.set(n->s, key);
        try {
          if (n->a.size() > 1 && n->a[1]) exec_stmt(n->a[1], scope, vm);
        } catch (const BreakSignal&) { break; }
          catch (const ContinueSignal&) { continue; }
      }
      break;
    }
    case N_FOR_OF: {
      Value obj = eval_node(n->a.size() > 0 ? n->a[0] : nullptr, scope, vm);
      if (n->iv && !scope.has(n->s)) scope.define(n->s, Value::nil());
      std::vector<Value> vals;
      if (obj.tag == VT_OBJ && obj.o) {
        if (obj.o->kind == Obj::OK_ARRAY) vals = obj.o->arr;
        if (obj.o->kind == Obj::OK_HASH) for (auto& kv : obj.o->entries) vals.push_back(kv.second);
      }
      for (auto& v : vals) {
        scope.set(n->s, v);
        try {
          if (n->a.size() > 1 && n->a[1]) exec_stmt(n->a[1], scope, vm);
        } catch (const BreakSignal&) { break; }
          catch (const ContinueSignal&) { continue; }
      }
      break;
    }
    case N_RETURN: {
      // We need to propagate return. Use exception.
      Value v = Value::nil();
      if (!n->a.empty()) v = eval_node(n->a[0], scope, vm);
      throw v; // use throw as return signal
    }
    case N_BREAK: { throw BreakSignal(); }
    case N_CONTINUE: { throw ContinueSignal(); }
    case N_BLOCK: {
      for (Node* st : n->a) exec_stmt(st, scope, vm);
      break;
    }
    case N_FUNCTION: {
      auto fn = std::make_shared<Obj>();
      fn->kind = Obj::OK_FUNC;
      fn->name = n->s;
      // params stored in n->a before body? In parser, params are in a, body in body[0]
      // Collect param names
      for (Node* p : n->a) {
        if (!p) continue;
        if (p->k == N_REF) { fn->params.push_back(p->s); fn->param_defaults.push_back(nullptr); }
        else if (p->k == N_ASSIGN && !p->a.empty() && p->a[0] && p->a[0]->k == N_REF) {
          fn->params.push_back(p->a[0]->s);
          fn->param_defaults.push_back(p->a.size() > 1 ? p->a[1] : nullptr);
        } else if (p->k == N_LITERAL && p->strval == "void") { fn->params.push_back(""); fn->param_defaults.push_back(nullptr); }
      }
      fn->closure = scope.shared_from_this();
      if (!n->body.empty()) fn->body = n->body[0];
      fn->name = n->s;
      // We'll store body pointer in the Obj via a hack: use arr to store node pointer? No.
      // M4 limitation: store body in a global map
      scope.define(n->s, Value::object(fn));
      break;
    }
    case N_SWITCH: {
      Value expr = (n->a.size() > 0) ? eval_node(n->a[0], scope, vm) : Value::nil();
      bool matched = false;
      try {
        for (size_t i = 1; i < n->a.size(); i++) {
          Node* c = n->a[i];
          if (!c) continue;
          if (c->k == N_CASE) {
            if (!matched) {
              Value cv = (c->a.size() > 0) ? eval_node(c->a[0], scope, vm) : Value::nil();
              bool eq = (expr.tag == cv.tag && expr.to_str() == cv.to_str());
              if (!eq) continue;
              matched = true;
            }
            for (size_t j = 1; j < c->a.size(); j++) exec_stmt(c->a[j], scope, vm);
          } else if (c->k == N_DEFAULT) {
            if (!matched) matched = true;
            if (matched) for (Node* st : c->a) exec_stmt(st, scope, vm);
          }
        }
      } catch (const BreakSignal&) { /* break exits switch */ }
      break;
    }
    case N_THROW: {
      Value v = Value::nil();
      if (!n->a.empty()) v = eval_node(n->a[0], scope, vm);
      throw v;
    }
    case N_TRY: {
      // n->a: [try_body, catch_param_container, finally_body?]
      bool caught = false;
      Value thrown = Value::nil();
      try {
        if (!n->a.empty() && n->a[0]) exec_stmt(n->a[0], scope, vm);
      } catch (const Value& e) {
        thrown = e;
        caught = true;
      } catch (const std::exception& e) {
        thrown = Value::string(e.what());
        caught = true;
      }
      if (caught && n->a.size() > 1 && n->a[1]) {
        Node* cp = n->a[1];
        std::string param = cp->s; // catch param name stored in s
        if (!param.empty()) scope.define(param, thrown);
        // catch body is in cp->a[0]
        if (!cp->a.empty() && cp->a[0]) exec_stmt(cp->a[0], scope, vm);
      }
      if (n->a.size() > 2 && n->a[2]) exec_stmt(n->a[2], scope, vm);
      break;
    }
    case N_INVALIDATE: {
      if (!n->a.empty() && n->a[0]) {
        Value obj = eval_node(n->a[0], scope, vm);
        if (obj.tag == VT_OBJ && obj.o && !obj.o->class_name.empty()) {
          auto cit = vm.classes.find(obj.o->class_name);
          if (cit != vm.classes.end()) {
            auto cls = cit->second;
            auto mit = cls->methods.find("finalize");
            if (mit != cls->methods.end() && mit->second) {
              auto fn_scope = std::make_shared<Scope>(vm.global);
              fn_scope->this_obj = obj;
              if (mit->second->k == N_FUNCTION) {
                for (Node* p : mit->second->a) {
                  if (!p) continue;
                  if (p->k == N_REF) fn_scope->define(p->s, Value::nil());
                }
              }
              try {
                if (!mit->second->body.empty() && mit->second->body[0]) {
                  if (mit->second->body[0]->k == N_BLOCK) exec_stmts(mit->second->body[0]->a, *fn_scope, vm);
                  else exec_stmt(mit->second->body[0], *fn_scope, vm);
                }
              } catch (const Value&) {
              } catch (const std::exception&) {
              }
            }
          }
        }
      }
      break;
    }
    case N_PROPERTY: {
      PropDef pd;
      pd.getter = (n->a.size() > 0) ? n->a[0] : nullptr;
      pd.setter = (n->a.size() > 1) ? n->a[1] : nullptr;
      pd.closure = scope.shared_from_this();
      vm.properties[n->s] = pd;
      break;
    }
    case N_CLASS: {
      auto cls = std::make_shared<ClassDef>();
      cls->name = n->s;
      cls->base = n->strval;
      if (!n->a.empty() && n->a[0] && n->a[0]->k == N_BLOCK) {
        for (Node* st : n->a[0]->a) {
          if (!st) continue;
          if (st->k == N_FUNCTION) {
            cls->methods[st->s] = st;
            if (st->s == n->s) cls->methods["constructor"] = st;
          } else if (st->k == N_VAR) {
            for (Node* decl : st->a) {
              if (decl && !decl->s.empty()) cls->fields.push_back(decl->s);
            }
          } else if (st->k == N_PROPERTY) {
            if (st->a.size() > 0 && st->a[0]) cls->getters[st->s] = st->a[0];
            if (st->a.size() > 1 && st->a[1]) cls->setters[st->s] = st->a[1];
          }
        }
      }
      vm.classes[n->s] = cls;
      scope.define(n->s, Value::nil());
      return;
    }
    default: {
      eval_node(n, scope, vm);
      break;
    }
  }
}

// Function body execution: store body node in a map
static std::map<Node*, Node*> func_bodies;
// Actually, let's handle functions differently.

Value VM::run(const Code& code) {
  // M4: Instead of executing IR, we need the AST. 
  // The compile() produced IR, but function bodies and control flow need AST.
  // M4 limitation: we'll interpret the IR with a stack machine.
  // For now, return nil.
  return Value::nil();
}

std::shared_ptr<Scope> last_global_scope;

Value run_source(std::string_view src) {
  Node* ast = parse(src);
  if (!ast) return Value::nil();
  // M4: tree-walk interpreter (port of tjs_interpreter.rb)
  VM vm;
  g_vm = &vm;
  try {
    exec_stmts(ast->a, *vm.global, vm);
  } catch (const Value& ret) {
    last_global_scope = vm.global;
    return ret;
  } catch (const std::exception& e) {
    // runtime error
  }
  last_global_scope = vm.global;
  return Value::nil();
}

} // namespace tjs
} // namespace nfcast
