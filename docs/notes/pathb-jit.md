# pathb-jit: Path B's IL to machine code in process

`tools/pathb-jit` compiles the IL that Path B writes ([docs/il](../il/il.txt)) to machine code in memory, in the calling process: `tools/pathb-cg` makes the
assembly, `tools/qbe-as` the objects, and a loader puts them into memory. It is the code generator and the assembler of a normal build, so the code is the same as
a native build's (without its `-O` extras: loops are not vectorized). There is no child process, file or `dlopen`. `lib/eval` can run snippets with it ([eval.md](eval.md), "In process").

It took the place of `tools/qbe-mir` (qbemir), which had two code generators of other projects, MIR and sljit (the submodules `3rd/mir` and `3rd/sljit`), and a translator
from the IL for each. Those, `scripts/setup-qbe-mir.sh` and the `QBEMIR_*` variables are gone.

```
ruby scripts/pathb-jit.rb        # build/pathb-jit: libpathb-jit.so, libpathb-jit.a, pathb-jit, libnfcxxld.so
build/pathb-jit/pathb-jit [--time] [--slots] [--profile N] [--tier SIZE] [--osr SIZE] [--auto | --auto-thread] [--cache DIR] [--threads N] [-l LIB]... FILE.ssa... [-- ARG...]     # runs the units' main
tests/pathb-jit/all.sh           # the tests; PATHB_JIT_ARCH=aarch64 or riscv64: with that machine's cross compilers and qemu
```

The IL of a program: `NFCXX_PATHB_IL=1 nfcxx -c X.cpp -o X.ssa`. C++ needs `-l libstdc++.so.6 -l libatomic.so.1 -l build/pathb-jit/libnfcxxld.so` (long double, `__int128`).

The machines are x86-64, AArch64 and RISC-V (64 bits), all on Linux: the one that the library is built for. `CXX=riscv64-linux-gnu-g++ CC=riscv64-linux-gnu-gcc ruby
scripts/pathb-jit.rb` builds `build/pathb-jit-riscv64`.

## The library

`tools/pathb-jit/pathb-jit.h` has the interface. A `PathbJit` is a context: add units of IL text (`pathb_jit_add_il`), link once (`pathb_jit_link`), run the constructors
(`pathb_jit_init`), and take addresses (`pathb_jit_sym`). More units can come later ("After the link"). Contexts are independent, and any number of them may be used in any number of threads. An error is a message with the
unit's name and the line (`pathb_jit_error`), and the process goes on.

- A name that the units do not define is looked up with `dlsym`; two units with a local function of the same name have one each.
- `pathb_jit_fini` runs the destructors, those that the code registered with `__cxa_atexit` too, as a `dlclose` does, and `pathb_jit_free` frees the code. Both refuse when the code
  imports something that registers a handler which cannot run early (`atexit`, `on_exit`, the destructor of a `thread_local` object).
- The `.so` has the C++ runtime inside and exports `pathb_jit_*` and GDB's two names. The `.a` is one object with the same names; the host links `-ldl -lpthread`.

## How it works

1. `compile.cpp` finds where each definition of a unit begins, without reading it, and cuts the unit into parts. Up to four threads (`pathb_jit_threads`) take the parts, when there
   are 12 KB of IL for each; a small unit stays in the caller's thread. A part is read, compiled and assembled by itself: all of its types, and its own data and functions. Within a part each
   stage goes over 48 functions before the next stage starts, which keeps the stage's code in the processor's cache (a tenth of the time).
2. What the unit does not define is reached through a slot, as in position-independent code, and calls that are too far through a stub.
3. `load.cpp` puts the sections of all objects into one mapping, resolves the names (the first definition that is not weak) and applies the relocations (`reloc.cpp`); then the code becomes
   executable and read-only. The unwind tables go to the process's unwinder, so exceptions pass between the code and the host.

What Path B adds to its assembly is a comment of the IL, `# pathb-WORD ...`: `startup` (constructors and destructors), `text` (assembly), `object` (an object: the helpers of GNU vectors,
which the C++ compiler makes), `weak`, `alias`, and AArch64's `hidden-...`. The small functions that `scripts/pathb-ssa-build` appends (`pathb_check`, `__pathb_fence`, ...) are the
library's own.

### Inline asm

