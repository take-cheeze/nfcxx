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

The lowering holds ids (loop bounds, data addresses) over the statement of a construct. When that has a label, such as an exception
handler, a definition before it does not dominate what follows. `keep_ids!` in `scripts/pathb-omp.rb` moves such an id to a slot; the
`(omp-directive)` marks tell it which functions to look at.

## What is supported

- Directives: `parallel`, `for`, `simd`, `loop`, `sections`, `single`, `master`, `masked`, `critical`, `atomic`, `barrier`, `flush`, `task`,
  `taskgroup`, `taskwait`, `taskyield`, `threadprivate`, `nothing`, and `parallel` combined with `for`, `for simd`, `sections` or `loop`.
- Clauses: `private`, `firstprivate`, `lastprivate`, `shared`, `default`, `reduction` (`+ - * & | ^ && || min max`, scalars and arrays),
  `schedule`, `collapse`, `nowait`, `num_threads`, `if`, and for tasks `depend`, `final`, `untied`, `mergeable`, `priority`.
- `simd` runs the loop as it is written: it does not ask for vector code.
- An `atomic` on 1, 2, 4 or 8 bytes is a compare-exchange loop (`__atomic_*_N`); a larger scalar uses libgomp's lock.

## What is refused

An unsupported directive or clause is `(unsupported openmp "...")` in the IR, so the unit does not compile: it is never ignored. With the
default backend `nfcxx` then builds the program with the gcc backend, where the pragmas have no effect, and the message says so.
`nfcc` gives the unit to gcc with `-fopenmp`.

- `target`, `teams`, `distribute`, `taskloop`, `ordered`, `cancel`, `declare reduction`, `copyin`, `copyprivate`.
- A worksharing loop over class iterators (a range `for` over a `std::vector`); over an array it works.
- A private copy of an object whose class has a constructor, destructor or copy operation of its own.
- A template's value parameter or a variable a lambda captured, named in a clause. Copy it to a local variable first.
- An array section in `depend`, and `threadprivate` on a variable of a function.

## Tests

`tests/pathb-omp/run.sh`: programs compared with GCC's output at `-O0` and `-O2`, with `nfcc`, `-flto`, `-fsanitize=address` and
`-fno-exceptions`, and the refusals of `refused.txt`.
