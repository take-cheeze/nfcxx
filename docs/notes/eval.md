# nfceval: evaluating C++ at run time with bound host objects

`lib/eval/nfceval.hpp` + `nfceval.cpp` let a program compiled with nfcxx evaluate C++ source text while it runs,
with named host objects and functions visible to the snippet:

```cpp
#include "nfceval.hpp"
#include "vec3.hpp"                                   // the user's own types

nfceval::Engine eng;                                  // finds nfcxx and a cache directory
eng.include("vec3.hpp");                              // snippets need the declarations of bound types
eng.add_flag("-I/path/to/headers");
int counter = 0; Vec3 pos{1, 2, 3};
eng.bind("counter", counter);                         // the snippet sees `int& counter`
eng.bind("pos", pos);                                 // ... and `Vec3& pos`
eng.bind_fn("scale", &scale);                         // `double scale(double)`; lambdas (also capturing) work
eng.bind_method("Vec3_len2", &Vec3::len2);            // `double Vec3_len2(const Vec3&)`
int r    = eng.eval<int>("counter += 2; return counter * pos.x;");
double d = eng.eval<double>("scale(pos.y)");          // a bare expression is wrapped as `return (expr);`
eng.eval_void("pos.x = 42;");
```

Build the host with `nfcxx -I lib/eval -rdynamic host.cpp` (see "Linking the host" below). Tests: `tests/eval/run.sh`
(both backends, wired into CI; with Path B also the jit route, see "In process").

Finding the driver, hashing a source, the per-user cache directory, running the driver in a child process and `dlopen` are in
`lib/eval/nfceval_build.hpp` (header only, no exceptions); the tier of `lib/ast` (`ast.md`) uses the same functions.

## Mechanism

1. `Engine::generate` writes one translation unit: default includes (`<new> <exception> <stdexcept> <string>
   <cstdio> <cstdlib> <cstring> <cmath> <type_traits>`), the user prelude, one file-scope function per bound
   function, and `static R nfceval_body(void* const* t)` whose first lines declare each bound object as a reference
   (`typedef T nfceval_T_x; nfceval_T_x& x = *static_cast<nfceval_T_x*>(t[i]);`) followed by the snippet. An
   `extern "C" int nfceval_entry(table, result, err, errlen)` calls the body inside `try`, constructs the result in
   host-provided storage, and turns an exception into a status plus message.
2. Object addresses and function thunks are **not** in the source: the host passes them in a table of `void*` on every
   call. So the source (hence the cache key) depends only on the bound names, types, prelude and snippet; the same
   snippet with a different object of the same type is a cache hit. Rebinding a name to another type changes the
   source and recompiles.
3. The source is hashed (two FNV-1a 64 passes, 32 hex digits, plus driver path, extra flags and `NFCXX_BACKEND`) and
   compiled as `nfcxx -shared [flags] <cache>/nfceval-<hash>.cpp -o <hash>.so.tmp` (stdout and stderr to a file),
   then renamed into place. An existing `.so` is just loaded: a second `Engine`, or a second run of the program,
   does not compile.
4. `dlopen(RTLD_NOW | RTLD_LOCAL)` once per distinct source per engine; handles stay open until the destructor
   `dlclose`s them. `nfceval_entry` is looked up with `dlsym`.
5. An engine remembers the hash of each snippet by its text and result type until a binding's declaration, the prelude, a flag, the
   driver or the route changes, so a further `eval` of a loaded snippet neither writes the source nor hashes it (50 thousand
   instructions of the 53 thousand that such an `eval` of `x * 2 + 1` took). Binding another object of the same type keeps it.
6. Bound functions are called through `R (*thunk)(void* state, A...)` pointers with the argument types spelled in the
   source; the host side of the thunk calls the stored callable (a heap copy kept by the engine).

Type names come from `__PRETTY_FUNCTION__` (`T = ...`), which the front end prints in GCC form, for example
`std::__cxx11::basic_string<char, std::char_traits<char>, std::allocator<char>>`; that is a valid spelling in the
snippet. `bind(name, obj, "spelling")` and `eval<R>(code, "spelling")` override it.

## Snippet forms

- Statements with `return`: used as the function body.
- No `return` and the last top-level statement is an expression without `;` (`"a + b"`, `"x = 3; x * 2"`): that
  expression becomes `return (expr);`. A snippet ending in `;` or `}` is statements only; for `eval<R>` with
  `R != void` that throws `RuntimeError("snippet did not return a value")`. For `eval_void` a trailing `;` is added
  when missing.
