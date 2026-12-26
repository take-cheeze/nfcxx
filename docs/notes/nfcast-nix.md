# nfcast-nix: the Nix language, evaluated lazily

`lib/ast/nix` is an interpreter for the Nix language in plain C++20, a sibling of nfcast-py (`nfcast-py.md`), nfcast-js and nfcast-cmake, and the
lazy one of the family. `nfcxx nix` (`nix.md`) evaluates with it. The interpreter knows no store, no settings and no library but the C++ one: it
asks its host for them.

```cpp
nfcast::nix::Host host;
nfcast::nix::State st(host);
nfcast::nix::Enter in(st);            // st is this thread's interpreter until IN goes
nfcast::nix::setBuiltins();
nfcast::nix::Value v;
nfcast::nix::evalText("let xs = [ 1 (throw \"never\") ]; in builtins.head xs", "/", v);   // v: the integer 1
```

It shares the shape of the family (a tree of nodes that evaluate themselves, names resolved to slots when the text is parsed, a `State`, native
functions and a host) and not the values: those of `ast.md`'s Lua core, of Python and of JavaScript are results, and a Nix value may be a promise of
one. A tag for that in the other siblings would put a test before each use of a value in languages that never need it.

## Layout

| File | Contents |
| --- | --- |
| `nfcast_nix.hpp` | the public API: `Value`, `State`, `Host`, `Enter`, forcing, calling, coercion, printing, JSON |
| `nfcast_nix_impl.hpp` | the nodes, scopes, and the frames of the debugger; for the interpreter's files, and tools that read the tree |
| `nfcast_nix_parse.cpp` | lexer, parser, places in the source |
| `nfcast_nix_eval.cpp` | binding of names, the nodes, calls, forcing, coercion, comparison, files, printing |
| `nfcast_nix_lib.cpp` | the builtins of the language (`setBuiltins`) |
| `nfcast_nix_toml.cpp` | `builtins.fromTOML` |
| `nfcast_nix_state.cpp` | memory, symbols, the stack, the default host |
| `nfcast_nix_gc.cpp` | the collector, for a `State` that asks for one |
| `nfcast_nix_text.cpp` | strings, files and JSON, which `nfcxx nix` uses too |

## Laziness

- A `Value` is 16 bytes: a tag with 56 bits, and a word. Three tags are for what is not evaluated: `tThunk` (an expression and its environment),
  `tApp` (a function and an argument, which `map` and `genList` make), and `tBlackhole`, a thunk that is being evaluated.
- `force(v)` writes the result over the promise, so all who hold the value see it, and nothing is evaluated twice. A blackhole that is forced is
  "infinite recursion encountered". When an evaluation throws, the promise is put back: it fails in the same way next time.
- Arguments, elements, attributes and bindings become thunks. A constant is its own value, and a variable that has a slot is that slot, so neither
  needs one.
- Lists hold pointers to values and sets are arrays sorted by symbol: `//`, `map` and `mapAttrs` copy pointers, never what they point at.
- Forcing recurses on the C++ stack, as deep as the program nests. `onEvalStack(f)` runs `f` on a stack of 4 GB of address space (256 MB where
  pointers have 32 bits), and `State::maxDepth` (10000 calls) ends what does not end. An evaluation that is not
  on that stack ends in the error "stack overflow (possible infinite recursion)" before the thread's own stack does (`StackLimit`).
- Nothing is done ahead of its use, not even arithmetic on two integers that are known, although it costs less than the thunk (`fib 32` was 15%
  faster with it, nixpkgs not at all): `nix-instantiate --eval --xml` and the REPL show what is not evaluated, and it has to be what stock Nix shows.

## Specialization

A place that selects an attribute (`x.a.b`, `x ? a`) remembers at which index each name was found last and looks there first. The test is the
comparison of one symbol, so a set of another form costs that and the binary search, which it needed anyway.

There is no compiled tier (`ast.md`, "Tiering"): it would have little to win in what Nix is used for. Of the instructions for nixpkgs' `hello.drvPath` (callgrind,
2026-12-25) the nodes and thunks are 6%; the rest is allocation, parsing, SHA-256 and the text of derivations. What counts there:

| | instructions, `hello` | time, `hello` | time, `firefox` |
| --- | --- | --- | --- |
| in `tools/nix`, before | 1268 M | 0.24 s | 1.30 s |
| nodes in the State's memory, operators and keywords by a `switch`, tokens as views | 1027 M | 0.21 s | 1.08 s |

(Times are means of five runs of `nfcxx nix eval` with nixpkgs in memory.)

In a program of nothing but calls and arithmetic it would matter: `fib 32` takes 0.41 s (0.43 s before two integers had a path of their own), and
0.18 s in CPython 3. Its profile has no single place to improve: lookups, calls and nodes share it.

## The host

