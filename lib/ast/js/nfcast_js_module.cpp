// nfcast-js: modules. A module's variables are cells (ModuleCode): an import is the exporting module's own cell, so it
// is live. Loading and linking are here; the order of evaluation, with top-level await, is the prelude's modEvaluate,
// which calls each module's `run`. A namespace object is a proxy the prelude makes over ns_get.
#include <algorithm>

#include "nfcast_js_ast.hpp"
#include "nfcast_js_impl.hpp"

namespace nfcast {
namespace js {

struct Module {
  int realm = 0;
  std::string name;  // what the host's loader calls it: the key it is cached under
  std::string type;  // its `type` import attribute: '' for JavaScript, else 'json', 'text' or 'bytes'
  Value data;        // the default export of one that is not JavaScript
  std::vector<std::u16string> requests, types;
  std::vector<ModuleImport> imports;
  std::vector<ModuleExport> exports;
  ModuleCode code;
  std::vector<Cell*> cells;   // by slot, once linked
  std::vector<Module*> deps;  // by request
  bool linked = false;
  std::vector<bool> deferred;  // by request: `import defer`
  Value ns, defer_ns;  // the namespace objects, once asked for
  Value record;  // what the prelude's evaluator works on: { deps, deferred, async, run, ns, deferNs }
};

void StateImpl::mark_modules() {
  for (Module* m : modules) {
    mark_obj(m->code.init);
    mark_obj(m->code.body);
    for (Cell* c : m->cells) mark_obj(c);
    mark_value(m->data);
    mark_value(m->ns);
    mark_value(m->defer_ns);
    mark_value(m->record);
  }
}

void StateImpl::free_modules() {
  for (Module* m : modules) delete m;
  modules.clear();
}

namespace {

#define FN(name) NRes name(State& S, const CallArgs& a, void* data)
#define TRY(x) \
  do {         \
    if (!(x)) return NRes::err(); \
  } while (0)

int slot_of(Module* m, const std::u16string& name) {
  for (std::size_t i = 0; i < m->code.names.size(); i++)
    if (m->code.names[i] == name) return static_cast<int>(i);
  return -1;
}

// What an exported name is: a variable of some module, or a module's namespace.
struct Found {
  Module* m = nullptr;
  int slot = -1;
  bool ns = false, defer = false;
  bool same(const Found& o) const { return m == o.m && slot == o.slot && ns == o.ns && defer == o.defer; }
};
typedef std::vector<std::pair<Module*, std::u16string>> Seen;

// ResolveExport: 0 no such export (or a cycle), 1 found, 2 ambiguous among `export *`.
int resolve(Module* m, const std::u16string& name, Seen& seen, Found& out) {
  for (auto& s : seen)
    if (s.first == m && s.second == name) return 0;
  seen.push_back({m, name});
  for (auto& e : m->exports) {
    if (e.exported != name || e.exported.empty()) continue;
    if (e.request >= 0) {
      if (e.name == kNamespace) {
        out.m = m->deps[e.request];
        out.ns = true;
        return 1;
      }
      return resolve(m->deps[e.request], e.name, seen, out);
    }
    int slot = slot_of(m, e.local);
    if (slot >= 0 && m->code.kinds[slot] == 2) {  // an import exported again: the binding it names
      for (auto& i : m->imports) {
        if (i.local != e.local) continue;
        if (i.name == kNamespace) {
          out.m = m->deps[i.request];
          out.ns = true;
          out.defer = m->deferred[i.request];
          return 1;
        }
        return resolve(m->deps[i.request], i.name, seen, out);
      }
    }
    out.m = m;
    out.slot = slot;
    return 1;
  }
  if (name == u"default") return 0;
  int have = 0;
  for (auto& e : m->exports) {
    if (!e.exported.empty()) continue;
    Found f;
    int r = resolve(m->deps[e.request], name, seen, f);
    if (r == 2) return 2;
    if (r == 0) continue;
    if (have && !out.same(f)) return 2;
    out = f;
    have = 1;
  }
  return have;
}

void exported_names(Module* m, std::vector<Module*>& visited, std::vector<std::u16string>& out) {
  if (std::find(visited.begin(), visited.end(), m) != visited.end()) return;
  visited.push_back(m);
  auto add = [&](const std::u16string& n) {
    if (std::find(out.begin(), out.end(), n) == out.end()) out.push_back(n);
  };
  for (auto& e : m->exports)
    if (!e.exported.empty()) add(e.exported);
  for (auto& e : m->exports) {
    if (!e.exported.empty()) continue;
    std::vector<std::u16string> theirs;
    exported_names(m->deps[e.request], visited, theirs);
    for (auto& n : theirs)
      if (n != u"default") add(n);
  }
}

FN(ns_get);

bool name_space(StateImpl& I, Module* m, Value& out, bool defer = false) {
  Value& cache = defer ? m->defer_ns : m->ns;
  if (cache.t == T_OBJ) {
    out = cache;
    return true;
  }
  std::vector<Module*> visited;
  std::vector<std::u16string> names;
  exported_names(m, visited, names);
  std::sort(names.begin(), names.end());
  Array* list = I.new_array();
  for (auto& n : names) {
    Seen seen;
    Found f;
    if (resolve(m, n, seen, f) == 1) list->elems.push_back(sv(I.new_str(n)));
  }
  Value args[3] = {ov(list), ov(I.new_native("get", ns_get, 1, m)), m->record};
  if (!I.call(I.get_data(I.generics, I.intern_ascii("makeNamespace")), Value(), args, defer ? 3 : 2, out)) return false;
  cache = out;
  return true;
}

// The value of export NAME of the module DATA, for its namespace object.
FN(ns_get) {
  StateImpl& I = *S.I;
  Module* m = static_cast<Module*>(data);
  Seen seen;
  Found f;
  if (a[0].t != T_STR || resolve(m, as_str(a[0])->s, seen, f) != 1) return NRes::ret();
  Value v;
  if (f.ns) {
    TRY(name_space(I, f.m, v, f.defer));
    return NRes::ret(v);
  }
  v = f.m->cells.empty() ? Value::uninit() : f.m->cells[f.slot]->v;
  if (v.is_uninit()) return S.error("ReferenceError", "Cannot access '" + utf16_to_utf8(as_str(a[0])->s) + "' before initialization");
  return NRes::ret(v);
}

Function* closure(StateImpl& I, Module* m, FuncProto* p) {
  Function* fn = I.new_closure(p);
  for (const UpvalDesc& u : p->upvals) fn->upvals.push_back(m->cells[u.index]);
  return fn;
}

FN(mod_run) {
  StateImpl& I = *S.I;
  Module* m = static_cast<Module*>(data);
  Value r;
  TRY(I.call(ov(closure(I, m, m->code.body)), Value(), nullptr, 0, r));
  return NRes::ret(r);
}

FN(mod_ns) {
  Value r;
  TRY(name_space(*S.I, static_cast<Module*>(data), r));
  return NRes::ret(r);
}

FN(mod_defer_ns) {
  Value r;
  TRY(name_space(*S.I, static_cast<Module*>(data), r, true));
  return NRes::ret(r);
}

Module* find(StateImpl& I, const std::string& name, const std::string& type) {
  for (Module* m : I.modules)
    if (m->name == name && m->type == type && m->realm == I.realm) return m;
  return nullptr;
}

// Loads SPECIFIER and what it imports. FRESH collects the modules this call added: they go again if one fails.
Module* load(State& S, const std::string& specifier, const std::string& referrer, const std::string& type, std::vector<Module*>& fresh) {
  StateImpl& I = *S.I;
  std::string name, source;
  if (!type.empty() && type != "json" && type != "text" && type != "bytes") {
    I.throw_type("Import attribute type '%s' is not supported", type.c_str());
    return nullptr;
  }
  if (!S.module_loader || !S.module_loader(specifier, referrer, name, source)) {
    if (!I.has_exc) I.throw_type("Cannot find module '%s'%s%s", specifier.c_str(), referrer.empty() ? "" : " imported from ", referrer.c_str());
    return nullptr;
  }
  if (Module* m = find(I, name, type)) return m;
  Value data;
  if (!type.empty()) {
    std::u16string text;
    if (type == "bytes") for (unsigned char c : source) text += static_cast<char16_t>(c);
    else text = utf8_to_utf16(source);
    Value args[2] = {S.str(type), Value()};
    args[1] = sv(I.new_str(text));
    if (!I.call(I.get_data(I.generics, I.intern_ascii("importData")), Value(), args, 2, data)) return nullptr;
    source = "var data; export { data as default };";
  }
  Ast ast;
  Module* m = new Module;
  m->realm = I.realm;
  m->name = name;
  m->type = type;
  m->data = data;
  int pin = S.pin(data);
  bool compiled = I.compile_module(source, name, ast, m->code);
  S.unpin(pin);
  if (!compiled) {
    delete m;
    return nullptr;
  }
  m->imports = ast.imports;
  m->exports = ast.exports;
  m->requests = ast.requests;
  m->types = ast.types;
  m->deferred = ast.deferred;
  I.modules.push_back(m);
  fresh.push_back(m);
  Object* rec = I.new_object();
  m->record = ov(rec);
  Array* deps = I.new_array();
  I.set_data(rec, "deps", ov(deps));
  Array* deferred = I.new_array();
  for (bool d : m->deferred) deferred->elems.push_back(Value::boolean(d));
  I.set_data(rec, "deferred", ov(deferred));
  I.set_data(rec, "deferNs", ov(I.new_native("deferNs", mod_defer_ns, 0, m)));
  I.set_data(rec, "async", Value::boolean(ast.has_tla));
  I.set_data(rec, "run", ov(I.new_native("run", mod_run, 0, m)));
  I.set_data(rec, "ns", ov(I.new_native("ns", mod_ns, 0, m)));
  for (std::size_t i = 0; i < m->requests.size(); i++) {
    Module* dep = load(S, utf16_to_utf8(m->requests[i]), name, utf16_to_utf8(m->types[i]), fresh);
    if (!dep) return nullptr;
    m->deps.push_back(dep);
    deps->elems.push_back(dep->record);
  }
  return m;
}

void graph(Module* m, std::vector<Module*>& out) {
  if (m->linked || std::find(out.begin(), out.end(), m) != out.end()) return;
  out.push_back(m);
  for (Module* d : m->deps) graph(d, out);
}

bool link(StateImpl& I, Module* root) {
  std::vector<Module*> todo;
  graph(root, todo);
  for (Module* m : todo) {
    m->cells.assign(m->code.names.size(), nullptr);
    for (std::size_t i = 0; i < m->cells.size(); i++) {
      if (m->code.kinds[i] == 2) continue;
      Cell* c = I.pooled<Cell>();
      I.link(c, G_CELL);
      c->v = m->code.kinds[i] == 1 ? Value::uninit() : m->code.kinds[i] == 3 ? ov(I.new_object(nullptr)) : Value();
      m->cells[i] = c;
    }
  }
  for (Module* m : todo)
    if (!m->type.empty()) m->cells[slot_of(m, u"data")]->v = m->data;
  bool ok = true;
  auto missing = [&](Module* m, int request, const std::u16string& name, int r, int line) {
    ok = false;
    I.throw_error("SyntaxError", "The requested module '%s' %s '%s' (%s:%d)", utf16_to_utf8(m->requests[request]).c_str(),
                  r == 2 ? "provides more than one export named" : "does not provide an export named", utf16_to_utf8(name).c_str(), m->name.c_str(), line);
  };
  for (Module* m : todo) {
    for (auto& e : m->exports) {
      if (!ok || e.request < 0 || e.exported.empty() || e.name == kNamespace) continue;
      Seen seen;
      Found f;
      int r = resolve(m, e.exported, seen, f);
      if (r != 1) missing(m, e.request, e.name, r, e.line);
    }
    for (auto& i : m->imports) {
      if (!ok) break;
      int slot = slot_of(m, i.local);
      Found f;
      if (i.name == kNamespace) {
        f.m = m->deps[i.request];
        f.ns = true;
        f.defer = m->deferred[i.request];
      } else {
        Seen seen;
        int r = resolve(m->deps[i.request], i.name, seen, f);
        if (r != 1) {
          missing(m, i.request, i.name, r, i.line);
          break;
        }
      }
      if (f.ns) {
        Cell* c = I.pooled<Cell>();
        I.link(c, G_CELL);
        m->cells[slot] = c;
        if (!name_space(I, f.m, c->v, f.defer)) ok = false;
      } else {
        m->cells[slot] = f.m->cells[f.slot];
      }
    }
  }
  if (!ok) {
    for (Module* m : todo) m->cells.clear();
    return false;
  }
  for (Module* m : todo) m->linked = true;
  for (Module* m : todo) {
    Value ignored;
    if (!I.call(ov(closure(I, m, m->code.init)), Value(), nullptr, 0, ignored)) return false;
  }
  return true;
}

// modLoad(specifier, referrer): the module, loaded and linked, as its record.
FN(mod_load) {
  StateImpl& I = *S.I;
  std::string spec, referrer, type;
  TRY(S.to_string(a[0], &spec));
  if (!a[1].is_undefined()) TRY(S.to_string(a[1], &referrer));
  if (!a[2].is_undefined()) TRY(S.to_string(a[2], &type));
  std::vector<Module*> fresh;
  Module* m = load(S, spec, referrer, type, fresh);
  if (!m || !link(I, m)) {
    for (Module* f : fresh) {
      I.modules.erase(std::find(I.modules.begin(), I.modules.end(), f));
      delete f;
    }
    return NRes::err();
  }
  (void)data;
  return NRes::ret(m->record);
}

}  // namespace

void init_lib_module(StateImpl& I) { I.set_data(I.generics, "modLoad", ov(I.new_native("modLoad", mod_load, 3))); }

Result State::exec_module(const std::string& specifier, const std::string& referrer) {
  I->ensure_stack();
  StateImpl::CEntry entry(*I);
  I->has_exc = false;
  Value args[2] = {str(specifier), str(referrer)}, st;
  if (!I->call(I->get_data(I->generics, I->intern_ascii("modMain")), Value(), args, 2, st)) return I->error_result();
  int pin = this->pin(st);
  if (!I->run_depth) I->run_jobs();
  st = pinned(pin);
  unpin(pin);
  Value failed;
  if (!I->get(st, I->intern_ascii("failed"), failed)) return I->error_result();
  if (I->truthy(failed)) {
    Value e;
    I->get(st, I->intern_ascii("error"), e);
    I->throw_value(e);
    return I->error_result();
  }
  return Result();
}

}  // namespace js
}  // namespace nfcast