- Line numbers are preserved: the snippet starts at `#line 1 "snippet"`. The compiler (EDG) reports `"snippet",
  line 2: error: ...`, so those numbers are lines of the text given to `eval`. Errors in the generated
  scaffolding or the prelude name the generated file in the cache directory (kept for inspection).

## Errors

- `nfceval::CompileError` (derives `Error`, `std::runtime_error`): the snippet did not compile; `what()` is
  `nfceval: compile failed (driver exit N)` plus the compiler's stderr. Also used for a compile timeout.
- `nfceval::Error`: the driver cannot be run, cache directory problems, `dlopen` failure, unspellable types, bad names.
- `nfceval::RuntimeError`: the snippet threw. nfcxx's exceptions are EDG's runtime (setjmp-based, one EH stack per
  shared object), not the host's: an exception cannot unwind across the host/snippet boundary. The generated entry
  function catches inside the snippet's object (`std::exception` and `...`), copies `what()` (or
  `"unknown exception"`) and the host rethrows it as `RuntimeError`. The original exception type and object are
  lost. Throwing from a *bound host function* works the other way round: it is thrown in the host runtime and
  is expected to unwind to the nearest host handler without running the snippet's destructors (untested);
  avoid it, or catch inside the bound function.
- Exceptions raised by libstdc++ itself (`std::string::at`, `vector::at`, ...) inside a snippet are thrown by the EH shim linked into
  the *host* executable (`eh-shim.md`; the host is built with `-rdynamic`, so the snippet binds to the host's runtime and shim): the
  snippet's own `catch` sees them, or, uncaught in the snippet, the entry function turns them into a `RuntimeError` with the
  library's message (`tests/eval/host.cpp`). Before the shim they ended in `terminate`. Build the host with `nfcxx` (it links the shim).

## Configuration

| what | how | default |
|---|---|---|
| driver | `set_driver`, env `NFCXX`, `-DNFCEVAL_DEFAULT_DRIVER="path"`, `<repo>/nfcxx` found from `__FILE__`, `nfcxx` on PATH | in that order |
| cache dir | `set_cache_dir`, env `NFCEVAL_CACHE` | `$TMPDIR` (or `/tmp`)`/nfceval-cache-<uid>`, mode 0700 |
| backend | environment `NFCXX_BACKEND=gcc|pathb`, or `add_flag("--backend=gcc")` | the driver's default (pathb) |
| flags | `add_flag("-I...")`, `-D...`, ... | none |
| compile timeout | `set_compile_timeout(seconds)`, 0 disables | 300 s, the compiler's process group is killed |
| route | `set_route(Engine::Route::jit)`, env `NFCEVAL_JIT=pathb` | `shared_object` (`nfcxx -shared` + `dlopen`) |
| adaptive jit | `set_jit_adapt(period, size)`, env `NFCEVAL_JIT_ADAPT=1` (or `=PERIOD`, `=PERIOD,SIZE`) | off; 1000 and 64 when on ("Adaptive") |
| the JIT's library | `set_jit_lib`, env `NFCEVAL_JIT_LIB`, `-DNFCEVAL_JIT_DEFAULT_LIB="path"`, `<repo>/build/pathb-jit/libpathb-jit.so`, `libpathb-jit.so` | in that order; `-DNFCEVAL_JIT_STATIC` links it instead |

`#include "x.hpp"` in a prelude is resolved against the generated file's directory (the cache) and the `-I` flags,
so give `add_flag("-I<dir>")` or an absolute path. The cache directory must be owned by the user and not group/world
writable (shared objects in it are executed); otherwise the engine refuses to use it. The cache is never cleaned;
delete it freely (not while another process is compiling).

## Linking the host

- **Out-of-line members** of bound types (and any host function the snippet names without a binding) are resolved by
  the dynamic linker against the host executable, so link it with `-rdynamic` (`nfcxx -rdynamic ...`). Inline
  members need nothing. `bind_method`/`bind_fn` avoid the requirement: they pass the member through a thunk.
- With glibc older than 2.34 add `-ldl` (nfcxx's driver cannot currently find `libdl.so` for `-ldl`; use a newer glibc).
- The library is an ordinary second translation unit: compile `nfceval.cpp` together with the host
  (`nfcxx -I lib/eval -rdynamic host.cpp lib/eval/nfceval.cpp -o host`) or as an object (`nfcxx -c`) linked later.
  Several nfcxx-compiled objects that use libstdc++ templates such as `std::string` link, see `multi-tu.md`
  (this used to fail with duplicate `std::allocator<char>` members on gcc and `__cmp_cat_id` on qbe, so the
  library had to be `#include`d into the host's single translation unit; that still works and is tested by
  `tests/eval/host_single.cpp`).
- Host and snippet must be built by the same compiler and flags (same backend, same EDG, same libstdc++ headers):
  they exchange `std::string`, class objects and function pointers directly. Run the engine with the same
  `NFCXX_BACKEND` as the host was built with; an extra `--backend=` flag selects another but only works for types
  whose layout and calling convention do not differ (they do not today, both backends emit the same C, but this is
  not guaranteed).

## `nfcxx -shared`

Added to the driver for this library: `-shared` (implies `-fPIC`), `-fPIC`/`-fpic`, `-rdynamic`. `-fPIC` and
`-rdynamic` are given to the C compiler step and the link as `--c_to_obj_option`; `-shared` is given to the link
through `EDG_OBJ_TO_EXEC_DEFAULT_OPTIONS` (which replaces the options eccp uses for its link command). QBE output is
position independent already (`-fPIC` is ignored by `scripts/qbe-cc`). C-only inputs work as well
(`nfcxx -shared a.c -o a.so`). EDG's runtime (`__throw`, `__curr_eh_stack_entry`, ...) is linked into each shared
object, which is why exceptions do not cross the boundary. Static constructors and destructors of globals in the
prelude run on `dlopen` / `dlclose` (tested). Test: `tests/eval/probe*.{c,cpp}` via `tests/eval/run.sh`.

QBE side: `scripts/qbe-prep` maps `__builtin_memchr` to `memchr` (needed by `std::string::find` in the
header, like the existing `memcpy`/`memcmp` mappings).

## In process

An opt-in second route (`eng.set_route(nfceval::Engine::Route::jit)`, or `NFCEVAL_JIT=pathb` in the environment) keeps
the driver for the front end but drops the assembler, the linker, the shared object and its `dlopen`: the snippet's
IL is compiled to machine code in the host process by `tools/pathb-jit` ([pathb-jit.md](pathb-jit.md)). (Until 2026-12-25 this was
`qbemir`, on MIR and sljit; `NFCEVAL_JIT=qbemir` still selects the route.)

1. The same generated source is compiled by `NFCXX_BACKEND=pathb NFCXX_PATHB_IL=1 nfcxx -c [flags] <hash>.cpp -o
   <hash>.ssa` in the child process, as before. `NFCXX_PATHB_IL=1` makes `scripts/pathb-cc.rb` write the unit's IL to
   the output instead of an object (`scripts/pathb-ssa-build --il=OUT --il-only`: no code generator, no assembler). The IL is kept
   in the cache directory under the source's hash (the key also says `route:jit`; the backend is always Path B), so a
   warm run does not start the driver at all. A file that is not IL (an ELF object: the driver fell back to gcc because
   Path B refused the unit, or a driver without `NFCXX_PATHB_IL`) is removed and reported as `Error`.
2. The library compiles it, all of it, one context per distinct source: `pathb_jit_add_il`, `pathb_jit_link`, `pathb_jit_sym("nfceval_entry")`
   (the entry is `extern "C"`, so its name is plain; nothing else is looked up), then `pathb_jit_init`. Its code cache is `<cache dir>/jit` (same
   ownership check), so the next process compiles nothing. `jit_cached()` / `jit_compiled()` count the functions taken from the cache and compiled.

What a shared object gave for free, and what the route does instead:
- **Static constructors and destructors**: `.init_array`/`.fini_array` become Path B's `# pathb-startup` lines;
  `pathb_jit_init` runs the constructors when the unit is loaded and registers the destructors.
- **Lifetime**: by default a context is never freed (`~Engine` frees nothing of it). Its destructors run at exit,
  C++ statics register theirs with `__cxa_atexit`, and a result or a host object may hold a vtable or function pointer
  into the code, so the code stays until the process exits (a `dlclose`d object had the same hazard). The cost is the
  memory of each distinct snippet a process evaluates; see "Releasing snippets" for a host that can promise more.
- **Symbols**: references to the host and its libraries are resolved with `dlsym(RTLD_DEFAULT)`, so the host
  still needs `-rdynamic` for out-of-line members it does not bind. The snippet's own definitions (template instances,
  inline functions) are its own: each context links its unit alone, first against its own exports.
- **Libraries**: libstdc++ is already in a C++ host. On first use nfceval also `dlopen`s, `RTLD_GLOBAL` and best effort,
  `libstdc++.so.6`, `libatomic.so.1` and Path B's support library `libnfcxxld.so` (long double, `__int128`; next to
  `libpathb-jit.so`).