An inline `asm` is a function in assembly, in a `# pathb-text` comment ([inline-asm.md](inline-asm.md)). `tools/qbe-as` assembles it in process; what it refuses goes to `$CC`
(or `cc`) in a child process, as everything does with `PATHB_JIT_AS=cc`. `PATHB_JIT_DEBUG=1` says which one it was. Unlike a linker, the loader has no indirect functions (`ifunc`).

### Thread-local data

The address of a thread-local variable is the result of a call (`tls.cpp`), made once per function where all of its uses are behind it and outside of loops. Each thread gets a context's block when it
first asks, and it is freed when the thread ends, after the destructors of `thread_local` objects.

### Frame and return addresses

`__builtin_frame_address(0)` and `__builtin_return_address(0)` are calls that read the caller's frame, as in a native build. On riscv64 the code keeps no chain of frames, so
`__builtin_frame_address(1)` has no meaning there.

### Memory

Small vectors that are made and dropped took a quarter of the compile time with `malloc`. `tools/pathb-cg/alloc.cpp` has a `new` and `delete` of its own with lists of free blocks by size, without locks,
for a thread while a `cg::Heap` lives; the `pathb-cg` program uses it too. In `libpathb-jit.a` they are not there, as they would be the host's.

## After the link

A context can get more units while its code runs, and a function can get other code (`tests/pathb-jit/host/update.cpp`).

- `pathb_jit_update(j, NAME, TEXT, LEN)` compiles and loads one more unit, and gives its number. It may name what the earlier units export; what no unit has is looked
  up with `dlsym`, as at the link. Its constructors run there, when `pathb_jit_init` was called.
- With `pathb_jit_slots(j, 1)`, before the first unit, an exported function of the new unit that an earlier unit exports is new code for that function. Without it that is
  an error, as is a second definition of data or of a function that is not code of Path B's (inline asm). A weak definition of something an earlier unit has is the earlier
  one's, as for a linker. A function that is not exported belongs to its unit: a later unit's function of that name is another one, and it cannot get new code.
- `pathb_jit_remove(j, UNIT)` frees a later unit: its destructors run (each later unit has a `__dso_handle` of its own), the unwind tables and the debugger's entries go,
  and the memory is unmapped. It refuses a unit that a slot still has code of, one that a later unit names something of, and one that imports `atexit` or the like.
  `pathb_jit_collect(j)` frees all later units that export no name of their own and whose code no slot has: the ones that an update replaced.
  `pathb_jit_units` counts the units and their memory.

**How a call reaches a function.** With slots, each exported function of Path B's code has a stub (`jmp *slot(%rip)`; `adrp`, `ldr`, `br` on AArch64; `auipc`, `ld`, `jr` on
RISC-V) and a slot, a word of the unit's data with the address of the function's code. The stub is the function's address for everything: a call from another unit, a
pointer in code or data, `pathb_jit_sym`, the constructors' table. So a pointer that was taken before an update runs the new code, and two pointers to a function are
equal whatever code it has. New code is one atomic store to the slot; no code is rewritten, and a frame that is in the old code ends there. Only the unwind tables and
the debugger's symbols name the code itself. A call of a function of the same unit reads the slot itself (`mov slot(%rip), %r11; call *%r11`), which saves the stub's
jump; the unit's symbol for that is `__pathb_jit_slot.NAME`. A later unit's calls do the same when the slot is within reach of the instruction (the loader asks for
memory near it), and go through the stubs otherwise. A tail call is a jump to the stub, for which the unit's exported functions are compiled as names of another unit.
The code cache's key has the two settings.

What the indirection costs, in instructions of one call (callgrind, `tests/pathb-jit/bench.sh`) and in time (x86-64, ms, the best of 9 runs of 15 calls):

| | as it is | all functions exported | with slots, through the stub (a build without the slot read) | with slots |
|---|---:|---:|---:|---:|
| `kfib(27)`, million instructions | 9.22 | 9.22 | 9.85 | 10.49 |
| `kfib(32)`, ms | | 8.85 | 12.9 | 9.7 |
| `kdot(500)`, `kmatmul(5)`, `kcollatz(20)`, million instructions | 3.09, 4.63, 17.30 | the same | the same | the same |

A call costs one instruction more through the stub and two more with the slot read, but the stub's jump is a second branch whose target the processor has to predict:
`kfib`, which does nothing but call, is 46% slower through the stub and 10% slower with the slot read. Code without calls of exported functions is the same. So slots
are off by default, and a function that is not exported has none with `pathb_jit_slots(j, 1)`.

