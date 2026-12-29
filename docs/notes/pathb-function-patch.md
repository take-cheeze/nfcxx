# Path B: rebuilding only the functions that changed (prototype)

The idea is from [Clangwerk](https://github.com/bonninr/clangwerk) (`src/part.h`, `docs/how-it-works.md`): after an edit
of a function body, compile only that function, and do the full rebuild later. `scripts/pathb-fpatch.rb` does this for
one C++ unit on x86-64 and arm64 Linux. `nfcxx` uses it for `--patch-state=DIR` (experimental, opt-in):

    nfcxx --patch-state=DIR -c file.cpp -o file.o      # or NFCXX_PATCH_STATE=DIR

It applies to Path B `-c` compiles of C++ sources; one DIR serves a whole build (the state is kept per source and output).
The objects are unoptimised, and the compile cache is neither read nor written. The tool takes the front end's options
(`-std`, `-I`, `-D`, `-U`, `-include`, `-isystem`, `-fno-exceptions`, `-fno-rtti` and the like); with a code generation
option (`-mavx2`, ...), or whatever else it cannot do, `nfcxx` says so and builds as without the flag.
`-O` flags are not passed on by the driver to Path B and do not turn patching off.

Through the driver on an idle 4-core machine (`opt.cpp`, one function edited): 2.1 s, against 5.9 to 6.2 s for a normal
build; the first build with the flag takes 9.4 s.

    ruby scripts/pathb-fpatch.rb --state=DIR [-std= -I -D -U] file.cpp -o out.o [--full]
    tests/pathb-fpatch/run.sh

## What existed

`scripts/pathb-function-cache.rb` and `scripts/pathb-object-cache.rb` serve the Rust (mrustc) route only. The C++ route
has no per-function cache; `nfcxx --cache` keys a whole unit, so a body edit misses it (read from the code, not timed).

`pathb-function-cache.rb` was tried on a C++ unit by preloading it into `pathb-ssa-build`. On
`tools/pathb-cg/opt.cpp` (3794 lines, 823 functions after inlining), code generation took 12.1 s without it, 14.0 s
cold with it and 12.9 s after a one-function edit: 518 functions missed. The inliner numbers its copies (`.iN`) and
exception regions (`eh.t.N`, `eh-outer N`) through the whole module, so an edit renames them in every later function.
With those renumbered per function, 22 to 54 functions differ instead. A normalised key could therefore make that cache
useful on C++, saving at most the per-function phases (SSA conversion and e-graph, about 7.7 of 12.3 s serial; less
against the default parallel code generation). The front end and the 7 s of IR passes would still run.

## How the prototype works

Unlike Clangwerk, nothing is redirected at run time and no second object is linked:

1. The full build runs the front end and `pathb-ssa-build` with no IR passes (as `--ir-opt=none`), and keeps the IR and
   the assembly.
2. After an edit the front end runs again. Each function's IR is compared with the kept one. Constant data, which the
   front end numbers through the unit, is named by content first.
3. Only the changed functions, and those the full build had dropped as unused that they now need, are compiled, in a
   module that has all the globals and layouts but no other bodies.
4. Their text replaces the old text in the kept assembly (local labels and literals renamed), which is assembled into
   one object.

The result has one definition of each symbol: statics stay shared, function pointers keep their value, and there is no
stale code to replace later. Comparing front-end IR, not source, catches header, macro, template, `constexpr` and
layout changes without parsing C++.

## Times

`tools/pathb-cg/opt.cpp`, one function edited (`count_uses`), CRuby 3.3 without YJIT, no compiled helpers, four cores
shared with other work (load 3 to 7), three runs:

| build | time | object |
|---|---|---|
| `pathb-cc.rb`, default | 12.6 to 15.7 s | 540 KB |
| `pathb-cc.rb --ir-opt=none` | 7.0 to 8.8 s | 1.5 MB |
| `pathb-fpatch.rb` after the edit | 2.2 to 2.4 s | 1.1 MB |

The patch run is about 1.5 s of front end, 0.25 s of comparing, 0.2 s of code generation and 0.15 s of splicing and
assembling. The front end is what is left to speed up. The first (full) run of `pathb-fpatch.rb` took 9.5 to 12 s.
With the compiled helpers or YJIT the full builds would be faster and the gap smaller; this was not measured.

## `-g`

`-g` gives the line table `pathb-cc` gives (the IR's `(loc ...)` statements and `pathb-ssa-build --debug-lines`). A patch
numbers its source files on its own, so its `.loc` lines take the kept assembly's file numbers. A function whose IR
differs in line numbers only is not compiled again: its `.loc` lines are rewritten (one with a `.loc` the IR's lines do
not explain is compiled). `tests/pathb-fpatch/run.sh` compares the patched line table with a full build's.

On `opt.cpp` with `-g`: a normal build 6.9 s, the first with `--patch-state` 11.2 s, a same-line edit 2.2 s, and a line
added at line 265 (163 functions move) 2.2 s (5.9 s when they were compiled again).

## `-fPIC`

Only the code generator differs (`pathb-ssa-build --pic`; the front end is run the same). The test links the patched
object into a shared library with `-z text`.

## Precompiled headers for the patch front end (measured, not used)

On `opt.cpp`, cpfe takes 1.25 s for the IR: 0.17 s preprocessing alone, 0.83 s without IR output. EDG's automatic PCH
(`--pch`) gives the same IR in 1.03 s. It saves 0.23 s of a 2.2 s rebuild for a 93 MB file per unit, and EDG judges a
header's staleness by its time stamp, which would need a guard of its own. Not used; a `.h.gch` beside an `-include`
header is still picked up as in any build.

## A CMake Debug build

`tools/pathb-cg` with `tools/qbe-as` (33 C++ files) as a CMake project, `nfcxx` as the compiler, `NFCXX_PATCH_STATE`
set, Ninja on 4 cores; no unit fell back to a full build:

| after | normal | with the state |
|---|---|---|
| clean build | 27.2 s | 28.8 s |
| one function body edited | 6.0 s | 2.4 s |
| lines added in one file | 6.2 s | 2.5 s |
| a line added at the top of a header all files include | 19.3 s | 7.2 s |

The linked program gave the same output as a normally built one on the three inputs tried.

## What is refused or handled

| case | what happens |
|---|---|
| inlined callees | none: the base has no inlining. An optimised base is not patchable, as callers may hold copies, stripped unwind entries, hoisted pure calls or merged functions of the old body. |
| a function the kept code assumes cannot throw, and now can | full build (callers have no unwind entry for it) |
| exceptions otherwise | the function's tables come with its text |
| static locals, file statics | stay where they are; new ones are added from the patch |
| a changed global, `data` or layout (`abi-type`) | full build |
| lambdas | closure functions are compared like any other; a renamed one is new, the old one stays as dead code |
| templates, inline functions | each changed instance is compiled |
| changed linkage, an external function removed | full build |
| `asm`, `section`, `constructor`, `destructor`, `alias` on a changed function | full build |
| GNU vector types that need helpers | the tool stops |
| sanitizers, `--profile`, `-mavx2`, other targets | not offered |

## Closed world (mrbbc, bc2cpp)

Nothing in the lowering changes. The tool works below it, on the C++ front end's IR: whatever a Ruby edit changes in
the generated code, including facts baked in from the whole program, shows as changed functions or data, and changed
data is built in full. The lowering itself must still run on the whole program each time.

## Limits

- The patched object is unoptimised, as `--ir-opt=none` is: a build for running or release is `pathb-cc.rb`'s.
- The patched code calls functions conservatively (it does not know the unchanged ones cannot throw), so it is not
  byte-identical to a full build.
- Dead code accumulates across patches until a `--full` build.
- The throw check reads the IR's `call` forms; an unwinding operation that is not a `call` would be missed. None was
  seen in the IR of the units tried.
- Tested with the small unit of `tests/pathb-fpatch` (run results compared with g++), and on `opt.cpp` by comparing the
  symbol table of a patched object with a full build's. The patched `opt.o` was not run.
- arm64 Linux: the host's flags and assembler, plain `char` renamed `unsigned_char` as `pathb-cc` does, and functions with
  a hidden result (`NAME.nfcxxhid`, entered through a thunk) spliced under their own name. `tests/pathb-fpatch` passed in an
  emulated arm64 Ubuntu 24.04 container (qemu); the times above are x86-64 only.

## The patched object linked and run

`tools/pathb-cg/opt.cpp` with a body edit in `count_uses` (patched: 1 function of 4902 compiled), linked with the rest of
`pathb-cg` and `scripts/pathb-ldrt.rb`'s runtime: the edited code runs, and the output and status on the 25 inputs of
`tests/pathb-cg/cases` are those of a g++ build (24 give assembly, one is refused by both).
An edit that adds a call that may throw (`fputc`) to a function the kept code takes not to throw is built in full.
