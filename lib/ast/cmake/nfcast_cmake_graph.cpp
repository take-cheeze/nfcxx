// nfcast-cmake: the dependency graph that runs a plain CMake script out of order (docs/notes/nfcast-cmake.md, "The
// dependency graph").
//
// The IR is the parsed command list with, per argument, the variables it references (parse: lower_args). Before a task
// runs a command while earlier commands are still pending, gate() expands its arguments, noting which ones read a variable a
// pending command will write (those stay unknown), and asks the effects model what the command reads and writes (Res:
// variables by name, files by path, the output, the properties...). The pending commands of a task are its window, in
// program order; a new command depends on every entry it conflicts with (it reads what the entry writes, writes what it
// reads or writes). Then:
//   - no conflict: the command runs now, ahead of the pending ones (they do not touch what it touches);
//   - execute_process always goes into the window: its processes start as soon as the entries it depends on to start
//     (what they read and write while running) have committed, and run while the task goes on; it commits (its result
//     variables, its uncaptured output, COMMAND_ERROR_IS_FATAL) after every entry it conflicts with;
//   - an atomic command that conflicts waits in the window and runs when its entries have committed;
//   - a block (if, foreach, while) or a function or macro call whose inputs are pending goes into the window whole, as a
//     region: a task of its own runs it later. Its effects are a summary of the IR of its commands (and of the functions it
//     calls), so the task can go on past it;
//   - anything else waits (the task is Blocked), and a command whose effects are unknown waits for the whole window.
// The values a deferred command reads that are already final are copied into an overlay layer when it is deferred, so the
// task may change them right away (no write-after-read edge). Commits that print or may fail are ordered by Out and Ctl:
// what the task prints, and whether it fails where it fails, is what CMake running the commands in order would give.
#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "nfcast_cmake_impl.hpp"

