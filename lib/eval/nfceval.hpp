// nfceval: evaluate C++ snippets at run time, with the host's objects and functions bound by name.
//
//   nfceval::Engine eng;
//   int counter = 0;
//   eng.bind("counter", counter);                         // the snippet sees `int& counter`
//   eng.bind_fn("twice", +[](int x) { return 2 * x; });   // ... and `int twice(int)`
//   int r = eng.eval<int>("counter += 2; return twice(counter);");
//
// A snippet is compiled with the nfcxx driver into a shared object (cached by a hash of the generated
// source), dlopen'd and called; or, on the opt-in jit route (set_route, NFCEVAL_JIT=pathb), to IL that is compiled in
// this process. It is arbitrary native code running in the host process: there is no
// sandbox. See docs/notes/eval.md. Needs libc, libstdc++ and (glibc < 2.34) libdl only.
#pragma once
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace nfceval {

// Base class of every error the engine reports.
struct Error : std::runtime_error {
  using std::runtime_error::runtime_error;
};
// The snippet did not compile. what() is the compiler's stderr; line numbers refer to the snippet
// (the file name is "snippet": "snippet:2:5: error: ..." is line 2 of the text given to eval).
struct CompileError : Error {
  using Error::Error;
};
// The snippet threw. what() is the exception's what() (or "unknown exception").
struct RuntimeError : Error {
  using Error::Error;
};

namespace detail {

// Spells a type the way the compiler prints it in __PRETTY_FUNCTION__ ("T = ...").
template <class T>
std::string type_name_of() {
  std::string s = __PRETTY_FUNCTION__;
  std::size_t p = s.find("T = ");
  if (p == std::string::npos) return std::string();
  p += 4;
  int depth = 0;  // brackets inside the type (arrays) do not end it
  std::size_t e = p;
  for (; e < s.size(); ++e) {
    if (s[e] == '[') ++depth;
    else if (s[e] == ']' && depth-- == 0) break;
    else if (s[e] == ';' && depth == 0) break;
  }
  return s.substr(p, e - p);
}

// Function signatures, from function pointers, function types and (const) call operators.
template <class F, class = void>
struct sig;
template <class R, class... A>
struct sig<R(A...), void> {
  using ret = R;
  template <template <class...> class L>
  using apply = L<R, A...>;
};
template <class R, class... A>
struct sig<R (*)(A...), void> : sig<R(A...)> {};
template <class R, class... A>
struct sig<R (&)(A...), void> : sig<R(A...)> {};
template <class C, class R, class... A>
struct sig<R (C::*)(A...) const, void> : sig<R(A...)> {};
template <class C, class R, class... A>
struct sig<R (C::*)(A...), void> : sig<R(A...)> {};
template <class F>
struct sig<F, std::void_t<decltype(&F::operator())>> : sig<decltype(&F::operator())> {};

struct Slot {
  std::string name;
  std::string decl;                  // the C++ declaration the snippet sees (a reference or a function)
  std::vector<void*> words;          // table words this binding occupies
  std::unique_ptr<void, void (*)(void*)> keep{nullptr, nullptr};  // owns a callable's state
};

}  // namespace detail

class Engine {
 public:
  Engine();
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  // ---- configuration -------------------------------------------------------------------------
  // The nfcxx driver: set_driver(), else $NFCXX, else the repository's ./nfcxx (NFCEVAL_DEFAULT_DRIVER,
  // or found from this library's source path), else "nfcxx" on PATH.
  Engine& set_driver(std::string path);
  // Directory for generated sources and shared objects: set_cache_dir(), else $NFCEVAL_CACHE, else
  // $TMPDIR (or /tmp)/nfceval-cache-<uid>. Created on demand.
  Engine& set_cache_dir(std::string dir);
  // Extra driver arguments (for example "-I/path", "-DNAME=1", "--backend=gcc"). Part of the cache key.
  Engine& add_flag(std::string flag);
  // Kill the compiler after this many seconds (0: no limit, the default is 300).
  Engine& set_compile_timeout(unsigned seconds);
  // Text put at the top of every generated source, after the default includes
  // (<new> <exception> <string> <cstdio> <cstdlib> <cstring> <cmath>).
  Engine& prelude(const std::string& code);
  // prelude("#include \"x.hpp\"") for "x.hpp", prelude("#include <x>") for "<x>".
  Engine& include(const std::string& header);

  // How a snippet's code gets into the process (docs/notes/eval.md):
  // - shared_object (the default): `nfcxx -shared`, then dlopen;
  // - jit: the driver (Path B) writes the snippet's IL, and tools/pathb-jit compiles it to machine code in this process; no
  //   assembler, linker or shared object. The IL and the machine code are cached. Needs a Path B host and
  //   build/pathb-jit/libpathb-jit.so (scripts/pathb-jit.rb), or a host built with -DNFCEVAL_JIT_STATIC and libpathb-jit.a.
  // The default is shared_object unless the environment has NFCEVAL_JIT=pathb.
  enum class Route { shared_object, jit };
  Engine& set_route(Route r);
  Route route() const;
  // The jit route: the library to dlopen (else $NFCEVAL_JIT_LIB, -DNFCEVAL_JIT_DEFAULT_LIB, <repo>/build/pathb-jit/
  // libpathb-jit.so, "libpathb-jit.so"; the first one loaded serves the whole process).
  Engine& set_jit_lib(std::string path);
  // The jit route, adaptive (off by default; docs/notes/eval.md, "Adaptive"): the snippets loaded from now on count the entries of their
  // functions and the rounds of their loops, and a function that reaches PERIOD is compiled again, with the functions of up to SIZE
  // instructions that it calls inlined and a test for the one callee of a call through a pointer. It pays for snippets that run long
  // or often and call through pointers (a function pointer, a virtual function, std::function); the others only pay for the counts.
  // PERIOD 0 turns it off. The environment's NFCEVAL_JIT_ADAPT=1 (or =PERIOD or =PERIOD,SIZE) is the default. A library without
  // pathb_jit_tier compiles the snippets as without it.
  Engine& set_jit_adapt(unsigned period = 1000, unsigned size = 64);

  // ---- bindings ------------------------------------------------------------------------------
  // The snippet sees `T& name` (`const T& name` for a const object) referring to obj itself. T is
  // spelled from the compiler's type name; pass `type` to spell it yourself (needed for lambdas and
  // unnamed types). The object must outlive every eval that uses the binding. Binding a name again
  // replaces the earlier binding (a different type recompiles, the same type reuses the cache).
  template <class T>
  Engine& bind(const std::string& name, T& obj) {
    return bind_ref(name, detail::type_name_of<T>(), static_cast<void*>(const_cast<std::remove_cv_t<T>*>(&obj)));
  }
  template <class T>
  Engine& bind(const std::string& name, T& obj, const std::string& type) {
    return bind_ref(name, type, static_cast<void*>(const_cast<std::remove_cv_t<T>*>(&obj)));
  }

  // The snippet sees `R name(A...)`. f is a function, function pointer, lambda or other callable with
  // one non-template call operator (captures are fine; the engine keeps a copy). Argument and return
  // types are spelled from the compiler's type names.
  template <class F>
  Engine& bind_fn(const std::string& name, F f) {
    using S = detail::sig<std::decay_t<F>>;
    return bind_fn_impl(name, std::move(f), static_cast<typename S::template apply<Tag>*>(nullptr));
  }

  // The snippet sees the free function `R name(C& self, A... args)` (`const C&` for a const member
  // function) that calls the member function. Use it for members the host binary does not export
  // (see "native member calls" in docs/notes/eval.md); with an exported member `obj.m(args)` works as is.
  template <class C, class R, class... A>
  Engine& bind_method(const std::string& name, R (C::*m)(A...)) {
    return bind_fn(name, [m](C& self, A... a) -> R { return (self.*m)(static_cast<A&&>(a)...); });
  }
  template <class C, class R, class... A>
  Engine& bind_method(const std::string& name, R (C::*m)(A...) const) {
    return bind_fn(name, [m](const C& self, A... a) -> R { return (self.*m)(static_cast<A&&>(a)...); });
  }

  Engine& unbind(const std::string& name);

  // ---- evaluation ----------------------------------------------------------------------------
  // Statements; `return` gives the value. A snippet with no `return` whose last statement is a bare
  // expression ("a + b", "x = 3; x * 2") returns that expression. R must be a non-reference type
  // that is move or copy constructible; the value is converted from the snippet's return value.
  template <class R>
  R eval(const std::string& code) {
    if constexpr (std::is_void_v<R>) {
      run(code, std::string(), nullptr);
    } else {
      static_assert(!std::is_reference_v<R>, "eval<R>: R must not be a reference");
      return take<R>(code, detail::type_name_of<R>());
    }
  }
  // Same, with R spelled by the caller.
  template <class R>
  R eval(const std::string& code, const std::string& r_type) {
    static_assert(!std::is_void_v<R> && !std::is_reference_v<R>, "eval<R>(code, type)");
    return take<R>(code, r_type);
  }
  void eval_void(const std::string& code) { run(code, std::string(), nullptr); }

  // ---- releasing snippets (opt-in) -----------------------------------------------------------
  // A loaded snippet's code stays loaded: until ~Engine on the shared-object route (dlclose), until the process exits on the
  // jit route, because what the snippet made may still point into it (an object with a vtable or a function pointer from the
  // snippet, a pointer to its static data). forget unloads one snippet now, when the caller promises that nothing points into its
  // code or data any more and no call is in it: its static destructors run (newest first) and its code is freed (dlclose; on
  // the jit route pathb_jit_fini and pathb_jit_free). A later eval of the same text loads it again, from the caches. The snippet is
  // named as eval names it: its text and its result type (void by default). False when it is not loaded, is running (a
  // re-entrant eval), or is kept: on the jit route, code that imports atexit, on_exit or a thread_local destructor (a
  // handler that cannot be run early) stays until the process exits.
  template <class R = void>
  bool forget(const std::string& code) {
    if constexpr (std::is_void_v<R>) return forget_source(generate(code, std::string()));
    else return forget_source(generate(code, detail::type_name_of<R>()));
  }
  bool forget(const std::string& code, const std::string& r_type) { return forget_source(generate(code, r_type)); }
  // Keeps at most N snippets loaded (0, the default: no limit): after each eval the least recently used ones beyond N are
  // forgotten, so the caller makes forget's promise for every snippet of this engine once its eval has returned.
  Engine& set_max_loaded(unsigned n);
  // Snippets loaded now, and forgotten (unloaded) so far.
  unsigned loaded() const;
  unsigned forgotten() const;

  // ---- introspection (for tests and debugging) -----------------------------------------------
  // The translation unit eval would compile for this code and result type ("" for void).
  std::string generate(const std::string& code, const std::string& r_type) const;
  // Number of compiler runs this engine has started / shared objects it has loaded.
  // (On the jit route a compile is a driver run that wrote IL, and a load is IL compiled in this process.)
  unsigned compiles() const;
  unsigned loads() const;
  // The jit route: functions of this engine's snippets taken from the code cache, and compiled, so far.
  unsigned long jit_cached() const;
  unsigned long jit_compiled() const;
  // The adaptive mode: functions of this engine's snippets compiled again so far.
  unsigned long jit_tiered() const;
  const std::string& cache_dir() const;

 private:
  template <class... T>
  struct Tag {};
  template <class F, class R, class... A>
  Engine& bind_fn_impl(const std::string& name, F f, Tag<R, A...>*) {
    struct Thunk {
      static R call(void* st, A... a) { return (*static_cast<F*>(st))(static_cast<A&&>(a)...); }
    };
    std::unique_ptr<void, void (*)(void*)> state(new F(std::move(f)), +[](void* p) { delete static_cast<F*>(p); });
    void* raw = state.get();
    std::vector<std::string> args;
    (args.push_back(detail::type_name_of<A>()), ...);
    return bind_function(name, detail::type_name_of<R>(), args, reinterpret_cast<void*>(&Thunk::call),
                         raw, std::move(state));
  }

  // Runs the snippet with the result constructed in heap storage (operator new: no alignas, which cproc rejects).
  template <class R>
  R take(const std::string& code, const std::string& r_type) {
    static_assert(alignof(R) <= alignof(std::max_align_t), "eval<R>: over-aligned result type");
    struct Guard {
      void* mem;
      R* obj = nullptr;
      ~Guard() {
        if (obj) obj->~R();
        ::operator delete(mem);
      }
    } g{::operator new(sizeof(R))};
    run(code, r_type, g.mem);
    g.obj = static_cast<R*>(g.mem);
    return static_cast<R&&>(*g.obj);
  }

  Engine& bind_ref(const std::string& name, const std::string& type, void* addr);
  Engine& bind_function(const std::string& name, const std::string& ret, const std::vector<std::string>& args,
                        void* thunk, void* state, std::unique_ptr<void, void (*)(void*)> keep);
  void run(const std::string& code, const std::string& r_type, void* result);
  bool forget_source(const std::string& src);

  struct Impl;
  std::unique_ptr<Impl> p_;
};

}  // namespace nfceval