- **Exceptions**: the code's unwind tables are registered, so the host's own runtime throws through it.
  The snippet's `catch`, a libstdc++ exception inside the snippet and an exception thrown by a bound host function and
  caught in the snippet (or passed on as `RuntimeError`) are all tested (`tests/eval/host.cpp`).
- **Not supported**: a unit that Path B refuses is an `Error`. Use the shared-object route for it.

**The library in the host is optional.** By default nfceval `dlopen`s `build/pathb-jit/libpathb-jit.so` (`RTLD_LOCAL`; built by
`scripts/pathb-jit.rb`) the first time an engine uses the route, so a host needs nothing at build time and one that never asks for the route never
loads it; a missing library is an `Error`. A host that would rather link it builds with `-DNFCEVAL_JIT_STATIC` and links
`build/pathb-jit/libpathb-jit.a -ldl -lpthread` (`lib/eval/nfceval_jit.hpp`).

The route needs a Path B host (the snippet is Path B's code; the gcc backend's exceptions are EDG's, see "Errors") on
x86-64, arm64 or riscv64. `tests/eval/run.sh` runs the whole host test on it for the Path B backend.

**Cost** (`tests/eval/bench.cpp`, Path B host, x86-64, 4 cores). "Warm" is a new process with the cache filled; "per eval" a further
`eval` of a loaded snippet (3.6 us while each one generated and hashed the source, see "Mechanism").

| | `x * 2 + 1` | `std::string`, `throw` and `catch` | per eval |
|---|---|---|---|
| shared object, cold | 1.2 s | 1.4 s | 0.39 us |
| jit, cold | 1.1 s | 1.2 s | 0.25 us |
| shared object, warm | 0.1 ms | 0.1 ms | |
| jit, warm | 0.5 ms | 0.3 ms | |
| jit, the IL cached and the code not (28 functions compiled) | 1.1 ms | 1.6 ms | |

(The first snippet's time has that of loading the library. qbemir took 2.3 ms and 14 ms for the last row, with MIR.)

Cold, the front end dominates both routes, and the jit route saves the back end's tail (the code generator, the assembler and the link).
The cold time it could win needs the front end in process, or a cheaper one.

## Adaptive

`eng.set_jit_adapt()` (or `NFCEVAL_JIT_ADAPT=1`; off by default) makes the jit route use what pathb-jit can do after the link
([pathb-jit.md](pathb-jit.md), "Profile" and "A hot function again"): the snippets loaded from then on count the entries of their functions and the
rounds of their loops, and a function that reaches `period` (1000) is compiled again by `pathb_jit_tier`, with the functions of up to `size`
(64) instructions that it calls inlined and, where a call through a pointer had one callee so far, a test for that callee and its code.
`jit_tiered()` counts the functions compiled again.

**What there is to gain** was measured first, on the IL of six snippets (`tests/eval/bench_adapt.cpp`: a loop of `n` rounds in each, a bound
`long n`). Path B inlines before it writes the IL, so a snippet's own small functions are gone when the JIT sees it: the functions of the
prelude, lambdas, the members of `std::vector`, and `nfceval_body` itself, which is inside `nfceval_entry`. What is left to inline is what
Path B cannot see through: a call through a pointer. Million instructions of one `eval` with `n` = 100000 (callgrind), and its time (us, the
best of 7 runs of 200 on a busy machine; the instructions are the measure):

| snippet | as it is | adaptive | us | us, adaptive |
|---|---:|---:|---:|---:|
| `helpers`: two small functions of the prelude in the loop | 1.204 | 1.204 | 81 | 84 |
| `kernel`: a loop without calls | 35.87 | 35.97 | 3020 | 2880 |
| `fnptr`: a function pointer from a table | 1.404 | 1.204 | 100 | 44 |
| `virtual`: a virtual function | 2.204 | 1.904 | 114 | 66 |
| `function`: a `std::function` | 5.004 | 3.004 | 336 | 199 |
| `vector`: two `std::vector<long>` | 4.206 | 4.206 | 292 | 292 |

So it pays for a snippet that runs long, or often, and calls through a function pointer, a virtual function or a `std::function` (a seventh to
two fifths of the instructions, and more of the time: the processor no longer waits for the call's target), and for nothing else. That is
why it is opt-in. What it costs:

- until a function is hot it counts: six instructions at each entry and one to three in each round of a loop, and six at each call through a
  pointer (`fnptr`'s and `function`'s loops take twice the instructions until then, `kernel`'s a tenth more);
- each exported function is reached through a slot, two instructions more at a call (`function`: 14% more instructions before it is compiled
  again);
- compiling a function again takes 0.1 to 0.5 ms, once, in the thread that runs it, whether or not anything was inlined (`vector`: 11 functions, nothing gained);
- loading a snippet takes a quarter longer when its code is not in the cache (the two snippets of `bench.cpp`: 3.1 ms for 2.5), and about the same when it is.

A function is not replaced while it runs (pathb-jit.md): a snippet whose one `eval` is one long loop gets new code at the next `eval`.

**How.** `lib/eval/nfceval_jit.hpp` asks the library for slots and the profile before the snippet's unit is added, and its `hot` callback
calls `pathb_jit_tier`. Two things had to change in what the library is given, both only in this mode:

- *Every function of the IL is exported* (`jit::export_all`, on the text). The library gives slots, and new code, to exported functions only,
  and a snippet's own functions are `static`. A context has one unit, so the names clash with nothing.
- *`nfceval_body` is `noinline`* in the generated source (so the source, the IL and their keys are other ones than without the mode). Inside
  `nfceval_entry` all of the snippet is under the `try`, and `pathb_jit_tier` inlines nothing at a call that a landing pad follows. For the
  same reason a call in a snippet's own `try`, or one made while an object with a destructor lives, stays a call.

`nfceval_entry` itself is never compiled again: it runs once for each `eval`, and its new code would only lack the count.

- **Threads.** The library calls `hot` in the thread that runs the code. An engine is for one thread at a time, but a snippet may start
  threads or leave a pointer to one of its functions in the host, so each snippet has a lock for the calls on its context; a thread that
  finds it taken asks again after another `period`. The snippet's `errno` is kept over the compile. `tests/eval/host.cpp` makes one function hot in two threads at once.
- **Caches.** The IL has another key (the source differs), and the library's code cache has the settings in its key. The code that
  `pathb_jit_tier` makes is not cached: a new process counts again.
- **`forget`** frees the context with all that was compiled again; the functions stay counted in `jit_tiered()`.
- **Exceptions** pass through the new code as through the old (its unwind tables are registered): thrown by an inlined callee, by a bound
  host function, caught in the snippet or passed on as `RuntimeError` (`tests/eval/host.cpp`).
- **Another snippet's function.** Each snippet is a context of its own with its own copy of the prelude's functions, so a function is
  counted and compiled again for each snippet that has it, and nothing is replaced across snippets (see "Redefining a function").
- **An older `libpathb-jit.so`** without `pathb_jit_slots`, `pathb_jit_profile`, `pathb_jit_tier` and `pathb_jit_tier_stats` loads as
  before; the mode then does nothing but keep `nfceval_body` out of line.

`tests/eval/run.sh` runs the whole host test once more with `NFCEVAL_JIT_ADAPT=1`.

## Redefining a function

Not there. A read-eval-print loop wants `f` defined again and the snippets that were evaluated before to call the new `f`;
`pathb_jit_update` does exactly that within one context. nfceval has one context for each snippet, and the prelude, which is the only place
for a function that several snippets see, is text that every snippet compiles again: a second definition of `f` in it is an error of the
front end, and each snippet calls its own copy. What one shared context would take:

1. *Definitions apart from snippets*: a `define(declaration, definition)` that compiles the definition once as a unit of its own
   (`pathb_jit_update`, with slots) and gives the snippets only the declaration. A second `define` of the name is new code for the slot,
   and every snippet calls it from then on. Today's prelude cannot serve: with one context a variable at namespace scope in it would be a
   second definition of data in the second snippet, which the library refuses, and a `static` one would still be one for each snippet.
2. *An entry name for each snippet* (`nfceval_entry` with the source's hash): in one context a second unit's `nfceval_entry` is new code
   for the first one's.
3. *`forget` and `set_max_loaded`* become `pathb_jit_remove`, which refuses a unit while a later unit names something that it exports. The
   template instances and inline functions of a snippet (`std::vector<long>`'s members) are weak definitions that later snippets use, so
   an early snippet could almost never go. The library would have to keep a unit's weak definitions to itself on request.
4. *Nothing checks* that the new definition has the declaration that the old snippets were compiled with (a parameter, a class's layout).

That is another engine beside the present one rather than a mode of it, so it was left alone.

## Releasing snippets

A long-running host that evaluates many distinct snippets can unload them, when it promises that nothing points into a
snippet's code or data any more once its `eval` has returned (no object with a vtable or a function pointer from the
snippet, no pointer to its statics, no thread in it):
- `eng.forget<R>(code)` (or `forget(code, r_type)`; the snippet named as `eval<R>` names it) unloads one now. Its
  static destructors run, newest first, and its code is freed: `dlclose` on the shared-object route; on the jit
  route `pathb_jit_fini` (which runs the context's `.fini_array` destructors and every `__cxa_atexit` handler registered
  with its own `__dso_handle`, through `__cxa_finalize`) and `pathb_jit_free`. A later `eval` of the same text loads it
  again, from the caches (no driver run, nothing compiled when they are warm).
- `eng.set_max_loaded(n)` keeps at most `n` snippets loaded: after each `eval`, the least recently used ones beyond
  `n` are forgotten. `loaded()` and `forgotten()` count them.

`forget` returns false for a snippet not loaded, one that is running (a re-entrant `eval` from a bound function; it is
never unloaded under its own call), and one the JIT keeps: code that imports `atexit`, `on_exit`, `at_quick_exit`,
`pthread_atfork` or `__cxa_thread_atexit` (a `thread_local` object's destructor) registers a handler that cannot be
run early, so it stays until the process exits and `set_max_loaded` stops counting it. `tests/eval/host.cpp` checks
that a static's destructor runs on `forget` and again after a reload, the LRU order, and the `thread_local` case.

## Safety: there is no sandbox

`eval` compiles and runs arbitrary native C++ **inside the host process** with the host's privileges. A snippet can
read and write any memory, call any libc function, `exit`, loop forever or crash the process. Do not evaluate text
from an untrusted source. There is no run-time timeout: only the compile step has one (a snippet that loops forever
hangs the host; run the engine in a worker process if that matters). The compiler is executed from `$NFCXX`/`PATH`
and the shared objects from the cache directory; both are trusted inputs (hence the ownership check on the cache).
Do not share a writable cache between users.

## Limitations

- Types and signatures are spelled by the generated source: a bound type must be named (not a lambda or
  unnamed/local type; give a spelling or bind a `std::function`-like named type) and its declaration must be
  visible to the snippet (`include`/`prelude`). Template instances are fine when their definitions are visible
  (`std::vector<int>`), and are spelled as the front end prints them.
- `bind_fn`: one non-template call operator, non-variadic, parameters and return type spellable (so no generic
  lambdas, no C varargs like `printf`; wrap them). Captures are fine (the engine copies the callable and keeps it
  alive; captured references must outlive the engine). Overloads of one name are not supported (one binding per name).
- `bind` passes the address of the object: it must outlive every eval that uses it, Bound references are plain references in the snippet (no pointer to rebind).
- Results: `eval<R>` needs a non-reference `R` whose spelling is valid in the snippet and alignment at most
  `max_align_t`. The value comes from `new (res) R(body())`, so it is converted like a function return.
- One eval at a time per engine; not thread-safe; re-entrant evals from a bound function are untested.
- Names: bound names are plain identifiers declared in the body (objects) or at file scope (functions). They can
  clash with names from the prelude or headers.
- The generated source contains no host addresses, but behaviour depends on the host objects' layout being the
  same as in the snippet's view of the type (same header); keep the declarations in one header.
- A function cannot be defined again for the snippets that were evaluated before ("Redefining a function").
- Compile cost: each new source runs the whole nfcxx pipeline (seconds per snippet with the libstdc++ headers); the cache makes repeats free. Pre-warm by evaluating once, or keep a directory of shared objects.
- `alignas` and `std::make_shared`/atomics in the library header are avoided on purpose: cproc rejects `aligned`
  attributes on locals and has no `__atomic_thread_fence`, so the library uses `operator new` and a
  `unique_ptr<void, deleter>` instead.