namespace nfcast {
namespace cmake {

namespace {

// ---- resources -------------------------------------------------------------------------------------------------------
bool name_overlap(const std::string& a, const std::string& b) {
  if (a.empty() || b.empty()) return true;
  bool pa = a.back() == '*', pb = b.back() == '*';
  if (pa && pb) {
    std::size_t n = std::min(a.size(), b.size()) - 1;
    return a.compare(0, n, b, 0, n) == 0;
  }
  if (pa) return b.compare(0, a.size() - 1, a, 0, a.size() - 1) == 0;
  if (pb) return a.compare(0, b.size() - 1, b, 0, b.size() - 1) == 0;
  return a == b;
}

bool under(const std::string& a, const std::string& dir) {
  return a.size() > dir.size() && a.compare(0, dir.size(), dir) == 0 && (a[dir.size()] == '/' || dir == "/");
}

bool overlap(const Res& a, const Res& b) {
  if (a.kind != b.kind) return false;
  if (a.kind == Res::Var || a.kind == Res::Fn) return name_overlap(a.name, b.name);
  if (a.kind == Res::File) return a.name.empty() || b.name.empty() || a.name == b.name || under(a.name, b.name) || under(b.name, a.name);
  return true;
}

// Must a command that reads R and writes W come after entry E?
bool conflicts(const std::vector<Res>& R, const std::vector<Res>& W, const Entry& e) {
  for (const Res& w : W) {
    for (const Res& x : e.fx.writes)
      if (overlap(w, x)) return true;
    for (const Res& x : e.fx.reads)
      if (overlap(w, x) && !(x.kind == Res::Var && e.frozen.count(x.name))) return true;
  }
  for (const Res& r : R)
    for (const Res& x : e.fx.writes)
      if (overlap(r, x)) return true;
  return false;
}

// What the window will write: a name read now may change.
struct Pending {
  std::vector<const Res*> w;
  explicit Pending(const Task& t) {
    for (auto& e : t.window)
      for (const Res& r : e->fx.writes) w.push_back(&r);
  }
  bool has(Res::Kind k, const std::string& name) const {
    Res q{k, name};
    for (const Res* r : w)
      if (overlap(q, *r)) return true;
    return false;
  }
};

// ---- arguments as the effects model sees them ------------------------------------------------------------------------
struct AV {
  bool known;
  bool quoted;  // unknown and not quoted: a splice, any number of unknown arguments
  std::string v;
};

struct AL {
  const std::vector<AV>& a;
  std::size_t splice;
  explicit AL(const std::vector<AV>& v) : a(v), splice(v.size()) {
    for (std::size_t i = 0; i < v.size(); ++i)
      if (!v[i].known && !v[i].quoted) {
        splice = i;
        break;
      }
  }
  const std::string* at(std::size_t i) const { return i < splice && i < a.size() && a[i].known ? &a[i].v : nullptr; }
  bool exact() const { return splice == a.size(); }
  bool has(const char* kw) const {
    for (const AV& x : a)
      if (x.known && x.v == kw) return true;
    return false;
  }
  bool maybe(const char* kw) const { return has(kw) || !exact(); }
  int find(const char* kw) const {
    for (std::size_t i = 0; i < splice && i < a.size(); ++i)
      if (a[i].known && a[i].v == kw) return static_cast<int>(i);
    return -1;
  }
  const std::string* last() const { return exact() && !a.empty() && a.back().known ? &a.back().v : nullptr; }
};

struct FX {
  Effects e;
  void r(Res::Kind k, std::string n = std::string()) { e.reads.push_back(Res{k, std::move(n)}); }
  void w(Res::Kind k, std::string n = std::string()) { e.writes.push_back(Res{k, std::move(n)}); }
  void rv(const std::string* n) { r(Res::Var, n ? *n : std::string()); }
  void wv(const std::string* n) {
    if (n && n->compare(0, 4, "ENV{") == 0) w(Res::Env);
    else w(Res::Var, n ? *n : std::string());
  }
  void rw(const std::string* n) {
    rv(n);
    wv(n);
  }
  void props() {
    r(Res::Props);
    w(Res::Props);
  }
  void print() {
    r(Res::Ctl);
    w(Res::Out);
  }
  Effects done() {
    if (e.may_fail) {
      r(Res::Ctl);
      w(Res::Ctl);
      w(Res::Out);
    }
    return std::move(e);
  }
};

void merge(Effects& into, const Effects& e) {
  into.reads.insert(into.reads.end(), e.reads.begin(), e.reads.end());
  into.writes.insert(into.writes.end(), e.writes.begin(), e.writes.end());
  into.run_reads.insert(into.run_reads.end(), e.run_reads.begin(), e.run_reads.end());
  into.run_writes.insert(into.run_writes.end(), e.run_writes.begin(), e.run_writes.end());
  into.may_fail = into.may_fail || e.may_fail;
}

std::string base_source(Impl& I, Task& t) {
  std::optional<std::string> v = I.var(t, "CMAKE_CURRENT_SOURCE_DIR");
  return v ? *v : I.dir_of(t)->source;
}

std::string path_of(Impl& I, const std::string& base, const std::string* p) { return p ? I.abs_path(base, *p) : std::string(); }

// if(), elseif(), while(): an unquoted argument may name a variable; some operators read files, targets or commands.
void cond_fx(FX& f, const AL& a) {
  for (const AV& x : a.a) {
    if (!x.known) {
      if (!x.quoted) {  // could be anything, operators included
        f.r(Res::Var);
        f.r(Res::File);
        f.r(Res::Props);
        f.r(Res::Fn);
        f.r(Res::Env);
        f.w(Res::Var, "CMAKE_MATCH_*");
      }
      continue;
    }
    if (x.quoted) continue;
    const std::string& v = x.v;
    if (v == "EXISTS" || v == "IS_DIRECTORY" || v == "IS_SYMLINK" || v == "IS_NEWER_THAN" || v == "IS_READABLE" ||
        v == "IS_WRITABLE" || v == "IS_EXECUTABLE" || v == "PATH_EQUAL")
      f.r(Res::File);
    else if (v == "TARGET" || v == "TEST" || v == "POLICY") f.r(Res::Props);
    else if (v == "COMMAND") f.r(Res::Fn);
    else if (v == "MATCHES") f.w(Res::Var, "CMAKE_MATCH_*");
    if (v.compare(0, 4, "ENV{") == 0) f.r(Res::Env);
    else if (v.compare(0, 6, "CACHE{") == 0 && v.back() == '}') f.r(Res::Var, v.substr(6, v.size() - 7));
    else f.r(Res::Var, v);
  }
}

void foreach_fx(FX& f, const AL& a) {
  if (!a.exact()) {
    f.r(Res::Var);
    f.w(Res::Var);
    return;
  }
  int in = a.find("IN");
  std::size_t nvars = in >= 0 ? static_cast<std::size_t>(in) : 1;
  for (std::size_t i = 0; i < nvars && i < a.a.size(); ++i) {
    const std::string* n = a.at(i);
    f.wv(n);
    if (n) f.w(Res::Var, *n + "_*");  // ZIP_LISTS with one variable: <var>_0, <var>_1...
  }
  bool lists = false;
  for (std::size_t i = nvars; i < a.a.size(); ++i) {
    const std::string* x = a.at(i);
    if (!x) continue;
    if (*x == "LISTS" || *x == "ZIP_LISTS") lists = true;
    else if (*x == "ITEMS") lists = false;
    else if (lists) f.rv(x);
  }
}

}  // namespace

Effects process_effects(Impl& I, const std::vector<ProcArg>& args, const std::string& base);

namespace {

// The effects of a built-in command. Control: it moves the frames (the task runs it itself). Barrier: not modelled.
Effects model(Impl& I, Task& t, const std::string& n, const AL& a) {
  FX f;
  Effects& e = f.e;
  auto fails = [&] { e.may_fail = true; };
  auto barrier = [&] {
    Effects b;
    b.kind = Effects::Barrier;
    return b;
  };
  if (n == "set") {
    f.wv(a.at(0));
    if (!a.at(0)) fails();
    if (a.maybe("CACHE")) {
      f.props();
      fails();
    }
  } else if (n == "unset") {
    f.wv(a.at(0));
    if (!a.at(0)) fails();
    if (a.maybe("CACHE")) f.props();
  } else if (n == "option") {
    f.rw(a.at(0));
    f.props();
    if (!a.at(0)) fails();
  } else if (n == "mark_as_advanced") {
    f.props();
    fails();
  } else if (n == "message") {
    const std::string* m = a.at(0);
    if (a.exact() && a.a.empty()) fails();
    f.print();
    if (!m) {
      f.rw(nullptr);
      f.w(Res::Ctl);
      fails();
    } else if (*m == "FATAL_ERROR") {
      fails();
    } else if (*m == "SEND_ERROR") {
      f.w(Res::Ctl);
    } else if (*m == "CHECK_START" || *m == "CHECK_PASS" || *m == "CHECK_FAIL") {
      static const std::string checks = "__nfcast_cmake_checks";
      f.rw(&checks);
    } else if (*m == "CONFIGURE_LOG") {
      e.reads.clear();
      e.writes.clear();
    }
  } else if (n == "math") {
    f.wv(a.at(0) && *a.at(0) == "EXPR" ? a.at(1) : nullptr);
    fails();
  } else if (n == "string") {
    const std::string* s = a.at(0);
    if (!s) return barrier();
    const std::string& sub = *s;
    int out = -1;
    bool safe = false;  // cannot fail once the output is known
    if (sub == "APPEND" || sub == "PREPEND") {
      f.rw(a.at(1));
      if (a.at(1)) return f.done();
      fails();
      return f.done();
    }
    if (sub == "CONCAT") out = 1, safe = true;
    else if (sub == "JOIN" || sub == "LENGTH" || sub == "TOLOWER" || sub == "TOUPPER" || sub == "STRIP" || sub == "HEX" ||
             sub == "MAKE_C_IDENTIFIER" || sub == "GENEX_STRIP")
      out = 2, safe = true;
    else if (sub == "FIND" || sub == "REPLACE") out = 3, safe = true;
    else if (sub == "REPEAT") out = 3;
    else if (sub == "SUBSTRING" || sub == "COMPARE") out = 4;
    else if (sub == "CONFIGURE") {
      out = 2;
      f.r(Res::Var);
    } else if (sub == "ASCII") {
      f.wv(a.last());
      fails();
      return f.done();
    } else if (sub == "REGEX") {
      const std::string* m = a.at(1);
      f.w(Res::Var, "CMAKE_MATCH_*");
      if (m && (*m == "MATCH" || *m == "MATCHALL")) out = 3;
      else if (m && *m == "REPLACE") out = 4;
      else f.wv(nullptr);
      if (out >= 0) f.wv(a.at(static_cast<std::size_t>(out)));
      fails();
      return f.done();
    } else {
      return barrier();
    }
    f.wv(a.at(static_cast<std::size_t>(out)));
    if (!safe || !a.at(static_cast<std::size_t>(out))) fails();
  } else if (n == "list") {
    const std::string* s = a.at(0);
    if (!s) return barrier();
    const std::string& sub = *s;
    const std::string* var = a.at(1);
    if (sub == "LENGTH" || sub == "GET" || sub == "JOIN" || sub == "FIND" || sub == "SUBLIST") {
      f.rv(var);
      f.wv(a.last());
      if (sub == "GET" || sub == "SUBLIST" || !a.last() || !var) fails();
    } else if (sub == "APPEND" || sub == "PREPEND" || sub == "REMOVE_ITEM" || sub == "REMOVE_DUPLICATES" ||
               sub == "REVERSE" || sub == "SORT" || sub == "INSERT" || sub == "REMOVE_AT" || sub == "FILTER") {
      f.rw(var);
      if (sub == "INSERT" || sub == "REMOVE_AT" || sub == "FILTER" || sub == "SORT" || !var) fails();
    } else if (sub == "POP_BACK" || sub == "POP_FRONT") {
      f.rw(var);
      if (!a.exact()) f.wv(nullptr);
      for (std::size_t i = 2; i < a.a.size(); ++i) f.wv(a.at(i));
      if (!var) fails();
    } else if (sub == "TRANSFORM") {
      f.rw(var);
      int o = a.find("OUTPUT_VARIABLE");
      if (o >= 0) f.wv(a.at(static_cast<std::size_t>(o) + 1));
      else if (!a.exact()) f.wv(nullptr);
      fails();
    } else {
      return barrier();
    }
  } else if (n == "cmake_parse_arguments") {
    const std::string* prefix = nullptr;
    if (a.at(0) && *a.at(0) == "PARSE_ARGV") {
      prefix = a.at(2);
      f.r(Res::Var, "ARGV*");
      f.r(Res::Var, "ARGC");
      f.r(Res::Var, "ARGN");
    } else {
      prefix = a.at(0);
    }
    f.w(Res::Var, prefix ? *prefix + "_*" : std::string());
    fails();
  } else if (n == "separate_arguments") {
    f.rw(a.at(0));
    fails();
  } else if (n == "get_filename_component") {
    f.wv(a.at(0));
    f.r(Res::Var, "CMAKE_CURRENT_SOURCE_DIR");
    const std::string* m = a.at(2);
    if (!m || *m == "REALPATH") f.r(Res::File, a.at(1) ? path_of(I, base_source(I, t), a.at(1)) : std::string());
    if (!m || *m == "PROGRAM") {
      f.r(Res::File);
      f.r(Res::Env);
    }
    fails();
  } else if (n == "site_name") {
    f.wv(a.at(0));
  } else if (n == "find_program") {
    f.rw(a.at(0));
    f.r(Res::File);
    f.r(Res::Env);
    f.props();
    fails();
  } else if (n == "file") {
    const std::string* s = a.at(0);
    if (!s) return barrier();
    const std::string& sub = *s;
    std::string src = base_source(I, t), bin = I.dir_of(t)->binary;
    f.r(Res::Var, "CMAKE_CURRENT_SOURCE_DIR");
    if (sub == "READ" || sub == "STRINGS" || sub == "SIZE") {
      f.r(Res::File, path_of(I, src, a.at(1)));
      f.wv(sub == "SIZE" ? a.at(2) : a.at(2));
    } else if (sub == "WRITE" || sub == "APPEND") {
      f.w(Res::File, path_of(I, bin, a.at(1)));
      f.r(Res::Ctl);
    } else if (sub == "TOUCH" || sub == "TOUCH_NOCREATE" || sub == "MAKE_DIRECTORY" || sub == "REMOVE" ||
               sub == "REMOVE_RECURSE") {
      const std::string& base = sub == "TOUCH" || sub == "TOUCH_NOCREATE" ? bin : src;
      if (!a.exact()) f.w(Res::File);
      for (std::size_t i = 1; i < a.a.size(); ++i) f.w(Res::File, path_of(I, base, a.at(i)));
      f.r(Res::Ctl);
    } else if (sub == "GLOB" || sub == "GLOB_RECURSE") {
      f.wv(a.at(1));
      f.r(Res::File);
    } else if (sub == "RELATIVE_PATH") {
      f.wv(a.at(1));
    } else if (sub == "TO_CMAKE_PATH" || sub == "TO_NATIVE_PATH") {
      f.wv(a.at(2));
    } else if (sub == "REAL_PATH") {
      f.r(Res::File, path_of(I, src, a.at(1)));
      f.wv(a.at(2));
    } else if (sub == "CONFIGURE") {
      int o = a.find("OUTPUT");
      f.w(Res::File, o >= 0 ? path_of(I, bin, a.at(static_cast<std::size_t>(o) + 1)) : std::string());
      f.r(Res::Var);
      f.r(Res::Ctl);
    } else {
      return barrier();
    }
    fails();
  } else if (n == "configure_file") {
    f.r(Res::File, path_of(I, base_source(I, t), a.at(0)));
    f.w(Res::File, path_of(I, I.dir_of(t)->binary, a.at(1)));
    f.r(Res::Var);
    f.r(Res::Ctl);
    fails();
  } else if (n == "set_property") {
    f.props();
    if (a.maybe("CACHE")) f.wv(nullptr);
    fails();
  } else if (n == "get_property") {
    f.wv(a.at(0));
    f.props();
    if (a.maybe("VARIABLE")) f.r(Res::Var);
    fails();
  } else if (n == "get_cmake_property") {
    f.wv(a.at(0));
    f.props();
    f.r(Res::Var);
    f.r(Res::Fn);
    fails();
  } else if (n == "get_target_property" || n == "get_directory_property" || n == "get_source_file_property") {
    f.wv(a.at(0));
    f.props();
    if (n == "get_directory_property" && a.maybe("DEFINITION")) f.r(Res::Var);
    fails();
  } else if (n == "get_test_property") {
    f.wv(a.last());
    f.props();
    fails();
  } else if (n == "define_property" || n == "set_target_properties" || n == "set_directory_properties" ||
             n == "set_source_files_properties" || n == "set_tests_properties") {
    f.props();
    fails();
  } else if (n == "add_executable" || n == "add_library" || n == "add_custom_target" || n == "add_test") {
    f.props();
    f.r(Res::Var);  // CMAKE_<PROP>, BUILD_SHARED_LIBS, INITIALIZE_FROM_VARIABLE
    fails();
  } else if (n == "add_custom_command" || n == "add_dependencies" || n == "enable_testing" || n == "enable_language" ||
             n == "install" || n == "target_include_directories" || n == "target_compile_definitions" ||
             n == "target_compile_options" || n == "target_compile_features" || n == "target_link_options" ||
             n == "target_link_directories" || n == "target_link_libraries" || n == "target_sources" ||
             n == "include_directories" || n == "add_compile_definitions" || n == "add_compile_options" ||
             n == "add_link_options" || n == "add_definitions" || n == "link_directories" || n == "link_libraries") {
    f.props();
    f.r(Res::Var, "CMAKE_*");
    fails();
  } else if (n == "execute_process") {
    std::vector<ProcArg> pa;
    for (const AV& x : a.a) {
      ProcArg p;
      if (x.known) p.v = x.v;
      else p.splice = !x.quoted;
      pa.push_back(std::move(p));
    }
    return process_effects(I, pa, I.dir_of(t)->binary);
  } else if (n == "include") {
    e.kind = Effects::Control;
    const std::string* p = a.at(0);
    f.r(Res::Var, "CMAKE_MODULE_PATH");
    f.r(Res::Var, "CMAKE_CURRENT_SOURCE_DIR");
    f.w(Res::Var, "CMAKE_CURRENT_LIST_FILE");
    f.w(Res::Var, "CMAKE_CURRENT_LIST_DIR");
    if (p && p->find('/') == std::string::npos && p->find('.') == std::string::npos) {
      std::optional<std::string> mp = I.var(t, "CMAKE_MODULE_PATH");
      for (const std::string& m : State::split_list(mp ? *mp : std::string()))
        f.r(Res::File, I.abs_path(base_source(I, t), m));
    } else {
      f.r(Res::File, path_of(I, base_source(I, t), p));
    }
    int rv = a.find("RESULT_VARIABLE");
    if (rv >= 0) f.wv(a.at(static_cast<std::size_t>(rv) + 1));
    else if (!a.exact()) f.wv(nullptr);
    return std::move(e);
  } else if (n == "add_subdirectory") {
    e.kind = Effects::Control;
    f.r(Res::File, path_of(I, I.dir_of(t)->source, a.at(0)));
    f.props();
    return std::move(e);
  } else {
    return barrier();  // cmake_language, project, cmake_minimum_required, cmake_policy, find_package, ...
  }
  return f.done();
}

// ---- summaries of the IR: what a block or a call does, whichever way it goes ---------------------------------------
struct Summ {
  Impl& I;
  Task& t;
  const Pending& pend;
  const Scope& scope;                     // where the region runs
  const std::vector<Res>* nolive = nullptr;  // pass 2: what the region may write anywhere; others read their current value
  Effects fx;
  int depth = 0;

