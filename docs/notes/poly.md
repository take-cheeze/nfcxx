# nfcpoly: scripts in other languages, embedded in a C++ program

`lib/poly` lets a program compiled with nfcxx evaluate source text of **Ruby** (nfcast-rb), **Lua**, **Python** (CPython),
**JavaScript** (QuickJS-NG), **Go** (yaegi), **ast** (Lua syntax, run by the self-specializing AST interpreter of `lib/ast`,
`ast.md`), **PHP** (tools/phpfe's lowering run by nfcast's IR interpreter, "PHP" below) and **CMake** (nfcast-cmake, "CMake"
below) while it runs, with host objects and functions visible to the scripts and the scripts' values visible to C++: a small
version of GraalVM's polyglot `Context.eval(language, source)` with shared bindings, several languages in one `Context`. Unlike
`nfceval` (`eval.md`) no compiler runs per snippet.

What it is not: GraalVM's partial evaluation, or one heap shared by the languages. Values cross by copy (plain data), or
as handles (a script wrapper around a C++ object, a `Value` rooting a script object), and the C++ side declares what a
script may touch. Each language has its own interpreter.

```cpp
#include "nfcpoly.hpp"
nfcpoly::Context ctx;
ctx.def_class<Vec3>("Vec3").ctor<double, double, double>().field("x", &Vec3::x).method("len2", &Vec3::len2);
Vec3 pos{1, 2, 3};
ctx.bind("pos", pos);                    // `pos` in a script is this very object, in every language
ctx.bind_fn("scale", &scale);            // `scale(2.0)` calls the C++ function
int    r = ctx.eval<int>("ruby", "pos.x = 4; pos.x * scale(2.0)");       // pos.x is 4 in C++ afterwards
double d = ctx.eval<double>("lua", "pos.x + scale(1.0)");
auto   v = ctx.eval<std::vector<int>>("python", "sorted([3, 1, 2])");
auto   s = ctx.eval<std::string>("js", "new Vec3(1, 2, 3).len2().toFixed(1) + '!'");     // "14.0!"
double g = ctx.eval<double>("go", "pos.X() + scale(1.0)");                // Go is typed: pos.X(), pos.SetX(4), NewVec3(1, 2, 3)
Value  f = ctx.eval_value("lua", "function(a) return a * 2 end");
int    n = f.execute(21).as<int>();                                       // 42
```

Build and test: link `nfcpoly.cpp` and the backend of each language you want (a backend registers itself when it is
linked in), plus that language's library:

| Language | backend | library | built by |
| --- | --- | --- | --- |
| Ruby (`"ruby"`, `"mruby"`) | `nfcpoly_rb.cpp` (with `-I tests/mrbbc/runtime/mruby_compat -I tests/mrbbc/runtime -I lib/ast/rb`) | `build/poly-rb/libnfcrb.so`: the mrbbc runtime and nfcast-rb (`lib/ast/rb`), a shared library built by the host's cc and c++ with `-Wl,-Bsymbolic` (so a program that holds its own nfcast-rb, as PHP's does, linked `-rdynamic`, cannot take the place of the library's), one for both back ends (`-Lbuild/poly-rb -lnfcrb -Wl,-rpath,...`) | `scripts/setup-poly-rb.sh` (and `ruby` with Prism 1.9.0 at run time) |
| Lua (`"lua"`) | `nfcpoly_lua.cpp` | `build/poly-lua/<backend>/lib/liblua.a` | `scripts/setup-poly-lua.sh` |
| Python (`"python"`, `"python3"`, `"py"`) | `nfcpoly_python.cpp` | the system libpython (`python3-config --ldflags --embed`) | `apt-get install python3-dev` |
| JavaScript (`"js"`, `"javascript"`, `"quickjs"`) | `nfcpoly_js.cpp` | `build/poly-js/<backend>/lib/libquickjs.a` | `scripts/setup-poly-js.sh` |
| ast (`"ast"`, `"nfcast"`) | `nfcpoly_ast.cpp` | the six `lib/ast/nfcast_*.cpp` files (`-I lib/ast`) | nothing to build |
| Go (`"go"`, `"golang"`) | `nfcpoly_go.cpp` | `build/poly-go/libnfcgo.so`: yaegi and the bridge of `lib/poly/go`, a cgo shared library | `scripts/setup-poly-go.sh` (Go >= 1.24 and the Go module proxy) |
| PHP (`"php"`) | `nfcpoly_php.cpp`, `nfcpoly_php_shim.c` | `lib/ast/rb/nfcast_rb.cpp` (`-I lib/ast/rb`, built `-std=c++17`) and `build/phpfe/phprt.o` (`-I tools/phpfe/runtime`), linked `-rdynamic` with the runtime's libraries; at run time `build/phpfe/php_lower` and the php CLI with php-ast | `scripts/setup-poly-php.sh` (`apt-get install php-cli php-ast`) |
| CMake (`"cmake"`) | `nfcpoly_cmake.cpp` (`-I lib/ast/cmake`) | the five `lib/ast/cmake/nfcast_cmake_*.cpp` files | nothing to build |
| astro (`"astro"`, `"luastro"`) | `nfcpoly_astro.cpp` | `build/poly-astro/<backend>/lib/libluastro.a`: `nfcpoly_astro_shim.c` and the evaluator ASTroGen generates for ASTro's `sample/luastro`, with `-ldl -lm -lpthread` | `scripts/setup-poly-astro.sh` (`ruby` and GitHub) |

A C program (or Rust, or anything with a C FFI) uses the same contexts through `nfcpoly.h` ("The C API" below). Without
`nfcpoly_lua.cpp`, `"lua"` runs on the ast backend ("Lua on nfcast").

`tests/poly/run.sh` builds all nine for Path B (`pathb`) and `gcc` and runs `tests/poly/host.cpp` (CI: `ci.yml`); Python is skipped
with a `SKIP` line when `python3-config` or `Python.h` is missing, Go when Go (>= 1.24, from `$GO`, `PATH` or
`/usr/local/go/bin`), a C compiler for cgo or the Go module proxy is missing, astro when `ruby` or GitHub is missing, and PHP when the php CLI or its php-ast extension is missing.
`POLY_LANGS="lua js ast go astro"` selects languages. astro is the one language that is not in the shared checks (it has no
registered classes, see "astro: ASTro's luastro" below); its own part of `host.cpp` is `astro_tests()`. PHP is not either
(its code is statements over `$variables`, which the shared snippets do not write): `php_tests()`. Nor is CMake (every value
is a string, and its code is commands): its checks are the program `tests/poly/cmake.cpp`.

Each backend has a header for raw access to its interpreter next to nfcpoly (`nfcpoly_rb.hpp`, `nfcpoly_lua.hpp`,
`nfcpoly_python.hpp`, `nfcpoly_js.hpp`, `nfcpoly_go.hpp`): the interpreter's state, and a way to get the script value behind a `Value`. For
JavaScript: `js_context(ctx)` (a `JSContext*`), `js_value(v)` (a new `JSValue` reference to free with `JS_FreeValue`) and
`js_wrap(ctx, jsvalue)` (a `Value` for a raw `JSValue`); `tests/poly/host.cpp` uses them to run `JS_RunGC`, to read a promise's
state, to define a native function with `JS_NewCFunction` and to build a `Value` from a `JSValue`. For Go there is `go_collect(ctx)`: it runs `nfc.GC()`, a full collection of Go's collector followed by the sweep of the weak pointers of the wrappers of host objects, so that the host objects the script dropped are released when it returns (`nfcpoly_go.hpp`).

## Architecture

- `nfcpoly.hpp` (the whole public API, no interpreter header) and `nfcpoly.cpp` are language neutral. C++ values convert to
  and from a neutral `Var` (nil, bool, integer, float, string, array, a registered C++ object, or a handle to a script
  value). `nfcpoly_lang.hpp` is the interface a backend implements: `eval`, `call`, deep conversion of arrays, and the
  declarations (global function, value, live variable, class with methods, properties and constructor).
- A backend converts between `Var` and its interpreter's values, defines what was declared, and registers itself with a
  static `LangRegistrar`. A language's interpreter starts on its first `eval`; everything declared before is replayed into
  it, and later declarations reach the running ones.
- A `Callable` also describes the C++ types of its parameters and result (`Callable::signature`: a `Sig` of `TypeDesc`s, computed
  from the template parameters where the callable is made). Only the Go backend reads it: a statically typed language has to write
  the types of the script-side function down (see "Go: the typed binding model").
- Decoding is shallow (plain data and registered objects convert, everything else becomes a rooted handle); arrays are
  converted when a C++ type asks for one (`std::vector<T>`, `Value::as`), so a script array passed to a `Value` parameter
  keeps its identity.
- Registered C++ objects carry a shared ownership record (`Owned`): the C++ object is deleted when the last script wrapper
  and the last `Var`/`Value` are gone. A handle to a script value is orphaned, not left dangling, when its `Context` goes
  away, so a `Value` outlives its `Context` safely (plain values and co-owned objects keep working; asking the interpreter
  throws `Error`).

## Building the interpreters

All five that need building are checked on both back ends (Go: one library for both); the `ast` engine is C++ and is compiled with the host.

**Ruby: nfcast-rb.** Ruby is not an embedded interpreter of its own. It is nfcast-rb (`nfcast-rb.md`): mrbc_rb
(`bc2cpp/tools/mrbc_rb`, Prism 1.9.0) compiles a snippet to mruby 4.0 bytecode, `mrbbc_lower --module` lowers it to Path B IR
(`tools/mrbbc`), and nfcast-rb's `World` loads the IR as the next module of one runtime (the mrbbc runtime,
`tests/mrbbc/runtime/mrbrt.c`) and interprets it. `scripts/setup-poly-rb.sh` builds `build/poly-rb/libnfcrb.so` (the runtime with
its conservative collector, `MRBBC_GC_CONSERVATIVE`; Onigmo built position independent; `nfcast_rb.cpp`, `nfcast_rb_world.cpp`
and the C interface `nfcast_rb_capi.h`) and `build/poly-rb/mrbbc_lower` with the host's cc and c++. The library carries the paths
of mrbc_rb and the lowering; `$NFCAST_RB_MRBC` and `$NFCAST_RB_LOWER` override them. Like Go's library, its C++ stays inside
it: the host, built by nfcxx on either back end, calls only C, so one library serves both back ends.

`nfcpoly_rb.cpp` is written against the mruby C API, as the backend for upstream mruby was: the layer of
`tests/mrbbc/runtime/mruby_compat` implements that API over the runtime and is compiled into the host (`mruby.h`, the
`mrb_state`, native methods, C data). The runtime raises with `longjmp`, and a `longjmp` across a frame that EDG registered on its
try stack corrupts it (it aborted in `__throw`'s `cleanup` before this was handled). So the backend compiles the layer with
`NFCX_MRUBY_CXX_EXCEPTION`, in which a raise is a C++ exception wherever C++ code runs and a `longjmp` only inside the runtime:
- `mrb_raise` and `mrb_exc_raise` in C++ code throw an `nfcx_cxx_raise` that carries the exception object (registered with the
  collector while it is in flight);
- `mrb_funcall` and `mrb_yield` run the call under `mrbbc_protect` and throw what it caught; `mrb_protect_error` is a `try`;
- a native method (every bound function and method) runs its C function inside a `try` in a function of its own that always
  returns; the hook that called it raises the caught exception into the script after the C++ frames are gone.

A `nfcx_runtime_zone` says which side runs: in the runtime's own protected calls a raise stays a `longjmp`. The trampoline lets an
`nfcx_cxx_raise` pass, as the backend for mruby let mruby's own throw pass, so the destructors of a bound function's locals run
when a script it called back into raises (`with_guard_raw`).

The cost: each snippet a `Context` has not run before is compiled by two programs, about 0.35 s; the `World` keeps the module of a
snippet it has run, so the same source again (3000 `1 + 1` in the test) only runs again. The gems are the runtime's (a closed world's
core and its gems, `mrbbc-pathb.md`), not mruby's: no `Kernel#eval` of a String, which raises `NotImplementedError`.

**Lua: ldo.c as C++.** `scripts/setup-poly-lua.sh` builds Lua 5.4.9 (the pin of `tests/realworld/run_lua.sh`) into
`liblua.a`. Lua raises an error with `longjmp`, or, when the file is compiled as C++, with `throw`; `ldo.c` is the only file
that does either, so it is built by nfcxx as C++ (in a generated wrapper that includes it inside `extern "C"`) and every
other file by nfcc as C. Checked with `nm`: only `ldo.o` references `__throw`. The source is built as it is (the qbe back end needed a patch
that dropped two `volatile` members). The libraries a script gets are base (without `dofile` and `loadfile`), coroutine, table, string, math and utf8: no
`io`, `os`, `package` or `debug`.

**astro: ASTro's luastro behind a C shim.** [ASTro](https://github.com/ko1/astro) is a framework that generates an AST
interpreter from a `node.def` (`astro.md`); its `sample/luastro` is a Lua 5.4 subset (74 node types, tables with metatables,
closures, `pcall`, a small standard library). It has a command line and no embedding API: `main.c` `#include`s the tokenizer,
parser, runtime and standard library (they share `static` state) and drives them from `argv`. `scripts/setup-poly-astro.sh`
fetches ko1/astro at the pin of `tests/realworld/run_astro.sh`, applies that script's two patches to a copy (Ruby 3.4's `it`
becomes `_1`; the `;;` ASTroGen writes between allocator declarations becomes a newline, which cproc needs), runs ASTroGen
(Ruby) on `node.def`, and compiles with nfcc, per back end, two files into `libluastro.a`: the generated `node.c` and
`lib/poly/nfcpoly_astro_shim.c`, which is `main.c` without the command line (the same declarations and `#include`s) plus the
entry points of `nfcpoly_astro_shim.h`: eval, call, a method call, the value constructors and accessors, the globals and a table
of roots. Nothing of luastro is edited; the Code Store (SD specialization, `dlopen`) is off (`OPTION.no_compiled_code`), so a
snippet runs in the interpreter and nothing is written to the current directory. Two things the shim does beyond forwarding: a
syntax error is caught with luastro's own hook (`lua_tok_error_jmp_set`), and `pcall` / `xpcall` are replaced by wrappers of the
originals that restore `LUASTRO_CUR_UPVALS`, the varargs and the branch state after a caught error (luastro's own crash on
`local n = 0; local function f() pcall(g); n = n + 1 end`: the caller then reads its upvalue from the failed callee's closure).
`io` and `os` are removed from the globals (no files, no `os.exit`, no clock).

What luastro's value model gives, and so what the backend supports: nil, booleans, **63-bit** integers (a `long long` that does not
fit is a `ConversionError`), doubles, strings (with NUL), tables (a table with the keys 1..n is an `Arr`), Lua and C functions,
coroutines. No userdata and no light userdata, no finalizers, no metatable hook on the global table. So:

- **There are no registered classes.** `def_class` is accepted and does nothing; its name is not defined in the script; a
  C++ object that would cross (a bound class object, a result of a class type) is a `ConversionError`, which a script sees as a
  `TypeError`, and which refuses to start astro when it is declared with `bind` / `set` before the first eval. Faking classes
  with tables would give no way to free the C++ object (no finalizers) and no identity.
