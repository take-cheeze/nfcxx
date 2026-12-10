// nfcpoly "php" backend: PHP on nfcast. Each eval is lowered by tools/phpfe (php_lower, which parses with the php CLI's
// php-ast extension) to Path B IR, which nfcast's IR interpreter (lib/ast/rb/nfcast_rb.cpp) runs against phpfe's runtime
// (build/phpfe/phprt.o, linked into the program with -rdynamic). No PHP interpreter of php.net runs the code: the php
// CLI only parses. See docs/notes/poly.md, "PHP".
//
// The runtime keeps its state in process globals: one Context at a time can use php, and what a context declares
// (functions, classes, constants, global variables, the host's bindings too) is forgotten when it ends
// (phprt_world_reset), so that the next context starts afresh. The runtime frees no object: a registered C++ object
// that entered PHP is released when the context ends.
//
// A PHP exception is a longjmp (phprt_throw), so the C shim (nfcpoly_php_shim.c) makes every call into PHP code under a
// handler of its own and every throw from a host function after the C++ code has returned; the interpreter's frames hold
// nothing that needs a destructor. A C++ exception inside a script is a NfcPoly\HostError (a RuntimeException), and the
// original C++ exception again where the script did not catch it.
//
// PHP idioms: a bound function is a PHP function; a bound value is a global variable ($GLOBALS['name'], or `global
// $name`); a bound variable is a function, name() reads it and name($v) writes it (PHP's globals cannot be hooked); a
// registered class is a PHP class (new Name(...), $o->method(...), $o->prop through __get / __set).
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <unordered_map>

#include "nfcast_rb.hpp"
#include "nfcpoly_lang.hpp"
#include "nfcpoly_php_shim.h"

extern "C" {
#include "phprt.h"
}

#ifndef NFCPOLY_PHP_LOWER
#define NFCPOLY_PHP_LOWER "build/phpfe/php_lower"
#endif
#ifndef NFCPOLY_PHP_AST_DUMP
#define NFCPOLY_PHP_AST_DUMP "tools/phpfe/php_ast_dump.php"
#endif

namespace nfcpoly {
namespace detail {

namespace {

struct PhpLang;

struct PHandle : Handle {
  PV* cell;
  PHandle(Lang* l, Impl* i, PV* c) : Handle(l, i), cell(c) {}
  ~PHandle() override { nfc_php_cell_free(cell); }
  void orphan() override {}
};

struct HostObj {
  ClassInfo* ci;
  void* p;
  Owned* own;
};

struct Entry {
  enum Kind { Fn, Var, Method, Ctor, Get, Set } kind;
  Callable* c = nullptr;
  Callable* set = nullptr;  // Var: the setter (null: read-only)
  ClassInfo* ci = nullptr;
  std::string name;
};

// A failure inside a host function, raised in the script as an exception of class cls (a PHP class, or mapped to one).
// (A constructor, not an aggregate: nfcxx's exception runtime destroyed a brace-initialized thrown aggregate twice.)
struct Plain {
  std::string cls, msg;
  Plain() {}
  Plain(std::string c, std::string m) : cls(std::move(c)), msg(std::move(m)) {}
};

std::string temp_root() {
  const char* t = std::getenv("TMPDIR");
  return t && *t ? t : "/tmp";
}

std::string read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

struct PhpLang : Lang {
  std::vector<Entry> entries;
  std::unordered_map<void*, HostObj> objs;             // PObj -> the C++ object it stands for
  std::map<std::pair<ClassInfo*, void*>, void*> by_ptr;  // (class, C++ object) -> its PObj
  std::vector<ClassInfo*> defined;                     // declared classes, made in PHP before the next script runs
  std::unordered_map<ClassInfo*, void*> made;          // ClassInfo -> PClass
  std::map<long, std::exception_ptr> hosts;            // the C++ exceptions inside scripts, by number
  std::unordered_map<void*, long> host_of;             // NfcPoly\HostError object -> its number
  long next_host = 1;
  PV* last_err;  // the exception the backend last handed to the host as a ScriptError
  std::vector<nfcast_rb::Module*> modules;  // kept for the life of the process: the runtime holds their functions
  std::string dir;
  std::vector<std::string> files;
  long nfiles = 0;
  bool open = false;