  bool live(const std::string& name) const {
    if (!nolive) return false;
    Res q{Res::Var, name};
    for (const Res& w : *nolive)
      if (overlap(q, w)) return false;
    return !pend.has(Res::Var, name);
  }

  // An argument of the IR: known when every variable it references is bound (a parameter) or live.
  void arg(const Arg& a, int line, const Scope* bind, std::vector<AV>& out, std::vector<Res>& reads) {
    if (a.kind == Arg::Bracket) {
      out.push_back(AV{true, true, a.text});
      return;
    }
    bool ok = !a.dyn && !a.env;
    Scope tmp;  // the bound values, then the live ones
    if (bind) tmp.vars = bind->vars;
    if (a.dyn) reads.push_back(Res{Res::Var, std::string()});
    if (a.env) reads.push_back(Res{Res::Env, std::string()});
    for (const std::string& r : a.refs) {
      if (r == "CMAKE_CURRENT_LIST_LINE" || tmp.vars.count(r)) continue;
      reads.push_back(Res{Res::Var, r});
      if (live(r)) {
        std::optional<std::string> v = I.get(scope, r);
        tmp.vars[r] = Slot{Slot::Value, v ? *v : std::string(), nullptr};
      } else {
        ok = false;
      }
    }
    if (!ok) {
      out.push_back(AV{false, a.kind != Arg::Unquoted, std::string()});
      return;
    }
    std::string v;
    try {
      v = I.expand_text(nullptr, tmp, a.text, a.kind == Arg::Quoted, line);
    } catch (const CmdError&) {
      out.push_back(AV{false, a.kind != Arg::Unquoted, std::string()});
      return;
    }
    if (a.kind == Arg::Quoted) out.push_back(AV{true, true, v});
    else
      for (std::string& x : State::split_list(v)) out.push_back(AV{true, false, std::move(x)});
  }