- **Bound functions** work, through one shared C function `__nfc_call(id, args...)` (luastro's C functions carry no data) and a
  Lua closure per function that passes its numbered parameters. luastro does not expand `...` in a call, a table constructor
  or an assignment (`f(...)` passes the first one; `select('#', ...)` is 1), so a bound function takes exactly `arity()` parameters
  plus one that must stay nil: more arguments are an `ArgumentError`, fewer are nil, and the conversion of the nil is the
  error (a `TypeError`; optional parameters get nil). `Value::execute(args...)` and `call(name, args...)` pass any number.
- **Bound variables** (`bind(name, int&)` ...) are copied across the boundaries, as in Go: into the globals when a script starts
  or a host function returns, back through the setter when it ends or a host function is called. A write to a `const` one is a
  `NameError` where the script hands control back, not at the write.
- **One interpreter per process.** luastro's interned names and object list are process globals, so a second `Context` using astro
  while the first lives is an `Error`; after the first is destroyed the next starts from fresh globals (the string pool stays).
- Nodes are never freed (each eval adds its AST to luastro's node list), strings are interned and kept, there is no depth limit
  (a runaway recursion overflows the C stack: luastro runs on a 4 GB thread for that, the shim does not), and `collectgarbage()` is
  the only collection: handles are roots, so it is safe, but nothing runs a collection by itself.

**JavaScript: QuickJS-NG in plain C.** `scripts/setup-poly-js.sh` builds QuickJS-NG v0.17.0 (the commit of tag `v0.17.0` is
the pin) into `libquickjs.a` from `quickjs.c`, `dtoa.c`, `libregexp.c` and `libunicode.c`, all as C by `nfcc`. QuickJS reports
errors as return values (`JS_EXCEPTION`), so no C++ build is needed (checked with `nm`: neither archive references `setjmp`,
`longjmp`, `__throw` or `_Unwind_*`). Not built: `quickjs-libc.c`, `qjs.c`, `qjsc.c`, so a script has no `std`, no `os`, no
files, no module loader, no `console` and no timers; it has every standard intrinsic of `JS_NewContext` (`JSON`, `RegExp`,
`Date`, `Proxy`, `Map`/`Set`/`WeakRef`, typed arrays, `Atomics`, `Promise`, `BigInt`, `queueMicrotask`, `atob`/`btoa`,
`performance`, ...) and no `Intl`, `TextEncoder`, `URL` or `structuredClone`. The source is built as it is, on Path B (the default) and gcc. Three points of the Path B build matter:
- The interpreter loop's computed goto (`&&label`, `goto *` after each of about 250 opcodes, `DIRECT_DISPATCH`): Path B turns a
  `goto *` into a switch over the function's labels, which for 250 sites of 250 cases is 60,000 edges, and QBE ran out of memory
  on it. From 16 address-taken labels on, every `goto *` of a function stores the label id in a slot and jumps to one shared switch
  at the end of the function (`be/nfcxx_ir.c`, `ir_assigned_goto`; `pathb-computed-goto.md`). `quickjs.c` builds in about 100 s.
- A `for` loop whose body has a label (`goto fail` into the loop from its own error path, `js_create_resolving_functions`) is not
  unrolled by the `sroa` pass any more (the copies defined the label twice: "B8 terminated twice").
- QBE gives each spilled value its own stack slot and shares none, so `JS_CallInternal` has a frame of about 14 KB on Path B (gcc:
  under 1 KB) and QuickJS's default stack limit of 1 MiB allows about 70 nested calls. `tests/poly/run.sh` builds the host with
  `-DNFCPOLY_JS_STACK_SIZE=6 MiB` on Path B, which `lib/poly/nfcpoly_js.cpp` passes to `JS_SetMaxStackSize`.
The qbe back end needed `scripts/quickjs-cproc.patch` (four spots cproc cannot compile: `return f();` in `void` functions,
`__attribute((unused))`, the computed goto, and `_Atomic`); it is gone with the library builds on qbe.

QuickJS is built **without `-D_GNU_SOURCE`**, which its CMakeLists defines but its sources do not need on Linux. With the macro,
glibc's `<stdlib.h>` and `<math.h>` declare functions of the types `_Float32x` and `_Float64x` (`strtof32x`, `acosf32x`, ...);
`qbe-prep` drops the typedefs of those two names (it maps `_Float32` and `_Float64`), and cproc stops with `declaration has
no type specifier` on the first of them, in every file that includes either header. This is why every QuickJS file failed at
once on the qbe back end with the flag. Checked by hand with a three-line C file (`#define _GNU_SOURCE`, `#include <stdlib.h>`):
qbe fails, gcc and qbe without the define compile it (`docs/README.md`, "cproc / qbe backend, other").

The qbe build of the engine itself was checked by hand, not by `tests/poly/run.sh`: a small C driver of about 100 lines (`JS_Eval`, the job loop,
a `gc()` function) built with each back end ran those of QuickJS's own `tests/` that need no `quickjs-libc` module, 53 files:
`test_language.js`, `test_closure.js`, `test_loop.js`, `test_builtin.js` (about 1400 lines, as a module), and the regression files
that import only `assert.js` (run as scripts, or as modules where they need strict mode or top-level `await`). 52 pass, the same
files on both back ends; the 53rd, `destructured-export.js`, imports itself as a module and needs the module loader. The test262
suite and the tests that import `qjs:std` or `qjs:os` were not run.

**Python: the system CPython.** Python reports errors through return values, never by unwinding, so nothing needs building:
`Python.h` compiles under EDG as it is, and the backend links `python3-config --ldflags --embed` (Python 3.12 here; the
backend uses `PyErr_GetRaisedException` from 3.12 and `PyErr_Fetch` before). One interpreter per process, started on first use
and never finalized; each `Context` gets its own globals (a `dict` subclass). The uop tinygrad back end (`lib/uop/nfcuop_tinygrad.cpp`) uses
the same rule: it loads the libpython of its executable with `dlopen` and reuses the interpreter if one is started, and it refuses a second
libpython in the process (see `docs/notes/uop.md`).

**ast: the nfcast engine.** `lib/ast` is an interpreter for a Lua 5.4 subset written in C++ (`ast.md`: self-specializing AST
nodes, its own collector, Lua's error messages), so a script error is a C++ exception natively and nothing needs to be built or
patched: the backend links the six `nfcast_*.cpp` files. It exists for what a bytecode VM cannot offer: nodes that specialize
on the types they see, host-object members cached per class, and a tree that later steps can lower to compiled code.

**Go: yaegi in a cgo shared library.** Go has no C++-exception-compatible runtime to rebuild, so the interpreter stays what it is, Go
code, and the host reaches it through a plain C API. `lib/poly/go` is a Go module (the bridge, and yaegi v0.16.1, a Go interpreter
written in Go, pinned by `go.mod` and `go.sum`); `scripts/setup-poly-go.sh` builds it with `go build -buildmode=c-shared` into
`build/poly-go/libnfcgo.so` (about 30 MB; about 50 s on a cold build cache here, a few seconds when only the bridge changed) and
checks that the hand-written `lib/poly/go/nfcgo.h` declares exactly the functions the library exports (`nfcgo_set_host`,
`nfcgo_open`, `nfcgo_close`, `nfcgo_do`). One library serves both back ends: the host, compiled by nfcxx on qbe or gcc, links
`-Lbuild/poly-go -lnfcgo -Wl,-rpath,<that directory>` and only calls into it (a C++ `throw` and `catch` with RAII still work with the
Go runtime loaded, `tests/poly/host.cpp`). It needs Go >= 1.24 (weak pointers make the collector exact), a C compiler for cgo and,
for the first build, the Go module proxy; without any of them `setup-poly-go.sh` exits with status 3 and `tests/poly/run.sh` prints a
`SKIP` line (checked by hand for each case, not part of the suite). The Go runtime starts when the library is loaded: a process that
links the backend has 2 threads and 9 MB resident at the start of `main`, and 7 threads and 29 MB after the first Go context
(measured with a scratch program, not tested).

A script gets a whitelist of standard packages, imported before the first script runs: `bufio bytes container/heap container/list
context encoding/base64 encoding/hex encoding/json errors fmt io math math/bits math/rand path regexp sort strconv strings sync
sync/atomic time unicode unicode/utf8`, yaegi's own source versions of `cmp`, `maps` and `slices`, and the package `nfc` of the
bridge. Not the whole `stdlib.Symbols`: there is no `os`, `net`, `os/exec`, `syscall`, `unsafe`, `reflect`, `runtime` or `plugin`
(importing one is a `SyntaxError` that says the package is not available), and `time.LoadLocation` (it reads files) is removed. A script
gets no files and no processes unless the host binds them. `fmt.Print*` and `println` write to the process's standard output, as
`print` does in Lua and Python; `fmt.Scan*` read an empty input (yaegi points them at the interpreter's own stdin, which is empty), so
the script cannot read the host's.

## Exceptions

Every backend keeps the same three rules (`nfcpoly_lang.hpp`):

1. **C++ calling an interpreter** checks for failure and converts it: `nfcpoly::ScriptError` (`class_name()`, `message()`,
   `backtrace()`), or `SyntaxError` for a parse failure. Never a raw interpreter exception in host code.
2. **An interpreter calling C++** goes through one trampoline per bound function or method. Whatever the C++ code throws is
   caught there and raised in the script instead: a conversion failure is a `TypeError`, a wrong argument count an
   `ArgumentError` (a `TypeError` in Python and JavaScript), a `ScriptError` coming from a nested `Value::call` raises that very script error
   object again, and anything else is an `NfcPoly::HostError` carrying the C++ exception in a `std::exception_ptr`.
3. **A script error unwinds C++ frames properly** where the interpreter's errors are C++ exceptions (Ruby, Lua, ast): the destructors of
   a bound function's locals run when a script it called back into raises (`tests/poly/host.cpp`, `with_guard_raw`). The trampoline
   lets the interpreter's own throw pass (Ruby: the layer's `nfcx_cxx_raise`, caught by name and rethrown, "Ruby: nfcast-rb"; Lua
   throws a pointer to its private `lua_longjmp`, caught as `void*`; the ast engine throws `nfcast::Thrown`, caught by name and rethrown). Python and JavaScript need no such care: their
   errors are return values, and a C++ frame is unwound by the `ScriptError` that `Value::call` throws.

**Go keeps the rules under a harder constraint.** The Go runtime's frames sit between the host and the bound function (the
host calls `nfcgo_do`, Go runs the script, Go calls `host_cb`, C++ runs the `Callable`), and EDG's exceptions unwind with
`longjmp`: a C++ exception that left `host_cb` would jump over Go frames and leave the Go runtime inconsistent. So `host_cb` catches
everything (`host_dispatch` has the handlers by kind, and `host_cb` a last `catch (...)`) and returns a status; the Go side raises
a Go panic from it (a conversion failure `*nfc.Error{Class: "TypeError"}`, a host exception `*nfc.HostError`, a script error from a
nested `Value::call` the very panic value again). Where `eval` / `Value::call` returns, an unrecovered panic is a `ScriptError`, a
compile error a `SyntaxError`, and a panic that carries a host exception is rethrown as that exception (the `std::exception_ptr` stays
in the host, keyed by a number the `HostError` carries). Removing the handlers of `host_cb` makes the host test end in the
`uncaught exception` handler of `main` with the Go thread still inside its cgo call (mutation check below).

At the host boundary the identity round-trips: a `HostError` that no script code rescued is rethrown by `eval` / `Value::call`
as the original C++ exception, same type and payload (`HostFail` with a code, an `int`); script `ensure`/`finally` blocks (Go:
deferred functions) run on the way. In JavaScript the identity covers whatever was thrown: the value that went through
`Value::execute` and a bound function is thrown again as itself (`e === obj`), be it an `Error`, a string or a plain object
(`tests/poly/host.cpp`, "js only").

| | script error is | host exception inside a script is | `class_name()` of a script error |
| --- | --- | --- | --- |
| Ruby | a Ruby exception | `NfcPoly::HostError < RuntimeError` | the Ruby class (`ArgumentError`) |
| Lua | any value; the backend raises tables `{class, message}` with a `__tostring` | such a table, with a hidden `host` userdata | `LuaError` for `error("text")` |
| Python | a Python exception | `HostError(RuntimeError)`, capsule in `_host` | the Python class (`ValueError`) |
| ast | any value, as in Lua; the backend raises the same `{class, message}` tables | such a table, with a hidden `host` object | `LuaError` for `error("text")` |
| astro | any value, as in Lua; the same `{class, message}` tables (no metatable: `tostring` of one is `table: 0x...`) | such a table, with the number of the saved `std::exception_ptr` in `host` | `LuaError` for `error("text")` and for the runtime's own errors |
| JavaScript | any value; an `Error` carries `name`, `message`, `stack` | `NfcPoly::HostError extends Error`, the `std::exception_ptr` in a property that only C code can name (a private symbol) | its `name` (`TypeError`), or the constructor's name for an `Error` subclass that keeps the name `"Error"`; a thrown value that is not an error (`throw "x"`) is `Error` with `String(value)` as the message |
| Go | a panic with any value | a panic with `*nfc.HostError` (an `error`; `recover()` gives it back as such) | `panic` for a value that is not an error, the Go type of an `error` (`errors.errorString`, `fmt.wrapError`), `runtime.Error`, the `Class` of an `*nfc.Error` (`TypeError`, `ArgumentError`, `GoroutineError`, `ReadOnlyError`) |

A source that does not parse is a `nfcpoly::SyntaxError`, in JavaScript too (QuickJS is asked to compile first and run second, so
that a `SyntaxError` the script throws itself, `new Function('1 +')` or a redeclared `let`, is a `ScriptError` of class
`SyntaxError`).

What the C++ exceptions of the Ruby layer buy: with the runtime's `longjmp` crossing the trampoline's frame, the host test aborted
in the first `throw` after a bound function's error was raised into a script (`cleanup` of EDG's exception runtime, on the gcc back
end), the try stack left with the record of a frame that was gone.

## Values and language idioms

| C++ | script | notes |
| --- | --- | --- |
| `bool`; integer types; `float`, `double` | boolean; integer; float (Go: `bool`, `int` or `uint`, `float64`) | integers are range checked (`ConversionError`; a `TypeError` in a script); a float parameter accepts an integer, an integer parameter a whole float (`5.0`); no implicit truthiness |
| `std::string`, `std::string_view`, `const char*` | string | byte strings (Python: UTF-8 text, other bytes become `bytes`; JavaScript: UTF-8 text, other bytes become a `Uint8Array`, and a string with a lone surrogate stays in JavaScript, where `as<std::string>()` throws `ConversionError`); a view or `const char*` is for parameters (valid during the call); as a result it is refused at compile time |
| `std::vector<T>`, `std::optional<T>` | Array / table / list; nil / None / null | copies; a Lua table is an array when its keys are exactly 1..n (`{}` is one), a Python tuple is one too, a JavaScript `Array` is one (typed arrays and array-likes are not; more than 2^24 elements refuse the copy) |
| `std::map<std::string, T>`, `std::unordered_map<std::string, T>` | Hash / table / dict / object / `map[string]any` | copies; see "Maps and JSON" below for which script values are maps |
| `Value` | any | rooted until destroyed; `as<T>()`, `call(name, args...)`, `execute(args...)`, `inspect()`, `class_name()` |
| registered class `T` | an object of the script class | `T&`, `const T&`, `T*` (nil is nullptr) share the object; `T` by value copies it in, and as a result is a new object the script owns |

`def_class<T>(name)` returns a `ClassBuilder` with `ctor<Args...>()`, `method(name, &T::f)`, `method_fn(name, f)` (the first
parameter is the object), `field(name, &T::m)` (reader, and writer unless const). Class-typed members and `T&` results are
shared with their owner; other members are copied. `bind(name, obj)` of a class object gives every language that object (the
same wrapper on every read); `set(name, value)` gives a copy; `bind_fn(name, f)` a function, exact arity. Names of globals are
lower-case identifiers.

| | `eval` returns | state between evals | class use | bound variable `counter` |
| --- | --- | --- | --- | --- |
| Ruby | the last expression | top-level locals (per `Context`), methods, globals (the process's, see "Ruby: one runtime") | `Vec3.new(1, 2, 3)`, `v.len2`, `v.x = 4` | `counter`, and `self.counter = 5` |
| Lua | the chunk's `return` value; a single expression is returned as is (tried as `return <code>` first) | globals (not `local`s) | `Vec3.new(1, 2, 3)` or `Vec3(1, 2, 3)`, `v:len2()`, `v.x = 4` | `counter`, and `counter = 5` (the globals' metatable) |
| ast | as Lua | globals (not `local`s) | as Lua: `Vec3.new(1, 2, 3)` or `Vec3(1, 2, 3)`, `v:len2()`, `v.x = 4` | as Lua (the globals' metatable) |
| astro | as Lua (tried as `return <code>` first) | globals (not `local`s) | none: no registered classes | `counter`, and `counter = 5`, copied at the boundaries |
| Python | the last expression statement (the source is split with `ast`) | the globals | `Vec3(1, 2, 3)`, `v.len2()`, `v.x = 4` | `counter`, and `counter = 5` at the top level (a `dict` subclass; reads work in functions too; a write through `global counter` does not reach the host and shadows the live variable from then on, so assign at the top level or with `set`) |
| JavaScript | the completion value of the script (a single expression gives its value; an object literal needs parentheses, `({a: 1})`, since `{` starts a block) | globals, `var`, functions; `let`, `const` and `class` of the global lexical scope persist too (declaring one again is a `SyntaxError` the script throws) | `new Vec3(1, 2, 3)` (without `new`: `TypeError`), `v.len2()`, `v.x = 4`; `class P extends Vec3` works | `counter`, and `counter = 5` (an accessor property of the global object; a `let counter` shadows it, and a variable without a setter throws a `TypeError` when assigned) |
| Go | the value of the last top-level statement when it is an expression (the source is cut into its top-level statements; that one is evaluated as `nfc.Ret(expr)`); a statement, a declaration or a call without a result gives nil, several results give the first | package-level declarations, and `var` / `:=` at the top level | `NewVec3(1, 2, 3)`, `v.Len2()`, `v.X()`, `v.SetX(4)` (exported Go names) | `counter`, and `counter = 5`: a Go variable that is synchronized with the host at the boundaries (see "What is live") |

Several languages in one `Context`: every declaration is visible in all of them, and one host object is the same C++ object in
each (`tests/poly/host.cpp`, "cross"). A script array declared with `set` is copied into plain data and visible everywhere; a
script value that is not plain data (a function, a table with keys that are not all strings) stays in its own language, and passing one into another
language (`Value::call` argument) throws `ConversionError`.

**JavaScript specifics** (`tests/poly/host.cpp`, "js only"). JavaScript has one number type, so a rule decides what the host
sees: a number is an integer when it is whole, within the safe integer range (|n| <= 2^53 - 1) and not `-0`; a BigInt is an
integer when it fits 64 bits (a larger one stays in JavaScript, `class_name()` `bigint`). A host integer goes in as a number when
it is a safe integer and as a BigInt otherwise, so a `long long` survives the round trip (and `big + 1` is JavaScript's usual
`TypeError` for mixing BigInt and Number). `NaN`, the infinities, `-0` and fractions are floats; a whole float still converts to an
integer type (`eval<long long>("2 ** 60")`), a fraction or an infinity throws `ConversionError`. `undefined` and `null` are both
nil, and nil goes in as `null` (so does the result of a bound `void` function). A bound class is a JavaScript class: its
constructor must be called with `new` (`TypeError` otherwise), methods and fields (accessors, read-only without a setter) are on
the prototype, so `Object.keys(v)` is empty and `JSON.stringify(v)` is `{}`, `String(v)` is `<Vec3 object>`, and a JavaScript
`class P extends Vec3` is accepted wherever a `Vec3` is. `inspect()` is `JSON.stringify` for arrays, objects and strings and
`String(v)` for the rest.

## Maps and JSON

**Maps.** `Var` has a map kind: string keys, in order, and values of any kind. A map is copied when it crosses, like an array.
`Value::is_map()` says whether a value is one, and `as<std::map<std::string, T>>()` (or `std::unordered_map`) converts it. A map
from C++ or from another language arrives as the language's own dictionary:

| language | a map is | a map arrives as |
| --- | --- | --- |
| Ruby | a `Hash` whose keys are all `String`s or `Symbol`s (a symbol gives its name) | a `Hash` with `String` keys |
| Lua, ast, astro | a table without a metatable whose keys are all strings; `{}` is an empty array, not a map | a table |
| Python | a `dict` (or a subclass) whose keys are all `str` | a `dict` |
| JavaScript | an ordinary object whose prototype is `Object.prototype` or `null`; not an array, a function, a class instance, a `Map` | an object; keys are defined, so `"__proto__"` is a key |
| Go | a `map` with a `string` key type, in key order | a `map[string]any` (`ctx.set` declares a `map[string]any` literal) |
| PHP | an array that is not a list (keys other than 0..n-1 in order); an integer key gives its decimal text; `[]` is an empty list | an array with string keys |

A Lua array with a `nil` in it is neither an array nor a map (its length is not its count), so it stays in Lua.

**JSON.** `nfcpoly::Json` (`nfcpoly.hpp`) is one node of an immutable document. `Json::parse(text)` reads RFC 8259 JSON into
two buffers:

- an array of 16-byte nodes. A container records where its subtree ends, so skipping a member is one step, and its count;
- the string bytes. Each object key is stored once however many objects use it.

The document is reference counted, and a node keeps its document alive. Reading is lazy:

- `at(i)`, `find(key)` (the last member wins when a key repeats, as in `value()`), `get(key)`, `pointer("/a/0/b")` (RFC 6901) and
  `keys()` walk the nodes;
- `boolean()`, `integer()`, `number()` and `string()` read a scalar. `string()` is a view into the document;
- `encode()` writes compact text, `value()` converts a subtree to plain values (maps and arrays) in one pass, and `memory()` is
  the document's size.

Numbers without a fraction or an exponent that fit 64 bits are integers, others doubles; `encode` writes a double with the
fewest digits that read back the same, and with `.0` when it is whole, so it stays a double. Strings are validated as UTF-8,
`\u` escapes are decoded (surrogate pairs combined, a lone surrogate becomes U+FFFD), and nesting stops at 1000 levels. Errors
are `JsonError` with the line and column. `json_encode(Value)` and `json_decode(text)` are the free functions.

`Context::enable_json()` registers `Json` as a class, so a `Json` crosses into a script as an object that every language
shares: passing it on copies nothing, and `&v.as<Json&>()` is the same C++ object after a round trip through Lua, ast, Python,
Ruby and JavaScript. It also binds `json`, a module object:

| | Ruby, Python, JavaScript | Lua, ast | Go |
| --- | --- | --- | --- |
| text to plain values | `json.decode(s)` | `json.decode(s)` | `json.Decode(s)` (`any`) |
| text to a lazy document | `json.parse(s)` | `json.parse(s)` | `json.Parse(s)` (`*Json`) |
| value to text | `json.encode(v)` | `json.encode(v)` | `json.Encode(v)` |
| a document's member | `doc.get("k")`, `doc.get(0)` | `doc:get("k")` | `doc.Get("k")` (`any`: `.(*Json)` for a container) |

In PHP the module and the documents are objects: `$json->decode($s)`, `$doc = $json->parse($s)`, `$doc->get('k')`.

The `Json` methods in scripts are `get` (a key, or a 0-based index in every language, so that it matches JSON Pointer; nil when
missing), `has`, `pointer`, `size`, `keys`, `type`, `value`, `encode` and `memory`. A scalar member comes back as a plain value, an
array or object member as another `Json` of the same document. `encode` takes plain values, maps, arrays, `Json` nodes, and
anything a language turns into those; a function or a host object is a `JsonError`, and so is NaN or an infinity. A `JsonError`
that a bound function throws reaches the host as itself, like any host exception (`tests/poly/json.cpp`).

- A module (`ClassInfo::module`) is a class whose methods are called with a dot in Lua and ast too (`json.decode`, not
  `json:decode`). The `json` object is a host object in the other languages.
- In Python, `json` shadows the standard module in the context's globals until a script imports `json`.
- astro has no registered classes, so it gets `json.decode` and `json.encode` (a table of functions) but no `Json` objects:
  `json.parse` there is a `ConversionError`.
- In the ast backend, the wrapper of a document's root reports the document's `memory()` to nfcast's collector
  (`State::host_bytes`), so a script that parses many documents and drops them collects as often as that memory needs.

**JSON5 and JSON Lines.** The same parser reads two more forms into the same document:

- `Json::parse_json5(text)` reads [JSON5](https://spec.json5.org): comments, unquoted (ECMAScript identifier) and single-quoted
  keys, single-quoted strings, the extra escapes (`\x41`, `\v`, `\0`, a line continuation, any other character for itself),
  trailing commas, hexadecimal integers, a leading `+`, a leading or trailing `.`, `Infinity` and `NaN`, and the Unicode spaces.
  A leading zero (`01`) is an error, as in JSON5. `encode5()` writes JSON5 back: keys that are identifiers without quotes, and
  NaN and the infinities as themselves, where `encode()` refuses them ("cannot be encoded (JSON5 can: encode5)").
- `Json::parse_lines(text)` reads [JSON Lines](https://jsonlines.org): one JSON value on each line (`\n` or `\r\n`), blank lines
  skipped, into one array document; a value cannot span lines, and an error names its line.
- The free functions are `json5_decode` / `json5_encode` and `json_lines_decode` (an array of plain values) /
  `json_lines_encode` (an array, one compact line each, every line ending with `\n`).

In scripts the `json` module has `decode5`, `parse5` and `encode5`, and `decode_lines`, `parse_lines` and `encode_lines` (Go:
`json.Decode5`, `json.DecodeLines`, ...; PHP: `$json->decode_lines($s)`). Plain `decode` and `parse` stay strict RFC 8259.

Tests: `tests/poly/json.cpp`, built and run by `tests/poly/run.sh` with `host.cpp` and `ops.cpp`. It checks the document from C++
(numbers, escapes, errors with positions, the depth limit, repeated keys, shared keys), and in each of the seven languages: a
script map to the host and back, a host map in the script, `json.encode` and `json.decode`, `json.parse` read lazily, a host
document shared with the script, and the JSON5 and JSON Lines functions (the example of the JSON5 home page from C++). It also passes one document and one map through Lua, ast, Python, Ruby and JavaScript.

## ffi

`Context::enable_ffi()` binds `ffi`, a module object: C functions declared at run time and called directly
(`lib/ffi/nfcffi_cdef.hpp`; the same core as nfcast's `ffi` library, [luajit.md](luajit.md), "ffi"). No compiler runs for a
function without a callback. A function with a function-pointer parameter is compiled by nfcffi ([ffi.md](ffi.md)), see
"Callbacks" below. Structs by value are not in this module (nfcffi has them, through `Ffi::load`).

| | Ruby, Python, JavaScript | Lua, ast, astro | Go |
| --- | --- | --- | --- |
| declare | `ffi.cdef("size_t strlen(const char *);")` | the same | `ffi.Cdef(...)` |
| call a function of the program or its libraries | `ffi.call("strlen", ["abc"])` | `ffi.call("strlen", {"abc"})` | `ffi.Call("strlen", []any{"abc"})` |
| load a library | `m = ffi.load("m")`, `m.call("fabs", [-2.5])` | `m:call(...)` | `m.Call(...)` |
| a buffer for C to fill | `b = ffi.buffer(32)`, `b.string()`, `b.get(i)`, `b.set(i, x)`, `b.size()`, `b.address()` | `b:string()` | `b.String()` |
| read memory | `ffi.string(address_or_buffer, len)` (len optional: up to the NUL) | the same | `ffi.String(...)` |

In PHP: `$ffi->cdef(...)`, `$ffi->call('strlen', ['abc'])`, `$b = $ffi->buffer(32)`, `$b->string()`.

`ffi.has(name)` (and `lib.has`) says whether a function is declared and found. The argument and result rules are nfcast's: an
argument is an integer, float, boolean, string (a NUL-terminated copy for the call), nil (NULL; in a Lua array, write `0`, since
a table ends at its first nil), an `FfiBuffer`, or an integer address. A result is an integer, float, boolean, a string for
`char *`, an integer address for another pointer, or nil for NULL. Errors are `FfiError`, a host exception, so they reach the
host as themselves. astro has no registered classes: it can declare and call (`ffi.call`), but not use buffers or `ffi.load`. In
the ast backend, a buffer's bytes count in nfcast's collector pacing.

**Callbacks.** A parameter declared as a function pointer (`int (*cmp)(const void *, const void *)`) takes a script function,
which the C side calls:

```
ffi.cdef("void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));")
buf = ffi.buffer("dcba")
ffi.call("qsort", [buf, 4, 1, lambda a, b: -1 if ffi.string(a, 1) < ffi.string(b, 1) else (1 if ffi.string(a, 1) > ffi.string(b, 1) else 0)])
buf.string()   # "abcd"
```

The first call of such a function compiles a wrapper: the `ffi.cdef` text read so far is the header, and nfcffi builds the
function's wrapper with `nfcxx -shared` (cached, as nfcffi's builds are: `NFCFFI_CACHE` or `$TMPDIR/nfcffi-cache-<uid>`), so it
takes seconds once and then reuses the object. The script function is called through a trampoline with the C arguments: an
integer for a pointer is its address (`ffi.string(a, n)` reads it, `ffi.buffer` is passed as its address). A result it returns
goes back to C. An error the script raises is caught at the trampoline and rethrown after the C call returns, so it reaches the
host as an error, and the context keeps working. Only functions of the program or the C library take callbacks (`ffi.call`,
not `ffi.load`); variadic callbacks are not supported. The compiler is nfcffi's, registered by linking `lib/ffi/nfcffi_poly.cpp`
(`Context::set_ffi_callback_hook`): a host without it gets an `FfiError` for such a call. `tests/poly/run.sh` links it into
every poly host.

Test: `tests/poly/ffi.cpp`, built and run by `tests/poly/run.sh`. In each language it calls `strlen`, `abs`, `labs`, `ldexp`,
`toupper`, `strtod`, `strcmp`, `strtoull` (the wrap), and `strchr` (a string result). It runs `snprintf` and `memset` into a
buffer, and `fabs`, `sqrtf` and `fmaf` from `ffi.load("m")`. It also checks the errors: an undeclared function, a wrong count, a
wrong kind, a struct definition, a missing library. The callback checks: `qsort` sorts a buffer with a script comparator, and a
comparator that raises is an error of the call after which the context still sorts. They run in Ruby, Python, Lua and JavaScript
(the languages that have the callback syntax in the test table; Go and ast do not run them).

Promises: QuickJS queues the jobs of promises and runs them only when asked, so nfcpoly runs them when the outermost `eval` or
`Value::call` returns (an `async` function has finished its `await`s of resolved promises by then), not inside a call that a bound
function makes. A job that throws is an error of the call that ran it (the first one, after every job has run); unhandled
rejections are ignored. Top-level `await` and `import` are `SyntaxError`s (an `async` function does the same job; there is no
module loader).

## protobuf

`Context::enable_protobuf(schema)` binds `protobuf`, a module object over a `nfcpoly::ProtoSchema`: protocol buffers with no
protoc and no generated code. A schema reads `.proto` text at run time (`ProtoSchema::add`): proto2 and proto3 (and `edition`
files, read with explicit presence), packages, nested messages and enums, `repeated` (packed by proto3's default or
`[packed = true]`), `map<K, V>`, `oneof`, `optional`, `[json_name = ...]`, `[default = ...]`. Options, `reserved`, `extensions`,
`extend` and `service` blocks are skipped, and so are imports, except those of the well-known types below; groups are refused. Type names resolve as protoc resolves them, innermost scope first, and when a
field is first used, so files can be added in any order. A file that does not parse adds nothing (`ProtoError` with the line).

A `ProtoSchema` is a handle: the context and the host share one, so a type that a script declares is the host's too.

| | Ruby, Python, JavaScript | Lua, ast, astro | Go |
| --- | --- | --- | --- |
| declare types | `protobuf.add(text)`, `protobuf.has(type)`, `protobuf.types()` | the same | `protobuf.Add(...)` |
| value to wire bytes | `protobuf.encode("pkg.T", v)` | the same | `protobuf.Encode(...)` |
| wire bytes to plain values | `protobuf.decode("pkg.T", bytes)` | the same | `protobuf.Decode(...)` |
| wire bytes to a lazy message | `m = protobuf.parse("pkg.T", bytes)`, `m.get("f")` | `m:get("f")` | `m.Get("f")` |
| the JSON mapping | `protobuf.to_json(type, bytes)`, `protobuf.from_json(type, text)` | the same | `protobuf.ToJson(...)` |

In PHP: `$protobuf->encode('pkg.T', [...])`, `$protobuf->decode('pkg.T', $bytes)` (an array), `$m = $protobuf->parse(...)`,
`$m->get('f')`. Wire bytes are a PHP string.

**Values.** A message is a map whose keys are field names (or JSON names, `fooBar` for `foo_bar`). Integers, floats, booleans and
strings map to themselves; a `bytes` field is a string of the raw bytes; an enum is its value's name (a number is taken too, and a
number the enum does not name comes back as a number); a repeated field is an array; a map field is a map with its keys as text
(`"7"`, `"true"`); a message field is a map, a `ProtoMessage`, or a `Json` object. Encoding writes the fields in field number
order and leaves out a proto3 field without presence that holds its default; it checks the ranges of the 32-bit kinds, and that at
most one member of a oneof is set (nil is not set). Decoding skips unknown fields (groups too), takes a repeated scalar packed or
not whatever the declaration says, and gives the fields present on the wire, in declaration order. As in protobuf, a message field
that occurs more than once is the merge of its occurrences (their bytes concatenated), and a oneof member read later clears the
member read before it. A `uint64` past `INT64_MAX` is its bits as a negative integer; a `float` reads as the
shortest decimal that is the same float (0.1, not 0.10000000149011612). Nesting stops at 100 levels.

**Lazy messages.** `ProtoMessage` is one message over immutable, shared bytes: `parse` copies the bytes once and checks them, and
then `get(field)` scans for that field alone. A message field comes back as another `ProtoMessage` over the same bytes (a repeated
one as an array of them); `value()` converts the whole message. A field that is absent reads as its default (0, `""`, false, the
first enum value, `[]`, `{}`; or proto2's `[default = ...]`), or as nil when it has presence and no declared default (a message,
proto2, `optional`, a oneof member); `has(f)` says whether it is on the wire. The other methods are `keys`, `bytes`, `json`, `type` and `size`. Like `Json`, a `ProtoMessage` crosses
between the languages as the same object, and is accepted wherever a message value is.

**JSON.** `to_json` and `ProtoMessage::json()` write the proto3 JSON mapping (JSON names, 64-bit integers as strings, bytes as
base64, enums by name, NaN and the infinities as strings); `from_json` reads it, with field names or JSON names, 64-bit integers as
numbers or strings, and base64 (standard or URL-safe) for bytes. A `Json` object given to `encode` is read the same way. A whole
`double` or `float` is written without a fraction (`3`, not `3.0`), as protobuf does.

**Well-known types.** `import "google/protobuf/timestamp.proto"` (and `duration`, `wrappers`, `struct`, `field_mask`, `any`, `empty`)
adds those types from definitions built into nfcpoly; no file is read. In the JSON mapping they take their special forms:
`Timestamp` is RFC 3339 text (`"1972-01-01T10:00:20.021Z"`; an offset is accepted when reading), `Duration` is `"-1.500s"`, a
wrapper is its plain value, `Struct`, `ListValue` and `Value` are any JSON object, array or value (`null` too), `FieldMask` is
`"fooBar,a.bC"`, and `Any` is `{"@type": "type.googleapis.com/pkg.T", ...fields}` (with `"value"` for a well-known type inside),
its type looked up in the schema. Fractions are written with 0, 3, 6 or 9 digits, as protobuf writes them. Plain values (`encode`,
`decode`, `get`) keep these messages as their fields (`{"seconds": ..., "nanos": ...}`).

Wire bytes are a string. Bytes that are not UTF-8 text arrive in Python as `bytes` and in JavaScript as a `Uint8Array`; bytes that
happen to be valid UTF-8 arrive as a `str` or a JavaScript string, which go back as the same bytes. The module takes a
`Uint8Array` wherever it takes wire bytes or a `bytes` field (`Lang::bytes`), though a `Uint8Array` stays a JavaScript object
everywhere else. Errors are `ProtoError`, a host exception. astro has no registered classes: it gets everything
but `parse` (a `ConversionError` there). In the ast backend, the wrapper of a message that owns its bytes (not a view into another)
reports them to nfcast's collector (`State::host_bytes`). Not done: extensions, the JSON forms of the other well-known types
(`Api`, `Type`, ...), and the JSON mapping's `ignoring_unknown_fields`.

Test: `tests/poly/protobuf.cpp`, built and run by `tests/poly/run.sh`. From C++ it checks the wire bytes against the examples of the
protobuf encoding guide (varints, strings, packed fields, zigzag, negative int32, fixed widths), proto2 and proto3 defaults and
packing, unknown fields and groups, maps with integer and boolean keys, scope resolution and files in any order, the JSON mapping,
lazy messages and views, oneof, merged message fields, proto2 defaults, the well-known types' JSON forms, and the errors. In each of the seven languages it encodes a script value to the host's bytes, decodes the
host's bytes in the script and encodes them again, declares a type from the script, and (not astro) reads a lazy message, its
repeated message field and a host message.

## FlatBuffers

`Context::enable_flatbuffers(schema)` binds `flatbuffers`, a module object over a `nfcpoly::FlatSchema`: FlatBuffers with no
flatc and no generated code. A schema reads `.fbs` text at run time (`FlatSchema::add`): `namespace`, `table` and `struct`, `enum`
(with an underlying type, and `bit_flags`) and `union` (members `Name: Type` too), scalars of every width, `string`, vectors
(`[T]`), fixed arrays in structs (`[int:3]`), defaults (enum values by name, `nan`, `inf`), optional scalars (`= null`),
`root_type` and `file_identifier`, and the attributes `id`, `deprecated`, `required` and `force_align`. `include`,
`native_include`, `attribute`, `file_extension` and `rpc_service` are read and skipped. Names resolve in the current namespace,
then the enclosing ones, when they are first used, so files can come in any order. As in flatc, `id`s are 0 to n-1 (a union field
takes two: its `_type` field is the id before it), and the fields are in id order from then on. A file that does not parse adds
nothing (`FlatError` with the line). A `FlatSchema` is a handle that the context and the host share.

| | Ruby, Python, JavaScript | Lua, ast, astro | Go |
| --- | --- | --- | --- |
| declare types | `flatbuffers.add(text)`, `has(type)`, `types()`, `root_type()` | the same | `flatbuffers.Add(...)` |
| value to a buffer | `flatbuffers.encode("ns.T", v)` (`""`: the root type) | the same | `flatbuffers.Encode(...)` |
| buffer to plain values | `flatbuffers.decode("", buf)` | the same | `flatbuffers.Decode(...)` |
| buffer to a table read in place | `t = flatbuffers.parse("", buf)`, `t.get("f")` | `t:get("f")` | `t.Get("f")` |
| flatc's JSON | `flatbuffers.to_json(type, buf)`, `flatbuffers.from_json(type, text)` | the same | `flatbuffers.ToJson(...)` |
| the file_identifier | `flatbuffers.identifier(buf)` | the same | `flatbuffers.Identifier(...)` |

In PHP: `$flatbuffers->encode('', [...])`, `$t = $flatbuffers->parse('', $buf)`, `$t->get('f')`.

**Values.** A table or a struct is a map of field names; a scalar is an integer, float or boolean; an enum is its value's name
(a number is taken too, and comes back as a number when the enum does not name it); `bit_flags` are names joined by spaces
(`"Fly Run"`; `"Fly|Run"` and a number are taken too); a vector is an array, and a `[ubyte]` or `[byte]` also takes a string of
the raw bytes; a union is two fields, `f_type` (the member's name) and `f` (its table). A table value can also be a `FlatTable` or
a `Json` object. `from_json` reads JSON5, which is what flatc's own JSON parser accepts (unquoted names, trailing commas,
comments); a 64-bit integer may be written as decimal text, so that one past 2^53 survives a JSON reader. `to_json` writes what
`flatc --json --strict-json` writes: fields in declaration order (id order when the schema gives ids), defaults left out, enums by name, a float as the shortest
decimal that is the same float, a whole double with `.0`.

**Buffers.** `encode` builds a finished buffer: the root offset, the `file_identifier` when the type is the root type and the
schema declares one, then each table with its vtable before it and its strings, vectors and subtables after it. A scalar equal to
its default is left out (an optional scalar is written whenever it is set), as flatc's builders do; identical vtables are shared;
fields are laid out largest first; the length is padded to the largest alignment. The buffers pass flatc's verifier
(`flatbuffers::Verifier`) and read back through flatc unchanged. A required field that is missing, a deprecated field that is
set, a value out of its type's range, a union value without its `_type`, and a struct with a field missing are `FlatError`s.

**Tables read in place.** `FlatTable` is one table of an immutable, shared buffer: `parse` copies the buffer once and checks the
root, and `get(field)` follows that field's vtable entry alone. An absent scalar reads as its default (an optional scalar as
nil), any other absent field as nil; `has(f)` says whether it is in the buffer. A table or union field comes back as another
`FlatTable` over the same bytes (a vector of tables as an array of them); `table(f)` is the same in C++, `value()` converts the
whole table. The other methods are `keys`, `bytes` (the buffer of a root table; a table inside is encoded on its own), `json`,
`type` and `size`. Every read is bounds-checked: a bad offset, a vtable or a vector past the end, or nesting past 64 levels is
"a bad buffer", never a read outside it (the test flips every bit of a buffer under ASan). In the ast backend, the wrapper of a
root table reports its buffer to nfcast's collector (`State::host_bytes`).

Buffers are strings, as wire bytes are for protobuf: Python `bytes` and a JavaScript `Uint8Array` when they are not UTF-8 text,
and the module takes a `Uint8Array` too. Errors are `FlatError`, a host exception. astro gets everything but `parse`. Not done:
vectors of unions, `nested_flatbuffer`, FlexBuffers, size-prefixed buffers, `key` lookups and the other attributes; a `ulong`
past `INT64_MAX` reads as its bits as a negative integer (so `to_json` writes it negative).

Test: `tests/poly/flatbuffers.cpp`, built and run by `tests/poly/run.sh`. It embeds a buffer that flatc 2.0.8 built from a schema
with every supported feature, and checks that decoding it gives flatc's own JSON, that a buffer built here gives the same JSON
and the same bytes from plain values, flatc's exact bytes for a small table, lazy reads, defaults, optional and deprecated
fields, unions with aliases, `id`s, namespaces, and the schema, value and buffer errors. In each of the seven languages it encodes
a script value to the host's bytes, decodes flatc's buffer in the script and encodes it again, declares a type from the script,
and (not astro) reads tables in place, a vector of tables, a union, and a host table.

## Optional arguments, computed properties and operators

Three additions for `lib/uop/nfcuop_poly.cpp` (`uop-poly.md`); a binding that does not use them behaves as before
(`tests/poly/host.cpp` is unchanged and passes; `tests/poly/ops.cpp` covers the additions in every language).

- **Optional trailing arguments**: `method_fn(name, f, min_args)` and `bind_fn(name, f, min_args)` let a script pass `min_args` to the
  full count; the missing ones arrive as nil, so those parameters are `Value` or `std::optional<T>`. `Callable::min_arity()` is the
  hook (equal to `arity()` unless asked), the backends check `min_arity() <= given <= arity()` and pad (`arity_fits`, `arity_message`,
  `arity_pad` in `nfcpoly_lang.hpp`), the error text is `wrong number of arguments (given 1, expected 2..3)`. In Go, which is typed,
  the generated function is variadic in the optional parameters (`func (v *Tensor) Sum(o ...any)`, `Index(a0 any, o ...any)`) and pads
  with nil itself; they must be `Value` parameters (`any`). JavaScript's `length` of the function is `min_arity()`.
- **Computed properties**: `property_fn(name, getter)` and `property_fn(name, getter, setter)` on a `ClassBuilder`: `obj.name` calls
  `getter(obj)`, `obj.name = v` calls `setter(obj, v)`; an accessor in JavaScript and Python, `name` / `name=` in Ruby, `__index` in
  Lua, `Name()` / `SetName(v)` in Go. `field()` stays for data members.
- **Operator methods**: a class that registers methods under Python's special method names gets the operators of the language.

  | methods | Python | Ruby | Lua | JavaScript, Go, ast |
  | --- | --- | --- | --- | --- |
  | `__add__ __sub__ __mul__ __truediv__ __mod__ __and__ __or__ __xor__`, `__neg__` | number slots (`+ - * / % & \| ^`, `-x`) | methods `+ - * / % & \| ^ -@` | metamethods `__add __sub __mul __div __mod __band __bor __bxor __unm` | none |
  | `__floordiv__`, `__matmul__`, `__abs__` | `//`, `@`, `abs()` | none | `__idiv` (`//`) | none |
  | `__radd__ ...` (the same names with `r`) | `x OP obj` for a left operand that returns NotImplemented | none (Integer does not ask the other operand) | `x OP obj` | none |
  | `__lt__ __le__ __gt__ __ge__ __eq__ __ne__` | rich comparison; a class without them compares by identity and stays hashable | methods `< <= > >= == !=` | none (Lua makes the result a boolean) | none |
  | `__getitem__` | `obj[k]` (a tuple key arrives as one list) | `obj[k, ...]` | none | none |
  | `__str__`, `__repr__` | `str()`, `repr()` | `to_s`, `inspect` | `__tostring` (`__str__`) | none |

  A method keeps its dunder name in every language too (a script can call `obj.__add__(1)`), except in Go, which skips the names that
  start with `__` (their Go names would collide with `Add`, `Sub`, ...). Python's `==` on the same object still calls the method.
- **Go: host objects in variables as a `Value`**: yaegi stores a value of an interpreted type that is converted to an interface in a
  box (`interp.valueInterface`), which the bridge took for a Go value to keep as a handle; `encodeDyn` now unwraps the box (a copy of the
  struct and its unexported field, read through its address) so a `*Tensor` held in a variable reaches a `Value` parameter as the
  host object. (`echo(pos)` in the tests used to round-trip as a handle, which hid it.)

## Go: the typed binding model

Go is the one language here with static types, and `Callable` does not know a bound function's parameter and result types. Two
ways out were considered. A *generic dynamic bridge* would bind every host function as `func(...any) any`: `twice_c(21) + 1` is then
a compile error (`any + int`), a class cannot have methods (Go cannot add methods to a type at run time; `reflect.StructOf` makes no
methods), and `v.Len2()` could only be `v.Call("len2")`. The other way, chosen, is to **describe the C++ types**: `make_callable`
computes a `Sig` (parameter and result `TypeDesc`s: bool, signed or unsigned integer, floating, string, `Value`, registered class,
`vector<T>`, `optional<T>`) from the template parameters, backwards compatibly (a new virtual `Callable::signature`, which the other
backends ignore), and the Go backend writes the script-side function down in Go and has yaegi define it as source. A bound function
`twice_c` becomes `func twice_c(a0 int) int { return nfc.Call(7, a0).(int) }`, where `nfc.Call` is the one compiled function that
crosses into C++. A registered class becomes a struct type holding a `*nfc.Obj` (the C++ object, by an id) with typed methods:

```go
type Vec3 struct{ H *nfc.Obj }                       // generated for ctx.def_class<Vec3>("Vec3")
func NewVec3(a0 float64, a1 float64, a2 float64) *Vec3 { ... }            // .ctor<double, double, double>()
func (v *Vec3) X() float64 { ... }                   // .field("x", &Vec3::x): X() and SetX(a0 float64)
func (v *Vec3) Len2() float64 { ... }                // .method("len2", ...): the Go name is the CamelCase of the C++ name (to_s -> ToS)
func (v *Vec3) Dot(a0 *Vec3) float64 { ... }         // a registered class is *Name, in parameters, results, slices and pointers
```

| C++ | Go | notes |
| --- | --- | --- |
| `bool` | `bool` | |
| signed integer types, unsigned integer types | `int`, `uint` | one Go type each, whatever the C++ width; the host range checks (`twice_c(1 << 40)` panics with a `TypeError`) |
| `float`, `double` | `float64` | |
| `std::string`, `std::string_view`, `const char*` | `string` | bytes, not text |
| `std::vector<T>` | `[]T` | copied; a vector of a class is `[]*Name` |
| `std::optional<T>` | `*T` (nil for none) | the optional of a class is the class's `*Name`, nil for none; a script's `*int` result reads in C++ as the number, `nil` as nil |
| `Value` | `any` | a script function, a map, a wrapper: anything; a result that is a host object comes back as a wrapper (`echo(pos).(*Name)`) |
| registered class `T` | `*Name` | `T&`, `const T&`, `T*` (nil is nullptr) share the C++ object; `T` by value copies it in, and as a result is a new object the script owns |

Because the types are known, a wrong call is a **compile error** (`twice_c(1, 2)`, `twice_c("a")`, `vadd(1, 2)`): a `SyntaxError`,
where the other languages raise a `TypeError` or `ArgumentError` at run time. All errors yaegi finds while compiling a snippet,
undefined names and type mismatches included, are `SyntaxError`; only a panic is a `ScriptError`. A host function that is bound
before the class it mentions is registered is defined together with the class when the interpreter starts; when the interpreter
is running already, the class counts as unknown and the parameter is an `any` (a call that really passes such an object still
works, it is checked by the host), and a class that is never registered is an `any` too (the usual "not registered" error comes at
the call). A class without `ctor` still gets `NewName(args ...any)`, which panics with a `TypeError` like the other languages'
`Name.new`. A Go keyword or a name that is not a Go identifier is refused when the declaration is made, with the generated source
in the message. `Value::call(name, ...)` on a host object (`Value pv`) takes the Go names too (`pv.call("Len2")`, `pv.call("SetX", 11.0)`).

A host object stays the same C++ object. Every time an object crosses into Go, the host keeps one reference to it in a table (an
`Owned` count, as in the other backends) and Go gets a new wrapper whose collection releases that reference; a `T&` result is a new
wrapper of the same object each time (`self_ref() != self_ref()`, both change the same C++ object), and `bind` makes one wrapper
that is the variable.

### What is live

A bound variable (`ctx.bind("counter", n)`) has no Go syntax, so it is an ordinary Go package variable of the script (`int`, `uint`,
`float64`, `bool` or `string`), and the backend moves values at the boundaries:

- Before every `eval` and `Value::call` the host's value is copied into the Go variable, and after every host function the script
  calls, since that function may have changed it.
- The script's value is copied back, when it differs from the last copy, before every host function the script calls and when the
  evaluation or call ends.

So a host function sees the script's writes, and the host sees them when `eval` returns; the script sees a change the host made
in between (another thread, a callback) only at the next boundary; a variable written by a goroutine of the script is not
synchronized (it races with the boundaries). A bound `const` variable is read-only: a write is noticed at the next boundary, raises a
`ScriptError` of class `ReadOnlyError`, and the Go variable is reset to the host's value at the boundary after. Tested:
`tests/poly/host.cpp`, "bound variables" (shared and Go-only). The shared tests read `counter` and assign `counter = 100` as they do in
the other languages; what differs is the model, not the syntax.

### The source

yaegi's REPL takes either declarations (when the text starts with `func`, `type`, `var`, `const` or `import`) or statements, not a
mix, does not say what the last statement's value is (a call without a result leaves a stale value), and wraps a statement that
starts with `func` in a function `main` that it then runs again after every later evaluation. So the backend cuts a source into
its top-level statements (`go/scanner`), evaluates declarations together and the statements before the last together, and the last
one, when it is an expression, as `nfc.Ret(expr)` (a call without a result does not compile there and runs plainly, giving nil).
Statements that define nothing, and the `nfc.Ret(expr)` of the last expression, run inside a function that the backend
defines and calls (`func nfc_run() { ... }`, then `nfc_run()`; the name is reserved): their temporaries then live in a frame that is
dropped afterwards. At yaegi's top level every call with arguments takes a slot of its global frame for good, which keeps the
host objects alive and makes each evaluation copy a bigger frame (12000 evaluations of `1 + 1` took 2.0 s that way and 0.7 s in
the function; a function literal called on the spot is no better than the top level, yaegi copies its frame for it). Statements
that define a variable (`x := 1`) run at the top level, where the variable has to live. A declaration of `func main` is refused
(yaegi would run it again after every later evaluation), and so is a `package` clause. `import "strings"` of a package already in
force is accepted and dropped, any other import of a package outside the whitelist is a `SyntaxError` that says so (yaegi also
has `SourcecodeFilesystem` set to an empty file system, so an import cannot load source from the host's disk).

### Threads and goroutines

A script's goroutines run on threads of the Go runtime. Host code runs only on the thread that entered the interpreter: `nfc.Call`
compares its thread (`gettid`) with the one that called `nfcgo_do` and panics with `*nfc.Error{Class: "GoroutineError"}` otherwise,
before anything is sent, and `host_cb` checks `pthread_self()` against the thread marked as inside the interpreter before it
touches any host state, and answers with a status (two independent checks; the mutation checks show each alone suffices and
that removing both makes the goroutine test fail). That also covers a goroutine that outlives the evaluation (the host is not
inside the interpreter then). A goroutine that recovers the panic gets a clean error. **A panic that nothing in the goroutine
recovers ends the process, unless the bridge guards the `go` statement that started the goroutine** (below). Go's rule applies to
the goroutines the bridge does not guard, for a `GoroutineError` as for a nil pointer or an index out of range. Tested in child
processes of the host binary (`go_child` and `go_child_status` in `tests/poly/host.cpp`): the child that starts
`time.AfterFunc(0, func() { panic(...) })` dies (status 2, or SIGABRT: a c-shared Go runtime aborts), and the children that do
the same through a `go` statement of the script (a function literal, a named function with arguments, a method value, a
variadic call, a `go` inside a goroutine) and through `nfc.Go` run on.

**The bare `go` statement is guarded by rewriting its callee** (`lib/poly/go/gostmt.go`). yaegi (v0.16.1, and its master of
February 2026 reads the same) has no hook for it: `interp.Options` has none for goroutines (GoPath, BuildTags, the three streams,
Args, Env, SourcecodeFilesystem, Unrestricted), and a `go` statement is `go runCfg(...)` (an interpreted function) or
`go callFn(...)` (a function value) in `interp/run.go`; `runCfg`'s deferred function prints the panic and panics again. Go has no
process-wide way to survive an unrecovered goroutine panic (`runtime/debug.SetPanicOnFault`, `SetCrashOutput` and signal handlers
only change what is written before the process ends). So the bridge changes the source where the AST says exactly what to change,
as `recover()` is rewritten: the callee of each `go CALL` is wrapped at its byte offsets, `go f(a, b)` becoming
`go nfcGoGuard__(f)(a, b)` (nothing else of the text changes; the line numbers stay). The go statement still evaluates the
function value and the arguments in the calling goroutine, in Go's order (`x := 1; go func(v int) { ... }(x); x = 2` starts with 1).
`nfcGoGuard__` is generic, so the value it gives has the callee's own type and the call checks as before; it calls `nfc.GoGuard`,
which builds that function with `reflect.MakeFunc` and calls the callee, passing the arguments on (a variadic callee gets its slice
through `CallSlice`). A panic of the call is printed on stderr (`panic in a goroutine of the script, contained by its go statement`)
and the goroutine ends with zero results, the process goes on. Covered: a `go` statement whose call has a function value as callee,
so `go f(x)`, `go func() { ... }()`, `go obj.m(x)`, `go pkg.F(x)`, a method expression, a variadic call, and a `go` inside a
goroutine (tests: the child processes of `go_child_status` exit 0; the in-process checks pin the evaluation at the statement, the
types and the results).
- Refused with a `SyntaxError`, before the statement runs: a builtin as the callee (`go close(c)`, `go panic(x)`, `go println(x)`,
  `go copy(a, b)`, ...) and a type written as the callee. The message says to write `go func() { close(c) }()`, which is guarded.
  The check looks at the text of one evaluation: a builtin name that an earlier snippet redeclared is refused too. A refusal stops at its
  statement: the statements before it in the same evaluation have run, as in yaegi's REPL.
- Not covered, and still bare: `time.AfterFunc` and `context.AfterFunc` (both in the whitelist, and both start their function in a
  goroutine of the runtime, not with a `go` statement): a panic in that function ends the process (`go_child_status("afterfunc")`
  pins it; `context.AfterFunc` is the same mechanism and has no test of its own). Any goroutine started by host code outside a
  script's `go` statement. A nil function value: the call panics in the goroutine and is reported, where Go stops the process with a
  fatal error. The names `nfcGoGuard__` and `nfc` are not reserved: a script that declares them breaks the rewrite. Text that does not
  parse is passed on as it is (yaegi reports the error, and no goroutine starts).
- `nfc.Go(f func()) <-chan error` is unchanged: it starts `f` in a goroutine and gives a channel that receives `nil` when `f`
  returned or an `*nfc.Error` (`Class` and `Msg` as the host would see them) for a panic nothing in `f` recovered, so
  `err := <-nfc.Go(f)` is a guarded join that hands the error back to the script. `go f()` is guarded too, but it reports the panic
  on stderr and does not return it; use `nfc.Go` where the error is needed.

Several `Context`s each have their own interpreter and one thread at a time (`tests/poly/host.cpp` uses one from another thread
than the one that created it).

### Errors, the class name and the backtrace

`ScriptError::class_name()` is `panic` for a value that is not an error (`panic("text")`, `panic(42)`), `runtime.Error` for the
runtime's errors that yaegi reports as such (division by zero, a write to a nil map), the Go type of an `error`
(`errors.errorString`, `fmt.wrapError`), and the `Class` of an `*nfc.Error` raised by the bridge. `message()` is the panic value
printed (`Error()` for an error). `backtrace()` is the Go stack of the interpreter (yaegi's frames, not script lines). Three yaegi
quirks matter to scripts and are covered by tests:
- `recover()` after a script's own `panic(x)` is a `reflect.Value` in yaegi, which defeats `r.(string)` and `r.(error)`. **Fixed in the
  bridge** (`lib/poly/go/recover.go`): every call of the builtin `recover()` in a script is wrapped as `nfc.Unwrap(recover())`
  (`nfc.Unwrap` gives `x` back; `nfc.ErrClass(r)` and `nfc.ErrMessage(r)` classify as the host does), found with `go/parser`
  and inserted at the byte offsets of the call, nothing else of the text changes. Not wrapped: `defer recover()` (the call is not
  made by a deferred function, and Go's `defer recover()` recovers nothing either; `go recover()` is a refused builtin of the go
  rewrite, "Threads and goroutines"), a `recover` that is declared
  in the same text, and everything once the script declared its own top-level `recover`. A text that does not parse is left to
  yaegi's error. The explicit form `nfc.Unwrap(recover())` keeps working.
- A script-defined error type loses its methods when it is panicked with (`panic(&MyErr{3})`): the panic builtin is compiled inside
  yaegi and hands over the bare struct, so the host sees `panic` and `&{3}`; this is not fixable in the bridge, which never sees
  the type. After the `recover()` fix an assertion `r.(*MyErr)` to the script's own type succeeds (the reflect types are identical)
  and its methods work, but `r.(error)` is false. A variable of type `error` keeps its methods: `var e error = &MyErr{3}; panic(e)`
  reaches the host as class `interp._error` (yaegi's wrapper type) with message `myerr`. Both are pinned in the tests.
- The value of `recover()` for a panic raised by the bridge (`*nfc.Error`, `*nfc.HostError`) is the typed value, which a script can
  assert.

### Speed and coverage gaps

Measured here (gcc back end, a shared virtual machine, so +-20% between runs; two runs of a scratch program that is not in the
repository, ranges below):

| | Go | Lua | Python |
| --- | --- | --- | --- |
| 100,000 calls of a bound function from a script loop | 445-510 ms | 90-100 ms | 205-220 ms |
| 100,000 method calls (`pos.Len2()`) | 600-820 ms | 120-135 ms | 235-280 ms |
| a loop of 5,000,000 iterations of `s += i` | 195-205 ms | 24-29 ms | 4.9-5.5 s (a module-level loop over a `dict` subclass) |

A call from Go into the host costs about 5 us: the arguments are encoded by hand, cross cgo (the Go runtime switches to a system
stack and back, twice), are decoded by C++ and the result goes back the same way. yaegi runs the loop itself at about 40 ns an
iteration, 8 times slower than Lua and 25 times faster than that Python loop. Compiling is the other cost: `eval` of a small
source takes 55-70 us (20,000 evaluations of `1 + 1`: 1.1-1.2 s) and leaves about 0.7 kB of live heap behind (yaegi keeps the
compiled function; 28-34 MB of resident memory for 20,000 evaluations, 13 MB of it still there after `go_collect`), against 6 us
for `Value::call` of a function the script defined (20,000 calls: 122 ms, no growth). A host that runs the same script many
times should evaluate it once and call the function. A `Context` with an interpreter starts and closes in 3-5 ms (the first one
in a process 6.5 ms), 100 of them one after the other, each keeping a host object, grew the process by 20 MB, 1 MB after
`go_collect` (`bench` numbers; the leak test in `host.cpp` pins the second).

Gaps found in yaegi v0.16.1 (the version pinned in `go.mod`; master of February 2026 behaves the same in the ones tried: `recover()`
after a script panic, `return <-ch`, the `main` re-run). Each is asserted in `tests/poly/host.cpp`, "yaegi's gaps", or in the Go-only
tests, so a yaegi upgrade that fixes one shows up there:

- `return <-ch` panics (`reflect.Value.Set using unaddressable value`); `x := <-ch; return x` works.
- Range over an integer (`for i := range 3`) and over functions are not supported (`internal error ... nil type`).
- Deferred call arguments alias the variable: `defer func(k int){...}(i)` in a loop sees the last `i` in every call.
- A method called on a nil pointer and a failed type assertion panic with `reflect.ValueError` and `interp.cfgError`, not
  `runtime.Error`; an index out of range panics with a plain string.
- Type arguments are inferred only when they agree (`MapSl([]int{1}, func(i int) string {...})` does not compile, `MapSl[int, string](...)`
  does). Generic functions and types with explicit instantiation work (`SumOf`, `Stack[T]`).
- The generic standard packages are yaegi's own partial sources: `slices.Contains`, `slices.Index` and `cmp.Compare` work, `slices.Sort`
  and `slices.Max` do not compile, `maps.Keys` is missing.
- Methods of a type the script defines are invisible to `reflect`, so `Value::call("Add")` on such a value is a `ScriptError` (a
  function value, a compiled type's method and a host object's method work). Not fixable without forking yaegi: a value that
  crosses into compiled code (which every `Value` does) is the bare reflect value of an unnamed struct type (`struct { N int }`,
  tried with a scratch program: no name, no methods, `NumMethod() == 0`), so the bridge cannot even tell which script type to
  dispatch on; a script-side trampoline would need the static type at compile time. Pinned in the tests.
- A statement that starts with `func` is run again after every evaluation by yaegi's own REPL (worked around, above).
- Not tried: the rest of the language (struct tags, `unsafe`, cgo-free reflection of interpreted types, `select` with timeouts, labels
  beyond `continue`/`break`, channels of channels); only what the tests above use is known to work.

## SQL

`lib/poly/nfcpoly_sql.cpp` gives every language of a `Context` SQLite databases whose statements run on nfcast's SQLite bytecode
machine (`ast.md`, "SQLite bytecode"). `nfcpoly::bind_sql(ctx)` registers two classes, which every language sees as it sees any
registered class:

| | |
| --- | --- |
| `SqlDb.new(path)` | a database (`":memory:"` for one in memory) with its own nfcast engine |
| `db.exec(sql)` | runs SQL, any number of statements (`sqlite3_exec`) |
| `db.rows(sql [, params])` | runs one statement on the machine and returns its rows (an array of arrays); `params` is an array bound to `?1 .. ?N`. A statement the machine refuses (an `EXPLAIN`) runs with `sqlite3_step` |
| `db.prepare(sql)` | a `SqlStatement`: prepared once, run many times |
| `db.func(name, nargs, fn)` | `fn`, a function of any language of the context, is the SQL function `name` (`nargs` -1: any number). The machine calls it directly as an nfcast native function; `sqlite3_step` calls it too |
| `db.close()` | closes the database; its statements fail afterwards with "the database is closed" |
| `st.run([params])` | the rows, as `rows` |
| `st.listing()` | the program, one instruction a line, each marked `nfcast` or `sqlite` |
| `st.runs`, `st.native`, `st.generic`, `st.sub_steps`, `st.script_calls` | what its runs did (`nfcast::SqlStats`) |

The same statement in each language:

```ruby
db = SqlDb.new(":memory:")                                   # Ruby
db.func("fee", 1, ->(x) { x * 2 + 1 })
db.rows("UPDATE acct SET bal = fee(bal) WHERE bal > ? RETURNING owner, bal", [10])
```
```lua
local db = SqlDb.new(":memory:")                             -- Lua and ast
db:func("fee", 1, function(x) return x * 2 + 1 end)
db:rows("UPDATE acct SET bal = fee(bal) WHERE bal > ? RETURNING owner, bal", {10})
```
```python
db = SqlDb(":memory:")                                       # Python
db.func("fee", 1, lambda x: x * 2 + 1)
db.rows("UPDATE acct SET bal = fee(bal) WHERE bal > ? RETURNING owner, bal", [10])
```
```js
const db = new SqlDb(":memory:");                            // JavaScript
db.func("fee", 1, (x) => x * 2 + 1);
db.rows("UPDATE acct SET bal = fee(bal) WHERE bal > ? RETURNING owner, bal", [10]);
```
```go
db := NewSqlDb(":memory:")                                   // Go: rows are an any holding []any
db.Func("fee", 1, func(x int) int { return x*2 + 1 })
db.Rows("UPDATE acct SET bal = fee(bal) WHERE bal > ? RETURNING owner, bal", []any{10})
```

The values:

- NULL is the language's nil (`nil`, `None`, `null`).
- INTEGER is an integer, REAL a float, TEXT a string.
- A BLOB is a string of its bytes. In Python, other bytes than UTF-8 text become `bytes`; in JavaScript, a `Uint8Array`.
- A parameter is nil, a boolean (1 or 0), an integer, a float or a string, which binds as TEXT.
- An SQL error, or an error of an SQL function, is an error of the script that ran the statement: a C++ `std::runtime_error` with SQLite's message, which each language raises as its own error.

In Lua a row with a NULL before its last column is a table with a hole. `row[k]` is right, but `#row` is not the column count, and the row is no longer an array to the host.

Each database has its own nfcast `State`, separate from the `ast` language's. A database lives as long as its `SqlDb` object or any of its statements, and it closes when the last of them goes. The statements are collected first, so the SQL functions are released while the engine still exists. A database made in one language can be handed to another (`tests/poly/sql.cpp` passes one through a bound function): it is one host object.

**Tests.** `tests/poly/sql.cpp` runs with `POLY_PROGRAMS="host ops sql" tests/poly/run.sh`.

- It runs the ledger example, `tests/poly/sql/ledger.{rb,lua,py,js,go}`, in every language; Lua's file serves for `lua` and `ast`. The example covers a trigger, an SQL function in the language, parameters, statements run twice, counters, a NULL, an SQL error and a closed database. Its output must equal `tests/poly/sql/ledger.out`, one text for all languages.
- Then one database shared by all the languages of one context. Each language registers an SQL function and runs a statement that calls every function so far, each in its own language. An error raised by the first language's function is the error of a statement the last one runs.

## System calls and the Win32 API

A script has no files, processes or system calls of its own (no `io`/`os` in Lua, no `syscall` package in Go, ...).
`lib/poly/nfcpoly_sys.cpp` gives them back on request: `nfcpoly::bind_sys(ctx)` binds raw Linux system calls, calls into native
libraries (the Win32 API on Windows, any shared object on POSIX) and native memory, in every language of the `Context`. It is built
only on `bind_fn` and `def_class`, so no backend knows about it. Without the call a script has none of it (checked for Lua and
Python). With it there is no sandbox at all: the script can do anything the process can, and a wrong pointer crashes the process.

| | |
| --- | --- |
| `syscall(nr [, a1 .. a6])` | Linux: the raw system call `nr`; the result is the kernel's, `-errno` on failure |
| `syscall_nr(name)` | Linux: the number of a system call on this architecture (`"write"`, `"pipe2"`, ...): every `__NR_` of the headers (373 on x86-64, 317 on AArch64, 318 on RISC-V 64); an error for an unknown name |
| `sys_const(name)` | Linux: an integer constant of the headers (`O_CREAT`, `AT_FDCWD`, `EPOLLIN`, `EBADF`, `TIOCGWINSZ`, `MAP_FAILED`, ...; about 2300) |
| `sys_sizeof(struct [, field])`, `sys_offsetof(struct, field)` | Linux: the layout of 28 structures of system calls (`stat`, `statx`, `epoll_event`, `sockaddr_in`, `msghdr`, `open_how`, ...)
| `native_call(lib, sym, ret [, a1 .. a12])` | calls the function `sym` of the library `lib` (`dlopen` / `LoadLibraryA`, kept open; nil: the program itself). `ret` is the C return type: `"void"`, `"i8"` .. `"u64"`, `"ptr"`, `"bool"` (an `int`, Win32's `BOOL`), `"str"` (a `char*` read as a string, nil for NULL), `"wstr"` (a UTF-16 `wchar_t*` of Windows, returned as UTF-8) |
| `native_error()` | `errno` (POSIX) or `GetLastError()` (Windows) captured right after the last `native_call` or `syscall`: the interpreter's own work in between would change them |
| `strerror(code)` | `strerror` (POSIX) or `FormatMessageA` (Windows) |
| `win32_call(dll, sym, ret, ...)`, `win32_last_error()` | Windows: the same two under their Win32 names |
| `win32(name [, a1 .. a12])` | Windows, with the Win32 metadata table: calls the API function `name` (`"MessageBoxW"`) with the DLL, parameter count, return type and calling convention of Microsoft's metadata; a string given to a `PWSTR` parameter is passed as UTF-16. More arguments than parameters, a float or a structure passed by value is an error |
| `win32_const(name)`, `win32_fn(name)` | Windows, with the table: an integer constant of the Win32 API (`MB_OK`, `ERROR_INVALID_HANDLE`, `WM_CLOSE`; about 147,000), and the signature `win32` uses, as text (`"USER32.dll MessageBoxW(ptr, pwstr, pwstr, u32) -> i32"`) |
| `Mem.new(size)` | zero-filled native memory the script owns (Go: `NewMem`), freed with its wrapper |
| `m.addr()`, `m.size()` | its address, to store in a structure or pass as an integer, and its size |
| `m.read(off, len)`, `m.write(off, s)` | bytes as a string |
| `m.get(off, type)`, `m.set(off, type, v)` | one value: `"i8"` .. `"u64"`, `"ptr"`, `"f32"`, `"f64"`, native byte order |
| `m.cstr(off)`, `m.wstr(off)` | the NUL-terminated string at `off` (`wstr`: UTF-16, returned as UTF-8) |
| `mem_str(s)`, `mem_wstr(s)` | a `Mem` holding `s` and a NUL: bytes, or UTF-16 for the `W` functions of Win32 |
| `mem_read(addr, len)`, `mem_cstr(addr)`, `mem_wcstr(addr)` | reads at a raw address (a returned pointer): not checked. The address may be any integer-class value, so in Go a `native_call` result (an `any`) goes in without `.(int)`; arithmetic on it needs the assertion |

The arguments of the three call functions are integer-class: nil is 0 (NULL), `false`/`true` 0/1, an integer is passed as it is,
a `Mem` (or any registered object) is its address, and a string is the address of a NUL-terminated copy that lives for the call; a
callee that writes there writes into the copy, so an output buffer is a `Mem`. A float argument is an error (`argument 1 is a float`),
since the call passes only integer registers; so are variadic functions (`printf`), which must not be called this way. Every access
of a `Mem` is bounds checked (`outside the 8 bytes`); the raw readers are not. A `Mem` must stay referenced while its address is in
use: `mem_wcstr(mem_wstr("ab").addr())` reads freed memory in Python, which frees the temporary at once.

```ruby
m = Mem.new(8)                                               # Ruby: a pipe of the script's own
syscall(syscall_nr("pipe2"), m, 0)
syscall(syscall_nr("write"), m.get(4, "i32"), "xyz", 3)
```
```python
buf = Mem(64)                                                # Python on Windows
win32_call("kernel32", "GetEnvironmentVariableW", "u32", mem_wstr("PATH"), buf, 32)
buf.wstr(0)
```

**Where the names come from.** The Linux tables are not typed in: `scripts/gen-poly-linux-sys.rb` generates
`lib/poly/nfcpoly_sys_linux_{x86_64,aarch64,riscv64}.inc` from the target's own headers, the kernel's UAPI headers (`<asm/unistd.h>`, the
`__NR_` numbers glibc's `syscall` uses) and glibc's, as the target's C compiler sees them (a cross compiler for the other two). The only
hand-written input is the list of headers and of structures and fields. A macro becomes a constant when the compiler accepts it as an
integer constant expression (a file-scope array bound, `(M) ? 1 : 1`, has to be one): strings, floats, types and calls such as
`SIGRTMIN` and `SIGSTKSZ` (they call into glibc) are left out, 14 macros in all; GCC folds a pointer constant in that test, so
`MAP_FAILED` (-1), `SIG_IGN` (1) and `NULL` are in, as their address values, which is what a raw system call wants. Values are not
computed by the generator, and nothing is run: every value is an initializer of one array in a section of its own, compiled by the
target's compiler and read back from the object with `objcopy`. So a value is what that compiler makes of the expression, and the
tables differ where the architectures do (`O_DIRECTORY` is 65536 on x86-64 and 16384 on AArch64; `struct epoll_event` is 12 bytes, packed,
on x86-64 only). The files in the tree come from GCC 13.3, glibc 2.39 and the UAPI headers of Linux 6.8 (Ubuntu 24.04 and its cross
packages); each file says so in its first lines. On another architecture the tables are empty (`syscall` still works with numbers).
`tests/poly/linux-sys-check.sh` runs the generator again into a scratch directory for each architecture whose compiler is installed
(a changed value fails; names only one side has are listed), and compares the x86-64 numbers with the kernel's own table,
`arch/x86/entry/syscalls/syscall_64.tbl` of the version the headers name (v6.8, fetched from GitHub): all 373 rows of ABI `common`
and `64` agree, and the table has nothing else. Changing `getpid` to 40 and `O_CREAT` to 65 in the tree was caught by both parts. The
generator is deterministic (two runs, the same bytes) and takes about 1.5 s for the three architectures.

**The Win32 metadata table.** On Windows the names come from Microsoft's own description of the API, the
`Windows.Win32.winmd` of the NuGet package `Microsoft.Windows.SDK.Win32Metadata` (what the Rust `windows` crate and CsWin32 are
generated from). `scripts/setup-poly-win32meta.sh` downloads version 71.0.45-preview, checks its sha256 and runs
`scripts/gen-poly-win32meta.rb` (Ruby's standard library and its own ECMA-335 metadata reader) to write
`build/poly-win32meta/nfcpoly_win32_meta.c` (about 6 MB, in the format of `lib/poly/nfcpoly_win32_meta.h`: 147,195 integer constants, 18,335
functions with their DLL, parameter and return types, `SetLastError` and calling convention, and the architectures they exist on). The
table is not in the tree because of its size; a host built with `-DNFCPOLY_SYS_WIN32_META` and that file gets `win32`, `win32_const`
and `win32_fn`. Left out: string, float and GUID constants, members of C++ `enum class` enums, and inline functions; 39 constants with a
different value per architecture keep the x64 one. Variadic functions (56) are listed with their fixed parameters only, so `win32`
refuses their extra arguments. On 32-bit x86 a call uses the exact parameter count of the metadata, so a trailing NULL can be nil.
`tests/poly/win32meta-check.sh` compares the table with MinGW-w64's headers and import libraries (x64 and i686), compiling them
together: of 88,150 constants MinGW declares, 442 differ, every one with a known cause (a newer SDK, MinGW choosing another variant,
renumbered `DISPID`s, ...); of 10,477 functions, parameter counts agree but one, and 17 parameter types really differ (MinGW header
errors, `LARGE_INTEGER` by value); the i686 import names agree with the stdcall byte counts but for 83 explained entries (41 are wrong
in MinGW's `.def` files); and 4,429 functions of 11 DLLs link. Not checked: the ARM64 entries, and what MinGW does not declare (58,808
constants, 7,596 functions).

How a call is made: the function pointer is called as a function of twelve machine words. On x86-64 (System V and Windows x64) and
AArch64 the caller removes the arguments and a callee reads only those it takes, so this is right for any non-variadic function of
up to twelve integer or pointer parameters. On 32-bit x86 Windows, WINAPI is `__stdcall` (the callee pops its arguments), so the call
is made through a `__stdcall` pointer of exactly as many words as were given (trailing nils do not count: pass 0 for a trailing NULL);
a `__cdecl` function of the C library is then called wrongly. The result is the integer register, narrowed by `ret` (a `BOOL` or
`DWORD` leaves garbage in the upper half of `rax`, which is why `ret` is required).

**Tests.** `tests/poly/sys.cpp` is part of `tests/poly/run.sh` (`POLY_PROGRAMS` default `host ops sys`) and runs in every language;
astro gets the functions only (no classes, so no `Mem`). On Linux it checks the system calls against the kernel (`getpid`, a
`write` to a pipe the host reads, a `read` into a `Mem`, `pipe2` filling a `Mem` and the script's own pipe, `-EBADF` and
`native_error()` for a bad descriptor), `native_call` into `libc.so.6` and the program itself (`strlen`, `getenv` as `"str"` and as a
pointer, `memcpy`/`memset` into a `Mem`, the narrowing of `abs` to `u8`, a 64-bit `labs`), the errors (a float argument, an unknown
return type, function or library), the generated tables against the host's own `<fcntl.h>`, `<sys/stat.h>` and `<sys/epoll.h>`
(`O_CREAT`, `O_DIRECTORY`, `AT_FDCWD`, `sizeof(struct stat)`, `offsetof(struct stat, st_size)`, `sizeof(struct epoll_event)`), a file
opened with `openat(AT_FDCWD, ...)` and `fstat`ed into a `Mem` of `sys_sizeof("stat")` whose `st_size` is read at `sys_offsetof`, and
`Mem` (every type, bounds, UTF-16 with a surrogate pair). 517 checks over the eight languages (PHP: 69; Windows-only checks aside), on Path B and gcc (`host` and `ops` unchanged: 1324 and 114). `tests/poly/win32.sh` is the Windows
half: the same program with the Lua backend, cross-compiled for x86_64 and i686 by MinGW-w64's g++, and for x86_64 also by
Path B (`scripts/pathb-cc.rb --target=mingw64`, which compiles the host, the library and Lua; docs/notes/pathb-windows.md),
and run under Wine (`GetCurrentProcessId` through both names, `SetEnvironmentVariableA` seen by the host, `CloseHandle(0)` and
`ERROR_INVALID_HANDLE`, `FormatMessage`, `lstrlenA`/`lstrlenW`, `GetEnvironmentVariableA`/`W` into a `Mem`, `GetSystemTime` into a
`SYSTEMTIME`, `GetCommandLineW` as `"wstr"`): 38 checks on each. It prints `SKIP` without MinGW-w64, Wine or the Lua source. Wine
9.0 aborted in `__wine_main` (`free(): invalid pointer`) with the environment of this session's shell, so the script runs Wine with a
minimal one. Not detected by the tests: calling a `__stdcall` function on i686 through the twelve-word `__cdecl` path instead
(tried: all 38 checks still pass, because the caller restores its stack pointer from its frame after the call). When
`scripts/setup-poly-win32meta.sh` can download the package, `win32.sh` links the table too and adds checks of `win32_const`
(`MB_OK`, `MB_ICONERROR`, `ERROR_INVALID_HANDLE`, `WM_CLOSE`, `GENERIC_READ`), `win32` (`GetCurrentProcessId`, `lstrlenA`, `lstrlenW`
with a UTF-8 string, `CloseHandle(0)` and the last error, `GetEnvironmentVariableW` into a `Mem`, `GetSystemTimeAsFileTime`), `win32_fn`
(`MessageBoxW`, `GetLastError`) and the errors: 55 checks on each architecture and compiler, all passing; it prints `SKIP` for that
part without the download.

## The C API

`nfcpoly.h` is the whole library for C: `lib/poly/nfcpoly_c.cpp` implements it over the C++ API, so a program links it with
`nfcpoly.cpp` and the backends as before (the link is a C++ one). Every function returns an `nfcpoly_status` (`NFCPOLY_OK`, or
the kind of the failure: `ERR_UNSUPPORTED`, `ERR_SYNTAX`, `ERR_SCRIPT`, `ERR_CONVERSION`, `ERR_HOST`, `ERR_ARGUMENT`,
`ERR_OTHER`), and the details of the last failure are the thread's (`nfcpoly_error_class`, `nfcpoly_error_message`,
`nfcpoly_error_backtrace_len/at`).

```c
nfcpoly_context* ctx = nfcpoly_context_new();
nfcpoly_bind_fn(ctx, "twice", 1, 1, twice, NULL, NULL);      /* min and max arity, the callback, its data and its free */
nfcpoly_value* v;
if (nfcpoly_eval(ctx, "ruby", "twice(20) + 2", -1, &v) == NFCPOLY_OK) {
  int64_t n;
  nfcpoly_value_as_int(v, &n);                               /* 42 */
  nfcpoly_value_free(v);
}
nfcpoly_context_free(ctx);
```

- Values are `nfcpoly_value*`, owned by the caller (`nfcpoly_value_free`): plain ones (`nfcpoly_value_int`, `_string`, `_array`,
  ...), and script values (a handle, as a `Value`). `nfcpoly_value_call` / `_execute` call into the script; a string or
  `inspect` result stays valid while the value lives.
- A bound function is `nfcpoly_status (*)(void* ud, const nfcpoly_value* const* args, size_t n, nfcpoly_value** out)`. It
  fails with `nfcpoly_raise(class, message)` (the script sees a `HostError` and the host, where the script did not rescue it,
  `ERR_HOST` with that class), or by returning the status of a call that failed: a conversion failure is a `TypeError` in
  the script, and a script error of a nested call is raised again as itself.
- Classes: `nfcpoly_def_class(ctx, name, destroy, &cls)`, then `nfcpoly_class_ctor`, `_method`, `_property` (a getter and an
  optional setter); `nfcpoly_value_object(cls, ptr, owned)` hands a C object to scripts (owned: `destroy` runs when the last
  reference is gone) and `nfcpoly_value_as_object` takes it back. `nfcpoly_set` and `nfcpoly_bind_variable` are `set` and a
  live variable.

`tests/poly/capi.c` (compiled by nfcc, `POLY_PROGRAMS=capi`) runs the same checks in every language through per-language
snippets: bound functions, strings, arrays, function values, a class with a constructor, methods and a property, the four kinds
of errors (rescued in the script, a script error, a host error through, a syntax error), a script error through a nested call,
variables, and the release of owned objects and of the callbacks' data.

**Rust.** `lib/poly/rust` is a crate (`nfcpoly`) over `nfcpoly.h`: `Context::eval`, `bind_fn` with a closure,
`def_class::<T>()` with closures for the constructor, methods and properties, `Value` (`Drop`, `Clone`, `From` the plain types),
and `Result<_, Error>` where `Error` carries the kind, the class, the message and the backtrace. A panic in a closure is caught
at the boundary and becomes a host error. `tests/poly/rust/run.sh` builds the crate with `rustc` as a static library and links
it with the C++ side built by nfcxx (`NFCXX_BACKEND=pathb|gcc`).

## Lua on nfcast

`nfcpoly_ast.cpp` declares `LangFallback("lua", "ast")`: a program that links the ast backend and not `nfcpoly_lua.cpp` runs
`"lua"` on nfcast (no PUC Lua is built or linked). The language reports itself as `ast` (`Lang::name()`, `Value::class_name`
of its values), is listed by `Context::languages()`, and shares one interpreter with `"ast"` in a context. A program that
links `nfcpoly_lua.cpp` gets PUC Lua for `"lua"` as before. `tests/poly/host.cpp`'s `lua_on_nfcast_tests()` (ast without
`TEST_LUA`) runs the shared checks as `"lua"` and checks the sharing.

## PHP

`nfcpoly_php.cpp` runs PHP without php.net's interpreter: each `eval` writes the source to a temporary file (adding `<?php`
when it has no open tag), runs tools/phpfe's lowering on it (`build/phpfe/php_lower`, or `$NFCPOLY_PHP_LOWER`; it parses
with the php CLI's php-ast extension, `$PHPFE_AST_DUMP` naming `php_ast_dump.php`), loads the Path B IR into nfcast's IR
interpreter (`lib/ast/rb/nfcast_rb.cpp`, `nfcast-rb.md`, "PHP on nfcast") and runs it against phpfe's runtime
(`build/phpfe/phprt.o`) in the global scope: the value is that of the file's top-level `return` (1 without one, as
`include` gives). So the PHP is phpfe's, with its coverage (`php-pathb.md`), and the same runtime as a compiled PHP program;
the lowering costs a process and the php CLI's start per `eval` (about 25 ms for a short source here), and the code is
interpreted.

PHP idioms:

| C++ | PHP |
| --- | --- |
| `bind_fn("f", ...)` | the function `f(...)` (too few or too many arguments: `ArgumentCountError`; a conversion: `TypeError`) |
| `set("x", v)`, `bind("o", obj)` of a class object | the global `$x` (`$GLOBALS['x']`, `global $x`) |
| `bind("n", var)` of a plain variable | the function `n()` reads it, `n($v)` writes it: PHP's globals cannot be hooked |
| `def_class<T>("T")` | the class `T`: `new T(...)`, `$o->method(...)`, `$o->field` through `__get` / `__set` |
| `Value::call(name)` | `$v->name(...)` on an object; on another value, the function `name($v, ...)` (`"abc"` `call("strtoupper")`) |
| arrays | a list (keys 0..n-1 in order) converts to and from `std::vector`; any other array is a map (`std::map<std::string, T>`, an integer key as its decimal text) |

A name that PHP already has (`strlen`, `is_null`, `pos`, ...) cannot be bound: the language does not start (`Error`, "the name
is taken").

**Exceptions.** A PHP exception is a `longjmp` (`phprt_throw`) to the innermost handler of `phprt_try_push`. So the C shim,
`nfcpoly_php_shim.c`, makes every call into PHP code under a handler of its own (`protect`), and the host functions are its
1000 C trampolines: each calls the backend, which catches whatever the C++ code throws and returns the exception to throw, and
the trampoline throws it once the C++ frame has returned. The interpreter's frames hold nothing that needs a destructor, so
the `longjmp`s that cross them are safe under EDG's exceptions too. A C++ exception inside a script is a
`NfcPoly\HostError` (a `RuntimeException`, so `catch (Exception $e)` rescues it), the original C++ exception again where the
script did not; a `ScriptError` from a nested `Value::call` is thrown again as that very PHP exception. `class_name()` of a
`ScriptError` is the PHP class, its backtrace `getTraceAsString()`'s lines, and a source that does not parse is a
`SyntaxError`.

**One runtime per process.** phpfe's runtime keeps its state in globals: one `Context` at a time can use `"php"` (a second
is refused with `Error` while the first lives). What a context declares, its scripts' functions, classes, constants and global
variables and the host's bindings, is forgotten when it ends (`phprt_world_reset`), so the next context starts afresh and may
declare the same names. The runtime frees no object (`phprt.h`): a registered C++ object that entered PHP is released when the
context ends, not when the script drops it. Each `eval` keeps its interpreted module for the life of the process (the runtime
holds its functions) and takes one of the interpreter's 2048 C trampolines, so a process can run about 2000 evaluations.

`tests/poly/host.cpp`'s `php_tests()` (78 checks) and `capi.c`'s PHP snippets cover the above.

## CMake

`nfcpoly_cmake.cpp` runs CMake code on nfcast-cmake (`nfcast-cmake.md`), one `nfcast::cmake::State` per context
(`cmake_state(ctx)` in `nfcpoly_cmake.hpp` gives it, for its tasks, properties and host commands). Every CMake value is a
string, so the binding follows CMake's conventions:

| C++ | CMake |
| --- | --- |
| `eval("cmake", code)` | the commands run in the top directory scope (what they set stays for the next eval); the value is what `return(PROPAGATE ...)` sends: nil for nothing, the value for one variable, a map for several. Code that is not commands is one argument list, evaluated: `"${A}-${B}"` |
| values to CMake | text: `TRUE`/`FALSE`, decimal numbers, arrays as lists (a `;` in an element as `\;`); maps are refused (`ConversionError`) |
| values from CMake | strings; a list is its `;`-joined text, and `as<std::vector<T>>` splits it |
| `bind_fn("f", ...)` | the command `f(<out-var> args...)`: the first argument names the variable that gets the result (none for a `void` function). Arguments convert to the parameter types; a trailing `std::vector` parameter takes the rest of the arguments |
| `set("x", v)`, `bind("n", var)` | the variable `${x}`; a bound variable is live (`def_live`), read-only when the binding is |
| `def_class<T>("T")` | `T(<out-var> args...)` constructs; the object is a handle string `nfcpoly:T:N`. `nfcpoly(CALL out obj method args...)`, `nfcpoly(GET out obj prop)`, `nfcpoly(SET obj prop value)`, `nfcpoly(CLASS out obj)`, `nfcpoly(RELEASE obj...)` |
| another language | `nfcpoly(EVAL out language code)` |
| `Value::call(name)` | on a string: the command `name`; on an object handle: its method |

A bound function is a host command to the dependency graph (nfcast-cmake.md, "The dependency graph"): it waits until the
commands before it are done, and the processes of the script run beside one another where their files allow. A script error is
a `ScriptError` of class `CMakeError` (a parse error a `SyntaxError`). A C++ exception thrown by a bound function comes back
unchanged. `tests/poly/cmake.cpp` checks all of this (33 checks; the `TEST_AST` build adds the other languages in one context).

## Lifetime

- Objects bound by reference must outlive their use in scripts, as with `nfceval`. Closing a `Context` finalizes the objects the
  scripts still own.
- A `Value` roots its script value (`mrbbc_gc_register`, `luaL_ref`, a Python reference, a JavaScript reference count, a Go `any` held by the bridge); `eval` and
  `Value::call` restore the GC arena, so a host loop does not grow it (`tests/poly/host.cpp`: 3000 iterations per language).
- Garbage collection: Ruby `GC.start` (the backend defines it: the runtime's `GC` has only `stat`), Lua and ast `collectgarbage()`, Python reference counting (`gc.collect()` for cycles) release the
  script-owned C++ objects (`Vec3::live` in the test). JavaScript: reference counting releases an object as soon as nothing
  refers to it, and `JS_RunGC` collects cycles (the test binds it as `js_gc()` with the raw access). Go: a wrapper holds a `*nfc.Obj`; when the Go collector finds it dead (a
  finalizer, and a table of weak pointers that `nfc.GC()` / `go_collect(ctx)` sweep after a full collection) the id is queued, and the host
  drops its reference at the next boundary, on the host thread (the end of the evaluation, or the next callback). With `nfc.GC()` that
  is exact for what Go no longer references (`tests/poly/host.cpp`, "the script's GC", and "host objects and the collector"), so the
  shared test passes without waiting; without it the release happens when Go's collector runs. `nfc.GC()` is held to that: it stops
  the collector from starting another cycle while it works (`debug.SetGCPercent(-1)` and no memory limit, under a mutex; a weak pointer
  is cleared when its span is swept, and `runtime.GC` returns before the sweep is complete if a second cycle began), runs at least two
  full passes (a `sync.Pool` keeps what it holds for one more cycle) and goes on while a pass still finds dead wrappers, at most four.
  `nfc.FinalizersOff(true)` silences the finalizers of the wrappers (a test knob): then only the sweep releases anything, which is how
  the tests check the sweep itself (below). What the interpreter still refers to
  keeps its object alive: the temporaries of a top-level `var x = NewVec3()` or `x := NewVec3()` stay in yaegi's top-level frame
  until a later evaluation reuses the slot (observed, untested), so the code that creates and drops objects belongs in a function, or
  in a statement that declares nothing (those run inside the function `nfc_run`, which is what the tests do).
- QuickJS `assert`s that no object is left when a runtime closes (it is built with asserts on, so a leak is an abort and not a
  silent one). The backend frees every `JSValue` it holds when a Context closes: the handles are orphaned first (`Impl::~Impl`),
  and their values are freed only when the interpreter closes, because freeing a value can run the finalizer of a script-owned
  C++ object whose destructor drops another handle while the list of handles is being walked (tested: a C++ object that holds a
  `Value`; freeing the values at once crashes that test). A `JSValue` that the host got through the raw API (`js_value`) has to be
  freed before the Context is destroyed (untested).
- A closed `Context` gives its Go interpreter (about 1 MB) back: the finalizer of a wrapper names the interpreter by number and
  looks it up in a registry, because a finalizer that referred to the interpreter would make a cycle through the runtime's own
  tables and keep every closed interpreter that held a host object alive for good (found by measuring: 1.2 MB of resident memory per
  context, 60 MB for 50 contexts; `tests/poly/host.cpp`, "host objects and the collector", creates 60 contexts that keep an object and
  checks the process grew by less than 30 MB, and the mutation check below fails it).

## Limitations

None of these is covered by a test unless stated.

- No sandbox and no time limit: a script runs in the host process and can loop forever. Not thread safe: one `Context` per
  thread. Python is one interpreter per process (contexts have separate globals but share modules and `sys`).
- Everything crossing the boundary is copied through the neutral `Var` (strings, arrays and maps twice), except registered objects,
  which are shared (a `Json` document is one); this is an embedding API, not
  a fast path.
- Constness is not enforced for scripts; inheritance is not tracked (a `Derived` is not accepted as a `Base`); a wrapper returned
  for `T&` is a new script object on every call. Only a Ruby or a JavaScript script can subclass a bound class.
- A bound function that throws a pointer to a non-const object is taken for the interpreter's own throw and passes through
  (Lua; Ruby, Python and JavaScript make a `HostError` of it).
- Ruby: one runtime. The process has one nfcast-rb `World` (one runtime, one heap): the classes, methods, constants and globals
  that scripts define are shared by every `Context`, as they are by every language of one `Context` in GraalVM. What a `Context`
  declares (bound functions, values, variables and classes) dispatches to that `Context`, and raises `NoMethodError` once it is
  closed. A top-level local is a `Context`'s own: the backend keeps it in a hidden global (`$__nfcpoly<serial>_<name>`) that the
  snippet reads before it runs and writes back in an `ensure` (the names come from a scan of the source for assignments at the
  top level). Closing a `Context` sets to nil the globals its scripts assigned that no other open `Context`'s scripts assigned,
  and runs a collection, which finalizes the host objects only those held; with upstream mruby each `Context` had its own
  interpreter and closing it freed everything.
- Ruby: the collector is conservative (it scans the C stack, `MRBBC_GC_CONSERVATIVE`), since the host's C++ holds values in its
  locals across calls into the runtime. A stale word on the stack can keep an object alive; the engine clears 256 KiB of the
  stack below it before each run, which the lifetime checks need. Not every snippet can run: what the lowering refuses is a
  `ScriptError` from `eval` (`mrbbc-pathb.md`, "Deviations from mruby"), and every new snippet runs two programs (above). The interpreter's
  trampolines are shared by every module (`nfcast-rb.md`): the engine is built with 8192, about 2000 different snippets a
  process; past them the process aborts (2048 gave out after about 510 snippets in a scratch test).
- Re-entrancy (a bound function that evaluates script code itself) is tested for one level of plain code in each language
  (JavaScript also 40 levels deep); deeper nesting is not. Ruby `Fiber`s are untested; Lua coroutines are tested.
- JavaScript: no sandbox (QuickJS has an interrupt handler and a memory limit; neither is wired), no modules, no timers, no
  `console`, no `Intl`; a script can read the clock (`Date.now()`, `performance`), and `Atomics.wait` is refused (`TypeError`: it
  would hang the host thread; tested). The native stack allowed to a script is QuickJS's 1 MiB, re-measured at each outermost
  call into JavaScript so that the host may call from any depth (the re-measuring is untested); runaway recursion is a
  `RangeError`, not a crash (tested). Arrays longer than 2^24 elements refuse the deep copy (tested). Unhandled promise
  rejections are silent. The `Atomics` operations give the right results for every element size on both back ends (tested); that
  they are atomic between threads is untested (nothing here runs a second thread).
- Path B (`NFCXX_PATH=b`) was not tried. The Python backend needs the development files of CPython and is skipped without them.
- Go (`tests/poly/host.cpp` covers the supported forms; the rest is stated as untested):
  - A panic that nothing in a script's goroutine recovers ends the process when the goroutine is not started by a guarded `go`
    statement: `time.AfterFunc` and `context.AfterFunc` start theirs in the runtime, and a refused builtin `go` is not started
    (`nfc.Go` is the guarded way to start one that reports to the script, "Threads and goroutines"). A host function called from a goroutine panics with
    a `GoroutineError` the goroutine can recover; it is never run.
  - yaegi is an interpreter and its coverage of Go has gaps (the list in "Speed and coverage gaps"); compile errors of every kind
    are `SyntaxError`; script-defined error types lose their methods across a panic (`recover()` itself gives the plain value since the
    bridge wraps it).
  - `Value::call` works on function values, methods of compiled types (`strings.Builder`) and host objects (by their Go names),
    not on methods of types the script defines.
  - Bound variables are synchronized at the boundaries only; a write to a read-only one is noticed at the next boundary; goroutines
    that touch a bound variable race with the synchronization. Integers are `int` and `uint` in Go whatever their C++ width
    (checked by the host at the boundary); `float` is `float64`; strings are bytes.
  - An object passed to `Value::call` that the call rejects (an object where an `int` is wanted) stays in the host's table until the
    `Context` closes (observed in the code, not tested). The temporaries of a top-level `var x = NewVec3()` keep that object alive
    until yaegi reuses the slot (observed, untested).
  - The library is about 30 MB and links the whole of yaegi's stdlib symbol table whatever the whitelist (the whitelist is what the
    interpreter is given, not what is linked); building it needs Go >= 1.24, cgo and, once, the module proxy; the Go runtime starts
    its threads when a program that links the backend starts, and stays for the life of the process. A `Context` closes its
    interpreter, but goroutines it started keep running (and keep its memory) until the process ends (untested).
  - Every `eval` compiles, and yaegi keeps part of what it compiles: about 0.7 kB of heap per evaluation stays (the function that
    wraps the statements), so a host that evaluates millions of small sources in one `Context` grows; define a function once and
    call it (`Value::call`, 6 us). To get that low the backend empties two lists of yaegi v0.16.1 that only its debugger reads
    (`Interpreter.roots` and the `child` list of the package scopes; 12 kB and 6 kB an evaluation otherwise) through `reflect` and
    `unsafe`, because they are unexported: another yaegi version has other fields, and the code then leaves them alone (memory then
    grows by that much; untested for another version). A statement that declares a variable (`x := f()`) runs at yaegi's top level
    and takes slots of its global frame for good, and the frame is copied whenever it grows, so the cost of an evaluation grows
    with the number of declarations made so far (measured in a scratch test, not tested: 12000 evaluations of `x := fmt.Sprint(1)`
    took 5.6 s against 0.7 s for 12000 of `1 + 1`).
  - `fmt.Print*` and `println` write to the process's standard output; a script cannot capture or redirect them from the host side.
  - Under AddressSanitizer the Go-only host is clean on the gcc backend (Path B is blocked, see asan-go.sh) (`tests/poly/asan-go.sh`); valgrind needs the suppression
    file and is much weaker (below).
- Not done: compile-time embedding of scripts (the lowered IR in the executable, as `pathb-ptx-emit --embed` does for GPU
  images), and a general fix for `volatile` in EDG's C on the qbe back end (`qbe-prep` handles it for C inputs only, which is
  why Lua was patched).
- `setup-poly-lua.sh` and `setup-poly-js.sh` fetch Lua and QuickJS-NG from GitHub at their pins, like `run_lua.sh`;
  `setup-poly-rb.sh` downloads nothing (Onigmo is the runtime's, `tests/mrbbc/runtime/onigmo.sh`), and Ruby needs `ruby` with Prism
  1.9.0 whenever a script is compiled; `setup-poly-astro.sh` fetches ko1/astro and needs `ruby` for ASTroGen on every build.
- PHP: one `Context` at a time; objects are released when the context ends; about 2000 evaluations a process; a host class
  cannot be subclassed in PHP (untested); the runtime's PHP preludes (SPL's `ArrayIterator`, Reflection, DateTime, ...) are
  not loaded, so only what phprt has in C is there; an uncaught `exit()` or a fatal error of the runtime (a class declared
  twice in a script) ends the process, as in a compiled PHP program; output (`echo`) goes to the process's stdout.
- astro: no registered classes, 63-bit integers, no `...` expansion, one `Context` at a time, no bound-function arity count; see
  "astro: ASTro's luastro". luastro is a young sample: besides the `pcall` crash above, `f(x) ~= nil` on a multiple-result call
  returned the call's count instead of a boolean until the shim stopped reading `ret_info` after a call (the shim now takes the
  first result from `lua_call`'s return value).

## Checks run

The Ruby backend on nfcast-rb (`nfcpoly_rb.cpp`) replaced the one on upstream mruby (`nfcpoly_mruby.cpp`, removed with
`scripts/setup-poly.sh` and `scripts/mruby-rt-config.rb`). Before the removal both ran `tests/poly/run.sh` with
`POLY_LANGS=ruby` on gcc and Path B: the same counts, 128 checks of `host.cpp` and 27 of `ops.cpp` per back end, all passed, with
`host.cpp` unchanged but for the header it includes (the counts of the earlier paragraphs are from mruby). The checks the
new backend first failed, each fixed in it: top-level locals that did not persist (one module per snippet), `GC.start`
(missing), the release of script-owned objects (stale words on the scanned stack; globals of a closed `Context`), and the abort of
a `longjmp` over the trampoline (above). `tests/ffi/run.sh`'s Ruby part (`lib.call(...)` of an `FfiLibrary`) found that the
runtime's `x.call` reached only block values; it now runs a native `call` too (21 of 21 per back end, with Python). `tests/uop/run_poly.sh` found `class_name()` of a Range
answered `Object` (the layer's `mrb_obj_classname` knows only its own classes); it is now Ruby's `class`.

`tests/poly/run.sh` on both back ends with all six languages (the host prints how many checks it ran: 1225; JavaScript alone 321, Go alone 337),
8 repeated runs of each binary, each binary under valgrind (`PYTHONMALLOC=malloc valgrind -q --error-exitcode=9`, no errors
reported), the setjmp control build described above, and mutation checks on scratch copies of the backends: dropping the
interpreter pass-through in the Ruby or Lua trampoline, losing script error identity in Python, or leaking the ownership record in
the Ruby or Lua wrappers each fail the checks written for it. The same for the ast backend: dropping the pass-through of
`nfcast::Thrown` in its trampoline, losing script error identity, and not counting the ownership of a wrapped object each fail (the
engine's own mutation checks are in `ast.md`). For JavaScript (gcc back end; three of them again on qbe): dropping
the identity of a rethrown script error (3 checks fail), not rethrowing the host exception (the test ends on an uncaught
`HostError`), not releasing the ownership record in the class finalizer (46 fail), not freeing the values of orphaned handles
(QuickJS's `assert` in `JS_FreeRuntime` aborts), freeing them at once in `orphan` (crash in the check with a C++ object that holds
a `Value`), running promise jobs inside a nested call or a nested eval (2 and 1 fail), the integer rule for whole doubles (3 fail),
the read-only setter (1 fails, then an uncaught `ConversionError`), and the lone surrogate rule (2 fail) are each noticed; a
trampoline that does not catch `std::exception` makes the C++ exception unwind through QuickJS frames and ends in the same
`assert`. The host with JavaScript only was also run under `valgrind --leak-check=full`: the only losses are the `ClassInfo`
objects that the core never frees on purpose (`nfcpoly.cpp`, `Impl::classes`), none from QuickJS or the backend.

For Go (before it met JavaScript and `ast` in one binary): `tests/poly/run.sh` with ruby, lua, python and go gave 697 checks, the
Ruby/Lua/Python binary (`POLY_LANGS="ruby lua python"`) 409, which is the count before Go was added, so the Go edits of the shared checks
changed nothing for the other three, and the Go-only binary (`POLY_LANGS=go`) 284 at the time (the shared checks written through the `Lg` builders, and `go_tests()`; 318 after the hardening below, and 322 with the two lost-release checks of the collector section, which added 34 and changed no shared check, so the six-language binary went from 1172 to 1206, and to 1210 with those checks). Repeated runs of the built host
binaries (`POLY_OUT=DIR`): 25 of each back end's Go-only binary and 10 of each back end's four-language binary, all passed, on a machine
that was busy with other builds. The Ruby/Lua/Python binary under valgrind (`PYTHONMALLOC=malloc valgrind -q --error-exitcode=9`) on
the final code, once per back end, no errors reported (8 repeated runs per back end on an earlier state of the change). The setjmp
control build described above, and the mutation checks on scratch copies of the Ruby, Lua and Python backends (dropping the interpreter
pass-through in the Ruby or Lua trampoline, losing script error identity in Python, leaking the ownership record in the Ruby or Lua
wrappers: each fails the checks written for it), were done before Go was added and not repeated.

For Go, mutation checks on scratch copies of the backend or of the module (`tests/poly/host.cpp` built with `-DTEST_GO` against the modified
`nfcpoly_go.cpp`, or against a library built from the modified module; gcc back end; `no_catch_host` and the finalizer change also on qbe, same result).
Each row is a change that was made and what the tests then did:

| change | result |
| --- | --- |
| no handlers in `host_cb` and `host_dispatch` | the exception unwinds into Go frames: the host test ends in the `uncaught exception` handler of `main`, return code 2 |
| no handlers in `host_dispatch` only | the last `catch (...)` of `host_cb` keeps the process alive but the exception's class and message are lost: the host-exception checks fail |
| no rethrow of the host exception at the boundary | the exception reaches the host as a `ScriptError`; the test ends in `uncaught exception: HostError`, return code 2 |
| no re-raise of a nested script error (on either side) | the destructor check, `same()` and the two-frame check fail |
| no release of dropped wrappers on the host side | 9 collector checks fail |
| the interpreter's objects are leaked at `Context` close instead of released | the shared "released at close" check fails |
| no push of the live variables to Go | the test ends in an uncaught `ReadOnlyError` |
| no keepalive of a host object while the script holds it | the test ends in an uncaught `TypeError` ("already released") |
| the `reflect.Value` of a recovered panic is not unwrapped | the class and message checks fail |
| the statements run at yaegi's top level, not in `nfc_run` | 7 collector checks fail |
| `func main` is not refused | the "main would run again" check fails |
| the finalizer of a wrapper refers to the interpreter | the closed-`Context` memory check fails (the test is the one that found the leak) |
| the thread check of the Go side removed, or that of the host side removed | nothing fails: either one alone refuses the call (both are kept deliberately) |
| both thread checks removed | the goroutine checks fail |
| no weak-pointer sweep in `nfc.GC()` (`sweepDead` finds the dead wrappers but queues nothing) | **6 checks fail in every run, 200 of 200** (`tests/poly/stress-go.sh`-style loop against the modified library): the "host objects and the collector" scenario runs a second time with `nfc.FinalizersOff(true)`, so only the sweep can release the objects. Before that pass existed this mutation was not deterministic (the finalizer goroutine usually released the objects in time: it passed in the last run and failed 4 of 20 earlier ones), which is the flakiness this row used to record |
| `recover()` is not wrapped in `nfc.Unwrap` (`rewriteRecover` returns the text as it is) | the first `recover().(string)` check fails, and the next one ends the test in an uncaught exception (`reflect: Method on nil interface value`) |
| `nfc.Go` does not recover | the in-process check ends the process with Go's fatal panic (the child-process check of the goroutine test would also fail: it expects the guarded child to run on) |
| the rewrite of `go` statements is disabled (`rewriteGo` returns the text as it is; `lib/poly/go/gostmt.go`) | the child-process checks of the literal, named, method, variadic and nested go statements end with a fatal panic, and the refusal checks of `go close(...)` and `go println(...)` find no SyntaxError (qbe, a private library built from a scratch copy: `POLY_LANGS=go`, the Go suite fails on exactly those checks) |
| `go_collect` runs one pass and no sweep when a second collection began (the old `nfc.GC()`: `debug.FreeOSMemory()`, then the sweep) | passes: not distinguishable by the tests, see "The exact collector" |

### The exact collector

`nfc.GC()` (`go_collect(ctx)`) has to release, before the evaluation that called it returns, every host object whose wrapper the
script dropped. Two things release a wrapper's object: its finalizer (on the runtime's finalizer goroutine, at a time nobody
controls) and the sweep of the weak pointers that `nfc.GC()` makes after a full collection (`sweepDead`, `lib/poly/go/interp.go`).
The sweep is what makes the call exact, and the check of it was flaky because the finalizer usually released everything first: a
copy of the library without the sweep passed the suite in most runs and failed it in 4 of 20 (the old row of the mutation table).

- Cause of the flaky check: the check could not tell the sweep from the finalizers. Fixed by `nfc.FinalizersOff(true)`, a knob that
  makes the finalizers release nothing, and by running the whole collector scenario of `go_tests()` a second time with it on
  (`NFC_GO_REPS=N` repeats each pass N times in one process). With it on, the library without the sweep fails 6 checks in every run
  (200 of 200 runs), and the real library passes.
- The rarer failure of the collector check (`Vec3::live != base` after the last `echo` loop, seen once in about 14,300 in-process
  repetitions with both release paths on) is not reproduced, and its cause is not established. Measured on this change, with
  the echo loop and its `go_collect` repeated in one process (`NFC_GO_ECHO=N`; `NFC_GO_BG=1` adds the allocating script goroutine;
  the 300 and 3000 iterations ran a copy of the host that loops only that check): 300 and 3000 iterations, 0 failures; 1500 with the
  goroutine, so that collections run during the loop, 0 failures; 200 with `GOGC=5` and the goroutine, 0 failures (three longer `GOGC=5` runs were stopped by hand after about five
  minutes each, with no failure line printed, so they are not a completed count). Checked against the Go 1.24
  runtime and yaegi v0.16.1 sources, the mechanisms that would leave a dead wrapper alive, or release it late, do not hold for
  `nfc.GC()`: (a) `runtime.GC` returns before the sweep of its cycle is done only when another cycle began meanwhile
  (`runtime/mgc.go`), and `nfc.GC()` holds the collector off (GC percent -1, no memory limit); a weak handle and the finalizer of the
  same object are handled in the same sweep step (`freeSpecial`, `runtime/mgcsweep.go`), so after `runtime.GC` returns a dead wrapper
  has its weak pointer cleared and its id queued by `sweepDead`, or it is still reachable; (b) `sync.Pool`: `reflect` clears a call
  frame before it puts it back (`reflect/value.go`), and yaegi allocates a frame per call without a pool (`interp/interp.go`); (c) a
  finalizer is queued in the same sweep step that clears its wrapper's weak pointer, so the sweep sees every wrapper a finalizer
  queues. One root was found and is harmless here: the finalizer
  goroutine's `runfinq` passes the object in its register area (`regs`, `runtime/mfinal.go`), so the last object finalized stays in
  memory until the next finalizer runs; its release was queued by the finalizer, so the host object is released. What is left is a
  root that keeps a wrapper reachable through the whole collection, and no source above shows one.
- Two paths that lost release ids were found while checking this (deterministic, and covered by two checks of
  `tests/poly/host.cpp`, "host objects and the collector"): (1) a call whose message writes a read-only variable failed with
  ReadOnlyError, and the host returned before reading the release list that follows the writes, so the host kept those objects;
  (2) a call from a goroutine the script started: the Go side took the release queue into the message, and the host refused the
  message (`hostThread`) without reading it. Fixed: `host_dispatch` reads the whole message before it raises a write error, and
  `writeMeta` returns an undo that puts the releases back and unmarks the variables when the host refuses. Neither path is taken by
  the echo-loop check (it sends no refused message), so they do not explain the rare failure.
- Stress: `tests/poly/stress-go.sh [N]` builds the Go-only host and runs it N times per back end (default 200, `JOBS=4` at a time).
  Result on this change: 200 runs of each back end's binary, 4 at a time: 0 failed on qbe, 0 failed on gcc. The mutation result recorded earlier (the same 200
  runs of the qbe binary against the library without the sweep: 200 failed, 6 checks each) was not repeated for this change.

### Sanitizers and valgrind

AddressSanitizer works with the Go backend, on the gcc backend (Path B: blocked, see asan-go.sh), and gives a clean run: `tests/poly/asan-go.sh` builds the Go-only host
with `nfcxx -fsanitize=address` (gcc: gcc's instrumentation of the C that EDG generates; qbe: cproc's checks of every load and store,
`asan.md`) and links the uninstrumented `libnfcgo.so`; it runs all the checks, and LeakSanitizer finds nothing at exit. (CI runs it
after `tests/poly/run.sh`.) What this covers and what it does not:

- What works: libasan is the first library in the process, so its `malloc` is the one `C.malloc` in cgo calls: the replies that Go
  hands to the host are ASan blocks, and a read past one, a write past the buffer the host allocates for a reply, or a reply nobody
  frees is found. The Go runtime does not mind: it starts its threads, installs its signal handlers and runs the whole suite
  with libasan loaded (nothing needed beyond `detect_leaks=1`; that the two coexist was found by trying, not by reading either one).
- What is not instrumented: the Go runtime and yaegi themselves (Go code; a Go build with `-asan` would need the whole library and
  cgo's `-asan` mode, not tried), and EDG's runtime library (`asan.md`, "Limits").
- Not clean without a suppression: nfcpoly's core keeps the table of registered classes for the life of the process on purpose
  (`Impl::classes`, "never freed"), so LeakSanitizer reports 164 allocations (12816 bytes) from `declare_class` and the `ClassBuilder`
  calls that hang off it. `tests/poly/lsan.supp` suppresses `declare_class`; the rest of the report is then empty. All of it
  was from the core: not one block from `GoLang` or the Go library.
- The signal is real (mutated copies of `nfcpoly_go.cpp`): without the `std::free(out)` of the reply in `go()`, LeakSanitizer
  reports 163,259 bytes in 6,587 blocks allocated in cgo's `_Cfunc__Cmalloc` (gcc); with the reply buffer of `host_cb`
  allocated 2 bytes short (`reply.b.size() - 1`), ASan reports a `heap-buffer-overflow` in `memcpy` from `host_dispatch`, on gcc and
  on qbe. The sanitizers are not run on the six-language binary; the Go-only one is the subject.

valgrind is much weaker. The Go runtime switches and copies goroutine stacks, which valgrind's stack-switch heuristics cannot
follow ("client switching stacks?"), and the collector reads memory it has not initialised, so an unfiltered run reports 3,800 to
6,100 errors (two earlier runs) and millions of reports are matched by the file. `tests/poly/valgrind-go.supp` and
`tests/poly/valgrind-go.sh` (by hand, 5-8 minutes per back end; `NFCXX_BACKEND=gcc|qbe`) give a run with a meaningful signal: the
rules drop an error kind (`Cond`, `Value*`, `Addr*`) only when its innermost frame is in `libnfcgo.so`; the `Addr*` errors whose
innermost frame is one of the host's functions that read memory Go owns (`host_cb`, `host_dispatch`, `GoLang::decode`, the `Rd`
reader: every such access to a Go stack or heap block is reported as "invalid ... in a rw- anonymous segment", whatever the code
does); the uses of "uninitialised" bytes that Go wrote, in any stack that passes through the reply parser (`read_meta`, `decode`) or the
two callbacks; the class table of the core; and the thread-local storage of the Go runtime's threads. What is left is a leak
of a block that C or C++ code, or cgo's `C.malloc`, allocated (Go allocates with `mmap`, so a leak report is never Go's), a bad or
mismatched free, and an invalid access by any C++ code that is not one of those functions. It cannot see a read past the end of a
buffer inside the suppressed functions: ASan does. Results: `NFCXX_BACKEND=gcc tests/poly/valgrind-go.sh` and the same with `qbe` run all 322 checks and report
0 errors (3.6 to 5.0 million reports matched by the file). The two mutated copies above are both found: no `free` of the reply gives
`definitely lost: 161,910 bytes in 6,587 blocks` (allocated in `_Cfunc__Cmalloc`, 51 errors, exit 9), and the short reply buffer an
`Invalid write of size 1` in `memmove` from `host_dispatch` (exit 9).


