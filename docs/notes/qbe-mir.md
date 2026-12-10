# qbemir: QBE IL to machine code in process, through MIR

`tools/qbe-mir` compiles QBE IL (what Path B, and any other front end of `3rd/qbe`, writes) to machine code in memory,
in the calling process, with [MIR](https://github.com/vnmakarov/mir). There is no `.s` file, assembler, linker,
`dlopen` or child process. It is the first step towards a low-overhead JIT for nfcxx: today `lib/eval`, `lib/ffi` and
the numeric tier of `lib/ast` run the whole `nfcxx -shared` pipeline and then `dlopen` the result.

```
scripts/setup-qbe-mir.sh        # build/qbe-mir/libqbemir.a, qbemir-run and libnfcxxld.so (MIR: the submodule 3rd/mir)
build/qbe-mir/qbemir-run [-O N] [--eager] [--dump] [--time] [-l LIB]... [--driver X.c]... X.ssa... [-- ARGS]
tests/qbe-mir/run.sh            # QBE's own tests (3rd/qbe/test) through qbemir
tests/qbe-mir/cases.sh          # tests/cases/*.cpp: nfcxx (Path B) -> pathb-ssa-build --il -> qbemir-run
```

The library API is in `tools/qbe-mir/qbemir.h`:
- `qbemir_new(opt)`
- `qbemir_add_il(q, name, text, len)`
- `qbemir_add_c` (C through MIR's c2mir, for test drivers)
- `qbemir_link(q, lazy)`
- `qbemir_init(q)` (static constructors and destructors)
- `qbemir_sym(q, name)`

## MIR's source

MIR is the submodule `3rd/mir`: the fork [take-cheeze/mir](https://github.com/take-cheeze/mir) of
[vnmakarov/mir](https://github.com/vnmakarov/mir). Each change qbemir needs in MIR is a branch there, on upstream's master:

| branch | what it adds |
|---|---|
| `code-hook` | `MIR_gen_set_code_hook`: each function's code, frame and calls, for qbemir's unwind tables (see "Exceptions") |
| `code-relocs` (on `code-hook`) | `MIR_gen_set_relocatable`: code with no address folded in, and its relocations reported to the hook, for the code cache (see "Code cache") |
| `ra-gap-search` | the register allocator's search of live range gaps a bitmap word at a time, and `gap_lr_spill_cost` without regrowing a bitmap: the same code, in less time for a long function (see "Exceptions", cost) |
| `lazy-gen-lock` | lazy generation one function at a time: two threads' first calls generated at once and broke the generator |
| `nfcxx` | all of them merged: the branch the submodule follows |

The submodule follows `nfcxx` (`branch = nfcxx` in `.gitmodules`). To update MIR, rebase the branches onto upstream,
merge them again into `nfcxx` and push them, then `git submodule update --remote 3rd/mir` and commit the new submodule
commit.

## How it works

**The parser.** QBE's own parser (`parse.c`, `util.c`, `cfg.c` of `3rd/qbe`, unchanged) reads the IL. `parse.c`'s
`err()` calls `exit(1)`; `parse-hooks.h` is forced into it (`-include`) so that the message goes to a memory stream and
the exit returns to `qbemir_add_il` with an error. No QBE pass runs: MIR does register allocation and its own
optimizations.

**The translator (`qbemir.c`).** Each IL unit becomes one MIR module:

- **Temporaries** become MIR variables (i64, f or d by class). A `w` value sits in an i64 whose upper half is
  undefined, as MIR's 32-bit (`*S`) instructions leave it, and every `w` use reads only the lower half.
- **Phis** become copies. Each phi has a staging variable that every predecessor writes before its jump and the block
  reads on entry, so no parallel-copy ordering is needed.
- **Aggregates by value** are classified as `amd64/sysv.c` does. They are passed as MIR block arguments of the matching
  case (`MIR_T_BLK + 1..4`), or `MIR_T_BLK` in memory once the 6 integer or 8 SSE registers are used up. An aggregate
  returned in registers is MIR's multiple results; one returned in memory is an `RBLK` argument. Call-result buffers
  are allocated once on entry, aligned to the type.
- **`xadd` and `cmpxchg`** are calls of `__atomic` helpers in `qbemir.c`.
- **`blit`** is inline loads then stores up to 64 bytes, and a call of `memmove` above that.
- **`hlt`** calls `abort`.

**Linking units.** Units meet only at the C ABI. An IL unit's exports are not MIR exports, and its imports carry a
private prefix, so the resolver binds both by address: first IL exports, then C units' exports, then `dlsym` in the
process. Within a unit, MIR binds calls directly and may inline them. Such a call follows the callee's real result
signature, because QBE lets a call take a value its callee does not return.

**Path B's extras.** `scripts/pathb-ssa-build` adds to its assembly what the IL alone does not say; qbemir does the same
in process:
- the helpers of its `ASM_HELPERS` (`pathb_check`, `__pathb_fence`, `__pathb_barrier`, ...) are functions in
  `qbemir.c`, except `__pathb_retaddr`, `__pathb_frameaddr` and `__pathb_sp`, which read QBE's frame layout;
- `# pathb-startup .init_array|.fini_array PRIO SYM` lines: `qbemir_init` calls the constructors in priority order and
  registers the destructors with `atexit`. After that the context must live until the process exits, since exit
  handlers (and `__cxa_atexit`'s, for C++ statics) run its code; `qbemir-run` exits without `qbemir_free`;
- `__dso_handle` is one object of `qbemir.c` for all MIR code;
- `be/nfcxx_ldrt.c` (long double, `__int128`, `__builtin_cpu_*`), which native links take as `libnfcxxld.a`, is built as
  `build/qbe-mir/libnfcxxld.so` for `qbemir-run -l`, with `libstdc++.so.6` and `libatomic.so.1`.

**Over-aligned data.** MIR places data at its own alignment (16 at most). A datum aligned above that is allocated by
qbemir (`aligned_alloc`) and reached through an import whose name holds its address; each pointer inside it is copied,
after `MIR_link`, from an anonymous MIR ref data item holding the same reference.

## Not supported (refused with a message)

- `env` parameters and arguments;
- thread-local symbols;
- 4-byte data references.

## Exceptions

C++ exceptions work through MIR's code: thrown in it or in native code, caught in it or in native code, with
destructors, rethrow, exception specifications and `noexcept` as Path B's IL describes them (QBE's `ehtype`, `ehpad`,
`ehunwind`, `ehspec`, `ehspecpad`, `ehnoexcept`, `ehnothrow` directives, and the older `eh.lp` cleanup pad).

**Unwind tables.** MIR writes none, so qbemir does, when MIR has made a function's code. The `code-hook` branch of the fork
(see "MIR's source") adds `MIR_gen_set_code_hook`, which reports each function's code,
its frame and the code range of each call insn. With a hook set, every function that has a frame keeps the frame pointer, so
one CFI rule holds at every call: CFA = rbp + 16, rbp saved at CFA - 16, each callee-saved register where the prologue
stored it. qbemir writes a CIE and an FDE per function into memory and registers them with `__register_frame`
(`qbemir_free` deregisters them). A leaf with no frame gets none: it is never in a stack the unwinder walks.

**LSDA.** A function with exception tables also gets an LSDA in the Itanium ABI format, built the way QBE's emitter
builds `.gcc_except_table` (`3rd/qbe/emit.c`): call sites, action chains, typeinfo pointers (absolute) and specification
lists. libstdc++'s `__gxx_personality_v0` reads it and does all the matching. A call site is the code of its call insn,
which the hook reports by the insn's prototype (each call has its own). Such calls go through a register, so MIR's link
does not inline their callee out of the table's reach, nor a callee that has tables of its own.

**Landing.** MIR has no notion of an edge from a call to a landing pad, and its register allocator would not hold at
one. So the personality is wrapped: when libstdc++'s installs a landing pad, the wrapper keeps the exception and the
selector for this thread and resumes the frame at the call's own return address instead, as if the call had returned.
After every call that has a landing pad, the code tests whether an exception landed, and on that rare path branches out
of line to the pad's dispatch, which takes the exception and the selector, then to the pad, whose `ehptr` and `ehsel`
read them. That branch is an ordinary MIR edge, so register allocation sees it. The stack and the callee-saved registers
are what the unwinder restored, exactly as at a return. The test is one of two:
- In a function with few such calls (fewer than 16), a global count of the exceptions landed and not yet taken, in any
  thread. Each call has a block of its own: it takes this thread's exception and goes to the pad, or, when the count
  was another thread's, back after the call. The normal path pays three instructions (the count's address, a load, a
  branch).
- In a function with many, this thread's own flag, through its address, which the function asks for once on entry
  (MIR's code cannot reach thread-local data). The test is exact, so every call of one pad branches straight to the
  pad's dispatch: a block and two edges fewer per call. The normal path pays two instructions (a load through a
  register, a branch) and a call per entry.

The bound is a trade: the entry call costs about 7 ns, which a small function called in a loop feels (a 2-call
function called 2*10^7 times: 410 ms with the count, 600 ms with the flag), while the blocks per call cost MIR's
allocator most in a large function. `QBEMIR_EHSHARED=N` in the environment sets the bound (tests run both ways: 0, and
one no function reaches). `tests/qbe-mir/cases/eh_threads.cpp` throws in four threads at once, through both kinds of
function.

**Cost.** The frame pointer is kept in every function with a frame (one register less for allocation, two instructions
of prologue): the C benchmark below runs in about 178 ms instead of 165 ms. Unwind tables are made when a function is
compiled, so a lazily compiled function gets its tables on its first call.

Compile time of exception handling was the larger cost: `eh_libstdcxx_throw` (24k lines of IL, a `main` of 8.8k lines
with 731 call sites) took 800 ms at MIR's level 2 (110 ms at level 1). Two thirds of it was MIR's register allocator
searching live range gaps point by point (quadratic in a function's length; the `ra-gap-search` branch, which makes the
same code), and much of the rest the block per call (the shared dispatch above). It now takes about 225 ms at level 2
(67 ms at level 0).

**Threads.** MIR's lazy generation was not safe with threads: two threads making the first calls of functions at once
generated them at once, in the context's one generator (crashes, "undeclared reg"). The `lazy-gen-lock` branch takes a
lock around it.

## Code cache

`qbemir_cache(q, dir)` (`qbemir-run --cache DIR`) keeps MIR's machine code in a directory, so a run of the same units
does not compile them again. The file is named by a hash of everything the code depends on: the units' text in order
(IL and C), MIR's optimization level, and the build (a hash of qbemir's and MIR's code generator sources, which
`scripts/setup-qbe-mir.sh` passes in; another build never reads another's files).

- **Relocatable code.** MIR folds addresses into code: an item's address as an immediate, or added into a displacement
  during optimization, with the instruction picked by whether the address fits in 32 bits. The `code-relocs` branch's
  `MIR_gen_set_relocatable` keeps every address whole (a 64-bit immediate, a constant pool slot, a switch table entry)
  and reports each place to the hook: the item, and an absolute, self-relative or call/jump kind. A call is `call
  [rip+slot]`, made `call rel32` when the target is in range, so a loaded call is the direct one again when it can be.
- **Items.** The code refers to MIR items (data, functions' thunks, imports, MIR's own constants). The units are still
  translated and linked on a run that hits (the translation is the cheap part), and an item is known by its number among
  the context's items once `MIR_link` has made its own, the same for the same units. Imports MIR makes while generating
  code (its helpers, `mir.*`) are known by name (`MIR_gen_builtin_addr`).
- **Loading.** With a cache, `qbemir_link` links lazily, puts every saved function in one piece of code memory with its
  relocations applied (one change of protection), points each function's thunk at its code and registers its unwind
  tables and LSDA as if MIR had just made it. A function not in the file is compiled when first called (or at once,
  eagerly), and saved: lazily compiled ones when the process ends (`qbemir_cache_save`; qbemir-run does it at exit).
- **Safety.** The file has a checksum; a file that does not read, or a function whose items cannot all be found, is not
  used, and MIR compiles instead. Files are written to a temporary name and renamed.

`eh_libstdcxx_throw`: compiled lazily, 262 ms of compiling during its run; from the cache, 63 functions loaded in the
link step (7 ms), and its run takes 20 ms. All of Path B's cases and QBE's tests pass from a filled cache with nothing
compiled again (`tests/qbe-mir/cache.sh` checks that, the same output, and a corrupted file). Relocatable code costs
little: an address is a 10-byte `movabs` where it could have been a 32-bit immediate.

## Status

All of QBE's tests pass at MIR's levels 0 to 3, both lazily and eagerly compiled: 91 run, plus 2 refused on purpose
(`tests/qbe-mir/expected`).
- **`abi10`:** its C driver is wrong when c2mir compiles it, because c2mir passes 128-byte-aligned structs differently
  from gcc. That IL runs against a gcc-built host instead (`tests/qbe-mir/abi10-host.c`).

The fib example from the design discussion translates in about 0.3 ms and links in 0.2 ms.

**Path B's C++ (`tests/qbe-mir/cases.sh`):** `tests/cases/*.cpp` (66, plus 1 PATHB-SKIP) and `tests/qbe-mir/cases/*.cpp`
(`eh_frames.cpp`: throws through frames with values in callee-saved registers, from IL code and from libstdc++;
`eh_threads.cpp`: throws in four threads at once). All give
the expected exit code at MIR levels 0 to 3, lazily and eagerly compiled, except 2 refused for thread-local data
(`qbe_gnu_forms`, `thread_local_init`). That includes the exception tests (`exceptions`, `eh_libstdcxx_throw`,
`eh_exception_ptr`, `frame_share`, `throw_only_class_return`). An exception thrown in MIR's code is also caught by a
native (g++) caller through `qbemir_sym`.

**Bug found on the way:** `datum()` made an import item, for a symbol a datum refers to, in the middle of the datum's
items. MIR lays a named data item out with the anonymous ones after it only up to the next item, so the rest of the
datum went to other memory: a typeinfo's base class pointer pointed at a vtable. Imports are now made first.

**Cost.** A C test (qsort, a struct by value, snprintf, a 10^8-iteration loop) from Path B's IL: qbemir translates it in
about 0.45 ms and links and compiles all of it (eager) in about 1.2 ms, against about 2.8 ms of `qbe` and 21 ms of
`cc -c` and link on the native route: the back end's tail goes from about 24 ms to 1.6 ms. MIR's code runs that loop in
165 ms against 118 ms native (QBE's), about 1.4x slower.

**MIR issues worked around:**
- `MIR_get_global_item` crashes on anonymous items.
- MIR's GVN crashes on a memory operand without a base register, so constant addresses are loaded into a register.

## sljit tier

`qbemir_sljit(q, 1)` (`qbemir-run --sljit`, or `QBEMIR_TIER=sljit`) compiles each eligible function straight from
QBE's parsed IL with [sljit](https://github.com/zherczeg/sljit) (`3rd/sljit`, a submodule), in `qbemir_add_il`, before
the MIR module is built. Every other function goes to MIR as before. The code is in `tools/qbe-mir/qbesljit.c`; qbemir.c
only gains the hook, the imports and the patching. Without the option nothing changes (the cache key differs too).

**Eligible.** A function is refused, and goes to MIR, when any of these hold:
- the function is variadic, returns an aggregate, has eh tables, or takes an aggregate or env parameter or more than 4
  parameters (sljit's limit);
- a call is variadic, passes an aggregate or env argument, passes more than 4 arguments, or returns an aggregate;
- it uses a thread-local symbol, an `alloc` that is not a constant in the start block, `xadd`/`cmpxchg`, `vastart`/
  `vaarg`, or any other op the translator does not handle;
- its frame would be over 1 MB.

Of the 227 IL functions in QBE's tests, 159 (70%) are eligible. 72 tests have at least one sljit function, and 67 are
all sljit. Refusals: variadic 18, aggregate or env parameter 12, more than 4 parameters 7, aggregate result 7,
thread-local 6, `cmpxchg` 5, a call with an aggregate, env or variadic argument 5, a call returning an aggregate 4, a
call with more than 4 arguments 2, `xadd` 1, an `alloc` of unknown size 1. `QBEMIR_SLJIT_DEBUG=1` prints each function's
decision and reason; `=2` also dumps the code.

**Code.** There is one pass over the blocks in QBE's order. Every temporary has an 8-byte frame slot. The heaviest
integer temporaries, by use counts weighted 10x per loop, live in sljit's saved registers instead. A loop is a back
edge to an earlier block in that order. Float temporaries live in FR4..FR14 when used more than twice as much as the
calls around them, and are spilled around calls, since SysV has no callee-saved xmm registers. Loads and extensions go
through a scratch register and are stored at full width. A compare that feeds the `jnz` right after it is fused. Phi
copies go on the edges: for `jnz`, the taken side's copies go in an out-of-line stub. A block whose phis read each
other's targets goes through staging slots. `jtab` is a compare chain. Aggregate copies go through a 64-byte buffer,
or `memmove` above that.

**Linking.** MIR imports each sljit function as `qbemir.mem.<address>`, which `resolve()` answers. sljit code refers to
a symbol through a rewritable jump (calls) or a patchable constant (addresses). These are bound to MIR items by name
after the module's data is made, and patched once `MIR_link` has given the items addresses. So sljit and MIR code call
each other in both directions. An exported sljit function is entered in the export table directly, and `qbemir_sym`
finds it.

**Unwinding.** sljit makes no unwind info, so qbesljit decodes its own prologue (pushes, register moves, `sub rsp`)
and registers a CIE and FDE with `__register_frame`: the CFA is rsp + 8 + 8*pushes + frame, with each pushed register at
its slot. An exception thrown in native or MIR code passes through sljit frames. The translator never handles one
there: functions with eh tables go to MIR. `tests/qbe-mir/sljit/eh.ssa` with `eh-host.cpp` throws from a g++ function
through two sljit frames, 1000 times. This is x86-64 SysV only. On another target the prologue does not decode, no FDE
is made, and exceptions must not pass through sljit code.

**Tests.** `tests/qbe-mir/sljit.sh` runs QBE's tests with `--sljit` and `--sljit --eager` (91 pass, 2 refused, the
same as MIR), the exception test, and the kernels in `tests/qbe-mir/sljit/kernels.ssa` against `-O2`'s results.
`--bench` adds the numbers below. `run.sh` also passes with `QBEMIR_SLJIT_NOREG=1` (slots only), at `-O0`, and at `-O3
--eager`. `cache.sh` with `--sljit` gives the same output. A unit that is all sljit has nothing in the MIR cache, so
6 tests there report 0 functions from it, as expected. Path B's cases (`cases.sh`) were not run with `--sljit`, as EDG
was not built in that tree.

**Numbers** (4-core VM, `tests/qbe-mir/sljit/bench.c`, eager, best of 10). The compile test has 500 small functions
(loops, calls, phis, float):

| mode  | translate | link   | total  |
|-------|-----------|--------|--------|
| sljit | 20 ms     | 0.5 ms | 21 ms  |
| -O0   | 25-36 ms  | 46-73 ms | 69-109 ms |
| -O1   | 24-37 ms  | 73-115 ms | 98-150 ms |
| -O2   | 24 ms     | 122-160 ms | 146-184 ms |

sljit's code generation is 5.3 ms of its translate, about 10 µs a function (3.6 ms with slots only). MIR's code
generation is about 100-300 µs a function. The rest of the translate, about 15 ms, is QBE's parser, the same for all
modes. In a callgrind profile of the sljit run, the parser is 78% (mostly `memset` of its tables) and sljit 13%.
Making code for a unit is 4-7x cheaper than MIR at `-O0`.

Kernel run times, in ms (each kernel's unit of 5 functions takes about 0.4 ms to make with sljit, 1.3 ms at -O0, and
1.5-2.3 ms at -O2):

| kernel              | sljit | -O0 | -O1 | -O2 |
|---------------------|-------|-----|-----|-----|
| `kdot` (float loop) | 58    | 41  | 20  | 15  |
| `kmatmul` 48x48     | 38    | 43  | 25  | 7.9 |
| `kcollatz` (int)    | 120   | 103 | 83  | 79  |
| `kfib` 32 (calls)   | 27    | 30  | 20  | 28  |

sljit's code is in the range of MIR `-O0`'s (0.9-1.4x), and 1.3-5x slower than `-O2` on loops. Before registers it was
2-4x slower than `-O0`.

**Limits.**
- x86-64 only for unwinding (above). Elsewhere it builds, but nothing has been run.
- At most 4 parameters and call arguments. Nothing variadic, no aggregates by value, no TLS, no atomics.
- Code is not in the code cache. A cached run still compiles sljit functions, which is cheap.
- 32-bit operations on registers that hold 64-bit temporaries rely on x86 zero-extending the upper half, as QBE does.
- Register choice is by weight only. Phis on loop headers usually live in slots unless they are heavy.

**Next.**
- Tiering: count calls or back edges in sljit code, and hand hot functions to MIR (`-O2`). The sljit code stays as the
  entry until MIR's is ready, and the import is patched to point at it.
- QBE's parser now dominates the sljit route. Clearing only the tables it uses, not all of them, would help.
- Helpers for `xadd`/`cmpxchg` and calls with more than 4 arguments, through a stack area, would make most remaining
  refusals eligible.
- Run Path B's cases with `--sljit`.

## Next

- Thread-local data (`thread` symbols): MIR has no TLS; a per-thread block found through a helper call would do.
- sljit tier: see its section (tiering to MIR, parser cost).
- Offer the `ra-gap-search` and `lazy-gen-lock` branches upstream: they do not depend on qbemir.