  explicit PhpLang(Impl* i) : Lang(i), last_err(nfc_php_cell()) {
    if (nfc_php_open(&PhpLang::host_cb, this) != 0) {
      nfc_php_cell_free(last_err);
      throw Error("nfcpoly: php (phpfe's runtime) keeps its state in process globals: one Context at a time can use it");
    }
    open = true;
    std::string tmpl = temp_root() + "/nfcpoly-php.XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    if (!mkdtemp(buf.data())) {
      nfc_php_close();
      nfc_php_cell_free(last_err);
      throw Error("nfcpoly: php: cannot make a temporary directory in " + temp_root());
    }
    dir = buf.data();
  }
  ~PhpLang() override {
    for (auto& o : objs)
      if (o.second.own) owned_unref(o.second.own);
    if (open) nfc_php_close();
    nfc_php_cell_free(last_err);
    for (const std::string& f : files) unlink(f.c_str());
    if (!dir.empty()) rmdir(dir.c_str());
  }
  const char* name() const override { return "php"; }

  // ---- values ----
  Var decode(const PV* v) {  // shallow
    Var r;
    switch (nfc_php_kind(v)) {
      case NFC_PHP_NIL: break;
      case NFC_PHP_BOOL: r = Var::boolean(nfc_php_bool(v) != 0); break;
      case NFC_PHP_INT: r = Var::integer(nfc_php_int(v)); break;
      case NFC_PHP_FLOAT: r = Var::real(nfc_php_float(v)); break;
      case NFC_PHP_STR: r = Var::string(std::string(nfc_php_str_data(v), nfc_php_str_len(v))); break;
      case NFC_PHP_OBJECT: {
        auto it = objs.find(nfc_php_obj(v));
        if (it != objs.end()) {
          r = Var::object(it->second.ci, it->second.p, it->second.own);
          break;
        }
        r = keep(v);
        break;
      }
      default: r = keep(v); break;  // arrays, other objects, resources
    }
    r.set_src(this);
    return r;
  }
  Var keep(const PV* v) {
    PV* c = nfc_php_cell();
    nfc_php_copy(c, v);
    return Var::script(new PHandle(this, impl, c));
  }

  void push(const Var& v, PV* out) {
    switch (v.kind()) {
      case Var::Nil: nfc_php_set_nil(out); return;
      case Var::Bool: nfc_php_set_bool(out, v.b() ? 1 : 0); return;
      case Var::Int: nfc_php_set_int(out, v.i()); return;
      case Var::Float: nfc_php_set_float(out, v.d()); return;
      case Var::Str: nfc_php_set_str(out, v.s().data(), v.s().size()); return;
      case Var::Arr: {
        nfc_php_new_array(out);
        for (const Var& e : v.a()) {
          PV* c = nfc_php_cell();
          push(e, c);
          nfc_php_array_push(out, c);
          nfc_php_cell_free(c);
        }
        return;
      }
      case Var::Map: {  // an array with string keys (PHP makes a key such as "7" the integer 7)
        nfc_php_new_array(out);
        for (std::size_t k = 0; k < v.a().size(); ++k) {
          PV* c = nfc_php_cell();
          push(v.a()[k], c);
          nfc_php_array_set(out, v.keys()[k].data(), v.keys()[k].size(), c);
          nfc_php_cell_free(c);
        }
        return;
      }
      case Var::Obj: {
        void* cls = class_of(v.ci());
        if (!cls) throw ConversionError("nfcpoly: class " + v.ci()->name + " is not defined in php");
        auto key = std::make_pair(v.ci(), v.ptr());
        auto it = by_ptr.find(key);
        if (it != by_ptr.end() && objs.count(it->second)) {
          nfc_php_set_obj(out, it->second);
          return;
        }
        nfc_php_new_bare(cls, out);
        adopt(nfc_php_obj(out), v.ci(), v.ptr(), v.owned());
        return;
      }
      case Var::Script: {
        Handle* h = v.handle();
        if (!h->lang) throw ConversionError("nfcpoly: a script value whose interpreter is gone");
        if (h->lang == this) {
          nfc_php_copy(out, static_cast<PHandle*>(h)->cell);
          return;
        }
        Var d = h->lang->to_var(v);  // from another language: by copy where it can be
        if (d.kind() == Var::Script)
          throw ConversionError(std::string("nfcpoly: a ") + h->lang->name() + " value cannot be passed to php");
        push(d, out);
        return;
      }
    }
  }