With `pathb_jit_slots(j, 2)` the functions that are not exported have slots too, so that `pathb_jit_tier` can give them new code. The object names them as global and
hidden (`.private_extern` in Mach-O); the loader keeps them the unit's own, and `HOT` and `pathb_jit_name` name them by the unit (`pathb_jit_sym` takes that name). Such a
function's address is its stub's as well: code that compares a return address with the address of a `static` function finds it outside of the function
(`tests/c/builtin_frame.c` and `builtin_extract_return_addr.c`, which `cases.sh` leaves out there).

**What the host promises** when it removes or collects a unit: no thread is in the unit's code, nor between the read of a slot and the call (a thread that has been
outside the context's code since the update is in neither), and no address of the unit's data or of its own functions is kept anywhere. The library does not look
at stacks. `pathb_jit_update` and the others are for one thread at a time, as all calls on a context are; the other threads may run the code meanwhile.

Not done: a function's `static` data is the unit's, so new code starts with new data; thread-local variables of an earlier unit are reached (through the call above),
but a thread's block of a removed unit is freed only when that thread ends (the calling thread's at once).

## Profile

`pathb_jit_profile(j, PERIOD, WHAT, HOT, USER)` makes the units that are compiled from then on count (`tests/pathb-jit/host/profile.cpp`; `pathb-jit --profile N`). It is a step
on the code generator's form of a function before its first pass (`profile` in `compile.cpp`), so it is the same on every machine, and the code cache's key has the settings.

- **Entries.** A function's record is data of its unit (`__pathb_jit_prof.NAME`: the count, the context, and the sites). The entry block takes one from the count and tests
  it; when it is used up, a block of its own calls the library, which calls `HOT(USER, NAME, SITES, N)` and sets the count to what that returns (0: never again for this
  function). The call must cost the other entries nothing, so the parameters are stored in the frame before it and loaded behind it, and none of them needs a register
  that a call keeps. `HOT` runs in the thread of the code and may call `pathb_jit_update`; the entry that it was called from goes on in the code that counted.
- **Loops** (`PATHB_JIT_LOOPS`). A block with a jump back (to a block on the way from the entry to it) takes one from the count as well, without a test: a call there would
  have every value of the loop live across it, which costs a tight loop its registers. So a loop makes the count run out sooner, and `HOT` is called at the function's
  next entry. In a function with loops the count is a temporary, read at the entry and written at each return: in memory it is a load and a store that each round waits
  for, which made `kdot`'s loop of five instructions 3.8 times as slow. What the function's calls and other threads count meanwhile is lost.
- **Sites** (`PATHB_JIT_SITES`). Before each of a function's first 16 calls of a temporary the code stores the callee in the record and adds to a count when it is not
  the one before (six instructions). `HOT` gets the records: a site with one callee has `changes` 1. `pathb_jit_name` gives the name that an address is exported under.

Not counted: a function with a vector parameter has no test at its entry, and one whose parameter is assigned as a `w` and as an `l` neither.

What it costs (`tests/pathb-jit/bench.sh`: million instructions of one call, counts that never run out; and ms, the second best of 7 runs of 15 calls):

| | as it is | entries | and loops | and sites |
|---|---:|---:|---:|---:|
| `kfib(27)` | 9.22 | 13.03 | 13.03 | 13.03 |
| `kdot(500)` | 3.09 | 3.09 | 4.63 | 4.63 |
| `kmatmul(5)` | 4.63 | 4.63 | 6.87 | 6.87 |
| `kcollatz(20)` | 17.30 | 17.30 | 19.16 | 19.16 |
| `kinl(200)` (a loop of two small calls) | 4.80 | 8.40 | 8.60 | 8.60 |
| `kind(200)` (a loop of a call through a pointer) | 2.80 | 4.60 | 4.80 | 5.80 |
| `kfib(32)`, ms | 8.8 | 13.0 | 13.8 | 13.8 |
| `kdot(20000)`, ms | 10.2 | 10.2 | 10.3 | 10.3 |
| `kmatmul(100)`, ms | 4.4 | 4.5 | 7.1 | 7.1 |
| `kcollatz(300)`, ms | 57.6 | 54.6 | 54.0 | 53.9 |
| `kinl(20000)`, ms | 100.9 | 110.7 | 112.0 | 112.1 |
| `kind(20000)`, ms | 60.0 | 69.2 | 75.1 | 80.6 |

