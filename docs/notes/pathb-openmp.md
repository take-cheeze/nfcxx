# OpenMP on Path B

`-fopenmp` compiles `#pragma omp` in C and C++ on x86-64 and arm64 Linux (`nfcxx`, and `nfcc` on Path B) and links GCC's libgomp.
`_OPENMP` is 201511 (4.5). On other hosts `nfcxx` warns that the pragmas have no effect, and `nfcc` refuses the option.

## How it works

1. **Front end** (`be/nfcxx_omp_fe.h`, patched into EDG by `scripts/setup-pathb.sh`, section 1c). With `NFCXX_IR_OPENMP=1`
   (`scripts/pathb-dump.rb --openmp`) an `omp` line stays in the IL as a pragma, macro-expanded and bound to the statement after
   it. Stand-alone directives (`barrier`, `taskwait`, ...) get an empty statement where no statement follows.
2. **Lowering** (`be/nfcxx_omp.h`). The clauses are read from the text. Private copies, reductions, worksharing loops, sections and
   atomics become ordinary IR with calls of `GOMP_*`. Code that other threads run stays in place, marked
   `(omp-outline KIND (args ...) (body ...) (outer ...) (eh ...))`; `outer` says how each variable from outside is seen.
3. **Outlining** (`scripts/pathb-omp.rb`, run by `scripts/pathb-cc.rb --openmp` before any other pass). Each marked piece, the
   innermost first, becomes a static function `NAME._omp_fn.N` that takes a block of addresses and values, and a call of
   `GOMP_parallel` or `GOMP_task` replaces it. The exception pads and cleanup nodes are divided between the two functions.

An exception that leaves a construct ends the program (`std::terminate`), as with GCC.

Two details of the front end matter in C++:

- The declaration in the head of a `for` or `while` is moved before the loop, into a block without a source position, while the
  pragma stays with the loop. `ir_omp_inside` finds such a block, so that the declaration is part of the construct. A `break` out of
  such a loop jumps to a label after it, which is lowered inside the construct too.
- `x += f()` is `t = f(), x += t`, followed by the destructors of its temporaries. An `atomic` takes that list apart
  (`ir_omp_comma`).

Clauses are text, and their expressions are the program's. At the start of a statement with directives the front end scans each one as a
hidden statement, `(void)(EXPR);`, so that names, templates, lambda captures, member access and overloads mean what they do there
(`nfcxx_omp_prepare`). The lowering keeps such a statement for its clause instead of running it (`ir_omp_hidden`), and finds it by a key made
of the text. The same way it gets the functions that make, copy, assign and destroy an object of a class: calls of small templates that are
declared at the start of the unit (`nfcxx_omp_prelude`).

- `declare reduction` becomes two functions per type, `__nfcxx_omp_comb_OP` and `__nfcxx_omp_init_OP`, declared where the directive stands.
  In C++ overload resolution picks one; in C the lowering picks it by the type.
- An item that is no variable of the function (a capture, a member, a structured binding) gets one in the lowering. While its private copy is
  in use, each expression of the program that means the object means the copy.
- A parameter of a class with a copy constructor is the address of an object (`ir_omp_isref`), so it is treated as a reference.
- A task's `firstprivate` object of a class is made by its copy constructor, in the copy function that `scripts/pathb-omp.rb` writes for
  `GOMP_task`.
- A range-based `for`, or one whose variable is an object of a class, is written again before it is parsed: a loop over a number, with the
  program's variable declared inside (`nfcxx_omp_rewrite_loop`). The directives go to that loop by the number of its `for` token.

The lowering holds ids (loop bounds, data addresses) over the statement of a construct. When that has a label, such as an exception
handler, a definition before it does not dominate what follows. `keep_ids!` in `scripts/pathb-omp.rb` moves such an id to a slot; the
`(omp-directive)` marks tell it which functions to look at.

## What is supported

- Directives: `parallel`, `for`, `simd`, `loop`, `sections`, `single`, `master`, `masked`, `scope`, `critical`, `atomic`, `barrier`, `flush`, `ordered`
  (also with `depend(source)` and `depend(sink: ...)`), `task`, `taskloop`, `taskgroup`, `taskwait`, `taskyield`, `cancel`, `cancellation point`,
  `teams`, `distribute`, `target` and its `data`, `enter data`, `exit data` and `update` forms, `threadprivate`, `declare reduction`,
  `declare target`, `nothing`, and the combined forms.
- Clauses: `private`, `firstprivate`, `lastprivate`, `shared`, `default`, `reduction` (`+ - * & | ^ && || min max` and the program's own, on scalars,
  objects and arrays), `copyin`, `copyprivate`, `schedule`, `collapse`, `ordered`, `nowait`, `num_threads`, `if`, and for tasks `depend` (array
  sections too), `in_reduction`, `final`, `untied`, `mergeable`, `priority`, `grainsize`, `num_tasks`.
- `target` regions run on the host, through libgomp's fallback: nothing is offloaded, and `map` moves nothing. A scalar that no clause names is
  `firstprivate` in the region.
- `cancel` works when `OMP_CANCELLATION=true`, as with GCC.
- `simd` runs the loop as it is written: it does not ask for vector code.
- An `atomic` on 1, 2, 4 or 8 bytes is a compare-exchange loop (`__atomic_*_N`); a larger scalar uses libgomp's lock.

## What is refused

An unsupported directive or clause is `(unsupported openmp "...")` in the IR, so the unit does not compile: it is never ignored
(`scripts/pathb-omp.rb` stops at one that is not in a function). With the default backend `nfcxx` then builds the program with the gcc
backend, where the pragmas have no effect, and the message says so. `nfcc` gives the unit to gcc with `-fopenmp`.

- `tile`, `unroll`, `scan`, `dispatch`, `error`, `metadirective`, `interop`, `depobj`, `allocate`, `declare mapper`.
- `reduction(task, ...)`, `reduction(inscan, ...)`, `depend(mutexinoutset: ...)`, and array sections in a clause that copies or reduces.
- `cancel` where an object with a destructor is alive between it and the construct it ends.
- A `task` or `taskloop` that takes a copy of an object of a class without naming it in `firstprivate`.
- `firstprivate` on a task for what a lambda captured or a member: copy it to a local variable first.
- `collapse` over class iterators or range-based loops, and `lastprivate` or `linear` of a class iterator.
- `threadprivate` on a variable that is initialized or destroyed by code, or that is a member of a namespace or class.
- `declare reduction` in a block or in a class template.

## Tests

`tests/pathb-omp/run.sh`: programs compared with GCC's output at `-O0` and `-O2`, with `nfcc`, `-flto`, `-fsanitize=address` and
`-fno-exceptions`, and the refusals of `refused.txt`.