  void adopt(void* obj, ClassInfo* ci, void* p, Owned* own) {
    auto it = objs.find(obj);
    if (it != objs.end() && it->second.own) owned_unref(it->second.own);
    if (own) owned_ref(own);
    objs[obj] = HostObj{ci, p, own};
    by_ptr[std::make_pair(ci, p)] = obj;
  }

  // ---- classes: made in PHP when a script first needs them, with the members declared by then ----
  void* class_of(ClassInfo* ci) {
    auto it = made.find(ci);
    if (it != made.end()) return it->second;
    for (ClassInfo* d : defined)
      if (d == ci) return make_class(ci);
    return nullptr;
  }
  void make_classes() {
    for (ClassInfo* ci : defined)
      if (!made.count(ci)) make_class(ci);
  }
  void* make_class(ClassInfo* ci) {
    void* cls = nfc_php_class_begin(ci->name.c_str(), nullptr);
    if (!cls) throw Error("nfcpoly: php: the class name " + ci->name + " is taken");
    made[ci] = cls;
    if (ci->ctor) nfc_php_class_method(cls, "__construct", add_entry(Entry{Entry::Ctor, ci->ctor, nullptr, ci, "__construct"}), 0);
    for (auto& m : ci->methods) nfc_php_class_method(cls, m.first.c_str(), add_entry(Entry{Entry::Method, m.second, nullptr, ci, m.first}), 0);
    if (!ci->props.empty()) {
      nfc_php_class_method(cls, "__get", add_entry(Entry{Entry::Get, nullptr, nullptr, ci, "__get"}), 0);
      nfc_php_class_method(cls, "__set", add_entry(Entry{Entry::Set, nullptr, nullptr, ci, "__set"}), 0);
    }
    nfc_php_class_end(cls);
    return cls;
  }
  long add_entry(Entry e) {
    if (static_cast<long>(entries.size()) >= nfc_php_max_trampolines())
      throw Error("nfcpoly: php: more than " + std::to_string(nfc_php_max_trampolines()) + " bound functions and methods");
    entries.push_back(std::move(e));
    return static_cast<long>(entries.size()) - 1;
  }

  // ---- running code ----
  Var eval(std::string_view code) override {
    make_classes();
    std::string src(code);
    std::size_t k = src.find_first_not_of(" \t\r\n");
    if (k == std::string::npos || src.compare(k, 2, "<?") != 0) src = "<?php\n" + src;
    long n = ++nfiles;
    std::string id = "p" + std::to_string(n), base = dir + "/e" + std::to_string(n);
    std::string php = base + ".php", ir = base + ".ir", err = base + ".err";
    files.push_back(php);
    files.push_back(ir);
    files.push_back(err);
    {
      std::ofstream o(php, std::ios::binary);
      o << src;
    }
    int st = lower(php, id, ir, err);
    if (st != 0) {
      std::string msg = read_file(err);
      while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r')) msg.pop_back();
      const std::string se = "syntax error: ";
      if (msg.compare(0, se.size(), se) == 0) raise_script_error(this, "ParseError", msg.substr(se.size()), {}, true);
      if (st == 127) throw Error("nfcpoly: php: cannot run " + lower_path() + " (NFCPOLY_PHP_LOWER): " + msg);
      raise_script_error(this, "CompileError", msg.empty() ? "php_lower refused the code" : msg, {}, false);
    }
    std::string text = read_file(ir), lerr;
    nfcast_rb::Module* m = nfcast_rb::load(text, &lerr);
    if (!m) raise_script_error(this, "CompileError", "nfcast cannot run the lowered code: " + lerr, {}, false);
    modules.push_back(m);
    void* fn = nfcast_rb::function_address(m, ("php_file_" + id).c_str());
    if (!fn) raise_script_error(this, "CompileError", "the lowered code has no php_file_" + id, {}, false);
    PV* out = nfc_php_cell();
    int rc = nfc_php_run_file(php.c_str(), fn, out);
    return finish(rc, out);
  }