An entry costs six instructions (the load, the subtraction, the store, the test and its jump, and the frame's room for the parameters), which is half as much again for
`kfib`, whose function is 15 instructions, and a tenth for a loop that calls two small functions. A loop's round costs one to three cheap instructions.

## A hot function again

`pathb_jit_tier(j, NAME, SIZE)` compiles an exported function again and gives its slot the new code, as `pathb_jit_update` does (`tests/pathb-jit/host/tier.cpp`;
`pathb-jit --profile N --tier SIZE` does it for each function whose count runs out). It needs the slots, and the profile on when the function's unit was compiled: only
then is a unit's IL kept. The new unit is the function alone. The names that it uses are looked up in its own unit first (the unit's functions that are not exported, its
data, its thread's variables), so the function's static data is the same as before. The new code has no counts. What of a unit is needed for this (where its definitions
begin, its types, what it exports) is found once and kept: compiling one of the 400 functions of a unit again takes 0.12 ms, and 0.49 without that.

Two changes are made on the code generator's form of the function before its passes (`inline.cpp`; `tools/pathb-cg` has no inliner, Path B inlines before it writes the IL
and knows nothing of what ran):

- **Small functions of the unit are inlined**: a call of a function with at most `SIZE` instructions and blocks becomes that function's blocks, with its places in the
  frame added to the function's own, and then the calls in what that brought, once more. The function grows by at most 16 times `SIZE`.
- **A test for the one callee** of a call through a pointer: where the profile's record of the site has one callee (`PATHB_JIT_SITES`), which is such a small function of
  the unit, the call becomes `if (the pointer == that function) its blocks; else the call`.

What is not inlined, because the copy would not have what the function relies on: a variadic function; one that returns or takes a structure, a parameter narrower than a
word or an environment; one with landing pads, or a call that a landing pad follows; one that takes room on the stack that is not a constant, or not at its entry; one that
calls `setjmp` or its like, or asks for its frame or return address; and an exported function whose code is not what this unit's IL says any more (it got new code, or
another unit's definition stands for it).

When an inlined exported function gets new code (`pathb_jit_update`), the functions that have it inside go back to the code that they had before `pathb_jit_tier`, with the
same store to the slot: that code calls the function through its slot. Its counts have run out, so the host decides whether to compile it again. `pathb_jit_collect` frees
the unit of a `pathb_jit_tier` when no slot has its code, under the same promise as for the others.

What it gains (`tests/pathb-jit/bench.sh` and `bench.sh --time`: the counts run out after 1000, each function that got hot is compiled again, and the third call of the
kernel is measured):

| | as it is | with slots | counting (loops, sites) | again, nothing inlined | again, `SIZE` 24 |
|---|---:|---:|---:|---:|---:|
| `kfib(27)`, million instructions | 9.22 | 10.49 | 13.03 | 10.49 | 6.49 |
| `kinl(200)` | 4.80 | 5.60 | 8.60 | 5.60 | 3.00 |
| `kind(200)` | 2.80 | 3.00 | 5.80 | 3.00 | 3.20 |
| `kdot(500)` | 3.09 | 3.09 | 4.63 | 3.09 | 3.09 |
| `kmatmul(5)` | 4.63 | 4.63 | 6.87 | 4.62 | 4.62 |
| `kcollatz(20)` | 17.30 | 17.30 | 19.16 | 17.30 | 17.30 |
| `kfib(32)`, ms | 8.8 | 9.8 | 13.9 | 8.9 | 5.0 |
| `kinl(20000)`, ms | 101 | 106 | 114 | 109 | 55 |
| `kind(20000)`, ms | 62 | 77 | 81 | 76 | 26 |

`kfib` has itself inlined two levels deep (six calls less of seven), `kinl` its two calls of each round, and `kind` the test and the callee in the place of a call through
a pointer: that is 0.2 million instructions more than the call, and less than half the time, because the processor no longer waits for the call and the return. The
kernels without calls (`kdot`, `kmatmul`, `kcollatz`) only lose their counts.

