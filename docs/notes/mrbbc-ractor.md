# Ractor in the compiled-Ruby runtime (worker threads)

A program lowered by `tools/mrbbc` can run blocks on threads of their own. It is a build option of the runtime
(`tests/mrbbc/runtime/mrbrt.c`, "Worker threads" and "Ractor"): `-DMRBBC_THREADS=1 -pthread`, the 8-byte value layout, and a
lowering with `--thread-cells` (or `--no-rt-direct --no-ic`, without inline caches). Without the option nothing changes, and
`Ractor.new` raises `NotImplementedError`.

```ruby
table = Ractor.make_shareable(build_table)        # frozen, deep, and ready for readers
rs = parts.map { |part| Ractor.new { work(table, part) } }
results = rs.map { |r| Ractor.value_of(r) }       # waits; a Ractor's error is raised here
```

## What a Ractor is here

- A thread with its own execution state, lookup caches and heap (`RT_TLS`). It allocates in chunks of its own and never collects.
- `Ractor.value_of(r)` joins the thread and moves its heap into the caller's: from then on the caller's collector owns what the
  Ractor made, and the value is an ordinary object. CRuby's `r.value` is not lowered: `value` is a name programs give their own
  accessors, and a row of the lowering's send table for it takes those sends (`tests/mrbbc/lower/class_new_block.rb`).
- The block is not a copy. It reads the variables of the frames it was made in (CRuby refuses such a block). Those variables
  must hold shareable values and the block must not assign them. Neither is checked.
- `Ractor.make_shareable(x)` freezes `x` and everything it refers to (Arrays, Hashes, Strings, objects of the program's classes),
  builds each Hash's index and boxes each Array's unboxed Floats, so that reading them writes nothing. A Proc, a Regexp, a
  MatchData or a host object is refused.

## While a Ractor runs

Until every Ractor's value is taken, the program is held as it is, in every thread:

- defining a class, a method or a constant, or prepending a module, raises `RuntimeError`; a Ractor cannot set a global variable
- the starting thread runs no collection (a Ractor's roots are in its own storage)
- a class may still learn an instance variable name (a new list under a lock, published before its count), unless its layout
  is the lowering's ROM one
- new Symbols are made under a lock
- the runtime writes none of its notes into objects that may be shared: a Hash's hint and a frozen Hash's index, a String's
  ASCII count, the buffer a String slice would share, the frozen-literal table and the cells of literal sites, a class's pool
  of dead instances, objects kept in a frame's storage

The classes the runtime makes at their first use (the builtin ones, `GC`, `Process`, `Math`, `ObjectSpace`, `Thread`) are made
before the first Ractor starts. `Comparable`, `Enumerable` and the host's classes are not: use them once before starting a
Ractor that needs them, or the Ractor's first use raises.

## Limits

- The 4-byte value layout has another allocator and no workers yet (`mrbbc_workers_available()` is 0 there).
- The lowered code's other cells (a literal's, a Symbol's, a constant's slot, a class's word) are still one process's; they
  hold the same value whoever fills them.
- An object a Ractor did not make is not protected from its writes: sharing an unfrozen object is a data race.
- A thread's state is about 15 MB of address space, cut from its stack's mapping; a worker's stack is asked for by size
  (`MRBBC_WORKER_STACK`, 16 MiB for the program).
- `--no-ic` alone fails four programs of `tests/mrbbc/lower` (core_subclass_super_more, param_facts_self,
  proven_arm_core_sub, string_subclass_sql), with or without threads.

## Inline caches: `--thread-cells`

A site's cache (a send's, an instance variable's, an operator's, a simple new's, a packed class's) is several words that a
miss rewrites, so two threads cannot share one. `--thread-cells` makes those cells thread-local (`(static) (thread)` in the
IR, `.tbss` in the program): each thread fills its own, from zero, and the lowering is otherwise the one-thread lowering.
The runtime's state that the lowered code reads by name (`mrbbc_rt_gc_top` and the other `RT_TLS` names of `mrbrt.h`) is
declared thread-local in the IR too, so `--no-rt-direct` is not needed either. Only the default code generator
(`tools/pathb-cg`) is tried; the C backend's emitter has no thread-local data.

What it costs, measured on nfld (4 processors, 21 alternating runs, every stage on processes): nothing on a debug link and
a RISC-V link, 4 to 6% on a large link without debug information. `--no-rt-direct --no-ic` made the same program 1.6 to 2.2
times slower, nearly all of it `--no-ic`.

A thread's state is cleared whole by the C library when the thread starts, so the megabytes of lookup caches (`meth_cache`,
`site_answers`) are not part of it: the first thread's are static, a worker's are zeroed pages asked for at its start. With
them in the state, starting a Ractor took 8 ms; nfld's 53,000 cells are 2.6 MB of it now, about 1 ms.

`scripts/nfcxx-mrbbc.rb`'s `threads: true` builds a helper this way (Linux, 8-byte values; `NFCXX_MRBBC_THREADS=0` builds it
without). `Ractor` is then the runtime's in that helper: the prelude of forked Ractors and its check of a block's variables
(`bc2cpp/tools/script_world/ractor_check.rb`) are left out, and where the build has no threads `Ractor.new` raises
`NotImplementedError`. `scripts/parallel_map.rb` runs its block on such Ractors when it finds them (`ParallelMap.threads?`),
on forked processes otherwise.

## C level

`mrbbc_worker_start(fn, data)` and `mrbbc_worker_join(w, &ret, &error)` (mrbrt.h) are what `Ractor` is made of.

## Scaling

One shared Array of 192,000 pairs, 64 passes that fill a Hash, split over n Ractors (32 processors, the machine not idle):

| Ractors | 1 | 2 | 4 | 8 | 16 |
| --- | ---: | ---: | ---: | ---: | ---: |
| seconds | 1.74 | 0.87 | 0.47 | 0.29 | 0.23 |

## Tests

`tests/mrbbc/runtime/worker_test.c` (run.sh: plain, a small threshold, ThreadSanitizer) and
`tests/mrbbc/lower/ractor_basic.rb` and `ractor_caches.rb` (eight Ractors at the same sites with receivers of other classes),
which `tests/mrbbc/lower/run.sh` runs only with `RT_CFLAGS="-DMRBBC_THREADS=1 -pthread"` and
`MRBBC_LOWER_FLAGS="--thread-cells"` (or `"--no-rt-direct --no-ic"`).
