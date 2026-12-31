# ThreadRactor: worker threads in the compiled-Ruby runtime

`Ractor` in a closed program is a forked process each (`mrbbc-ractor.md`): isolated by the build, its values copied through
a pipe. `ThreadRactor` is the other trade: threads of one process that read the starter's objects in place and hand their
results over without a copy, with nothing but the rules below between them.

A program lowered by `tools/mrbbc` can run blocks on threads of their own. It is a build option of the runtime
(`tests/mrbbc/runtime/mrbrt.c`, "Worker threads" and "ThreadRactor"): `-DMRBBC_THREADS=1 -pthread`, the 8-byte value layout, and a
lowering with `--thread-state` (bc2cpp's mrbbc backend adds it when `RT_CFLAGS` has `MRBBC_THREADS=1`). Without the option nothing changes, and `ThreadRactor.new` raises `NotImplementedError`.

```ruby
table = ThreadRactor.make_shareable(build_table)        # frozen, deep, and ready for readers
rs = parts.map { |part| ThreadRactor.new { work(table, part) } }
results = rs.map { |r| ThreadRactor.value_of(r) }       # waits; a ThreadRactor's error is raised here
```

## What one is

- A thread with its own execution state, lookup caches and heap (`RT_TLS`). It allocates in chunks of its own and never collects.
- `ThreadRactor.value_of(r)` joins the thread and moves its heap into the caller's: from then on the caller's collector owns what the
  ThreadRactor made, and the value is an ordinary object. `r.value` is the same in a program that has no `value` of its own: the name
  is one programs give their accessors, so it is no row of the lowering's send table (a row takes those sends,
  `tests/mrbbc/lower/class_new_block.rb`) but the last resort of that name; where the program makes a `value` accessor at
  run time, use `ThreadRactor.value_of(r)`.
- The block is not a copy. It reads the variables of the frames it was made in (the build refuses such a block for `Ractor`).
  Those variables must hold shareable values. The build (`bc2cpp/tools/script_world/thread_ractor_check.rb`) refuses a block
  that assigns an outer local or a global variable, and one that reads a variable the `while`, `until` or `for` loop around
  `ThreadRactor.new` assigns: such a loop makes no scope, so every thread started in it reads the one variable while the next
  turn changes it (the first lanes of `pathb-ir-flat` read each other's bounds that way). Start it from a block of its own
  (`times`, `each`). What a method called from the block does, and what the starter assigns afterwards, is not checked.
- `ThreadRactor.make_shareable(x)` freezes `x` and everything it refers to (Arrays, Hashes, Strings, objects of the program's classes),
  builds each Hash's index and boxes each Array's unboxed Floats, so that reading them writes nothing. A Proc, a Regexp, a
  MatchData or a host object is refused.

## While a ThreadRactor runs

Until every ThreadRactor's value is taken, the program is held as it is, in every thread:

- defining a class, a method or a constant, or prepending a module, raises `RuntimeError`; a ThreadRactor cannot set a global variable
- the starting thread runs no collection (a ThreadRactor's roots are in its own storage)
- a class may still learn an instance variable name (a new list under a lock, published before its count), unless its layout
  is the lowering's ROM one
- new Symbols are made under a lock
- the runtime writes none of its notes into objects that may be shared: a Hash's hint and a frozen Hash's index, a String's
  ASCII count, the buffer a String slice would share, the frozen-literal table and the cells of literal sites, a class's pool
  of dead instances, objects kept in a frame's storage
- a frozen literal met first in that time is kept in a table of the thread's own, so a literal in a loop is still one String
  for that thread and allocates once. (It was a new String at every evaluation: a lane that appended `"("` in a loop spent a
  tenth of its time making them.) The starting thread's table goes at the last join, before it collects again, and a worker's
  with the worker; a literal met again afterwards is the process's.
- what a `super`, an escape and a `respond_to?` leave for their caller is each thread's own
- a slice of a String shares its bytes only when that String shares its own already (it was sliced before the ThreadRactor
  started): the slice then writes nothing in it. Any other slice is a copy. A text that lanes read in pieces is sliced once
  first for that.

The classes the runtime makes at their first use (the builtin ones, `GC`, `Process`, `Math`, `ObjectSpace`, `Thread`) are made
before the first ThreadRactor starts, and so are the methods of an open `File` or `IO`, so a ThreadRactor may be the first to
open a file. `Comparable`, `Enumerable` and the host's other classes are not: use them once before starting a ThreadRactor that
needs them, or the ThreadRactor's first use raises.

## Limits

- The 4-byte value layout has another allocator and no workers yet (`mrbbc_workers_available()` is 0 there).
- `--thread-state` declares the runtime's per-thread state thread-local in the lowered code and gives each thread its own
  cache cells (a send's, an instance variable's, an operator's, a Symbol's), zeroed at its start. A threaded build runs one
  thread as fast as a plain one: `pathb-ir-flat` on `sqlite3.c`'s IR takes 1.01 s either way with 8-byte values (1.32 s with
  the caches off, `--no-rt-direct --no-ic`, which also works). The cells that hold a value of the program (a literal's String
  or Float, a constant's slot) stay the process's, and are not filled while a ThreadRactor runs.
- An object a ThreadRactor did not make is not protected from its writes: sharing an unfrozen object is a data race.
- A thread's static storage is under 1 MB of the runtime's (the big lookup tables are asked for at their first use) and the
  lowered program's cells (3 MB for scripts/nfld.rb), cut from its stack's mapping, which has 8 MiB of room for it on top of
  the program's stack (`MRBBC_WORKER_STACK`, 16 MiB). Eight workers that return at once take 0.7 ms.
- The stack of a joined worker is kept for the next one, up to `MRBBC_WORKER_STACKS_KEPT` of them (64; 0 leaves every stack
  to the C library): the C library clears the thread's storage at each start, and on a new mapping every page of that is a
  fault. Each kept stack has a guard page below it.

## C level

`mrbbc_worker_start(fn, data)` and `mrbbc_worker_join(w, &ret, &error)` (mrbrt.h) are what it is made of.

## Scaling

One shared Array of 192,000 pairs, 64 passes that fill a Hash, split over n ThreadRactors (32 processors, the machine not idle):

| ThreadRactors | 1 | 2 | 4 | 8 | 16 |
| --- | ---: | ---: | ---: | ---: | ---: |
| seconds | 1.74 | 0.87 | 0.47 | 0.29 | 0.23 |

## Tests

`tests/mrbbc/runtime/worker_test.c` (run.sh: plain, a small threshold, ThreadSanitizer) and
`tests/mrbbc/lower/thread_ractor_basic.rb`, which `tests/mrbbc/lower/run.sh` runs only with
`RT_CFLAGS="-DMRBBC_THREADS=1 -pthread" MRBBC_LOWER_FLAGS="--thread-state"`.