**From the code cache.** With `pathb_jit_cache` the new code of a function (and a continuation, below) is a file of its own there. Its key is the hash of the unit's text,
the settings, the function, `SIZE`, the callee that each site has a test for, by name, and the functions of the unit whose code is not what its IL says; a
continuation's has the block too. Addresses and counts are not in it, so another process with the same profile finds it. The file also keeps which functions are inside, which
`pathb_jit_update` needs. It takes 0.02 ms a function in the place of 0.12.

## Into the new code from a loop

With `pathb_jit_osr(j, SIZE)` a loop that is entered once and runs long does not keep the code that it was entered with (`tests/pathb-jit/host/osr.cpp`; `pathb-jit --profile N
--osr SIZE`). The count is tested at the start of each round of a loop too (the loop's head, behind its phis). When it runs out there, a block of its own stores the values that are live at the head in a buffer in the
frame, 8 bytes each, and calls the library, which gives the address of the function's **continuation** at this head: the function whose entry loads the values from the buffer and
jumps to the head. It is made from the IL as `pathb_jit_tier` makes a function: no counts, with inlining and tests for the callees seen. The frame calls it and returns
what it returns, so the old frame stays below the new one until then. Its room on the stack (`alloc` at the entry) stays where it is, and the continuation gets
the addresses. An exception passes through the old frame, which has no landing pad for that call: the continuation has the function's own.

A continuation is made once for a head and used by every frame that leaves there, in any thread. It is a unit of the context: `pathb_jit_collect` frees the ones that are not given to frames any more, and a unit's go
with it. When an inlined function gets new code they are dropped, and the next frame gets a new one; a frame that is in one ends there. As the code calls the library
from any thread now, the context has a lock; a frame that finds it taken goes on counting and tries again.

These are not left, and their loops count as without this: a variadic function; one that returns a structure or a vector, or has an environment; one with room on
the stack that is not a constant or not at the entry; one that calls `setjmp` or its like, or asks for its frame or return address; and one with cleanups of C
(`__attribute__((cleanup))` with `-fexceptions`). Nor a head with more than 256 live values, with one that is a vector, or that is a landing pad.

The test costs a round one more jump than counting does (`kcollatz(20)`: 21.1 million instructions, 19.2 with counts alone and 17.3 as it is), for as long as the counting code runs. The
continuation of an inner loop is a function with that loop's middle as its entry, which gives the loops around it another shape: `kcollatz` runs the same instructions there and takes a
tenth longer than when it is entered at its start.

`tests/pathb-jit/fuzz.sh` runs random C programs with nested loops, whose functions call each other, in five such ways, and compares the output with the program's as it
is. It found that `tools/pathb-cg` mixed up two values on the edges into a loop when the last block of a function jumps back and keeps values in registers, which a
continuation's does and Path B's functions seldom do: the registers of that last block were taken for those of phis that live in the frame. The code of the first 300 programs as they are was the same before the repair and after.

## By itself

`pathb_jit_auto(j, THREAD)`, before the first unit, is all of the above without a word from the host (`tests/pathb-jit/host/auto.cpp`; `pathb-jit --auto`, `--auto-thread`): slots for all functions,
the profile with loops and sites, a function compiled again when its count runs out, and frames that leave their loops. It is off by default. With `THREAD` a thread of the
context's own compiles, and the code goes on as it is until that is done; `pathb_jit_fini`, `pathb_jit_free` and the exit of the process wait for what it is at. After `fork` the
child has no such thread and compiles nothing again.

- The **period** is 10000. The long kernels take the same time from 1000 up; what ends soon after the count does pays for compiling and gets nothing back (`kfib(20)`, 22000 calls:
  0.03 ms as it is, 0.25 by itself, 0.07 with the thread).
- The **size** is 24. 40 and 80 gave the same times.
- When a count runs out in a loop but the function was entered often (its loops are short), the function is compiled again and not a continuation: the next entry has the new code.
- When an inlined function gets new code and its callers go back, their counts start again.
- The code of a function goes into a chunk of 1 MB that many share. A mapping for each made 400 small functions 3.4 times as slow as their unit, by misses of the instruction cache and
  its page table. While code is added, the page that it shares with the code before it can be written to and run for a moment; the other pages never are both. macOS has a mapping for each.

The first call of each kernel, with all the compiling in it, in million instructions, and longer ones in ms (the second best of 15 processes, on a
machine with other work: differences under a tenth mean little):

| million instructions | as it is | by itself | with the thread (its instructions are in it) | the third call |
|---|---:|---:|---:|---:|
| `kfib(27)` | 9.22 | 7.62 | 7.61 | 6.49 |
| `kdot(500)` | 3.09 | 3.78 | 3.72 | 3.09 |
| `kmatmul(5)` | 6.81 | 7.89 | 7.24 | 6.81 |
| `kcollatz(20)` | 17.30 | 17.87 | 17.94 | 17.30 |
| `kinl(200)` | 4.80 | 3.88 | 5.99 | 3.00 |
| `kind(200)` | 2.80 | 4.00 | 4.36 | 3.20 |

| ms | as it is | by itself | with the thread | a later call |
|---|---:|---:|---:|---:|
| `kfib(32)` | 9.1 | 5.3 | 6.4 | 4.9 |
| `kinl(20000)` | 104 | 54 | 56 | 52 |
| `kind(20000)` | 66 | 27 | 29 | 26 |
| `kdot(20000)` | 10.8 | 11.0 | 11.9 | 10.2 |
| `kmatmul(100)` | 8.5 | 8.7 | 10.1 | 8.5 |
| `kcollatz(300)` | 66 | 71 | 71 | 59 |

**When it loses.** The code that counts takes longer to compile, and slots, tests and packing cost something for good, so only small functions that are called much win. A program
of 400 functions with a small loop each, all hot and none with a call to inline, took 22 ms to link in the place of 7.4 (one processor), and then 355 ms in the place of 288. A program
of four such functions linked in 2.4 ms and not 1.3, and ran in the same time.

Not done: a frame that is in a continuation, or in code without counts, does not change again; there is one level above the counting code; and the profile itself is not kept
from one process to the next, so each one counts again before it finds the new code in the cache.

## macOS

On Apple silicon the same commands build and test it; the libraries keep their `.so` names. There is no x86-64 macOS target. What differs from AArch64 Linux:

- **Objects:** `tools/qbe-as` and `cc` write Mach-O. `macho.cpp` makes the ELF object of it that says the same (names without their first underscore, `__eh_frame` as `.eh_frame`,
  `__mod_init_func` as `.init_array`, macOS's relocations as AArch64 ELF's), so there is one loader, and the code cache has ELF objects there too.
- **Frames:** the compact unwind tables are for the linker, so qbe-as writes an `__eh_frame` entry for every function here. macOS 15's unwinder crashes when an exception lands in code
  that was registered with `__register_frame` and has no Mach-O header, so `frames.cpp` answers the unwinder's lookups (`__unw_add_find_dynamic_unwind_sections`) with the tables and a
  header. Before macOS 14, which lacks that, it is `__register_frame` (not tested).
- **Thread-local data** has no descriptors (`cg::Options::plain`): it is reached by the call above, as on Linux.
- **Calls** follow Apple's convention: arguments on the stack take their own size, and variadic ones are all on the stack.
- **A jump table's** targets are the function's symbol and a distance in Mach-O. `macho.cpp` makes them places in the section, as the symbol of a function with a slot is its stub's.
- **Inline asm** has Mach-O syntax.
- **Memory:** the library there has the process's `new` and `delete`, not `alloc.cpp`'s: libc++ is a library of its own, which would free with its `delete` what code inlined in
  this one took with ours. (On Linux the C++ library is inside.) The `pathb-jit` program has `alloc.cpp`'s, which all of its process uses then.

Not there: data that holds an address in 32 bits (a process has no memory in the first 4 GB), a difference of symbols whose second one is in another section, a debugger's view of the code (LLDB
does not read ELF objects there), line numbers, and a hardened runtime (untried: it would need the entitlement `allow-unsigned-executable-memory`).