  // MODE: 0 a block (break, continue and return would leave it), 1 a function body, 2 a macro body (return leaves it)
  bool range(const Code& code, int from, int to, const Scope* bind, int mode) {
    int loops = 0;
    for (int k = from; k <= to; ++k) {
      const Cmd& c = code.cmds[static_cast<std::size_t>(k)];
      std::vector<AV> av;
      FX f;
      for (const Arg& x : c.args) arg(x, c.line, bind, av, f.e.reads);
      AL a(av);
      const std::string& n = c.name;
      if (n == "if" || n == "elseif" || n == "while") {
        cond_fx(f, a);
        if (n == "while") ++loops;
      } else if (n == "else" || n == "endif" || n == "endblock") {
      } else if (n == "block") {
        int p = a.find("PROPAGATE");
        if (p >= 0)
          for (std::size_t i = static_cast<std::size_t>(p) + 1; i < av.size(); ++i) f.rw(a.at(i));
        if (!a.exact()) f.rw(nullptr);
      } else if (n == "foreach") {
        foreach_fx(f, a);
        ++loops;
      } else if (n == "endforeach" || n == "endwhile") {
        --loops;
      } else if (n == "function" || n == "macro") {
        f.w(Res::Fn, a.at(0) ? lower(*a.at(0)) : std::string());
        k = c.match;
      } else if (n == "break" || n == "continue") {
        if (loops <= 0) return false;
      } else if (n == "return") {
        if (mode != 1) return false;
        for (std::size_t i = 1; i < av.size(); ++i) f.rw(a.at(i));
        if (!a.exact()) f.rw(nullptr);
      } else if (n == "endfunction" || n == "endmacro") {
      } else {
        auto fi = I.functions.find(n);
        if (fi != I.functions.end()) {
          f.r(Res::Fn, n);
          if (!call(fi->second, a)) return false;
        } else if (I.host_cmds.count(n) || !I.builtins.count(n)) {
          return false;
        } else {
          Effects m = model(I, t, n, a);
          if (m.kind == Effects::Control || m.kind == Effects::Barrier) return false;
          merge(f.e, m);
          if (m.kind == Effects::Process) {
            f.e.reads.insert(f.e.reads.end(), m.run_reads.begin(), m.run_reads.end());
            f.e.writes.insert(f.e.writes.end(), m.run_writes.begin(), m.run_writes.end());
          }
        }
      }
      merge(fx, f.done());
    }
    return true;
  }

