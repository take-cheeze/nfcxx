# qbemir: QBE IL to machine code in process, through MIR

`tools/qbe-mir` compiles QBE IL (what Path B, and any other front end of `3rd/qbe`, writes) to machine code in memory,
in the calling process, with [MIR](https://github.com/vnmakarov/mir). There is no `.s` file, assembler, linker,
`dlopen` or child process. It is the first step towards a low-overhead JIT for nfcxx: `lib/eval` can use it (opt-in, see
"nfceval" below); `lib/ffi` and the numeric tier of `lib/ast` run the whole `nfcxx -shared` pipeline and then `dlopen` the
result. Inline asm is assembled by a child `cc` (see "Inline asm").

```
scripts/setup-qbe-mir.sh        # build/qbe-mir/libqbemir.a, libqbemir.so, qbemir-run and libnfcxxld.so (MIR: the submodule 3rd/mir)
build/qbe-mir/qbemir-run [-O N] [--eager] [--dump] [--time] [-l LIB]... [--driver X.c]... X.ssa... [-- ARGS]
tests/qbe-mir/run.sh            # QBE's own tests (3rd/qbe/test), and tests/qbe-mir/il, through qbemir
tests/qbe-mir/cases.sh          # tests/cases/*.cpp: nfcxx (Path B) -> pathb-ssa-build --il -> qbemir-run
tests/qbe-mir/gdb-jit.sh        # gdb's backtraces and breakpoints in qbemir's code (skipped without gdb)
```

The library API is in `tools/qbe-mir/qbemir.h`:
- `qbemir_new(opt)`
- `qbemir_add_il(q, name, text, len)`
- `qbemir_add_c` (C through MIR's c2mir, for test drivers)
- `qbemir_link(q, lazy)`
- `qbemir_init(q)` (static constructors and destructors)
- `qbemir_sym(q, name)`
- `qbemir_gdb(q, on)` (GDB's JIT interface; see "Debuggers")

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

**The parser.** QBE's own parser (`parse.c`, `util.c`, `cfg.c` of `3rd/qbe`, built as they are) reads the IL. `parse.c`'s
`err()` calls `exit(1)`; `parse-hooks.h` is forced into it (`-include`) so that the message goes to a memory stream and
the exit returns to `qbemir_add_il` with an error. No QBE pass runs: MIR does register allocation and its own
optimizations. The fork's `qbemir-parse-speed` branch made the parser about 5x cheaper (see "Translation cost").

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

## Inline asm

Path B lowers an inline `asm` statement to a call of an out-of-line helper, `__pathb_asm_<digest>`, written as assembly
text (docs/notes/inline-asm.md, "Path B"). The text is not in the IL's code: it is a `# pathb-text BASE64` comment line
of the IL (one per helper, and one per file-scope `asm`), which `scripts/pathb-ssa-build` decodes and appends to the
`.s` it makes; `--il` keeps the comments. MIR reads no assembly, so before this every such program failed to link in
qbemir (`undefined symbol __pathb_asm_...`).

Now `qbemir_add_il` gathers the decoded texts of every unit (each distinct text once: two units with the same asm have
the same weak helper), and `qbemir_link`, before MIR links, has the system's assembler make an object of them
(`${CC:-cc} -c -x assembler`, one child process per context) and loads that object in process (`qbemir-elf.c`): the
sections copied into a mapping, the code part made read and execute, the relocations applied. The object's undefined
symbols are looked up as an asm operand means them: the IL's definitions, local ones too (`"m"(static_var)`,
`"i"(&x)`), then the process (`dlsym`). The IL's calls of the helpers then resolve to the object's symbols, and so do
`__start_SEC`/`__stop_SEC` of a section the asm adds to (asm goto's jump tables), as a linker would define them.
- A call or jump out of reach of a 32-bit displacement goes through a stub (`jmp *0(%rip)` and the address), a GOT
  reference through a slot of the object's own. Data reached by a 32-bit displacement (`sym(%rip)`): the mapping is
  asked for within 1 GB of it; failing that, the link fails with "not supported".
- Not supported (the link fails with a message): an address in a 32-bit immediate (`$sym` in a template, `movl $sym`:
  a native non-PIE link puts data in the low 2 GB, MIR does not), `.init_array`/`.fini_array` and thread-local
  sections in the asm, common symbols. The object's `.eh_frame` (only `.cfi_*` directives make one) is not loaded.
- **Cost.** Assembling costs about 6 ms (one `cc -c`); with a code cache (`qbemir_cache`) the object is kept in its
  directory as `asm-HASH.o` (a hash of the text) and the next run only loads it (0.2 ms). Units without asm pay nothing.

All of `tests/c/inline_asm_*.c` (basic forms, fixed registers, clobbers, flag outputs, memory operands on statics and
arrays, `"i"(&symbol)`, asm goto with its jump table, the kernel's `static_cpu_has` forms) give the native exit code
through Path B and qbemir, at levels 0 to 3, lazily and eagerly, and from the cache; `tests/qbe-mir/cases.sh` runs
them.

## Debuggers (GDB's JIT interface)

MIR's code is in no file, so gdb showed `?? ()` for its frames, could not unwind through them, and a breakpoint by a
function's name never resolved. qbemir now describes its code to gdb through GDB's JIT interface (the GDB manual, "JIT
Compilation Interface"; `qbemir-elf.c`): `__jit_debug_descriptor` and `__jit_debug_register_code` (weak, so another
JIT in the process shares the one pair), and per batch of code an ELF object in memory, made as LuaJIT's
`lj_gdbjit.c` makes one: `ET_REL`, a `.text` section of type `SHT_NOBITS` at the code's address (the code is not
copied), a global `STT_FUNC` symbol per function, and an `.eh_frame`.
- **When.** The code hook (`codehook`) registers each function MIR makes; a cache load (`cacheload`) registers all the
  functions it puts in place as one object; the inline asm object registers its helpers. `qbemir_free` unregisters
  them all, before the code goes.
- **Unwinding.** gdb cannot analyse MIR's prologue (`mov %rbp,-8(%rsp); lea -8(%rsp),%rbp`, not `push %rbp`), so
  without CFI a backtrace stopped at the first MIR frame. The object carries the function's entries of qbemir's unwind
  tables (see "Exceptions"), with the frame pointer's rules moved after the prologue (the C++ unwinder never sees a
  function in its prologue, gdb does when it stops at a breakpoint on the function), and for a leaf without a frame an
  FDE that says CFA = rsp + 8 throughout. The inline asm helpers have none: they begin with `push %rbp; mov %rsp,%rbp`,
  which gdb knows.
- **On or off.** Only when asked, so a normal run pays nothing but one read of `/proc/self/status`: `QBEMIR_GDB=1` in
  the environment (or `0` to keep it off), `qbemir_gdb(q, on)` before `qbemir_link`, and by default when a debugger
  traces the process as `qbemir_new` runs (`TracerPid` in `/proc/self/status`), which is the case of `gdb --args
  qbemir-run ...`. A debugger attached later finds only what was registered: run with `QBEMIR_GDB=1` for that.
  Registering costs an ELF object of a few hundred bytes per function, and a stop of gdb per object while it runs.

```
$ gdb -batch -ex run -ex bt --args build/qbe-mir/qbemir-run leaf.ssa middle.ssa main.ssa
#0  0x00007fffefc00233 in leaf ()
#1  0x00007fffefc00257 in middle ()
#2  0x00007fffefc00296 in main ()
#3  0x00005555555675f1 in main (argc=<optimized out>, argv=<optimized out>) at tools/qbe-mir/qbemir-run.c:158
$ gdb -batch -ex 'catch throw' -ex run -ex bt --args build/qbe-mir/qbemir-run -l libstdc++.so.6 ... eh_frames.ssa
#0  0x00007ffff78bb35a in __cxa_throw () from /lib/x86_64-linux-gnu/libstdc++.so.6
#1  0x00007fffef8020d0 in thrower(int) ()
#2  0x00007fffef801eda in mid(int, long, long, long, long, long, long) ()
#3  0x00007fffef801bbe in outer(int, int*) ()
#4  0x00007fffef8010ea in main ()
#5  0x00005555555675f1 in main (argc=<optimized out>, argv=<optimized out>) at tools/qbe-mir/qbemir-run.c:158
```

`tests/qbe-mir/gdb-jit.sh` checks such backtraces (a crash in a lazily compiled, an eagerly compiled and a cached
function; a breakpoint by name on a function not compiled yet; an inline asm helper; `QBEMIR_GDB=0`; a C++ throw), and
skips when gdb is not installed.

**Line numbers (not done).** With `pathb-ssa-build --debug-lines` the IL has a `dbgloc` line per source location (QBE's
`dbgfile`/`dbgloc`), which qbemir reads and drops. A `.debug_line` in the same object would be cheap to write (LuaJIT
does it), but it needs each location's code offset, and MIR does not say where an insn's code went: its code hook
reports only the calls' ranges. It would take a change to MIR (the hook reporting the code offset of marked insns, as it
does for calls), and the dbgloc kept on a MIR insn through MIR's optimizations.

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

## Translation cost

`qbemir_add_il` (the translate step: QBE's parser, then the MIR module) was mostly QBE's parser, and most of the parser was
bookkeeping. Two workloads: `eh_libstdcxx_throw`'s IL (400 KB, 372 functions; `qbemir-run --time`) and the 500 small
functions of the sljit bench (360 KB; `tests/qbe-mir/sljit/bench.c`, eager). Instructions are callgrind's, in
`qbemir_add_il`; times are the best of 15 runs on a 4-core VM.

| | `eh_libstdcxx_throw` before | after | 500 functions (sljit) before | after |
|---|---:|---:|---:|---:|
| translate, instructions | 192M | 62M | 204M | 59M |
| of which QBE's parser | 137M | 26M | 162M | 28M |
| translate, time | 32 ms | 18 ms | 20 ms | 9.5 ms |

The parser (the fork's branch `qbemir-parse-speed` of `3rd/qbe`; QBE's output is unchanged, see
`docs/notes/pathb-qbe-parser-performance.md`):
- **Table clears.** The temps' and blocks' hash tables (64 KB each) were cleared after every function: 128 KB of
  `memset` per function, whatever its size, 32% of the whole translation. Entries now carry the function's generation,
  so a new function starts with empty tables and nothing is cleared.
- **Allocation.** Each `alloc()` was a `calloc`, four of them per block, and every function's temporaries grew from 2 by
  doubling into fresh zeroed memory. `alloc()` is now an arena of 128 KB chunks, `vgrow()` zeroes only the new part,
  and a function's temporaries start with room for 128.
- **Lexing.** A locked `fgetc` per character became a buffer read with `fread`; a name or string that ends in the buffer
  is copied with `memcpy` and hashed as it is scanned, and its hash goes with it, so `findblk`, `tmpref` and keyword
  lookup hash nothing again and compare hashes before strings. Names are copied with their length, not `strf`.

The translator (`qbemir.c`):
- **The cache key** hashed the IL a byte at a time, two multiplications per byte (5.6M instructions on 400 KB), with
  or without a cache. It now hashes only with a cache (`qbemir_cache` comes before the first unit), 8 bytes at a time.
- **Prototypes.** Every call made a prototype, which is an item of MIR's module with tables of its own (about 2,400
  instructions). A call that is not a call site of the exception tables now shares one with the unit's other calls
  of its signature (on `eh_libstdcxx_throw`, 843 prototypes instead of 1,550; a call site keeps its own, as the code
  hook reports its call by it).
- **Register names** are written without `snprintf`.

What remains on `eh_libstdcxx_throw`: the parser 26M (lexing 11M), and building the MIR module 35M, most of it in MIR
(`MIR_new_func_reg` 5M, `MIR_new_func_arr` 5M per function's tables, `MIR_finish_func` 4M, `malloc`). Without the
memsets, the sljit bench's translate is now half sljit's code generation (5 ms).

**A binary form of the IL** (an estimate, not built): a token stream with names as indices into a table, numbers as
varints. It would save the lexing (11M) and most name lookups (`tmpref`, `findblk`, `intern`, about 5M), less its own
decoding: the parser at about 12M instead of 26M, so 1.5-2 ms of `eh_libstdcxx_throw`'s 18 ms, and about 1 ms of the
sljit bench's 9.5. The IL would be about half its size. Against that: a second writer (`scripts/pathb-ssa-build`) and
a second reader to keep in step with the text, which stays the format of QBE, of tests and of the cache key. Not worth
it while MIR's module building is the larger part.

## Status

All of QBE's tests pass at MIR's levels 0 to 3, both lazily and eagerly compiled: 93 run, `tls` and `env` among them,
none refused (`tests/qbe-mir/expected`); and qbemir's own in the same form, `tests/qbe-mir/il/tls_env_narrow.ssa`
(a template with pointers, 64-byte-aligned thread-local data, `env` through a function pointer, narrow references).
- **`abi10`:** its C driver is wrong when c2mir compiles it, because c2mir passes 128-byte-aligned structs differently
  from gcc. That IL runs against a gcc-built host instead (`tests/qbe-mir/abi10-host.c`).

The fib example from the design discussion translates in about 0.3 ms and links in 0.2 ms.

**Path B's C++ (`tests/qbe-mir/cases.sh`):** `tests/cases/*.cpp` (66, plus 1 PATHB-SKIP) and `tests/qbe-mir/cases/*.cpp`
(`eh_frames.cpp`: throws through frames with values in callee-saved registers, from IL code and from libstdc++;
`eh_threads.cpp`: throws in four threads at once; `tls_threads.cpp`: thread-local data in six threads at once), and `tests/c/inline_asm_*.c` (14, see "Inline asm"). All give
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
| sljit | 20 ms, now 9-10 ms | 0.5 ms | 21 ms, now 10 ms |
| -O0   | 25-36 ms, now 13 ms | 46-73 ms | 69-109 ms, now 64 ms |
| -O1   | 24-37 ms, now 13 ms | 73-115 ms | 98-150 ms, now 88-92 ms |
| -O2   | 24 ms, now 13 ms | 122-160 ms | 146-184 ms, now 138 ms |

sljit's code generation is 5.3 ms of its translate, about 10 µs a function (3.6 ms with slots only). MIR's code
generation is about 100-300 µs a function. The rest of the translate was about 15 ms of QBE's parser, the same for all
modes, mostly `memset` of its tables (78% of the sljit run's instructions); since "Translation cost" it is about 4 ms,
and sljit's code generation is half of the sljit translate (the table gives the times before and after).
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
- QBE's parser no longer dominates the sljit route (see "Translation cost"); sljit's code generation and qbesljit's
  saving of float registers around calls (`fsave`) are the larger part now.
- Helpers for `xadd`/`cmpxchg` and calls with more than 4 arguments, through a stack area, would make most remaining
  refusals eligible.
- Run Path B's cases with `--sljit`.

## Next

- The thread-local block's helper call at the nearest common dominator of the uses (out of loops) rather than on
  entry.
- `__builtin_return_address` and `__builtin_frame_address` (Path B's `__pathb_retaddr`, `__pathb_frameaddr`) and a
  global register variable on `%rsp` (`__pathb_sp`) are still undefined symbols (`tests/c/builtin_frame*.c`,
  `global_register_sp.c`): MIR keeps the frame pointer in every function that has a frame, so the first two could read
  QBE's layout there too, but not in a leaf without one.
- sljit tier: see its section (tiering to MIR).
- Translation: building the MIR module is now the larger part (see "Translation cost"); a hit in the code cache still
  parses and translates every unit, which a cache of the module (or of its items' numbering) could skip.
- Offer the `ra-gap-search` and `lazy-gen-lock` branches upstream: they do not depend on qbemir.
