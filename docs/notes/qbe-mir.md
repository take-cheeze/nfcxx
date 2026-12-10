# qbemir: QBE IL to machine code in process, through MIR

`tools/qbe-mir` compiles QBE IL (what Path B, and any other front end of `3rd/qbe`, writes) to machine code in memory,
in the calling process, with [MIR](https://github.com/vnmakarov/mir). There is no `.s` file, assembler, linker,
`dlopen` or child process. It is the first step towards a low-overhead JIT for nfcxx: `lib/eval` can use it (opt-in, see
"nfceval" below); `lib/ffi` and the numeric tier of `lib/ast` run the whole `nfcxx -shared` pipeline and then `dlopen` the
result.

```
scripts/setup-qbe-mir.sh        # build/qbe-mir/libqbemir.a, libqbemir.so, qbemir-run and libnfcxxld.so (MIR: the submodule 3rd/mir)
build/qbe-mir/qbemir-run [-O N] [--eager] [--dump] [--time] [-l LIB]... [--driver X.c]... X.ssa... [-- ARGS]
tests/qbe-mir/run.sh            # QBE's own tests (3rd/qbe/test), and tests/qbe-mir/il, through qbemir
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

## Thread-local data, `env`, narrow data references

**Thread-local data.** MIR's code cannot address thread-local storage (it has no `%fs`). So all the `thread` data of a
context's IL units is laid out in one template: a 16-byte header, then each datum at its alignment, in the order of the
units, with its initial bytes; the pointers in it (`thread data $p = { l $x }`) are copied in after `MIR_link`, as for
over-aligned data. Each thread gets its own copy of the template, a block, on its first use (`aligned_alloc` at the
largest alignment). A function whose constants include a thread-local symbol asks for this thread's block once on entry,
with a call of the helper `qbemir.tls.base` (given the context's descriptor, an import resolved to it at link time);
`thread $x` is then the block plus `$x`'s offset: a constant for the unit's own data, so a load or store of it is one
instruction with a displacement from the block, and an import resolved to the offset (`qbemir.tlsoff.X`, never 0 as the
header comes first) for an exported datum of another unit of the context. `extern thread` (initial-exec) is the same
here. The helper reads a vector of blocks by context id in qbemir's own `initial-exec` TLS: a load, a compare and a
return when the block exists.
- Blocks are freed when their thread exits, by a pthread key's destructor, which glibc runs after the C++
  `thread_local` destructors (`__cxa_thread_atexit`), so those still see their objects. The main thread's blocks live
  until the process exits; `qbemir_free` frees the calling thread's block of the context and the others are freed as
  their threads exit. Context ids are never reused, so a thread's vector is as long as the largest id it used.
- Dynamic initialization (`thread_local std::string s = "hi";`) is Path B's own guard code on thread-local data, and
  its destructors are registered with `__cxa_thread_atexit`: nothing more is needed.
- `qbemir_sym` on a thread-local symbol gives its address in the calling thread, as `dlsym` does (exported data first,
  then a unit's local one).
- The code cache: the helper and the descriptor are imports made before linking, known by their item numbers, and the
  template's layout is the same for the same units, so offsets in the code are the same.
- Refused: a thread-local symbol no IL unit of the context defines (native code's TLS, which only `__tls_get_addr`
  with its module would reach), at link time; a symbol used both as thread-local and not.

**Cost.** A call on entry of each function that refers to thread-local data, about 2.5 ns: a 3-instruction function
incrementing a thread-local counter, called 10^8 times from another unit, takes 0.40 s against 0.16 s for the same
function on a global (QBE's native code: 0.16 s, its `%fs:` access costs nothing). The call is on entry rather than at
the first use, so a function that touches thread-local data only on a cold path pays it too; placing it in the nearest
common dominator of the uses (out of loops) would avoid that. `tests/qbe-mir/cases/tls_threads.cpp` runs six threads
at once on thread-local counters, an array, a pointer initialized to a global, 64-byte-aligned data, a GNU `__thread`
and a `thread_local` object with a constructor and a destructor.

**`env`.** QBE passes a function's environment (`env %e` parameter, `env` argument) in `rax`, which MIR's calls cannot
set nor its functions read. So it goes through a cell of the calling thread instead: the block's header points at it
(one cell per thread, for all contexts), a call with an `env` argument stores the value there just before the call, and
a function with an `env` parameter reads it on entry, before it can call any other IL code (only the entry's
`qbemir.tls.base` and `qbemir.eh.flag` helper calls come first, and they are not IL code). Like QBE's, a function
called with an `env` argument that it does not take ignores it, and a call through a pointer works the same as a
direct one. What it cannot do: take an environment from native code that puts it in `rax` (only QBE-compiled code
could, and that is not what qbemir runs with), or keep it across a signal handler that makes `env` calls between the
store and the callee's entry.

**Narrow data references.** `w $x` (and `h $x`, `b $x`) in a datum is `$x`'s address truncated, which a native link
writes as an `R_X86_64_32` (`_16`, `_8`) relocation and refuses when the address does not fit (unsigned for 32 bits,
either way for 16 and 8). qbemir writes it after `MIR_link` and fails the link in the same case, with the datum's and
the symbol's names. MIR's data and code are allocated anywhere in the address space, so a datum of the same unit that a
narrow reference names is placed in the low 2 GiB instead (`mmap` with `MAP_32BIT`, reached like over-aligned data),
where the reference fits; one to a function or to another unit's datum fits only by chance.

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
- **The bound.** Each distinct input, optimization level and qbemir build adds a file, so the directory is kept within
  `QBEMIR_CACHE_MAX` bytes (a `K`, `M` or `G` suffix; `0` for no bound; 256 MiB by default). After each write
  (`qbemir_cache_save`) the cache's files past the bound are deleted least recently used first, down to 3/4 of it so
  that the next writes do not each delete again. "Used" is the file's mtime: when it was written, or when a run last
  loaded it (refreshed with `utimensat` at most once an hour, so a hit is not a write every run). Only the cache's own
  names are touched (32 hex digits and `.qmc`, and its `.qmc.PID.tmp`); other files in the directory are neither counted
  nor deleted. Processes may share the directory: a file another one deleted meanwhile is not an error, a process that
  has opened a file reads it whole even if it is deleted, and a temporary file is deleted only once it is a day old (a
  writer that died; younger, it counts). Files of another qbemir build are never read again, so never refreshed: dead
  weight at once, they age and go first as new files come. `qbemir-run --cache-trim DIR` (`qbemir_cache_trim`) trims without running anything.

`eh_libstdcxx_throw`: compiled lazily, 262 ms of compiling during its run; from the cache, 63 functions loaded in the
link step (7 ms), and its run takes 20 ms. All of Path B's cases and QBE's tests pass from a filled cache with nothing
compiled again (`tests/qbe-mir/cache.sh` checks that, the same output, and a corrupted file). `tests/qbe-mir/cache-trim.sh`
fills a directory with 20 programs past a bound of about five: the files stay within it after every run, a program
used in between survives and keeps loading from the cache, and other files stay untouched. Relocatable code costs
little: an address is a 10-byte `movabs` where it could have been a 32-bit immediate.

## Status

All of QBE's tests pass at MIR's levels 0 to 3, both lazily and eagerly compiled: 93 run, `tls` and `env` among them,
none refused (`tests/qbe-mir/expected`); and qbemir's own in the same form, `tests/qbe-mir/il/tls_env_narrow.ssa`
(a template with pointers, 64-byte-aligned thread-local data, `env` through a function pointer, narrow references).
- **`abi10`:** its C driver is wrong when c2mir compiles it, because c2mir passes 128-byte-aligned structs differently
  from gcc. That IL runs against a gcc-built host instead (`tests/qbe-mir/abi10-host.c`).

The fib example from the design discussion translates in about 0.3 ms and links in 0.2 ms.

**Path B's C++ (`tests/qbe-mir/cases.sh`):** `tests/cases/*.cpp` (66, plus 1 PATHB-SKIP) and `tests/qbe-mir/cases/*.cpp`
(`eh_frames.cpp`: throws through frames with values in callee-saved registers, from IL code and from libstdc++;
`eh_threads.cpp`: throws in four threads at once; `tls_threads.cpp`: thread-local data in six threads at once). All give
the expected exit code at MIR levels 0 to 3, lazily and eagerly compiled, and from the code cache; none is refused
(`qbe_gnu_forms` and `thread_local_init` were, for thread-local data). That includes the exception tests (`exceptions`, `eh_libstdcxx_throw`,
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

## nfceval

`lib/eval`'s qbemir route (`NFCEVAL_JIT=qbemir` or `Engine::set_route`; `eval.md`, "In process through qbemir") runs a
snippet in process through qbemir: the driver, still in a child process, writes the snippet's IL
(`NFCXX_PATHB_IL=1 nfcxx -c`, i.e. `pathb-ssa-build --il=OUT --il-only`: no QBE, no assembler), and the host compiles it
with a lazily linked context, `qbemir_init`, and `qbemir_sym("nfceval_entry")`. The IL is cached next to nfceval's
shared objects and the machine code in `<cache>/qbemir` (`qbemir_cache`; `qbemir_cache_save` after each call), so a warm
run starts no driver and compiles nothing. Contexts are never freed (exit handlers and pointers into the code). Hosts
`dlopen` `build/qbe-mir/libqbemir.so`, which `scripts/setup-qbe-mir.sh` links from the same objects as `libqbemir.a`
with a version script exporting only `qbemir_*`, so a host needs no MIR to build (or links `libqbemir.a` with
`-DNFCEVAL_QBEMIR_STATIC`). `tests/eval/run.sh` runs nfceval's host test this way (Path B). Cold, it saves the back end's
tail (QBE, assembler, link: about 0.5 s of 3-4 s, the rest is the front end); warm, it takes 1-6 ms per distinct
snippet (the IL is translated again before the cached code is used) against 0.1-0.2 ms for `dlopen`.

## Next

- The thread-local block's helper call at the nearest common dominator of the uses (out of loops) rather than on
  entry.
- An sljit baseline tier, built from the same parsed IL, for code that runs once.
- Offer the `ra-gap-search` and `lazy-gen-lock` branches upstream: they do not depend on qbemir.
