// nfcast-tjs VM (M4): tagged values, scope, and a stack machine that executes
// the M3 IR. Port of tjs_interpreter.rb's tree-walk evaluator.
#pragma once
#include "nfcast_tjs_compile.hpp"
#include "nfcast_tjs_lex.hpp"
#include "nfcast_tjs_parse.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nfcast {
namespace tjs {

// ---- tagged value ---------------------------------------------------------
enum VTag { VT_NIL = 0, VT_BOOL, VT_INT, VT_FLOAT, VT_STR, VT_OBJ };

struct Obj; // forward
struct Value {
  VTag tag = VT_NIL;
  bool b = false;
  std::int64_t i = 0;
  double d = 0.0;
  std::string s;
  std::shared_ptr<Obj> o;
  static Value nil() { Value v; v.tag = VT_NIL; return v; }
  static Value boolean(bool x) { Value v; v.tag = VT_BOOL; v.b = x; return v; }
  static Value integer(std::int64_t x) { Value v; v.tag = VT_INT; v.i = x; return v; }
  static Value floating(double x) { Value v; v.tag = VT_FLOAT; v.d = x; return v; }
  static Value string(const std::string& x) { Value v; v.tag = VT_STR; v.s = x; return v; }
  static Value object(std::shared_ptr<Obj> x) { Value v; v.tag = VT_OBJ; v.o = x; return v; }
  bool truthy() const {
    if (tag == VT_NIL) return false;
    if (tag == VT_BOOL) return b;
    if (tag == VT_INT) return i != 0;
    if (tag == VT_FLOAT) return d != 0.0;
    if (tag == VT_STR) return !s.empty();
    return true;
  }
  std::string to_str() const {
    if (tag == VT_NIL) return "void";
    if (tag == VT_BOOL) return b ? "true" : "false";
    if (tag == VT_INT) return std::to_string(i);
    if (tag == VT_FLOAT) return std::to_string(d);
    if (tag == VT_STR) return s;
    return "[object]";
  }
};

struct Scope;
struct ClassDef {
  std::string name;
  std::string base;
  std::map<std::string, Node*> methods;   // method name -> function node
  std::map<std::string, Node*> getters;   // property name -> getter function
  std::map<std::string, Node*> setters;   // property name -> setter function
  std::vector<std::string> fields;
};

struct PropDef {
  Node* getter = nullptr;
  Node* setter = nullptr;
  std::shared_ptr<Scope> closure;
};


struct Obj {
  enum Kind { OK_ARRAY, OK_HASH, OK_FUNC, OK_REF };
  Kind kind = OK_ARRAY;
  std::vector<Value> arr;
  // ordered map (string keys)
  std::vector<std::pair<std::string, Value>> entries;
  // function
  Code* code = nullptr;
  Node* body = nullptr;
  std::vector<std::string> params;
  std::vector<Node*> param_defaults; // aligned with params; nullptr = no default
  std::shared_ptr<struct Scope> closure;
  // native
  std::function<Value(const std::vector<Value>&, Scope&)> native;
  std::string name;
  std::string method_name; // for Dictionary methods
  Value bound_receiver;     // set by incontextof
  Value this_obj;           // for method binding
  std::string class_name;   // for instances
  std::shared_ptr<ClassDef> class_def; // for class objects
  Value get(const std::string& key) const {
    for (auto& kv : entries) if (kv.first == key) return kv.second;
    return Value::nil();
  }
  void set(const std::string& key, const Value& v) {
    for (auto& kv : entries) if (kv.first == key) { kv.second = v; return; }
    entries.push_back({key, v});
  }
  bool has(const std::string& key) const {
    for (auto& kv : entries) if (kv.first == key) return true;
    return false;
  }
  std::int64_t size() const {
    if (kind == OK_ARRAY) return (std::int64_t)arr.size();
    return (std::int64_t)entries.size();
  }
};

// ---- scope ---------------------------------------------------------------
struct Scope : public std::enable_shared_from_this<Scope> {
  std::shared_ptr<Scope> parent;
  Value this_obj; // current `this` binding
  std::map<std::string, Value> vars;
  Scope(std::shared_ptr<Scope> p = nullptr) : parent(p) {}
  bool has(const std::string& name) const {
    if (vars.count(name)) return true;
    return parent ? parent->has(name) : false;
  }
  Value get(const std::string& name) const {
    auto it = vars.find(name);
    if (it != vars.end()) return it->second;
    if (parent) return parent->get(name);
    return Value::nil();
  }
  void set(const std::string& name, const Value& v) {
    auto it = vars.find(name);
    if (it != vars.end()) { it->second = v; return; }
    if (parent && parent->has(name)) { parent->set(name, v); return; }
    vars[name] = v;
  }
  void define(const std::string& name, const Value& v) { vars[name] = v; }
  bool erase(const std::string& name) {
    auto it = vars.find(name);
    if (it != vars.end()) { vars.erase(it); return true; }
    if (parent) return parent->erase(name);
    return true;
  }
};

// ---- VM ------------------------------------------------------------------
struct VM {
  std::shared_ptr<Scope> global;
  std::map<std::string, std::shared_ptr<ClassDef>> classes;
  std::map<std::string, PropDef> properties; // global properties
  std::vector<Value> stack;
  std::vector<std::shared_ptr<Scope>> scope_stack; // for function calls
  std::shared_ptr<Scope> current_scope;

  VM();
  Value run(const Code& code);

  void push(const Value& v) { stack.push_back(v); }
  Value pop() { Value v = stack.back(); stack.pop_back(); return v; }
  Value& top() { return stack.back(); }

  // exception for return
  struct ReturnSignal { Value value; };
};

// Run a TJS2 source string end-to-end: parse -> compile -> VM.
extern std::shared_ptr<Scope> last_global_scope;
Value run_source(std::string_view src);

} // namespace tjs
} // namespace nfcast