  static std::string lower_path() {
    const char* p = std::getenv("NFCPOLY_PHP_LOWER");
    return p && *p ? p : NFCPOLY_PHP_LOWER;
  }
  // php_lower --id ID PHP > IR 2> ERR; its exit status (127: it could not be run)
  static int lower(const std::string& php, const std::string& id, const std::string& ir, const std::string& err) {
    std::string exe = lower_path();
    const char* dump = std::getenv("PHPFE_AST_DUMP");
    std::string dump_path = dump && *dump ? dump : NFCPOLY_PHP_AST_DUMP;
    std::fflush(nullptr);
    pid_t pid = fork();
    if (pid < 0) return 127;
    if (pid == 0) {
      int o = ::open(ir.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600), e = ::open(err.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
      if (o < 0 || e < 0) _exit(127);
      dup2(o, 1);
      dup2(e, 2);
      setenv("PHPFE_AST_DUMP", dump_path.c_str(), 1);
      char* argv[] = {const_cast<char*>(exe.c_str()), const_cast<char*>("--id"), const_cast<char*>(id.c_str()),
                      const_cast<char*>(php.c_str()), nullptr};
      execv(exe.c_str(), argv);
      std::fprintf(stderr, "%s: %s\n", exe.c_str(), std::strerror(errno));
      _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0)
      if (errno != EINTR) return 127;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
  }

  // The end of a run of PHP code: the result, or the error (rc 2, OUT the exception). Frees OUT.
  Var finish(int rc, PV* out) {
    nfc_php_flush();
    if (rc == 2) {
      std::unique_ptr<PV, void (*)(PV*)> hold(out, nfc_php_cell_free);
      throw_for_error(out);
    }
    Var r = decode(out);
    nfc_php_cell_free(out);
    return r;
  }

  Var to_var(const Var& v) override { return deep_var(v, 0); }
  Var deep_var(const Var& v, int depth) {
    if (v.kind() != Var::Script || v.handle()->lang != this) return v;
    PV* c = static_cast<PHandle*>(v.handle())->cell;
    if (nfc_php_kind(c) != NFC_PHP_ARRAY) return v;
    if (depth > 100) throw ConversionError("nfcpoly: array nested too deeply (or cyclic)");
    if (!nfc_php_array_is_list(c)) {  // an associative array: a map, an integer key as its decimal text
      std::vector<std::string> keys;
      std::vector<Var> vals;
      long long n = nfc_php_array_len(c);
      PV* e = nfc_php_cell();
      for (long long k = 0; k < n; ++k) {
        nfc_php_array_key(c, k, e);
        keys.push_back(nfc_php_kind(e) == NFC_PHP_INT ? std::to_string(nfc_php_int(e)) : std::string(nfc_php_str_data(e), nfc_php_str_len(e)));
        nfc_php_array_at(c, k, e);
        vals.push_back(deep_var(decode(e), depth + 1));
      }
      nfc_php_cell_free(e);
      Var r = Var::map(std::move(keys), std::move(vals));
      r.set_src(this);
      return r;
    }
    std::vector<Var> out;
    long long n = nfc_php_array_len(c);
    PV* e = nfc_php_cell();
    for (long long k = 0; k < n; ++k) {
      nfc_php_array_at(c, k, e);
      out.push_back(deep_var(decode(e), depth + 1));
    }
    nfc_php_cell_free(e);
    Var r = Var::array(std::move(out));
    r.set_src(this);
    return r;
  }

  // target(args) for an empty METHOD (a callable: a closure, 'name', [obj, 'm']); $target->method(args) for an object;
  // else the function METHOD with target first (Value("hi").call("strtoupper")).
  Var call(const Var& target, const std::string& method, const std::vector<Var>& args) override {
    make_classes();
    std::vector<PV> pv(args.size() + 1);
    std::memset(pv.data(), 0, sizeof(PV) * pv.size());
    PV* t = nfc_php_cell();
    std::unique_ptr<PV, void (*)(PV*)> hold_t(t, nfc_php_cell_free);
    push(target, t);
    for (std::size_t k = 0; k < args.size(); ++k) push(args[k], &pv[k + 1]);
    PV* out = nfc_php_cell();
    int rc;
    if (method.empty()) {
      rc = nfc_php_call(t, pv.data() + 1, static_cast<int>(args.size()), out);
    } else if (nfc_php_kind(t) == NFC_PHP_OBJECT) {
      rc = nfc_php_call_method(t, method.c_str(), pv.data() + 1, static_cast<int>(args.size()), out);
    } else {
      pv[0] = *t;
      rc = nfc_php_call_named(method.c_str(), pv.data(), static_cast<int>(pv.size()), out);
    }
    return finish(rc, out);
  }

  std::string inspect(const Var& v) override {
    PV a[2];
    std::memset(a, 0, sizeof a);
    push(v, &a[0]);
    nfc_php_set_bool(&a[1], 1);
    PV* out = nfc_php_cell();
    std::unique_ptr<PV, void (*)(PV*)> hold(out, nfc_php_cell_free);
    if (nfc_php_call_named("var_export", a, 2, out) != 0 || nfc_php_kind(out) != NFC_PHP_STR) return "(php value)";
    return std::string(nfc_php_str_data(out), nfc_php_str_len(out));
  }

  std::string type_name(const Var& v) override {  // get_debug_type's names
    PV x;
    std::memset(&x, 0, sizeof x);
    push(v, &x);
    switch (nfc_php_kind(&x)) {
      case NFC_PHP_NIL: return "null";
      case NFC_PHP_BOOL: return "bool";
      case NFC_PHP_INT: return "int";
      case NFC_PHP_FLOAT: return "float";
      case NFC_PHP_STR: return "string";
      case NFC_PHP_ARRAY: return "array";
      case NFC_PHP_OBJECT: return nfc_php_class_name_of(&x);
      default: return "resource";
    }
  }

  bool is_map(const Var& v) override {  // an array that is not a list
    if (v.kind() != Var::Script || v.handle()->lang != this) return false;
    PV* c = static_cast<PHandle*>(v.handle())->cell;
    return nfc_php_kind(c) == NFC_PHP_ARRAY && !nfc_php_array_is_list(c);
  }
  bool is_array(const Var& v) override {
    if (v.kind() != Var::Script || v.handle()->lang != this) return false;
    PV* c = static_cast<PHandle*>(v.handle())->cell;
    return nfc_php_kind(c) == NFC_PHP_ARRAY && nfc_php_array_is_list(c);
  }

  // ---- declarations ----
  void def_fn(const std::string& name, Entry e) {
    long id = add_entry(std::move(e));
    PV* exc = nfc_php_cell();
    std::unique_ptr<PV, void (*)(PV*)> hold(exc, nfc_php_cell_free);
    if (nfc_php_def_fn(name.c_str(), id, exc) != 0) throw Error("nfcpoly: php could not define " + name + "(): the name is taken");
  }
  void define_fn(const std::string& name, Callable* c) override { def_fn(name, Entry{Entry::Fn, c, nullptr, nullptr, name}); }
  void define_value(const std::string& name, const Var& v) override {
    make_classes();
    PV x;
    std::memset(&x, 0, sizeof x);
    push(v, &x);
    nfc_php_set_global(name.c_str(), &x);
  }
  void define_variable(const std::string& name, Callable* get, Callable* set) override {
    def_fn(name, Entry{Entry::Var, get, set, nullptr, name});
  }
  void class_define(ClassInfo* ci) override { defined.push_back(ci); }
  void class_method(ClassInfo* ci, const std::string& name, Callable* c) override {
    auto it = made.find(ci);  // a member declared after the class was made in PHP: added to it (not a constructor)
    if (it != made.end()) nfc_php_class_method(it->second, name.c_str(), add_entry(Entry{Entry::Method, c, nullptr, ci, name}), 0);
  }
  void class_prop(ClassInfo*, const std::string&, Callable*, Callable*) override {}  // found by __get / __set in ClassInfo
  void class_ctor(ClassInfo*, Callable*) override {}

  // ---- errors ----
  std::string exc_message(const PV* exc) {
    PV* out = nfc_php_cell();
    std::unique_ptr<PV, void (*)(PV*)> hold(out, nfc_php_cell_free);
    if (nfc_php_call_method(exc, "getMessage", nullptr, 0, out) != 0 || nfc_php_kind(out) != NFC_PHP_STR) return "";
    return std::string(nfc_php_str_data(out), nfc_php_str_len(out));
  }
  std::vector<std::string> exc_trace(const PV* exc) {
    std::vector<std::string> bt;
    PV* out = nfc_php_cell();
    std::unique_ptr<PV, void (*)(PV*)> hold(out, nfc_php_cell_free);
    if (nfc_php_call_method(exc, "getTraceAsString", nullptr, 0, out) != 0 || nfc_php_kind(out) != NFC_PHP_STR) return bt;
    std::string s(nfc_php_str_data(out), nfc_php_str_len(out));
    std::size_t a = 0;
    while (a < s.size()) {
      std::size_t b = s.find('\n', a);
      if (b == std::string::npos) b = s.size();
      bt.push_back(s.substr(a, b - a));
      a = b + 1;
    }
    return bt;
  }

  // The host side of the exception EXC: the original C++ exception when it carries one, else ScriptError.
  [[noreturn]] void throw_for_error(const PV* exc) {
    if (nfc_php_kind(exc) != NFC_PHP_OBJECT) raise_script_error(this, "Error", "a thrown value that is not an object", {}, false);
    auto h = host_of.find(nfc_php_obj(exc));
    if (h != host_of.end()) {
      auto it = hosts.find(h->second);
      if (it != hosts.end()) std::rethrow_exception(it->second);
    }
    std::string cls = nfc_php_class_name_of(exc), msg = exc_message(exc);
    nfc_php_copy(last_err, exc);  // so that a trampoline can throw this very exception again
    raise_script_error(this, cls, msg, exc_trace(exc), false);
  }

  // An exception of class CLS with MSG, for a host function's failure (classes of the other languages mapped to PHP's).
  void make_exc(const std::string& cls, const std::string& msg, PV* out) {
    static const std::map<std::string, std::string> kMap = {
        {"ArgumentError", "ArgumentCountError"}, {"RuntimeError", "RuntimeException"}, {"NameError", "Error"},
        {"AttributeError", "Error"}, {"NoMethodError", "Error"}, {"ValueError", "ValueError"}};
    auto m = kMap.find(cls);
    std::string pc = m != kMap.end() ? m->second : cls;
    PV arg;
    std::memset(&arg, 0, sizeof arg);
    nfc_php_set_str(&arg, msg.data(), msg.size());
    std::string tries[2] = {pc, "Exception"};
    for (const std::string& c : tries) {
      std::string probe = c;
      if (nfc_php_new(probe.c_str(), &arg, 1, out) == 0) return;  // an unknown class throws an Error: try the next
    }
  }

  // Every host function, method and accessor: catches whatever the C++ code throws and returns 1 with the exception to
  // throw, which the shim throws once this frame is gone.
  static int host_cb(void* user, long id, PV* args, int nargs, void* self, PV* ret) {
    PhpLang* L = static_cast<PhpLang*>(user);
    enum { None, Existing, Bad, Host } kind = None;
    Plain p;
    std::exception_ptr host;
    try {
      L->dispatch(id, args, nargs, self, ret);
      return 0;
    } catch (const Plain& e) {
      kind = Bad;
      p = e;
    } catch (const ScriptError& e) {
      if (e.owner() == L && e.serial() == L->exc_serial) {
        kind = Existing;
      } else {
        kind = Bad;
        p = Plain("RuntimeError", e.what());
      }
    } catch (const ConversionError& e) {
      kind = Bad;
      p = Plain("TypeError", e.what());
    } catch (const std::exception& e) {
      kind = Host;
      host = std::current_exception();
      p.msg = e.what();
    } catch (...) {
      kind = Host;
      host = std::current_exception();
      p.msg = "unknown C++ exception";
    }
    try {
      if (kind == Existing) {
        nfc_php_copy(ret, L->last_err);
      } else if (kind == Host) {
        L->make_exc("NfcPoly\\HostError", p.msg, ret);
        long h = L->next_host++;
        L->hosts[h] = host;
        L->host_of[nfc_php_obj(ret)] = h;
      } else {
        L->make_exc(p.cls, p.msg, ret);
      }
    } catch (...) {
      L->make_exc("Error", "nfcpoly: php: an error while raising an error", ret);
    }
    return 1;
  }

  void dispatch(long id, PV* args, int nargs, void* self, PV* ret) {
    const Entry& e = entries.at(static_cast<std::size_t>(id));
    switch (e.kind) {
      case Entry::Fn: {
        std::vector<Var> av = arguments(e.c, args, nargs);
        Var r = e.c->invoke(nullptr, av.data());
        push(r, ret);
        return;
      }
      case Entry::Var: {
        if (nargs == 0) {
          push(e.c->invoke(nullptr, nullptr), ret);
          return;
        }
        if (nargs > 1) throw Plain("ArgumentCountError", e.name + "() takes 0 arguments (read) or 1 (write), " + std::to_string(nargs) + " given");
        if (!e.set) throw Plain("Error", "variable " + e.name + " is read-only");
        Var v = decode(&args[0]);
        e.set->invoke(nullptr, &v);
        push(v, ret);
        return;
      }
      case Entry::Ctor: {
        std::vector<Var> av = arguments(e.c, args, nargs);
        Var r = e.c->invoke(nullptr, av.data());
        if (r.kind() != Var::Obj) throw Plain("Error", "the constructor of " + e.ci->name + " made no object");
        adopt(self, r.ci(), r.ptr(), r.owned());
        nfc_php_set_nil(ret);
        return;
      }
      case Entry::Method: {
        Var recv = receiver(e.ci, self, e.name);
        std::vector<Var> av = arguments(e.c, args, nargs);
        push(e.c->invoke(&recv, av.data()), ret);
        return;
      }
      case Entry::Get:
      case Entry::Set: {
        std::string prop = nargs > 0 && nfc_php_kind(&args[0]) == NFC_PHP_STR ? std::string(nfc_php_str_data(&args[0]), nfc_php_str_len(&args[0])) : "";
        const ClassInfo::Prop* found = nullptr;
        for (const ClassInfo::Prop& pr : e.ci->props)
          if (pr.name == prop) found = &pr;
        if (!found) throw Plain("Error", "Undefined property: " + e.ci->name + "::$" + prop);
        Var recv = receiver(e.ci, self, prop);
        if (e.kind == Entry::Get) {
          push(found->get->invoke(&recv, nullptr), ret);
          return;
        }
        if (!found->set) throw Plain("Error", "Cannot modify readonly property " + e.ci->name + "::$" + prop);
        Var v = nargs > 1 ? decode(&args[1]) : Var();
        found->set->invoke(&recv, &v);
        nfc_php_set_nil(ret);
        return;
      }
    }
  }

  Var receiver(ClassInfo* ci, void* self, const std::string& what) {
    auto it = self ? objs.find(self) : objs.end();
    if (it == objs.end()) throw Plain("Error", ci->name + "::" + what + ": the object has no C++ object (made without its constructor?)");
    Var r = Var::object(it->second.ci, it->second.p, it->second.own);
    r.set_src(this);
    return r;
  }

  std::vector<Var> arguments(Callable* c, PV* args, int nargs) {
    if (!arity_fits(c, nargs)) throw Plain("ArgumentCountError", arity_message(c, nargs));
    std::vector<Var> av;
    av.reserve(static_cast<std::size_t>(c->arity()));
    for (int k = 0; k < nargs; ++k) av.push_back(decode(&args[k]));
    arity_pad(c, av);
    return av;
  }
};

std::unique_ptr<Lang> make_php(Impl* impl) { return std::unique_ptr<Lang>(new PhpLang(impl)); }
LangRegistrar registrar("php", nullptr, nullptr, &make_php);

}  // namespace
}  // namespace detail
}  // namespace nfcpoly