`Host` has a method for each thing that the language leaves open, and its defaults are a plain interpreter: messages go to stderr, all files can be
read, settings are off, and a path in a string is an error, as there is no store to copy it to.

| Method | For |
| --- | --- |
| `log` | `trace`, `warn`, warnings of the parser |
| `on`, `text` | settings, by their names in nix.conf (`pure-eval`, `restrict-eval`, `abort-on-warn`, `lint-url-literals`, ...) |
| `mayRead`, `checkAccess`, `virtualFile` | which files an expression may read, and those that are not on the disk |
| `copyPath`, `realise`, `fileContext` | string contexts: the store path of a path, building what a string refers to, what the text of a file refers to |
| `stopped` | a debugger, when `State::debugging` is set |

Its own builtins it gives to `setBuiltins(more, plain)`, where they count more than those of the language. `tools/nix/builtins.cpp` is the example:
`derivationStrict`, `path`, `toFile`, `findFile`, the hashes and the fetchers.

## Memory and threads

Unless it is asked to, a State frees nothing while it lives: values, environments and nodes come from chunks of 32 MB and go with it. For
`nfcxx nix`, whose process ends with the evaluation, that is the fastest. Several States may live in one process,
each in its own thread or in turns in one; `interp` is the one of this thread. A `Sym` or `Value` belongs to the State that made it.

### The collector

`State::collectAfter(bytes)`, before anything is evaluated (before `setBuiltins` too), turns on a mark-and-sweep collector. It runs when as much was
allocated as was in use after the last collection, and at least `bytes`; `collect()` runs it at once. The REPL and nfcpoly use it (`poly.md`, "Nix").

Why not reference counts: a `rec` set or a recursive function is a cycle (environment, thunk, environment), as is all of nixpkgs, which refers to
itself through its fixed point. Counts would free none of that, and cost a write at each copy of a pointer.

- What an object refers to is told by the block of memory that it is in, whose slots have one size and one kind (`MemKind`), never by what refers to
  it. A word that only looks like a pointer keeps something for longer and does no harm.
- Values, sets, lists and environments are traced exactly. The C++ stack and the registers are searched for anything that points into an object, also
  into the middle of one, so local variables need nothing. The stacks of threads that wait in `onEvalStack` are searched too.
- The search goes to the end of the stack that the evaluation runs on. On a stack that the interpreter does not know, such as a coroutine's, nothing
  is collected.
- Nodes, symbols and builtins are not in that memory and stay until the State goes. So does what files evaluated to (`State::files`), which
  `forgetFiles()` empties.
- Nothing moves, so a pointer stays good as long as something is seen to hold it.

What a host has to do for it:

| A value that is held by | |
| --- | --- |
| a local variable or an argument | nothing |
| a member of an object on the heap, or a static variable | `Root`, a pointer that the collector knows |
| a container (`std::vector` keeps its elements on the heap) | `Values`, or `GcAlloc` as the allocator of another one; the container itself on the stack |
| `new Value`, or a capture of a `std::function` on the heap | is not seen: use `newValue()`, a `Root` |
| a table that must not keep it | `Host::marked()`, which is called between marking and freeing; `State::alive(p)` tells what goes |

A `Root` belongs to the thread that evaluates, and may outlive its State.

| | without | with |
| --- | --- | --- |
| `fib 32`, memory | 219 MB | 5 MB, collecting after each 1 MB; 20 MB after 16 MB |
| `fib 32`, time | 0.48 s | 0.49 s; 0.54 s |
| nixpkgs' `firefox.drvPath` 5 times in one REPL | 4.9 s, 1.8 GB | 6.3-6.6 s, 1.1-1.3 GB |
| ... 12 times | | 20 s, 1.0 GB |

(2026-12-25, single runs.) The heap may grow to twice what is in use, and a word that an earlier evaluation left on the stack can keep all of
nixpkgs until the next collection.

## Tests

`tests/nfcast-nix/run.sh` builds the interpreter alone with `$CXX` and runs `host.cpp`; `NFCAST_NIX_SANITIZE=1` adds the address and undefined
behaviour sanitizers, and `NFCAST_NIX_FLAGS=-m32` 32-bit pointers. `NFCXX_BACKEND="pathb gcc"` builds with
nfcxx instead. Nix's own language tests run on `nfcxx nix` in `tests/nix/run.sh`, and `tests/poly/nix.cpp` is for its nfcpoly backend (`poly.md`, "Nix").

`State::stress = N` collects at each N-th allocation, which shows a value that the collector does not see at once: with the address sanitizer, freed
slots are poisoned. `host.cpp` runs all its checks without the collector, with it, and with N = 1. `NFCXX_NIX_TEST_GC=N` does that to
`nfcxx nix repl`, for `tests/nix/run.sh`. With the sanitizer it needs `ASAN_OPTIONS=detect_stack_use_after_return=0`, as local variables
are elsewhere than on the stack otherwise; `run.sh` sets it.