`PATHB_JIT_ARCH=aarch64 PATHB_JIT_MACHO=1 tests/pathb-jit/all.sh` runs the suites with macOS's objects and calling convention on Linux, with AArch64's cross compiler, clang and qemu. The code under
`__APPLE__` (the unwinder, the C++ runtime) runs in CI's macOS job only.

## Code cache

`pathb_jit_cache(j, DIR)` keeps the objects of a context in one file, named by a hash of the units and of the library's build. It is checked against damage, and read, loaded and relocated instead
of compiling; a file is written under another name and renamed. The directory stays within `PATHB_JIT_CACHE_MAX` bytes (with `K`, `M` or `G`; 256M by default, 0 for no bound): a write
that goes past it removes the files that were used least recently, down to three quarters. `pathb-jit --cache-trim DIR` does it by hand. What `pathb_jit_tier` makes is in files of its own ("A hot function again").

## Debuggers

GDB's JIT interface gets the objects with their addresses, when the process is traced at the link or with `PATHB_JIT_GDB=1`: names in backtraces, breakpoints by name, the call frame information of inline
asm, and lines (`NFCXX_IR_LOC=1 nfcxx -g`, `pathb-ssa-build --debug-lines`). `PATHB_JIT_GDB=0` turns it off. `PATHB_JIT_DUMP=1` prints the assembly.