  bool call(const Function& fn, const AL& a) {
    if (depth >= 6) return false;
    // the parameters and ARGV... are written into the callee's layer: no live value of those names inside
    for (const std::string& p : fn.params) fx.writes.push_back(Res{Res::Var, p});
    for (const char* v : {"ARGC", "ARGV", "ARGN", "ARGV*", "CMAKE_CURRENT_FUNCTION*"}) fx.writes.push_back(Res{Res::Var, v});
    Scope bind;
    for (std::size_t i = 0; i < fn.params.size(); ++i)
      if (const std::string* v = a.at(i)) bind.vars[fn.params[i]] = Slot{Slot::Value, *v, nullptr};
    if (a.exact()) {
      bool all = true;
      std::vector<std::string> vals;
      for (const AV& x : a.a) {
        if (!x.known) all = false;
        vals.push_back(x.v);
      }
      if (all) {
        auto put = [&](const std::string& k, const std::string& v) { bind.vars[k] = Slot{Slot::Value, v, nullptr}; };
        put("ARGC", std::to_string(vals.size()));
        put("ARGV", State::join_list(vals));
        std::vector<std::string> rest(vals.begin() + static_cast<std::ptrdiff_t>(std::min(vals.size(), fn.params.size())), vals.end());
        put("ARGN", State::join_list(rest));
        for (std::size_t i = 0; i < vals.size(); ++i) put("ARGV" + std::to_string(i), vals[i]);
      }
    }
    // a binding the body may change is not one
    Summ p1{I, t, pend, scope, nullptr, Effects(), depth + 1};
    if (!p1.range(*fn.code, fn.begin, fn.end - 1, nullptr, fn.macro ? 2 : 1)) return false;
    for (const Res& w : p1.fx.writes) {
      if (w.kind != Res::Var) continue;
      for (auto it = bind.vars.begin(); it != bind.vars.end();) {
        if (name_overlap(w.name, it->first)) it = bind.vars.erase(it);
        else ++it;
      }
    }
    ++depth;
    bool ok = range(*fn.code, fn.begin, fn.end - 1, &bind, fn.macro ? 2 : 1);
    --depth;
    return ok;
  }
};

// The summary of a region: a block [from, to] of CODE, or a call of FN with ARGS. False when it cannot be deferred.
bool summarize(Impl& I, Task& t, const Pending& pend, const Code* code, int from, int to, const Function* fn, const AL* args,
               Effects& out) {
  const Scope& scope = *I.scope_of(t);
  // pass 1: every name the region may write, wherever; pass 2: the effects, the other names read with their values now
  Summ p1{I, t, pend, scope, nullptr, Effects(), 0};
  bool ok = fn ? p1.call(*fn, *args) : p1.range(*code, from, to, nullptr, 0);
  if (!ok) return false;
  std::vector<Res> written = p1.fx.writes;
  Summ p2{I, t, pend, scope, &written, Effects(), 0};
  ok = fn ? p2.call(*fn, *args) : p2.range(*code, from, to, nullptr, 0);
  if (!ok) return false;
  out = std::move(p2.fx);
  out.kind = Effects::Control;
  out.may_fail = true;
  out.reads.push_back(Res{Res::Ctl, std::string()});
  out.writes.push_back(Res{Res::Ctl, std::string()});
  out.writes.push_back(Res{Res::Out, std::string()});
  return true;
}

// The arguments of command C now: each one is known unless it reads a pending variable.
struct Scan {
  std::vector<AV> av;
  std::vector<Res> reads;  // of the unknown arguments
  std::vector<std::string> cache_reads;
  std::vector<std::optional<std::vector<ExpandedArg>>> pre;
};

Scan scan(Impl& I, Task& t, const Cmd& c, const Pending& pend) {
  Scan s;
  for (const Arg& a : c.args) {
    std::vector<Impl::Look> rec;
    std::vector<ExpandedArg> out;
    I.expand_arg(t, a, c.line, out, &rec);
    bool unknown = false, wild = false;
    for (const Impl::Look& l : rec) {
      bool p = l.kind == 1 ? pend.has(Res::Env, std::string()) : pend.has(Res::Var, l.name);
      if (p) {
        unknown = true;
        if (l.depth > 0) wild = true;
      }
    }
    if (!unknown) {
      for (ExpandedArg& x : out) s.av.push_back(AV{true, x.quoted, x.v});
      s.pre.emplace_back(std::move(out));
      continue;
    }
    s.pre.emplace_back(std::nullopt);
    s.av.push_back(AV{false, a.kind != Arg::Unquoted, std::string()});
    for (const Impl::Look& l : rec) {
      if (l.kind == 1) s.reads.push_back(Res{Res::Env, std::string()});
      else s.reads.push_back(Res{Res::Var, l.name});
      if (l.kind == 2) s.cache_reads.push_back(l.name);
    }
    if (wild) s.reads.push_back(Res{Res::Var, std::string()});
  }
  return s;
}

// What popping frame F writes: the list-file variables it restores, the loop variables, a block's PROPAGATE.
void pop_fx(const Frame& f, FX& out) {
  for (auto& r : f.restore) out.w(Res::Var, r.first);
  for (auto& l : f.loops)
    for (auto& s : l.saved) out.w(Res::Var, s.first);
  if (f.kind == Frame::Block && f.block_vars)
    for (const std::string& n : f.block_propagate) out.rw(&n);
}

}  // namespace

// ---- the window ----------------------------------------------------------------------------------------------------
namespace {

bool in_window(const Task& t, std::uint64_t seq) {
  auto it = std::lower_bound(t.window.begin(), t.window.end(), seq,
                             [](const std::unique_ptr<Entry>& e, std::uint64_t s) { return e->seq < s; });
  return it != t.window.end() && (*it)->seq == seq;
}

bool preds_done(const Task& t, const std::vector<std::uint64_t>& preds) {
  for (std::uint64_t s : preds)
    if (in_window(t, s)) return false;
  return true;
}

const Entry* find_entry(const Task& t, std::uint64_t seq) {
  for (auto& e : t.window)
    if (e->seq == seq) return e.get();
  return nullptr;
}

// Runs code of an entry in the task, in the entry's place: its layer, directory, location and call stack.
struct InPlace {
  Task& t;
  CodeP saved_code;
  int saved_idx;
  const std::string* saved_stack;
  InPlace(Task& task, Entry& e) : t(task), saved_code(task.cur_code), saved_idx(task.cur_idx), saved_stack(task.stack_override) {
    Frame f;
    f.kind = Frame::Region;
    f.code = e.code;
    f.scope = e.scope;
    f.dir = e.dir;
    f.fn_name = e.fn_name;
    t.frames.push_back(std::move(f));
    t.cur_code = e.code;
    t.cur_idx = e.idx;
    t.stack_override = &e.stack;
  }
  ~InPlace() {
    t.frames.pop_back();
    t.cur_code = saved_code;
    t.cur_idx = saved_idx;
    t.stack_override = saved_stack;
  }
};

std::vector<std::string> entry_args(Impl& I, Task& t, Entry& e) {
  const Cmd& c = e.code->cmds[static_cast<std::size_t>(e.idx)];
  std::vector<std::string> args;
  for (std::size_t k = 0; k < c.args.size(); ++k) {
    if (k < e.pre.size() && e.pre[k]) {
      for (auto& x : *e.pre[k]) args.push_back(x.v);
      continue;
    }
    std::vector<ExpandedArg> out;
    I.expand_arg(t, c.args[k], c.line, out);
    for (auto& x : out) args.push_back(std::move(x.v));
  }
  return args;
}

}  // namespace

void Impl::graph_event(int kind, const Task& t, const Entry* e, const std::string& at, const std::vector<std::uint64_t>& after) {
  if (!st->on_graph) return;
  GraphEvent g;
  g.kind = static_cast<GraphEvent::Kind>(kind);
  g.task = t.parent ? t.parent : t.id;
  g.at = e ? e->at : at;
  if (e) {
    const Cmd& c = e->code->cmds[static_cast<std::size_t>(e->idx)];
    g.what = e->kind == Entry::Region ? (e->region_end >= 0 ? "block" : "call") : e->kind == Entry::Process ? "process" : e->kind == Entry::Error ? "error" : "command";
    (void)c;
  }
  for (std::uint64_t s : after)
    if (const Entry* o = find_entry(t, s)) g.after.push_back(o->at);
  st->on_graph(g);
}

Impl::Gate Impl::gate(Task& t, const Cmd& c, int pc) {
  const std::string& n = c.name;
  // jumps that read nothing
  if (n == "else" || n == "elseif" || n == "endif" || n == "endfunction" || n == "endmacro" || n == "endblock" ||
      n == "endwhile" || n == "block" || n == "continue")
    return Gate::Run;
  Pending pend(t);
  Scan s = scan(*this, t, c, pend);
  AL a(s.av);
  FX f;
  bool region = false;
  int region_end = -1;
  const Function* fn = nullptr;
  Frame& fr = t.frames.back();
  if (n == "if") {
    cond_fx(f, a);
    for (int k = c.match; k >= 0;) {  // the elseif conditions it may evaluate
      const Cmd& b = t.cur_code->cmds[static_cast<std::size_t>(k)];
      if (b.name != "elseif") break;
      Scan sb = scan(*this, t, b, pend);
      cond_fx(f, AL(sb.av));
      s.reads.insert(s.reads.end(), sb.reads.begin(), sb.reads.end());
      k = b.match;
    }
    f.e.kind = Effects::Control;
    region = true;
    region_end = c.end;
  } else if (n == "while") {
    cond_fx(f, a);
    f.e.kind = Effects::Control;
    region = !(!fr.loops.empty() && fr.loops.back().start == pc && fr.loops.back().is_while);
    region_end = c.match;
  } else if (n == "foreach") {
    foreach_fx(f, a);
    f.e.kind = Effects::Control;
    region = true;
    region_end = c.match;
  } else if (n == "endforeach" || n == "break") {
    for (auto& l : fr.loops) {
      for (auto& v : l.names) f.w(Res::Var, v);
      for (auto& v : l.saved) f.w(Res::Var, v.first);
    }
    f.e.kind = Effects::Control;
  } else if (n == "function" || n == "macro") {
    f.w(Res::Fn, a.at(0) ? lower(*a.at(0)) : std::string());
    f.e.kind = Effects::Control;
  } else if (n == "return") {
    for (std::size_t i = 1; i < s.av.size(); ++i) f.rw(a.at(i));
    if (!a.exact()) f.rw(nullptr);
    for (std::size_t k = t.frames.size(); k-- > 0;) {
      pop_fx(t.frames[k], f);
      Frame::Kind fk = t.frames[k].kind;
      if (fk != Frame::Block && fk != Frame::Macro) break;
    }
    f.e.kind = Effects::Control;
  } else {
    auto fi = functions.find(n);
    if (fi != functions.end()) {
      fn = &fi->second;
      f.r(Res::Fn, n);
      f.e.kind = Effects::Control;
      region = true;
    } else if (host_cmds.count(n)) {
      f.e.kind = Effects::Barrier;
    } else if (builtins.count(n)) {
      Effects m = model(*this, t, n, a);
      Effects::Kind k = m.kind;
      merge(f.e, m);
      f.e.kind = k;
      f.e.approx = m.approx;
    } else {
      return Gate::Run;  // an unknown command: it fails in program order
    }
  }
  f.e.reads.insert(f.e.reads.end(), s.reads.begin(), s.reads.end());
  Effects fx = f.e.kind == Effects::Atomic ? f.done() : std::move(f.e);
  if (fx.kind == Effects::Process) {  // the processes need the values of the unknown arguments to start
    fx.run_reads.insert(fx.run_reads.end(), s.reads.begin(), s.reads.end());
  }
  if (fx.kind == Effects::Barrier) {
    if (t.window.empty()) return Gate::Run;
    std::vector<std::uint64_t> all;
    for (auto& e : t.window) all.push_back(e->seq);
    if (t.wait_key != &c) graph_event(GraphEvent::Wait, t, nullptr, where(t), all);
    t.wait_key = &c;
    return Gate::Wait;
  }
  std::vector<std::uint64_t> preds;
  for (auto& e : t.window)
    if (conflicts(fx.reads, fx.writes, *e)) preds.push_back(e->seq);
  if (fx.kind != Effects::Process && preds.empty()) {
    t.wait_key = nullptr;
    return Gate::Run;
  }
  Entry::Kind kind = Entry::Atomic;
  if (fx.kind == Effects::Process) {
    kind = Entry::Process;
  } else if (fx.kind == Effects::Control) {
    Effects re;
    bool ok = false;
    if (region) {
      if (fn) ok = summarize(*this, t, pend, nullptr, 0, 0, fn, &a, re);
      else ok = summarize(*this, t, pend, t.cur_code.get(), pc, region_end, nullptr, nullptr, re);
    }
    if (!ok) {
      if (t.wait_key != &c) graph_event(GraphEvent::Wait, t, nullptr, where(t), preds);
      t.wait_key = &c;
      return Gate::Wait;
    }
    re.reads.insert(re.reads.end(), fx.reads.begin(), fx.reads.end());
    re.writes.insert(re.writes.end(), fx.writes.begin(), fx.writes.end());
    fx = std::move(re);
    kind = Entry::Region;
    preds.clear();
    for (auto& e : t.window)
      if (conflicts(fx.reads, fx.writes, *e)) preds.push_back(e->seq);
  }
  t.wait_key = nullptr;
  auto e = std::make_unique<Entry>();
  e->seq = t.next_seq++;
  e->task = t.id;
  e->kind = kind;
  e->code = t.cur_code;
  e->idx = pc;
  e->region_end = kind == Entry::Region && !fn ? region_end : -1;
  e->dir = fr.dir;
  e->fn_name = fr.fn_name;
  e->at = where(t);
  e->stack = stack_lines(t);
  e->pre = std::move(s.pre);
  e->preds = preds;
  if (kind == Entry::Process) {
    for (auto& o : t.window)
      if (conflicts(fx.run_reads, fx.run_writes, *o)) e->start_preds.push_back(o->seq);
  } else {
    e->start_preds = preds;
  }
  // what it reads that is final now is frozen in an overlay: the task may change it from here on
  ScopeP real = fr.scope;
  ScopeP ov;
  for (const Res& r : fx.reads) {
    if (r.kind != Res::Var || r.name.empty() || r.name.back() == '*' || e->frozen.count(r.name)) continue;
    if (pend.has(Res::Var, r.name) || std::find(s.cache_reads.begin(), s.cache_reads.end(), r.name) != s.cache_reads.end())
      continue;
    if (!ov) {
      ov = std::make_shared<Scope>();
      ov->parent = real;
      ov->overlay = true;
      ov->owner = t.id;
    }
    std::optional<std::string> v = get(*real, r.name);
    ov->vars[r.name] = v ? Slot{Slot::Value, *v, nullptr} : Slot{Slot::Gone, std::string(), nullptr};
    e->frozen.insert(r.name);
  }
  e->scope = ov ? ov : real;
  e->fx = std::move(fx);
  fr.pc = kind == Entry::Region && !fn ? region_end + 1 : pc + 1;
  Entry* raw = e.get();
  t.window.push_back(std::move(e));
  graph_event(GraphEvent::Defer, t, raw, std::string(), raw->preds);
  advance(t);
  return Gate::Done;
}

Impl::Gate Impl::gate_pop(Task& t) {
  FX f;
  pop_fx(t.frames.back(), f);
  if (f.e.reads.empty() && f.e.writes.empty()) return Gate::Run;
  for (auto& e : t.window)
    if (conflicts(f.e.reads, f.e.writes, *e)) return Gate::Wait;
  return Gate::Run;
}

namespace {

void refine(Impl& I, Task& t, Entry& e, const std::vector<std::string>& args) {
  std::vector<ProcArg> pa;
  for (const std::string& a : args) {
    ProcArg p;
    p.v = a;
    pa.push_back(std::move(p));
  }
  Effects fx = process_effects(I, pa, e.dir->binary);
  // the unknown arguments' variables stay read (CMake read them at the command)
  for (const Res& r : e.fx.reads)
    if (r.kind == Res::Var) fx.reads.push_back(r);
  e.fx = std::move(fx);
  for (auto& o : t.window) {
    if (o->seq <= e.seq) continue;
    auto drop = [&](std::vector<std::uint64_t>& v, bool run) {
      auto it = std::find(v.begin(), v.end(), e.seq);
      if (it == v.end()) return;
      bool c = run ? conflicts(o->fx.run_reads, o->fx.run_writes, e) : conflicts(o->fx.reads, o->fx.writes, e);
      if (!c) v.erase(it);
    };
    drop(o->preds, false);
    drop(o->start_preds, o->kind == Entry::Process);
  }
}

}  // namespace

void Impl::advance(Task& t) {
  if (t.advancing) {
    t.advance_again = true;
    return;
  }
  t.advancing = true;
  bool progress = false;
  for (;;) {
    t.advance_again = false;
    bool moved = false;
    for (std::size_t i = 0; i < t.window.size();) {
      Entry& e = *t.window[i];
      if (e.st == Entry::Waiting && preds_done(t, e.start_preds)) {
        moved = true;
        if (e.kind == Entry::Atomic) {
          InPlace in(t, e);
          try {
            const Cmd& c = e.code->cmds[static_cast<std::size_t>(e.idx)];
            std::vector<std::string> args = entry_args(*this, t, e);
            builtins[c.name](*this, t, c, args);
          } catch (const CmdError& x) {
            e.failed = true;
            e.error = x.msg;
          }
          e.st = Entry::Ran;
        } else if (e.kind == Entry::Process) {
          std::string err;
          std::vector<std::string> args;
          {
            InPlace in(t, e);
            try {
              args = entry_args(*this, t, e);
            } catch (const CmdError& x) {
              err = x.msg;
            }
          }
          if (err.empty() && e.fx.approx) refine(*this, t, e, args);
          graph_event(GraphEvent::Start, t, &e, std::string(), {});
          if (err.empty() && start_process(e, args, err)) {
            e.st = Entry::Running;
          } else {
            e.failed = true;
            e.error = err.compare(0, 1, " ") == 0 ? "execute_process" + err : err;
            e.st = Entry::Ran;
          }
        } else if (e.kind == Entry::Region) {
          graph_event(GraphEvent::Start, t, &e, std::string(), {});
          Task* c = new_task("region");
          c->parent = t.id;
          c->parent_seq = e.seq;
          c->outer_stack = e.stack;
          c->base_depth = t.base_depth + static_cast<int>(t.frames.size());
          Frame base;
          base.kind = Frame::Region;
          base.code = e.code;
          base.scope = e.scope;
          base.dir = e.dir;
          base.fn_name = e.fn_name;
          if (e.region_end >= 0) {
            base.pc = e.idx;
            base.end = e.region_end + 1;
          }
          c->frames.push_back(std::move(base));
          e.child = c->id;
          e.st = Entry::Running;
          if (e.region_end < 0) {
            const Cmd& cmd = e.code->cmds[static_cast<std::size_t>(e.idx)];
            c->cur_code = e.code;
            c->cur_idx = e.idx;
            c->stack_override = &e.stack;
            try {
              std::vector<std::string> args = entry_args(*this, *c, e);
              c->stack_override = nullptr;
              invoke(*c, cmd.orig, std::move(args), cmd.line);
            } catch (const CmdError& x) {
              c->stack_override = nullptr;
              fail(*c, x.msg);
            }
          }
          if (c->st == Task::Ready) ready.push_back(c->id);
        }
      }
      if (e.st == Entry::Ran && preds_done(t, e.preds)) {
        std::unique_ptr<Entry> own = std::move(t.window[i]);
        t.window.erase(t.window.begin() + static_cast<std::ptrdiff_t>(i));
        Entry& d = *own;
        if (d.kind == Entry::Process && !d.failed) {
          InPlace in(t, d);
          try {
            commit_process(t, d);
          } catch (const CmdError& x) {
            d.failed = true;
            d.error = x.msg;
          }
        }
        graph_event(GraphEvent::Commit, t, &d, std::string(), {});
        if (d.failed) {
          if (!d.emitted) emit_at(MessageLevel::FatalError, d.at, d.stack, d.error);
          t.error = d.emitted ? d.error : d.at + ": " + d.error;
          while (!t.window.empty() && t.window.back()->seq > d.seq) {  // what came after it never runs in CMake
            discard(t, *t.window.back());
            t.window.pop_back();
          }
          t.frames.clear();
          t.front_done = true;
          t.failing = true;
          if (t.st == Task::Ready) t.st = Task::Blocked;
        }
        moved = true;
        i = 0;
        continue;
      }
      ++i;
    }
    progress = progress || moved;
    if (!moved && !t.advance_again) break;
  }
  t.advancing = false;
  if (t.st == Task::Done || t.st == Task::Failed) return;
  if (t.front_done && t.window.empty()) {
    finish(t, t.failing || t.send_error, t.error);
    return;
  }
  if (progress && t.st == Task::Blocked && !t.front_done) {
    t.st = Task::Ready;
    if (std::find(ready.begin(), ready.end(), t.id) == ready.end()) ready.push_back(t.id);
  }
}

void Impl::child_ended(Task& c) {
  TaskId pid = c.parent;
  c.parent = 0;
  reap.push_back(c.id);
  auto pi = tasks.find(pid);
  if (pi == tasks.end()) return;
  Task& p = *pi->second;
  for (auto& e : p.window) {
    if (e->seq != c.parent_seq) continue;
    e->st = Entry::Ran;
    e->failed = c.failing;
    e->emitted = true;
    e->error = c.error;
    if (c.send_error && !p.send_error) {
      p.send_error = true;
      p.error = c.error;
    }
    p.outbox.insert(p.outbox.end(), c.outbox.begin(), c.outbox.end());
    break;
  }
  advance(p);
}

void Impl::discard(Task& t, Entry& e) {
  graph_event(GraphEvent::Discard, t, &e, std::string(), {});
  if (e.proc) stop_process(e);
  if (e.child) {
    auto ci = tasks.find(e.child);
    if (ci != tasks.end()) abort_task(*ci->second);
    e.child = 0;
  }
}

void Impl::abort_task(Task& c) {
  c.parent = 0;
  c.frames.clear();
  while (!c.window.empty()) {
    discard(c, *c.window.back());
    c.window.pop_back();
  }
  c.st = Task::Failed;
  reap.push_back(c.id);
}

}  // namespace cmake
}  // namespace nfcast