## Cost

x86-64, 4 cores, ms; the best of 80 to 150 rounds of a new context, its link and its release (MIR: 12). `big.ssa` is 500 small functions (360 KB of IL), `eh.ssa` the 372
functions of `tests/pathb-ir/eh_libstdcxx_throw` (400 KB), "one function" is `$kdot` alone. qbemir's columns are its last version's, which compiled in one thread; sljit's code had
counters by default, so that MIR could compile the hot functions again.

| compile | pathb-jit | with 2 threads | with 1 thread | sljit | sljit with counters | MIR `-O0` | MIR `-O2` |
|---|---:|---:|---:|---:|---:|---:|---:|
| `big.ssa` | 4.5 | 8.0 | 13.4 | 3.8 | 5.4 | 41 | 91 |
| `eh.ssa` | 4.0 | 6.7 | 11.7 | 5.2 | 6.2 | 33 | 66 |
| one function | 0.05 | 0.05 | 0.05 | 0.07 | | 0.21 | 0.29 |
| `big.ssa` from the cache | 0.24 | | | 0.51 | | | |
| `eh.ssa` from the cache | 0.40 | | | 0.78 | | | |

One thread alone needs 2.3 to 3.5 times sljit's time, which allocated registers in one pass and optimized nothing, and less than MIR at any level.
Where one thread's time goes (ms a unit, `big.ssa` and `eh.ssa`): reading the IL 2.1 and 2.2, SSA 0.7 and 1.0, the optimizer 1.0 and 1.0, instruction selection 0.9 and 0.8,
register allocation 3.9 and 2.9, writing the assembly 0.8 and 0.7, the assembler 1.9 and 2.7. Half a millisecond more was the system's: a block of more than 8 KB was
malloc's, which maps and unmaps the large ones (the text, the object, a section's bytes) each time; a thread keeps the last ones it freed now (`alloc.cpp`). No function has more than 5% of the instructions (callgrind). The assembler
keeps the bytes of each instruction line that names no symbol, by the line's text (`Asm::instruction`): a unit has a few hundred different ones, so nine in ten lines are
not parsed. The text between the two is still a quarter of the time, but little of that is the text as such. Handing the assembler instructions without text was tried (the emitter's
pieces noting a name and operands as they print, a session of the assembler that takes them, and the bytes kept by name and operands): the objects were the same, and a unit
took 13.2 ms where the text takes 12.4. A repeated line costs about 55 ns to write and 40 ns to find, and operands as data cost as much to pass, compare and encode. Of the
assembler's 2.5 ms, the lines that are found again are a quarter; the rest is writing the object (0.8 ms), the directives (unwind information above all) and the lines that
name a symbol (jumps and calls), each of which can get a short path of its own in the assembler, as a byte of data on a line has.

`big.ssa` is all loops over arrays, which `hoist` and `reduce` (`opt.cpp`) work on: 1.7 ms of its 13.4 are theirs. For that, the product of two 48x48 matrices of
doubles (`kmatmul` of `tests/pathb-jit/host/kernels.ssa`) is 4.63 million instructions for 5 times where it was 6.81, and 6.5 ms for 100 times where it took 8.2. The place of a
loop in memory made as much of a difference, 3.8 to 6.5 ms for the same code; a small loop no longer crosses a line of the cache (`pathb-cg.md`, "The stages"), and it takes 4.4 ms.
Differences of some percent in ms alone say little of the code. `eh.ssa` has few such loops and takes what it took.

qbemir could compile a function at its first call, and compile sljit's hot functions again with MIR. Here all of a unit is compiled at the link; what can change
afterwards is in "After the link", what the code can count in "Profile", and what is done with that in "A hot function again", "Into the new code from a loop" and "By itself".
