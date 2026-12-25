# qbemir: QBE IL to machine code in process, through MIR

`tools/qbe-mir` compiles QBE IL (what Path B, and any other front end of `3rd/qbe`, writes) to machine code in memory,
in the calling process, with [MIR](https://github.com/vnmakarov/mir). There is no `.s` file, assembler, linker,
`dlopen` or child process. It is the first step towards a low-overhead JIT for nfcxx: `lib/eval` and the numeric tier of
`lib/ast` can use it (both opt-in, see "nfceval" and "nfcast" below); by default they, and `lib/ffi` always, run the whole
`nfcxx -shared` pipeline and then `dlopen` the result. Inline asm is assembled by `tools/qbe-as` in process, or a child `cc` (see "Inline asm").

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
- `qbemir_fini(q)` (the destructors now, before `qbemir_free`; see "Path B's extras")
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
| `code-hook-lines` (on `code-hook`) | mark insns (`MIR_new_mark_insn(ctx, id)`): no code, kept in place through the optimizations, and their code offsets reported to the code hook (`MIR_gen_frame_t.marks`), for line numbers (see "Debuggers") |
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
  `qbemir.c`; `__pathb_retaddr`, `__pathb_frameaddr` and `__pathb_sp` too (see "Frame and return addresses");
- `# pathb-startup .init_array|.fini_array PRIO SYM` lines: `qbemir_init` calls the constructors in priority order and
  registers the destructors with `__cxa_atexit` and the context's `__dso_handle`. They run at exit, after which the
  context must still be there (`qbemir-run` exits without `qbemir_free`), or earlier with `qbemir_fini`;
- `__dso_handle` is one object per context (`QbeMir.dso`), so C++ statics register their destructors with the
  context, and `qbemir_fini` runs them all as a `dlclose` does (`__cxa_finalize(&q->dso)`, newest first; they do not
  run again at exit). The caller promises that nothing uses the code or its data again. It refuses (and `qbemir_free`
  then frees nothing) when the code imports what registers a handler `__cxa_finalize` cannot run early: `atexit`,
  `on_exit`, `at_quick_exit`, `pthread_atfork`, `__cxa_thread_atexit` (a `thread_local` object's destructor);
- `be/nfcxx_ldrt.c` (long double, `__int128`, `__builtin_cpu_*`), which native links take as `libnfcxxld.a`, is built as
  `build/qbe-mir/libnfcxxld.so` for `qbemir-run -l`, with `libstdc++.so.6` and `libatomic.so.1`.

**Frame and return addresses.** Path B lowers `__builtin_return_address(0)`, `__builtin_frame_address(0)` and a global
register variable on `%rsp` to calls of `__pathb_retaddr`, `__pathb_frameaddr` and `__pathb_sp`, helpers that read
QBE's frame (rbp-based) from inside the call. qbemir defines them the same way, per target (`qarch_pbframe`; x86-64
asm: `8(%rbp)`, `%rbp`, the caller's `%rsp`; riscv64: `8(s0)`, `s0`, `sp`; aarch64: `[x29, 8]`, `x29`, `sp`): the code hook makes MIR keep the frame pointer in every function with a frame, and MIR's
prologue (`mov %rbp,-8(%rsp); lea -8(%rsp),%rbp`) leaves the same frame record as `push %rbp; mov %rsp,%rbp`. A
function that calls one is never inlined into its callers (MIR would read its caller's frame): `call()` makes such a
call a real one, as for functions with exception tables. Two things differ from native code and the tests allow for
them under `NFCXX_QBEMIR` (`tests/c/builtin_frame*.c`, `builtin_extract_return_addr.c`): a function's address is
MIR's thunk, not its code, so a return address is not within `[caller, caller + N)`; and MIR may inline the caller
itself (the IL has no `noinline`), so the tests check that one call site in a loop gives one address. The sljit tier
keeps a frame record in a function that calls `__pathb_retaddr` or `__pathb_frameaddr` (see "sljit tier", "Frame
records"), so the same helpers read it there; a function that calls neither keeps none in sljit's code (as with
`-fomit-frame-pointer`), and MIR's keeps one when it has a frame, so `__builtin_frame_address(1)` and above walk a
chain that is whole where each function on it calls one. `tests/qbe-mir/il/frame_chain.ssa` walks it two levels up,
through functions of both tiers (`sljit.sh` sends some of them to MIR). With tiering, a function called before and
after its tier-up gives two return addresses for one call site (two versions of its code), as `dark.ssa` sees: the
`builtin_frame*` cases' "one call site, one address" fails at `QBEMIR_TIERUP=2` (it passes at 1 and at the default).
On riscv64 the record is in s0 (`qsl_fprec`, see "Targets"). A target with no `qarch_pbframe` leaves the helpers
undefined (a unit that calls one fails to link); one with `qsl_fprec` -1 leaves such a function to MIR.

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
the same weak helper), and `qbemir_link`, before MIR links, has an assembler make an object of them
(on x86-64, arm64 and riscv64 `tools/qbe-as` in process, `build/qbe-mir/libqbe-as.so`; for what it refuses, without that library, with
`QBEMIR_AS=gas` and on other targets `${CC:-cc} -c -x assembler`, one child process per context) and loads that object in process (`qbemir-elf.c`): the
sections copied into a mapping, the code part made read and execute, the relocations applied. The object's undefined
symbols are looked up as an asm operand means them: the IL's definitions, local ones too (`"m"(static_var)`,
`"i"(&x)`), then the process (`dlsym`). The IL's calls of the helpers then resolve to the object's symbols, and so do
`__start_SEC`/`__stop_SEC` of a section the asm adds to (asm goto's jump tables), as a linker would define them.
- A call or jump out of reach of a 32-bit displacement goes through a stub (`jmp *0(%rip)` and the address), a GOT
  reference through a slot of the object's own. Data reached by a 32-bit displacement (`sym(%rip)`): the mapping is
  asked for within 1 GB of it; failing that, the link fails with "not supported".
- Not supported (the link fails with a message): an address in a 32-bit immediate (`$sym` in a template, `movl $sym`:
  a native non-PIE link puts data in the low 2 GB, MIR does not), `.init_array`/`.fini_array` and thread-local
  sections in the asm, common symbols.
- **Unwind tables.** The object's `.eh_frame` (`.cfi_*` directives make one) is loaded too: copied with a zero
  terminator, relocated (its PC-relative references to the code), and registered with `__register_frame` (and removed
  by `__deregister_frame` in `qbemir_free`), so an exception thrown from an asm helper's callee unwinds through a helper
  that keeps no frame pointer (`tests/qbe-mir/cases/asm_cfi_eh.cpp`: aborted before), and gdb gets the same FDEs.
- **Cost.** With qbe-as, a unit with inline asm links in 0.4-0.5 ms, where one `cc -c` makes it 5-6 ms; its object is not kept in
  the code cache. `QBEMIR_AS_DEBUG=1` prints which assembler ran, and why qbe-as did not; `tests/qbe-mir/asm.sh` checks each
  way. With `cc` and a code cache (`qbemir_cache`) the object is kept in its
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
- **When.** The code hook (`codehook`) registers each function MIR makes; a cache load (`cacheload`, or `imgload` for
  the whole image) registers all the functions it puts in place as one object; the inline asm object registers its helpers. With the sljit tier, each
  `qbesljit_link` (once the code is final) registers the functions it linked as one object (`qbesljit_gdb`): each by
  its name and code range, with the FDE registered for it, and its tier-up stub as `NAME [entry]` (a `jmp`, described
  as a leaf). A function tiered up to MIR is registered by the code hook under the same name, so `break NAME` gets a
  location in each version (gdb's `1.1`, `1.2`) and keeps stopping after the tier-up; a frame's address tells which
  version it is in. `qbemir_free` (and `qbesljit_free`) unregisters them all, before the code goes.
- **Unwinding.** gdb cannot analyse MIR's prologue (`mov %rbp,-8(%rsp); lea -8(%rsp),%rbp`, not `push %rbp`), so
  without CFI a backtrace stopped at the first MIR frame. The object carries the function's entries of qbemir's unwind
  tables (see "Exceptions"), with the frame pointer's rules moved after the prologue (the C++ unwinder never sees a
  function in its prologue, gdb does when it stops at a breakpoint on the function), and for a leaf without a frame an
  FDE that says CFA = rsp + 8 throughout. The inline asm object's own `.eh_frame` goes into its object (`.cfi_*`
  helpers); helpers without one begin with `push %rbp; mov %rsp,%rbp`, which gdb knows. sljit's FDE already starts its rules after the prologue (pushes and `sub rsp`), with the CIE's
  CFA = rsp + 8 before it, so it is copied as it is; for a function with exception tables it also names the
  personality and the LSDA, which gdb ignores.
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

**Line numbers.** With `pathb-ssa-build --debug-lines` (`nfcxx -g` with `NFCXX_IR_LOC=1`) the IL has a `dbgloc` line
per source location after a `dbgfile`. When gdb registration is on, qbemir keeps each function's file and turns each
`dbgloc` into a MIR mark insn whose id is the file and the line (`code-hook-lines` branch of the fork: a mark has no
code, is a fixed-place insn for GVN and the other passes, and the code hook gets each surviving mark's code offset).
The code hook makes rows (address, file, line) of them, and the function's ELF object gets a DWARF 2 `.debug_info`
(one compile unit with `DW_AT_stmt_list`, `low_pc`/`high_pc`), `.debug_abbrev` and `.debug_line` (a line program per
function), as LuaJIT's `lj_gdbjit.c` writes them. The sljit tier does the same with a label at each `dbgloc`
(`qbesljit_srcfile`; the labels' addresses once the code is made). So `break file.cpp:LINE` stops there (pending, on
a function not compiled yet) and `bt` shows `file.cpp:LINE` in each frame. With line numbers qbemir links eagerly when
gdb is on: gdb resolves a pending `file:line` breakpoint at the first registered unit of that file, so a line in a
function not compiled yet would land on a later line of one that is. Code taken from the code cache has no line
numbers (the cache does not keep the marks).

```
$ gdb -batch -ex 'break eh_frames.cpp:15' -ex run -ex bt --args build/qbe-mir/qbemir-run -l ... eh_frames.ssa
#0  thrower(int) () at tests/qbe-mir/cases/eh_frames.cpp:15
#1  0x00007fffef8004ea in mid(int, long, long, long, long, long, long) () at tests/qbe-mir/cases/eh_frames.cpp:21
#2  0x00007fffef8005ce in outer(int, int*) () at tests/qbe-mir/cases/eh_frames.cpp:28
#3  0x00007fffef8010ea in main () at tests/qbe-mir/cases/eh_frames.cpp:52
```

`tests/qbe-mir/gdb-jit.sh` checks such backtraces (a crash in a lazily compiled, an eagerly compiled and a cached
function; a breakpoint by name on a function not compiled yet; an inline asm helper, and one with only `.cfi_*` and no
frame pointer; `QBEMIR_GDB=0`; a C++ throw), and skips when gdb is not installed. With `--sljit` it checks a crash in
sljit code called from MIR's code and the reverse, a breakpoint by name on an sljit function and one on a stub (`break
'main [entry]'`: sljit's callers jump through the stub's target word, so a stub stops calls from the host and from MIR's code), a function before and after its tier-up (`QBEMIR_TIERUP=1`: a breakpoint with a location in each
version, stopped in both, then a crash in MIR's), `QBEMIR_GDB=0`, and the C++ throw through sljit frames (`catch
throw`, `bt`); and line numbers: `break eh_frames.cpp:15` and each frame's `file:line`, lazily, eagerly and with
`--sljit`: 18 checks.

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
function on a global (QBE's native code: 0.16 s, its `%fs:` access costs nothing). The call is placed at the nearest
common dominator of the function's uses of the block (`tlswhere`: the blocks with a thread-local constant, a phi's
predecessor for a phi argument, the entry for an `env` parameter; landing pads' edges count), then hoisted out of any
loop containing it (natural loops of the back edges; an irreducible graph puts it on entry, as does a use in the entry
block). A function whose only use is on a cold path no longer pays it on the hot one: 10^8 calls of a function that
returns at once unless its argument says otherwise went from 0.38-0.43 s to 0.16-0.28 s (best of 5, a noisy VM); the
counter above and a loop over thread-local data (the call before the loop either way) are unchanged.
`tests/qbe-mir/il/tls_place.ssa` checks the placements (a cold path, both arms, a phi argument, a loop, an irreducible
graph) in the main thread and two others. `tests/qbe-mir/cases/tls_threads.cpp` runs six threads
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

`qbemir_cache(q, dir)` (`qbemir-run --cache DIR`) keeps the machine code in a directory, so a run of the same units
neither parses nor compiles them again. The file is named by a hash of everything the code depends on: the units' text
in order (IL and C), MIR's optimization level, the sljit tier's settings (on, and with tiering), `QBEMIR_EHSHARED`, and
the build (a hash of qbemir's, the cache's and MIR's code generator sources, which `scripts/setup-qbe-mir.sh` passes in;
another build never reads another's files). The code is in `tools/qbe-mir/qbemir-cache.c` (included by `qbemir.c`).

A file has three sections, each with its own checksum, so a damaged one is only left out (format version 2):
- **IMAGE**, the whole context: a hit with it parses no unit, translates nothing, and makes no MIR module.
- **FUNCS**, MIR's code of each function by item number: the partial path, taken when the image does not load. The
  units are parsed and translated, and each saved function takes the place of MIR's code generation.
- **TIER**, the code MIR made for hot sljit functions (see "Tiering" under "sljit tier").

With a cache, `qbemir_add_il` and `qbemir_add_c` only keep the unit's text and hash it into the key. `qbemir_link`
tries the image first. If the file has none, or it does not load (a damaged section, a name that no longer resolves,
a personality routine that cannot be found), it parses the units as before (`replay`) and takes the partial path. So
an error in the IL shows at `qbemir_link`, not at `qbemir_add_il`, when there is a cache.

**The image** holds everything the run needs:
- every item's address by its number: a MIR function's code, a place in the data, memory qbemir allocates (over-aligned
  or low data, sljit stubs), an sljit function, or a name resolved at load (an import, a MIR helper);
- the data: the first bytes of each MIR data section, laid out as MIR lays it (the same offsets mod 16), and every
  address in it (MIR's ref data, narrow references, the low and over-aligned regions, the thread-local template) as a
  relocation by item, name or region;
- the symbols: exports, every named definition (for `qbemir_sym`), the thread-local ones by offset; the startup
  functions;
- each MIR function's code with its relocations and exception tables (the LSDA's call sites, actions, specs and
  typeinfo references), and the CIE/FDE is made again at load;
- each sljit function's code (`qbesljit_get`/`qbesljit_put`) and its LSDA's parts. Every address in it is a patch
  point, made again at load: symbols, typeinfos, call cells (the callee's stub word, or a cell of the reference), the
  hot count (every load and store of it, also the count kept in a register, goes through a patched constant), the
  tier-up and dynamic-alloc helpers (`dynalloc`, `dynfree`; the FDE's personality is `dynpers` again, registered with
  the function's own and its slot offset), and the 4-byte `fs:[off]` of this thread's EH flag, which another binary
  (`qbemir-run`, `libqbemir.so` in a host) has elsewhere: a process with no such offset does not load the image;
- the units tiering may need again (their text is the IL the caller adds anyway; their symbols by item);
- the inline asm's text (its object is cached as before).

Not in it: MIR's line marks and sljit's line tables for GDB. A function loaded from the image is registered with GDB
by name and range, without lines. Destructors registered by an image's startups go to the context's `__dso_handle`
(resolved at load like any name), so `qbemir_fini` runs them as for a translated context.

`imgload` reads the file, puts all MIR code in one piece of code memory, puts each sljit function in sljit's
executable memory, lays out the data, resolves names (the process's symbols, the asm object's), applies the
relocations, makes the unwind tables and LSDAs, registers them with the unwinder and with gdb, and runs nothing until
`qbemir_init`. On failure it undoes all of it and the partial path runs. The image is written only when every
function has code: `qbemir_cache_save` (and an eager link) first has MIR compile the functions a lazy run did not
call, under a `setjmp`; a function MIR cannot compile leaves the file without an image. sljit code is kept on
x86-64 only (a constant's place is the 8 bytes before its label there). sljit's float negation to memory used an
absolute address of its own constant; qbesljit now negates in a register, so its code holds no address it does not
report. `QBEMIR_CACHEDEBUG=1` prints what the image held and how long it took to load, why it was not
used, and which sections were damaged.

- **Relocatable code.** MIR folds addresses into code: an item's address as an immediate, or added into a displacement
  during optimization, with the instruction picked by whether the address fits in 32 bits. The `code-relocs` branch's
  `MIR_gen_set_relocatable` keeps every address whole (a 64-bit immediate, a constant pool slot, a switch table entry)
  and reports each place to the hook: the item, and an absolute, self-relative or call/jump kind. A call is `call
  [rip+slot]`, made `call rel32` when the target is in range, so a loaded call is the direct one again when it can be.
- **Items.** The code refers to MIR items (data, functions' thunks, imports, MIR's own constants). An item is known by
  its number among the context's items once `MIR_link` has made its own, the same for the same units. Imports MIR
  makes while generating code (its helpers, `mir.*`) are known by name (`MIR_gen_builtin_addr`).
- **The partial path.** `qbemir_link` links lazily, puts every saved function in one piece of code memory with its
  relocations applied (one change of protection), points each function's thunk at its code and registers its unwind
  tables and LSDA as if MIR had just made it. A function not in the file is compiled when first called (or at once,
  eagerly), and saved: lazily compiled ones when the process ends (`qbemir_cache_save`; qbemir-run does it at exit).
- **Safety.** Each section has a checksum; a file or section that does not read, or a function whose items cannot all
  be found, is not used, and MIR compiles instead. Files are written to a temporary name and renamed. A file loaded
  from its image is written again only when tiering added code.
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

**Numbers** (best of several runs on the shared 4-core VM; `qbemir-run --time`, `tests/qbe-mir/sljit/bench.c --cache`):

| | no cache | cold (fills it) | warm, partial path (before) | warm, image |
|---|---:|---:|---:|---:|
| 500 functions, `-O2` eager: translate + link | 148 ms | 209 ms | 26 ms | 0.85 ms |
| 500 functions, `--sljit`: translate + link | 13 ms | 22 ms | 16 ms (sljit not cached) | 1.4 ms |
| `eh_libstdcxx_throw`: translate + link | 22 + 6 ms | 0.6 + 21 ms (parsed in link) | 22 + 7 ms | 0.55 + 1.0 ms |
| `eh_libstdcxx_throw` with `--sljit` and tiering at 1: run | | 465 ms (63 tier-ups) | | 28-36 ms (no tier-up) |

On the image, the bench's 500 functions load in 0.5 ms (`-O2`) and 1.1 ms (sljit, which allocates each function on
its own); `eh_libstdcxx_throw`'s 83 functions and 389 items in 0.6 ms. The rest of its link is the unwinder's and
gdb's registration. Its translate step is the key's hash of 400 KB of IL. A cold run with a cache costs more than
none: the lazy run's uncalled functions are compiled for the image, and relocatable code is a little slower to make.
The section checksum went from FNV a byte at a time to 8 bytes at a time: it was half of `imgload`'s instructions.

`eh_libstdcxx_throw`'s run is 20-40 ms whatever the path (its exceptions). All of Path B's cases and QBE's tests pass
from a filled cache with nothing parsed or compiled (`tests/qbe-mir/cache.sh` checks that, the same output, the
partial path when only the image section is damaged, and a file corrupted in its middle; `cases.sh` with `--cache`
reports `0 compiled, 0 units parsed (the whole image)` for all 83 cases warm). `tests/qbe-mir/cache-trim.sh`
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

The parser (written on the fork's branch `qbemir-parse-speed`; the pin was without it for a while, and has it again since
`114af96`; QBE's output is unchanged, see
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
- **`abi_cc`** (`tests/qbe-mir/il/abi_cc.ssa`, qbemir's own): calls both ways between IL and gcc's code
  (`tests/qbe-mir/abi_cc-host.c`) with many float and int arguments, small and floating point structs, structs by
  reference and aggregates returned, so that MIR's and sljit's calls are checked against gcc's, not against each other.
  It found a bug in qbemir's `call()` on x86-64: a call with an aggregate result and aggregate arguments took the
  result's class from the last argument. `run.sh` counts 97 with it.

The fib example from the design discussion translates in about 0.3 ms and links in 0.2 ms.

**Path B's C++ (`tests/qbe-mir/cases.sh`):** `tests/cases/*.cpp` (66, plus 1 PATHB-SKIP) and `tests/qbe-mir/cases/*.cpp`
(`eh_frames.cpp`: throws through frames with values in callee-saved registers, from IL code and from libstdc++;
`eh_threads.cpp`: throws in four threads at once; `tls_threads.cpp`: thread-local data in six threads at once;
`asm_cfi_eh.cpp`: a throw through an asm helper with only `.cfi_*`), `tests/c/inline_asm_*.c` (14, see "Inline asm"),
and `tests/c/builtin_frame*.c`, `builtin_extract_return_addr.c`, `global_register_sp.c` (see "Frame and return
addresses"). All give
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
run starts no driver and compiles nothing. Contexts are kept until the process exits (exit handlers and pointers into
the code), unless the host promises otherwise: `Engine::forget` and `Engine::set_max_loaded` (least recently used)
release a snippet with `qbemir_fini` and `qbemir_free`. Hosts
`dlopen` `build/qbe-mir/libqbemir.so`, which `scripts/setup-qbe-mir.sh` links from the same objects as `libqbemir.a`
with a version script exporting only `qbemir_*`, so a host needs no MIR to build (or links `libqbemir.a` with
`-DNFCEVAL_QBEMIR_STATIC`). `tests/eval/run.sh` runs nfceval's host test this way (Path B). Cold, it saves the back end's
tail (QBE, assembler, link: about 0.5 s of 3-4 s, the rest is the front end); warm, it takes 1-6 ms per distinct
snippet before the image (the IL was translated again before the cached code was used), and 0.5-0.9 ms now (nothing
parsed or translated: see "Code cache"), against 0.1-0.2 ms for `dlopen`.

## nfcast

The C tier of `lib/ast` has the same route (`TierOptions::QbeMir`, `NFCAST_TIER_JIT=qbemir`; `ast.md`, "In process through
qbemir"): a hot kernel's generated C++ becomes IL in a child process (`scripts/pathb-cc.rb --ir-opt=none` with
`NFCXX_PATHB_IL=1`, without the rest of the driver) and code here: `qbemir_cache` on `<cache>/qbemir`, `qbemir_add_il`, an eager
`qbemir_link`, `qbemir_sym("nfcast_tier_run")`, `qbemir_init`; `qbemir_fini` and `qbemir_free` when the version goes. qbemir's
part is 2 ms for a unit of one function and 16 ms for one of 24 (70 KB of IL, 30 functions), and 0.2 ms from its cache; the
whole compile went from 0.7 and 1.5 s to 0.2 and 0.4 s, most of which is the Ruby the route no longer runs, not the back end
(115 ms of QBE, assembler and link). What the tier found in qbemir and MIR, and works around by building a shared object:
- `vload` (the volatile load of nfcxx's QBE, `scripts/pathb-ssa-qbe.rb`) is an unknown keyword to the QBE parser here. A third
  of the fuzzer's units have one (a call of `pow` through a volatile pointer), so for its own two pointers the tier rewrites
  the load to `loadl` in the text it hands over; a `vload` of anything else is still refused, and the unit is a shared object;
- a function with no `ret` that is small enough to be inlined makes MIR's `process_inlines` walk off the callee's instruction
  list (it looks for the last `RET`; the assertion is compiled out): a crash in `qbemir_link`, not an error. The tier checks
  the IL's text for such a function first;
- MIR's code for integer loops with `%` or `//` by a constant is 1.9 to 2.4 times slower than QBE's (a division where QBE
  multiplies), at level 2 and 3 alike; a recursion (`fib`) is as fast. MIR's own inlining of the small operator functions is
  as good for these units as Path B's IR inliner, which is why the route can skip the IR passes.

## sljit tier

`qbemir_sljit(q, 1)` (`qbemir-run --sljit`, or `QBEMIR_TIER=sljit`) compiles each eligible function straight from
QBE's parsed IL with [sljit](https://github.com/zherczeg/sljit) (`3rd/sljit`, a submodule), in `qbemir_add_il`, before
the MIR module is built. Every other function goes to MIR as before. The code is in `tools/qbe-mir/qbesljit.c`; qbemir.c
only gains the hook, the imports and the patching, and lends it what it keeps (`qmsl_*` in `qbesljit.h`: the
aggregate types' classification, the personality wrappers, the LSDA's making). Without the option nothing changes
(the cache key differs too). Its code is cached in the image like MIR's (see "Code cache").
Hot sljit functions are compiled again by MIR as the program runs (see "Tiering" below).

**Eligible.** A function is refused, and goes to MIR, when any of these hold:
- a landing pad has phis, or the process has no personality for its exception tables (libstdc++ not loaded);
- any op the translator does not handle, or a frame over 1 MB;
- it is named in `QBEMIR_SLJIT_MIR` (names separated by commas: for tests of mixed sljit and MIR code).

**Frame records** (x86-64 SysV). A function that calls `__pathb_retaddr` or `__pathb_frameaddr` (Path B's
`__builtin_return_address(0)`, `__builtin_frame_address(0)`; see "Frame and return addresses") keeps a frame record
as QBE's and MIR's code do, which the helpers read through the caller's rbp: 16 bytes of the frame hold rbp as it was
on entry and the return address (read at CFA - 8, the CFA a constant patched once the prologue is read, as for the
stack arguments), and rbp points to them for the whole body. rbp is sljit's `S4`: the register allocator uses
`S0`-`S3` only in such a function, and its entry declares 5 saved registers, so sljit's prologue pushes rbp and its
returns pop it, and the FDE read from the prologue tells the unwinder where it is (a landing pad gets the record
back). A callee walking the chain (`__builtin_frame_address(1)`, `(2)`) reads this record, then the caller's.

**Allocs.** An `alloc` in the start block, or in a block on no loop with a constant size of at most 256 KB, is a slot of
the frame (a block on a loop: between a jump back, in the IL's order of blocks, and its target; every cycle is
covered). Any other is dynamic: QBE's alloc on a loop is a new one on each iteration, all freed at the return. rsp
cannot move for them (the FDE's one CFA rule, and the stack arguments' area at rsp), so they come from a growing area
off the stack: blocks of `malloc` (a 16-byte header, the data 16-aligned) chained from a frame slot, 0 on entry
(`dynalloc`). Every return frees the chain (`dynfree`). An exception that unwinds the frame without landing in it frees
it too: the FDE of such a function names `dynpers` as its personality, which calls the function's own (qbemir's
wrapper when it has exception tables) and, on the cleanup phase, when that one lets the exception pass, frees the chain
whose head it finds at `_Unwind_GetCFA` (in a personality: the frame's rsp at the call) plus the slot's offset, looked
up by the function's start under a mutex (only unwinding pays it). A `longjmp` over such a frame leaks its area, as C
allows for a VLA. `sljit/eh.ssa`'s `$dynloop` allocates 4 KB and more on each of 1000 iterations, links them, throws
through the frame 1000 times; `eh-host` checks the result and that the heap does not grow (`mallinfo2`: 0-32 bytes;
41 MB with the frees taken out).

That is all on x86-64 SysV. On another target, sljit's own call and entry are all there is: at most 4 scalar parameters
and arguments, no aggregates, nothing variadic, no `env`, no exception tables (the FDE is read from x86-64 code).

**Coverage.** `QBEMIR_SLJIT_DEBUG=1` prints each function's decision and reason; `=2` also dumps the code.
`QBEMIR_SLJIT_FORCE=1` makes a refusal an error of `qbemir_add_il` (`@f: the sljit tier refuses it`), so a test can
check that every function was sljit's.

| | functions sljit takes, before | after |
|---|---|---|
| QBE's tests (`3rd/qbe/test`, `tests/qbe-mir/il`) | 160 of 233 | 233 of 233 |
| Path B's cases (`cases.sh`: 83 programs; 88 with the frame address cases) | 143 of 501 | all |
| `eh_libstdcxx_throw` | 1 of 83 | 83 of 83 |

Path B's refusals were exception tables 317 (eh tables are on most C++ functions with a call), allocs outside the start
block 14 (the inline asm operand blocks), aggregates by value 19, more than 4 parameters or arguments 3 (24 once eh is
not counted first), thread-local data 3, atomics 2. The last two were `main` of `inline_asm_goto` and
`inline_asm_kernel_alt`, with an alloc on a loop, now dynamic (above): `QBE_MIR_FLAGS=--sljit QBEMIR_SLJIT_FORCE=1
tests/qbe-mir/cases.sh` passes (88 ok now, with the frame address cases), and so it does at `QBEMIR_TIERUP=1`.

**Calls and parameters beyond sljit's** (x86-64 SysV). sljit's call and entry take at most 4 scalar arguments. A call
with more, or with an aggregate by value, an `env` or variadic argument, or an aggregate result, is classified as QBE's
`amd64/sysv.c` does (`qmsl_typclass` gives qbemir.c's classification of the type). Its arguments are written to an area
at the bottom of the frame: the stack arguments at rsp, where the callee finds them (16-aligned for an aggregate aligned
on 16 or more, as gcc), then a slot for each of the 14 argument registers. Then raw instructions
(`sljit_emit_op_custom`) load the registers used from their slots, set al to the SSE registers used for a variadic call,
and `call r11`, the callee's address loaded by sljit before. An aggregate result in registers is stored from rax, rdx,
xmm0 and xmm1 into a buffer of the frame (aligned at run time when its type is aligned beyond 16), whose address is the
result; one in memory gets the buffer as the hidden first argument. sljit keeps no value in a scratch register across
an instruction, so the raw code only has to leave the saved registers alone; the float temporaries in registers are
saved around the call as before. A function with more than 4 parameters, an aggregate or `env` parameter, an aggregate
result or variadic declares no parameters to sljit, and its first instructions store the argument registers used into
the same area. A parameter is then read from its register's slot, or from the stack above the CFA: rsp plus a constant
(`sljit_emit_const`) patched once the code is made and its prologue read (8 + 8 per push + the frame). An aggregate
parameter in registers is copied into a buffer of the frame; one in memory is its address in the caller's frame. The
function's own aggregate result is copied to the hidden pointer (which is returned in rax), or loaded into rax, rdx,
xmm0 and xmm1 just before an sljit return, which leaves those registers alone. A variadic function also stores all of
them in a register save area of va_list's layout (6 integer registers, 8 SSE ones of 16 bytes), and keeps its CFA;
`vastart` fills the va_list from it (the named parameters' registers and stack size) and `vaarg` is inline (the next
register of the save area, or the next stack argument). The stack arguments' area is part of the fixed frame, so rsp
does not move after the prologue and the unwinding rule below still holds.

**Exceptions** (x86-64 SysV, riscv64 LP64D). The same landing as MIR's code (see "Exceptions"): the FDE of a function with exception
tables names qbemir's personality wrapper (`qmsl_personality`) and an LSDA, the wrapper lands at the call's return
address as if the call had returned, the stack and the saved registers restored by the unwinder (sljit's saved
registers are the callee-saved ones, and its scratch registers hold nothing across a call). After each call with a
landing pad, the code tests for a landed exception and on that rare path goes to a stub after the function's blocks,
which calls `qbemir.eh.take`; the exception and then the selector (`qbemir.eh.sel`) go to two frame slots, which `ehptr`
and `ehsel` read, and it jumps to the pad. The test is one of three (`ehmode`):
- This thread's flag (qbemir.c's `eh_has`, initial-exec TLS) at its fixed offset from the thread pointer, found once
  per context (`qmsl_ehflag` against the thread pointer, `qsl_tpoff`): on x86-64 `cmp qword fs:[off], 0` and a branch,
  two instructions and no call on entry; on riscv64 `lui a0, hi; add a0, a0, tp; ld a0, lo(a0)` and a branch (one
  form for any offset: the code cache sets the loading process's offset, `qsl_tpset`). It is exact, so every call of
  one pad goes to one dispatch of that pad. The default;
  `QBEMIR_SLJIT_EHTLS=0` turns it off.
- Otherwise MIR's hybrid (see "Exceptions"): in a function with `QBEMIR_EHSHARED` (16) or more such calls, the flag's
  address from `qbemir.eh.flag` on entry, kept in a frame slot, a load through it and a branch;
- in one with fewer, qbemir's count of every thread's landed exceptions (`qbemir.eh.pending`: a constant address, a
  load and a branch), with a stub per call that goes back after the call when `qbemir.eh.take` finds none (the count
  was another thread's).
The float temporaries in registers are reloaded from their slots after the call and after the stub's calls (and saved
before `qbemir.eh.take`, as the stub may go back with a float result still in xmm0).

The count's cost is under another thread's exceptions: a benchmark (2*10^7 calls of a function with 2 calls with pads,
while 2 other threads throw and catch in a loop) took 4.1-7.5 million trips through the stub with the count, 348-805
ms against 190-242 ms alone (MIR's code with the count: 3.95 million, 318 against 224 ms). With the TLS test there are
none: 252-308 ms against 204-294 ms alone (the VM was loaded: the throwing threads take cores). MIR's flag mode costs
its entry call: 355-450 ms alone. `eh_threads` and `eh_libstdcxx_throw` run in the same time in all three modes
(within noise: 148-175 and 31-32 ms best). The LSDA's call sites are the
labels around each call instruction the tables list (qbemir.c's call site rules: `ehnothrow` callees, `EhTerm` blocks,
`ehnoexcept`), with their pads' action chains; its static parts come from qbemir.c (`qmsl_ehacts`, the code
`ehrecord` used, now shared) and it is assembled by the same function as MIR's (`qmsl_lsda`). As the typeinfos are
symbols bound like any other reference, the LSDA and the FDE of such a function are made and registered in
`qbesljit_link`, once they have addresses.

**Thread-local data and `env`.** A function with thread-local symbols, or an `env` parameter or argument, calls
`qbemir.tls.base` with the context's descriptor on entry (as MIR's code does) and keeps this thread's block in a frame
slot. A thread-local symbol's address is the block plus its offset: a constant patched at link, which
`qbesljit_bind`'s `tlsoff` callback gives (the unit's own datum's offset, or the `qbemir.tlsoff.*` import resolved to
another unit's). `env` goes through this thread's env cell, as in MIR's code: stored just before the call, read on
entry.

**Atomics.** `xadd` and `cmpxchg` call qbemir's helpers (`qbemir.xadd.w`, `qbemir.cas.l`, ...), as MIR's code does.

**Code.** There is one pass over the blocks in QBE's order. Every temporary has an 8-byte frame slot, or a register
(below). Loads, stores and extensions work on registers directly; without one they go through a scratch register and
are stored at full width. A compare that feeds the `jnz` right after it is fused, and leaves no value when nothing else
reads it. Phi copies go on the edges: for `jnz`, the taken side's copies go in an out-of-line stub, unless there are
none. The copies of an edge are one parallel copy: ordered so that no source is overwritten before it is read, a cycle
broken through a scratch register (staging slots only for a `jtab`'s targets and past 32 phis). `jtab` is a compare
chain. Aggregate copies go through a 64-byte buffer, or `memmove` above that.

**Registers.** `regalloc` is a linear scan over the blocks in the order they are laid out:
- Each temporary has one interval, from its definition to its last use, extended over every loop it is live into. Phis
  and copies are joined with their sources where the intervals do not meet, so most of an edge's copies disappear.
- An interval with no call inside may take a scratch register (R3-R6), any other one of the saved registers. When
  none is free, the interval that weighs least (uses, 10x per loop) stays in its slot. Float temporaries live in
  FR4..FR14, and are saved around the calls inside their interval, since SysV has no callee-saved xmm registers.
- The out-of-line calls (tier-up, landing pads) save the scratch registers that are live there.
- The IL need not be SSA. A temporary defined several times, or read where its definition does not dominate, gets
  an interval that covers all of its positions and the loops around them, and is not joined.
- The tables of one function come from a block of memory kept for the next, so a small function costs no `malloc`.

`QBEMIR_SLJIT_NOREG=1` keeps every temporary in its slot. `tests/qbe-mir/il/regalloc.ssa` and random IL
(`tests/qbe-mir/sljit/fuzz.rb`, from `sljit.sh`) check it against MIR's results.

**Linking.** MIR imports each sljit function as `qbemir.mem.<address>`, which `resolve()` answers. sljit code refers to
a symbol through a rewritable jump (calls) or a patchable constant (addresses); with tiering, a call by name loads a
cell's address and calls through it (see "Tiering"). These are bound to MIR items by name
after the module's data is made, and patched once `MIR_link` has given the items addresses. So sljit and MIR code call
each other in both directions. An exported sljit function is entered in the export table directly, and `qbemir_sym`
finds it. With tiering, the address of an sljit function is its stub's, everywhere ("Tiering").

**Unwinding.** sljit makes no unwind info, so qbesljit decodes its own prologue (pushes, register moves, `sub rsp`)
and registers a CIE and FDE with `__register_frame`: the CFA is rsp + 8 + 8*pushes + frame, with each pushed register at
its slot. An exception thrown in native or MIR code passes through sljit frames, and lands in one that has a pad for
it (above). `tests/qbe-mir/sljit/eh.ssa` with `eh-host.cpp` throws from a g++ function through two sljit frames, 1000
times; Path B's exception cases catch in sljit code. This is x86-64 SysV only. On another target the prologue does
not decode, no FDE is made, and exceptions must not pass through sljit code. When the context registers its code
with gdb (`QBEMIR_GDB=1`, a tracing debugger, `qbemir_gdb`), the sljit functions, their FDEs and their stubs are
registered too (see "Debuggers").

**Tests.** `tests/qbe-mir/sljit.sh` runs QBE's tests with `--sljit` and `--sljit --eager` (94 pass, the same as MIR),
and with `QBEMIR_SLJIT_FORCE=1` (every function sljit's), the exception test, and the kernels in
`tests/qbe-mir/sljit/kernels.ssa` against `-O2`'s results; `--cases` adds Path B's cases with `--sljit`, lazily and
eagerly (`QBE_MIR_FLAGS=--sljit tests/qbe-mir/cases.sh`: 83 ok, the same as MIR; 5 more fail at the nfcxx step in this
tree, as without `--sljit`). QBE's ABI tests (`abi1` to `abi10`, `vararg1`, `vararg2`, `env`, `tls`, ...) are all
sljit's, so they test the calls and parameters above against c2mir's drivers (and `abi10` against gcc's:
`QBEMIR_TIER=sljit` with its host). `run.sh` also passes with `QBEMIR_SLJIT_NOREG=1` (slots only), at `-O0`, and at
`-O3 --eager`; the cases also with `QBEMIR_SLJIT_EHTLS=0` and `QBEMIR_EHSHARED` at 0 and 100000, and with
`QBEMIR_SLJIT_FORCE=1`. `cache.sh` with `--sljit` gives the same output, and loads sljit's functions from the image
like MIR's (on the partial path sljit compiles them again). `eh-host.sh` passes with `QBEMIR_TIER=sljit`: the
exception from sljit code is caught by g++'s caller.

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

With the linear scan (the heaviest temporaries had the saved registers for the whole function before), sljit's code
alone (`QBEMIR_TIERUP=0`), on another VM, best of the runs:

| | before | linear scan |
|---|---:|---:|
| `kdot(20000)` | 37.9 ms | 10.8 ms |
| `kmatmul(100)` | 20.6 ms | 11.9 ms |
| `kcollatz(300)` | 80.0 ms | 73.0 ms |
| `kfib(32)` | 13.4 ms | 10.6 ms |
| making the 500 functions' code | 5.2-5.8 ms | 4.0-4.5 ms |
| making the code of Path B's C++ (91 units) | 12.4 ms | 11.8 ms |

Path B's C++ (the 83 cases, the sums of qbemir-run's `--time` over them; the inline asm cases' assembler is about 90 ms
of each link):

| mode | translate | link (and compile) | run | total |
|---|---|---|---|---|
| MIR -O2, lazy (the default) | 106 ms | 114 ms | 1345 ms | 1565 ms |
| MIR -O2, eager | 103 ms | 1299 ms | 223 ms | 1625 ms |
| MIR -O0, eager | 104 ms | 422 ms | 248 ms | 774 ms |
| `--sljit` before (143 functions sljit's) | 114 ms | 108 ms | 1380 ms | 1602 ms |
| `--sljit` (499 functions) | 108 ms | 104 ms | 265 ms | 477 ms |
| `--sljit --eager` | 96 ms | 94 ms | 214 ms | 404 ms |

sljit's code generation for the 499 functions is 27-30 ms of the translate (the rest is QBE's parser and the MIR side
of the units, which the MIR modes pay too). `eh_libstdcxx_throw` (83 functions, a `main` of 8.8k lines of IL): sljit
makes all of it in about 9.5 ms, the link takes 0.6 ms and the run 34 ms; MIR -O2 takes 240-290 ms to compile it and
runs it in 20 ms, -O0 70 ms and 33 ms.

### Tiering

With the sljit tier on, a hot sljit function is compiled again by MIR, at the context's level (`-O2` by default), while
the program runs, and later calls run MIR's code. The count is `QBEMIR_TIERUP=N` in the environment or
`qbemir_tierup(q, N)` before the first unit: 100000 by default, 0 for sljit's code only (the tier as it was before).
`qbemir_tier_stats` (and `qbemir-run --time`) gives how many functions were tiered and the time it took.
`QBEMIR_TIERDEBUG=1` prints each one. Without `--sljit` nothing changes.

**Counting.** Each sljit function has a 32-bit count in memory, which its code decrements on entry and at the start of
each block that jumps back (to itself or an earlier block in the IL's order: a loop's last block). That is three
instructions (the count's address, `sub dword [r], 1`, `jz`), so calls and loop iterations share one budget. At zero
the code calls out of line (on x86-64 through a small helper that keeps all xmm registers, so the float temporaries
in registers need no spill) to `tierhot`, which sets the count to `INT32_MAX` and asks qbemir for MIR's code. The
decrement is not atomic. Two threads may lose a decrement, or both reach zero; the second one finds the work done.

A decrement in memory is a load and a store of one word, a chain of dependent accesses from one iteration (or call) to
the next. When the loop ends weigh more than a temporary would (twice the blocks' weight, against the heaviest integer
temporary left), the register allocator gives the count one of sljit's saved registers (`lcreg`): the entry decrements
the memory word and loads it into the register, each loop end decrements the register (one instruction), and each
return, and the reload after `tierhot`, keep the two in step. The store at the return may undo decrements made
meanwhile by calls from this frame or by other threads; the count only has to run out some time.

**Redirection.** Every sljit function has a stub, 16 bytes of sljit's executable memory: `jmp *[rip+2]`, two bytes of
padding, then the target, aligned. The stub is the function's address everywhere: MIR's code imports it
(`qbemir.mem.<stub>`), and the export table and `qbemir_sym` give it. The target is the sljit code at first. Tier-up
stores MIR's code there with one aligned atomic 8-byte store, so a thread entering at that moment takes either
version. No code is rewritten.

sljit's own calls by name skip the stub's jump: the call loads a cell's address (a patched constant) and calls through
it, `call [reg]`. For a function of the context, the cell is its stub's target word, so the call goes straight to the
current code; for anything else it is a word of the reference holding the address. The stub's extra indirect jump was
most of what tiering cost a call: `kfib(30)` (2.7 million calls) ran in 9.6 ms with counts and the stub, 9.1 ms with
the stub alone, 7.8 ms with the counts alone and 7.7 ms with neither. A function compiled by MIR for a tier-up calls
a function of its unit that is already tiered by its MIR code (`callitemof`), and one that is not by its stub. Only
the call: the function's address is its stub's wherever it is taken (it was the MIR code's in a function tiered
later, so two pointers to one function compared unequal; `il/fnaddr_tier.ssa`). A `break`
on `NAME [entry]` in gdb so stops calls from the host and from MIR's code only.

**What tiering is worth** (`tests/qbe-mir/tierup.sh --bench`, Linux x86-64): tiering pays when a function runs long
enough to pay back the stub. After one tier-up each kernel runs at MIR's speed, while the untiered sljit code stays
several times slower:

| kernel | sljit only (no tiering) | tiered | MIR alone |
| --- | ---: | ---: | ---: |
| `kdot(20000)` | 36.6 ms | 7.8 ms | 8.2 ms |
| `kmatmul(100)` | 17.1 ms | 3.1 ms | 3.2 ms |
| `kcollatz(300)` | 46.8 ms | 37.9 ms | 38.6 ms |
| `kfib(32)` | 8.5 ms | 9.9 ms | 10.0 ms |

`kfib` is the one where tiering does not pay: its calls are so many and so short that the stub's cost is not
recovered, and it lands on MIR's time rather than beating sljit. The 500-function translate test costs about 0.7 ms
more with tiering (7.2 ms to 7.9 ms), the price of the stubs and counts at link time.

**Making MIR's code.** At start the sljit function gets no MIR function. Translating it to MIR and loading it would
cost about 10 mprotect calls a function in MIR's thunks, and a lazily linked MIR copy of the 500-function test costs
34 ms against sljit's 21 ms. Instead, `qbemir_add_il` keeps the unit's text and its symbols (by name, the items of its
module, local ones included). When a function is hot, the unit's text is cut into top-level items once (each function,
and the type definitions). Braces at depth 0 end an item, and comments and strings are skipped. Then the type
definitions plus the function's own text are parsed again, and the function is translated into a MIR module of its
own. In that module the unit's symbols are imports of their addresses (`qbemir.mem.<addr>`); other names are imports
by name, as in the unit. The module is linked with an interface that does nothing, then `MIR_gen` makes its code. So a
call to another function of the unit, recursion included, is a call through that function's stub or thunk, unless
the tier-up inlines it (below).

**Profile-guided tier-up** (`tools/qbe-mir/qbeprof.c`, part of qbemir.c's translation unit). What the sljit tier
knows when a function gets hot goes to MIR with it: which callees to inline, what the indirect calls called, and
(off by default) what values the arguments had. `qbemir_prof_stats` (and `qbemir-run --time`) counts what it did;
`tests/qbe-mir/tierprof.sh` tests it and `--bench` measures it. With `QBEMIR_TIERINLINE=0 QBEMIR_TIERDEVIRT=0`
tiering is as it was; without the sljit tier or with `QBEMIR_TIERUP=0` none of it exists.

*Inlining* (`QBEMIR_TIERINLINE=N`, 24 by default, 0 for none: tiering as it was). A hot function's direct calls of its
unit's own functions are inlined when MIR compiles it. The tier-up parses the hot function, finds the callees worth
it, and parses it again with their text after it, two levels deep (a callee's callees). A callee is worth it when it
has at most N IL instructions (each block counts one more), or up to 4 N when its own count says it is hot (it is
tiered, or half of its count is used: the count is the function's, calls from anywhere and its loop iterations, so
this is not the edge's weight). Each one is translated into the tier's module as a function of its own (`NAME
[inlined]`), and the call becomes MIR's `inlay` instruction, which MIR's link always inlines. The copy never has code:
`MIR_gen` is asked for the hot function only and nothing else refers to the copy. The names and sizes of a unit's
functions are kept when it is added (0.5% more instructions for the 500-function test); a unit loaded from the cache's
image is parsed once, at its first tier-up.
- A hot function that calls itself has a copy too: one level of its recursion is inlined, and the copy's own calls
  of it go through the stub.
- A copy inlines only copies made before it, and they are made from the deepest level up, so nothing is inlined
  into itself. The hot function grows by at most 16 N IL instructions, a copy by N.
- Everything else goes to the import as before: the callee's address (a pointer to it is its stub, whoever takes it),
  a call that is not inlined, and the callee's own calls.

It is refused, and the call is the stub's as before, when:
- the callee is variadic, returns an aggregate, has a parameter that is not a plain scalar (an aggregate, `env`, a
  sub-word type), has exception tables, or reads its caller's frame (`__pathb_retaddr`, `__pathb_frameaddr`,
  `__pathb_sp`);
- the call is one the hot function's LSDA lists (the inlined callee's calls would be outside its call sites), as in a
  unit MIR compiles alone;
- the call's arguments are not the callee's parameters one for one in number and class (the IL lets a call pass a `w`
  for an `l`, or fewer arguments; MIR's inliner moves them by position);
- the size limits above.

An exception thrown below an inlined callee unwinds the hot function's frame instead of two; a callee tiered later
gets its own module and code, and the hot function keeps its copy. The code cache's key holds N (the TIER section's
code differs).

Measured (`tierprof.sh --bench`; the instructions of one call after the tier-ups, callgrind, in millions, since wall
time on the shared VM moves by 20%):

| kernel | sljit alone | tiered before | tiered, inlining | MIR -O2 alone |
| --- | ---: | ---: | ---: | ---: |
| `kdot(500)` | 5.14 | 3.09 | 3.09 | 3.09 |
| `kmatmul(5)` | 8.49 | 5.14 | 5.14 | 5.14 |
| `kcollatz(20)` | 20.97 | 17.30 | 17.30 | 17.30 |
| `kfib(27)` | 10.81 | 12.71 | 8.10 | 14.30 |
| `kinl(2000)` (a loop of two small calls) | 82.97 | 41.93 | 21.93 | 21.93 |
| `kinlrows(2000)` (the same, a row per call) | 85.02 | 43.99 | 23.97 | 23.95 |
| `kinl2(300)` (two levels, and a recursive callee) | 64.60 | 42.53 | 27.02 | 36.29 |

`kfib` was the kernel tiering did not pay for; with one level of `fib` inlined into itself it makes a third of the
calls for the same result (8.1 ms best of 5 for `kfib(32)`, against 14.5 ms tiered before and 14.0 ms sljit alone).
`kinl2` beats MIR alone because MIR's own inliner does not take a recursive callee's first level. A tier-up with
copies costs more: 0.29-0.35 ms against 0.22-0.27 ms for `fib`, 0.47-0.61 against 0.41-0.47 ms for `kinl`.
QBE's tests at `QBEMIR_TIERUP=1`: 29 calls inlined in 14 functions (31 in 15 with every callee the rules allow,
`QBEMIR_TIERINLINE=1000`), all 102 as expected (56 in 21 of 104 with the `il/prof_*.ssa` tests below).

*Call targets* (`QBEMIR_TIERDEVIRT=0` turns it off: the sljit code is then as before). With tiering, the sljit code
of a function records what each of its indirect calls (a call of a temporary; the first 16 of a function, in the IL's
order) calls: a slot per site, after the function's count, holds a target and a count of the calls that went
elsewhere. Before the call's arguments are loaded the code compares the callee with the slot: the count's address (a
constant the code cache already patches), a compare with memory and a branch when they agree, 3 instructions. A call
of another target is counted, and every 16th of them becomes the slot's target (the first call's does: the count
starts at 15), so a site that calls one function nearly always holds that one, whichever it called first, and a site
with several targets has many misses. Nothing is locked: a thread may lose a count or a target.

At the tier-up a site is rewritten when its target is a function of the hot function's unit, its misses are at most
a 16th of the tier-up count, that function gets a copy (the rules of inlining; a tested target counts as hot, so up
to 4 N instructions), and the call could be inlined were it direct (the arguments match, the LSDA does not list it):

    if callee == $target (its stub's address) then the call, direct and inlined else the call as it was

`call()` translates the call twice, the first time with the target's name for a callee (`devsplit`). A site whose
direct side would not be inlined is left alone: the test and a direct call are 3 instructions more than the indirect
call (measured: `kvirt` 52.1 M against 46.1 M). The test is on the value called, so no deoptimization is needed and
the profile only has to be likely: a racy or stale target, a target that changes after the tier-up
(`il/prof_devirt.ssa`'s `switch`), or sites numbered otherwise than the sljit code's, cost the compare. The compare
needs a function's address to be one value everywhere, which it is (its stub: see "Redirection").

Refused: a site with no target yet (a function tiered at its first call, as at `QBEMIR_TIERUP=1`, has no profile),
too many misses, a target outside the unit (a call through `movabs` either way) or one that has no copy (variadic,
exception tables, ...), and the sites past a function's 16th. The cache key holds the switch (sljit's code differs);
code loaded from the cache records into slots made for it (16 a function).

| kernel (instructions of a call, millions) | sljit alone | tiered before | inlining | and call targets | MIR -O2 alone |
| --- | ---: | ---: | ---: | ---: | ---: |
| `kvirt(2000)` (a virtual call, one class in 1024 another) | 70.08 | 46.11 | 46.11 | 38.12 | 46.03 |
| `kfnptr(2000)` (a comparison function passed down) | 61.88 | 34.05 | 34.05 | 28.06 | 35.99 |

In time (best of 5 calls, the VM loaded): `kvirt(20000)` 18.0 ms against 58.9 ms tiered before and 44.1 ms MIR alone;
`kfnptr(20000)` 35.4 against 54.8 and 51.9 ms. The other kernels are unchanged (no indirect calls). Recording costs
the sljit code 3 instructions an indirect call until the tier-up: `kvirt(2000)` with a count never reached executes
88.11 M instructions against 82.10 M without (7%), `kfnptr` 79.89 against 73.89 M.
`tierprof.sh` runs `il/prof_devirt.ssa` at counts from 1 to 20000 (20 sites split at 20 and 1000), and
`sljit/prof-host.c`: the kernels in four threads at once, 960 of 960 runs as MIR's.

*Value versions* (`QBEMIR_TIERVALUES=1`; off by default, for what it measured: below). The sljit code samples the
plain integer parameters (`w` or `l`) among a function's first four, at four entries before the function is hot, with
nothing added to the code every call runs: the count starts three sixteenths early (3 times
`count / 16`), the out-of-line code of an entry whose decrement finds zero stores the parameters after the count
before it calls `tierhot`, and `tierhot` keeps the first sample, clears the parameters that differ in a later one,
and sets the count to `count / 16` for the next. When the count runs out in a loop instead, it is set to 1 until the
next entry, so that the next entry's decrement is the one that finds zero: every loop end goes out of line meanwhile,
256 at most (a longer loop: the count again, once; then the function tiers without its samples). A count below 16
samples nothing (the tests at 1, 2 and 5 tier as before), nor does sljit code loaded from the cache.

At the tier-up a parameter is taken when it had one value in all four samples and MIR can fold something for it:
it is compared with a constant, or branched on, in a block on a loop (`specfolds`; elsewhere a folded branch saves
what the entry's test costs). The hot function is then parsed once more, and that copy (`NAME [version]`) is
translated with the parameter set to the value instead of read. The hot function's entry tests its arguments (the
lower half of a `w`) and, when all agree, is the version, inlined (`inlay`, then a return); else its own body. The
version's own calls of the function go through the stub, so through the test. Refused: a function that cannot have a
copy (the rules of inlining) or of more than 400 IL instructions, a parameter past the fourth, a float, a value that
varied. The test is on the arguments, so a sample that lied (a race, a value that changes after the tier-up:
`il/prof_values.ssa`'s `changes`) costs a compare.

What MIR folds is the control flow: `kvalue` (a loop that selects one of four operations by a parameter that is
always 2) executes 10.76 M instructions a call of `kvalue(20000)` with the version against 24.72 M without (MIR `-O2`
alone 24.22 M, sljit alone 28.58 M). In time that is within the VM's noise: 7.0-7.5 ms against 7.4-7.6 ms for
`kvalue(100000)` (best of 5 calls, five runs each), and nothing at all when the selected operation is a
multiplication, whose latency the loop waits for either way: the compares that go away were predicted and off the
loop's critical path. MIR does not fold arithmetic on a constant operand (a remainder by a parameter that is always 7
runs as fast as one by the constant 7: 9.3 ms both). Against that, the tier-up of a function with a version costs
0.7-1.0 ms instead of 0.5 ms, its code is twice the size, and the 500-function test executes 1.1% more instructions
at start (the parameters' stores in each entry's out-of-line code). So it is off by default: `QBEMIR_TIERVALUES=1`
turns it on (the cache key holds it). `tierprof.sh` runs `il/prof_values.ssa` (4 versions at counts 20 and 100, none
without the switch), QBE's tests at 20 and 100 and the threads with it on; Path B's cases pass with it at 20 (1
version, in `eval_order_calls`).

**What the profile cost at start.** The 500-function test (no tier-up happens), instructions of the whole run
(callgrind): 70.17 M with tiering as it was, 70.52 M with the names and sizes kept for inlining (+0.5%), 70.62 M with
the call targets' slots (+0.14%), 71.39 M with the argument samples (+1.1%; off by default); 57.38 M with
`QBEMIR_TIERUP=0`.

**Frames already running** keep running the sljit code, unless on-stack replacement is on (`QBEMIR_OSR=1`, below).
Without it a function called once whose loop got hot finishes in sljit, and only its next call runs MIR's code.
sljit's code is never freed before
`qbemir_free`, and its FDE stays registered, so an exception can unwind a stack that holds both versions of a
function. MIR's code gets its FDE from the code hook, as any MIR function does, with its LSDA when the function has
exception tables: a pad catches in either version. The function's own thread-local data is known to the new
module by its offset in the block (`tiersyms` keeps it with the unit's symbols).

**Threads.** `tierhot` runs in the thread whose count ran out, under `qlock`, a process-wide mutex. `qbemir_add_il` and
`qbemir_link` take the same mutex, because QBE's parser and the translator keep global state that tier-up uses too.
MIR's generator has one state per context, so in a context with tiering, lazy generation goes through qbemir's own lazy
interface (`lazyiface`: MIR's wrapper with a hook that calls `MIR_gen` under `qlock`), not MIR's, whose lock is
private. So a tier-up and a lazy first call never generate at once. A function another thread tiered meanwhile is not
made again.

**In the background.** `QBEMIR_TIERBG=1` (or `qbemir_tierbg(q, 1)`) makes a tier-up a request instead: `tierhot` puts
the stub on a queue (its own mutex, `bglock`, never `qlock`, so the hot thread only waits for a push) and returns, and
the thread goes on in sljit's code. A worker thread, started at the first request, takes requests one by one and
makes each under `qlock`, as `tierhot` does: everything that touches QBE's globals, the context's MIR state and its
generator stays serialised by the same mutex, so it is as safe as a tier-up in the calling thread (MIR's context is
used by one thread at a time). The result goes to the stub with the same atomic store (`qbesljit_retarget`).
`qbemir_free` stops the worker and waits for the compile in progress. `qbemir_tier_stats` counts the tier-ups
finished. It is off by default: with few hot functions a tier-up costs 0.1-1 ms once, and the worker adds a thread to
the process. It pays when many functions get hot at once: `eh_libstdcxx_throw` at `QBEMIR_TIERUP=1` (63 tier-ups,
325-456 ms of compiling) runs in 367-497 ms in the calling thread and 34-99 ms in the background (33-92 ms at the
default count, where nothing tiers).

**Code cache.** Tiered code is saved in the file's TIER section: the code MIR made for the function (`tiersave1`, from
the code hook while `tiermake` runs, in the calling thread or the background worker), by the unit's number and the
function's number in it. Its items are made after linking, in the tier's own module, so their addresses are kept by
kind: an item of the context by number, a name, or a constant's bytes (MIR's own constants of the tiered module,
copied into the file). A run loaded from the image puts each tiered function in place of its sljit code at once: no
sljit code, no count, no stub call. On the partial path the tiered code is loaded at link and the function's `Tier`
entry is marked made, so the count running out switches to it without compiling. A run that tiers more functions
marks the file dirty and `qbemir_cache_save` writes it again with the image and FUNCS sections as they were (a
tier-up still in progress in the background when the save runs is saved by a later run). So tier state persists as
the set of functions that went hot in some run; the count starts from zero for the others. The cache key is the sljit
tier's (with tiering on or off), whatever the count.

**The count.** A tier-up of a kernel costs 0.1-0.8 ms (parse, translate, link, and `MIR_gen` at `-O2`, which is most of
it). That is about what `-O2` costs a function at start. MIR's `-O2` code saves about 2 ns a loop iteration over
sljit's on the float and integer kernels, and nothing on calls (`kfib`). So a function pays its compile back after
about 10^5 more events. Measured:
- **The kernels**, called 3 to 1000 times with small and large arguments: the total time (make the code and run) is the
  same within noise for counts from 10^4 to 3*10^5. At 10^3 it is the same or slightly worse.
- **100 copies of the kernels**, each called once with small arguments (`kfib(12)`, `kdot(1)`, `kcollatz(1)`): at 10^3,
  200 functions are tiered in 63 ms and the run takes 117 ms. At 10^4 and 3*10^4, 100 are tiered (22-28 ms). At 10^5
  none are, and the run takes 65 ms, like sljit alone (80 ms in that noisy run). Without on-stack replacement, a
  function called once never gains from its tier-up, so a low count only adds compiles.
So the default is 10^5. The tests use 1, 2, 5 and 100, so that nearly everything is tiered.

**On-stack replacement** (`QBEMIR_OSR=1` in the environment, or `qbemir_osr(q, 1)` before the first unit; off by
default, and without it nothing changes: the sljit code is the same and the cache key too). When the count runs out
at the end of a loop, the frame that is running leaves sljit's code for MIR's within that call: it calls the
function's *continuation* at that block, made by MIR then, and returns what the continuation returns. So a function
called once with a long loop reaches MIR's speed in that call. `qbemir_osr_stats` (and `qbemir-run --time`) gives how
many continuations were made, how many were refused, how many frames entered one and the time; `QBEMIR_TIERDEBUG=1`
prints each one and each refusal's reason.

*Continuation functions* (`tools/qbe-mir/qbecont.c`). The continuation of `f` at block `B` is a function made from
`f`'s own parsed IL, with no stack map: `f.osr.N(l buffer)`, of `f`'s result. Its body is `f` with another start, a
new first block that loads each temporary live into `B` from the buffer and jumps to `B`; what `B` does not reach is
cut out (`f`'s start with its parameters, the landing pads no remaining call can enter). Which temporaries are live
comes from QBE's own analysis (`live.c`'s `filllive`, built into `libqbemir` now, on the function as parsed: it counts
a landing pad's values live at the end of the block whose call may unwind there). A temporary keeps its number and
name. The translators take IL that is not SSA (a temporary is a variable), so the load is one more definition of it;
a phi of `B` gets the loaded value as its argument from the new block. An `alloc`'s result is a temporary like any
other: the frame's stack slots and dynamic allocs stay where they are, in the sljit frame, which outlives the call,
and the continuation gets their addresses as values. An alloc the continuation runs itself (one on a loop) is MIR's.

*The frame's side* (`qbesljit.c`, `osrcall` and `osrshared`). Every sljit temporary has a frame slot at
`tbase + 8 * its number`, or a register for its whole life. The out-of-line code at a loop end notes its block's
number (in the IL's order) in a spare slot and jumps to the function's one copy of the rest, which stores each
temporary that has a register to its slot: the slots are then the buffer, and the continuation reads temporary `t` at
`8 * t` (`QBECONT_BYTMP`). It calls `osrhot` with the function's count record and the block's number, which asks
qbemir for the continuation (`qbemir-osr.c`: made once per function and block, under `qlock`, from the function's text
as a tier-up makes the function, in a MIR module of its own). With one, the frame calls it with the slots' address,
frees its dynamic allocs and returns the result as it came, in the result register. With none, every register is
loaded back from its slot and the loop the block names goes on. The sljit frame stays on the stack below the
continuation's until both return.

*The function itself* is not made at that moment: the call needs it no more, and a function entered once never does.
The count is left at 1, so its next entry asks for the tier-up as any hot function does, and a loop end of another
frame comes for its continuation at once. Once the function is tiered the count starts again at each visit
(`QBEMIR_TIERUP` more loop ends), so the frames still in sljit's code (other threads', a recursion's outer ones, the
one that just made the function hot on its entry) get to a continuation too; before, they stayed in sljit for good.
`QBEMIR_OSR=2` makes the function at once as well (measured below: worse).

*The way in.* MIR moves a loop's invariants out only when the loop's header has one entry from outside, from the block
laid out just before it. A jump from the new start straight to the header is a second entry: `kmatmul`'s inner loop
kept a multiplication MIR otherwise hoists, 11% more instructions per iteration. So the header gets a block of its own
before it, which takes over its entry from outside (with the phi arguments of that edge), and the new start jumps
there. When `B` is not the header of the innermost loop around it (it is where an iteration ends), a copy of `B`
runs the rest of that iteration and then enters the loop as `B`'s jump says, through that block. The loops further out
have two entries in the continuation and are no loops to MIR; a first version that entered through every header
(each with a test of a flag) kept them, and was 11% slower on `kcollatz` for it.

*Exceptions.* The continuation has `f`'s landing pads, for the calls it can still make, and its own LSDA. In the
sljit frame the call of the continuation is a call site without a landing pad, so an exception that leaves the
continuation passes through the sljit frame without running a pad twice (the frame's personality still frees its
dynamic allocs). The landed exception (`ehptr`, `ehsel`) is the frame's own state and is not handed over, so a block
from which one is read without a landing in between has no continuation.

*Threads.* Two threads may run out together, as before: both ask, the second finds the continuation made. With
`QBEMIR_TIERBG=1` the hot thread does not wait for `qlock`: when the helper thread holds it, the frame goes on and
asks again after another count; otherwise it makes the continuation itself (it is the one that gains).

*Refused* (the frame stays in sljit's code, and the function is tiered as before):
- by the sljit tier, which then makes no call: a variadic function (its `va_list` reads the frame's save area), an
  aggregate result, an `env` parameter, an `eh.lp` landing pad (every call of such a function lands in it: untested),
  a function that calls `__pathb_retaddr` or `__pathb_frameaddr`; a loop end that is a landing pad;
- by `qbecont_make`: those, a use of `__pathb_sp`, a read of the landed exception as above, a landing pad with phis
  (the sljit tier takes no such function either), and landing pads in IL that is not SSA (a temporary assigned
  after a call and read in that call's pad is not live by `filllive`).
The continuations are not in the code cache: a run from the image makes them again (the sljit code that asks is
cached, and the cache key has `osr` in it). A function compiled by MIR from the start has no counts and nothing to
replace.

*Mid-function exits* (`qbecont_exit`, the building block for speculation; nothing uses it yet). Given a specialized
copy of `f` and a guard in it, the guard's failing edge becomes a block that stores the temporaries live in `f`'s
continuation at `B` into a buffer of its own (an `alloc`, `QBECONT_DENSE`: the live ones only), calls the continuation
and returns its result. A live temporary's value is that of the temporary of the same name in the copy, or what a
callback gives (a constant the specialization folded, say). The caller promises that the copy has done at the guard
exactly what `f` has done on reaching `B`. In IL text the same is two comment lines of a unit, which qbemir applies
when the unit is added (such a unit's functions are not tiered: a tier-up parses the text again):
`# qbemir-cont $F @B $NAME` adds the continuation as a function of the unit, and `# qbemir-exit $S @FROM @TO $NAME`
rewrites the edge. `sljit/cont.ssa` has a function that sums what a host function makes of each element, and a copy
specialized for small elements whose guard fails at element 600 of 1000: both give the same sum, by MIR and by
sljit, and the host function is called 400 times from the continuation.

*What it measured* (`tests/qbe-mir/osr.sh --bench`; each kernel called once in a process; the process's instruction
count under callgrind, in millions, since the times on this shared VM vary by a factor of 2):

| kernel, one call | sljit alone | tiered | tiered, `QBEMIR_OSR=1` | MIR `-O2` alone |
|---|---:|---:|---:|---:|
| `kdot(20000)` | 206.8 | 249.8 | 127.5 | 131.1 |
| `kmatmul(100)` | 170.3 | 196.3 | 108.0 | 109.7 |
| `kcollatz(300)` | 408.7 | 482.0 | 339.5 | 343.5 |
| `kfib(32)` (no loop) | 121.7 | 143.8 | 143.9 | 166.6 |

The call's time in ms, the best of 7 processes, in two runs of the script (the VM at a load of 8 to 12):

| kernel, one call | sljit alone | tiered | tiered, `QBEMIR_OSR=1` | MIR `-O2` alone |
|---|---:|---:|---:|---:|
| `kdot(20000)` | 10.3, 15.1 | 13.6, 13.4 | 13.0, 13.1 | 12.1, 13.1 |
| `kmatmul(100)` | 14.4, 18.8 | 14.9, 18.4 | 6.8, 7.2 | 7.9, 8.2 |
| `kcollatz(300)` | 80.3, 134.5 | 99.1, 112.2 | 71.3, 64.4 | 70.6, 82.2 |

(`kdot`'s time is its chain of floating point additions, the same in sljit's code and MIR's, whatever the count of
instructions.)

Tiering without it costs a function called once its counts and a compile for nothing (2 instructions an iteration:
+18 to +21%); with it the call ends at MIR's count, a little below MIR alone because sljit made the code of the
unit's other functions. In steady state the continuation's code is the function's: instructions per repetition of
the outer loop, MIR alone against the continuation, `kdot` 6154 and 6153, `kcollatz` 1146043 and 1146043, `kmatmul`
1016265 and 1018570 (sljit's: 10247, 1389739, 1684416). The steps that got there, each measured:
1. the continuation and the function both made when the count runs out: 129.1, 121.5, 340.3 (million instructions,
   the three kernels above);
2. the function left to its next entry: 127.4, 118.6, 339.3. A kernel's compile is small (1.7 to 3 million); a large
   function's is not: one with a loop of 2 million iterations followed by 6000 instructions of straight code, called
   once, takes 657 million tiered without replacement, 667 with it and 1116 when the function is made too
   (`QBEMIR_OSR=2`). Called 5 times, the lazy way costs the second call its first `QBEMIR_TIERUP` loop ends in sljit:
   `kmatmul(20)` 112.0 against 111.2, `kdot(3000)` 99.1 against 98.5 (with the final entry; 125.0 and 114.7 without
   replacement);
3. the entry through every loop header: 127.7, 119.6, 376.0 (worse: see "The way in");
4. the entry that keeps the innermost loop's shape: 127.6, 108.1, 339.7;
5. one copy of the stores, the calls and the return for a function, where each loop end had its own: sljit's code
   for `kdot`, `kmatmul` and `kcollatz` is 1036, 1649 and 576 bytes (1439, 3590 and 868 before; 649, 1145 and 491
   without replacement), and making the code of the 500-function test takes 72.0 million instructions with
   replacement on against 71.1 without (83.7 before).
The count matters little once replacement is on: from 10^3 to 10^5 the three kernels' totals move by under 0.5%
(except where a lower count catches an earlier loop: `kmatmul` at 10^3 enters from its fill loop). That large
function shows what is still wrong: a compile of 80 ms for a loop that needs 3 ms, with or without replacement,
because the count does not know the function's size.

**Tests.** `tests/qbe-mir/osr.sh` checks on-stack replacement (x86-64: 12 continuations made and entered, 2 refused):
- `sljit/osr-host.cpp` calls each function of `sljit/osr.ssa` once, at counts 1, 7, 100 and 1000, and compares with a
  context of MIR's code alone: results of class `w`, `l`, `s`, `d`, a signed byte and none; eight parameters; a stack
  slot written in the loop; allocs on a loop (one list through sljit's dynamic area and MIR's stack; `mallinfo2` shows
  the area freed); IL that is not SSA; a jump table; a landing pad that catches in the loop on some iterations (the
  catches counted); an exception that leaves from iteration 1200 through both frames to the host, its cleanup pad run
  once and the dynamic allocs freed. A variadic function and one with an aggregate result do not ask; one that calls
  `__pathb_sp` and one whose loop is followed by an `ehsel` are refused, and all four give the right result.
- four threads enter one function's loop at once; the mid-function exit and a refused directive (above);
- the same host without `QBEMIR_OSR` (no continuation), with `QBEMIR_OSR=2`, and with `QBEMIR_TIERBG=1`;
- QBE's tests with `--sljit` at counts 1 and 2; the kernels called once at 3, 100 and 20000; `eh-host` and `tier-host`;
  random IL (`sljit/fuzz.rb`) at 1, 3 and 40 (20 programs: 162 continuations; 80 programs by hand: 645, no difference);
  `cache.sh` with `--sljit` at 2 (the sljit code that asks, from the image).

Also, by hand: Path B's cases (`QBE_MIR_FLAGS=--sljit QBEMIR_OSR=1 tests/qbe-mir/cases.sh`) at counts 1 and 3 give
what they give without it (87 ok; 8 fail in this tree before their code runs: IL with `vload`, which this parser
refuses, and a vector helper that is not linked), with 144 continuations made at 1 (in 41 programs, entered 150
times) and 96 at 3, none refused. `tierup.sh` passes with `QBEMIR_OSR=1` in the environment; `eh-host`'s bound on
malloc's growth went from 100 KB to 1 MB for it (a continuation made inside its loop is MIR's memory: 61 or 102 KB
in the background, the same after 20000 iterations as after 1000).

`tests/qbe-mir/tierup.sh` checks, at low counts:
- QBE's tests with `--sljit` at `QBEMIR_TIERUP=1`, lazily and eagerly linked, and at 2. All pass and none are refused;
  229 functions are tiered (`QBEMIR_TIERDEBUG=1`), none fails to tier: those with thread-local data, env, aggregates,
  variadic calls and more than 4 arguments too. At 1 `dark.ssa` is left out: it compares the return addresses of its
  own recursive calls, which its tier-up changes in mid-recursion (it recurses once more); at 2 it passes.
- The kernels at 1, 2 and 100 give `-O2`'s results, and tiering happened.
- `eh-host` at 1, 2 and 500.
- `sljit/tier-host.cpp` at 1, 5 and 100: the kernels in four threads at once (tier-ups race), checked against a MIR-only
  context. Exceptions thrown below `sljit/eh-tier.ssa`'s `$rec` in four threads. Its first call recurses 30 deep, so
  at a count of 5 the 5 outer frames are sljit's and the 26 inner ones MIR's when `thrower` throws. 1001 caught of 1001.
  Landing pads in a tiered function (`sljit/eh-pad-tier.ssa`'s `$catchrec`): each level has a pad, the level asked
  for catches and the others rethrow, so the exception lands in sljit's or MIR's version and passes through both; 412
  of 412 in four threads.

`tier-host` also passed 160 runs in a loop at counts 1, 3, 7 and 50, and 160 more with `QBEMIR_TIERBG=1`.
In the background (`QBEMIR_TIERBG=1`): `run.sh` with `--sljit` at 1 (93: `dark.ssa` is left out, as above), `kdot` and
`kfib` at 100 tiered, `eh-host` at 500, `tier-host` at 1 and 5.

Also:
- `run.sh` passes with `--sljit -O0` and `QBEMIR_SLJIT_NOREG=1` at 1, and with `--sljit -O3 --eager` at 3.
- `cache.sh` with `--sljit` at 1 gives the same output as before.
- Path B's cases (`cases.sh`) with `--sljit` at 1: 83 ok, none refused, including `eh_frames`, `eh_threads` and
  `tls_threads`, with 392 tier-ups and none failed (all 501 of their functions are sljit's now: their exception tables,
  aggregates and thread-local data tier too). 5 fail in the front end (`nfcxx` itself fails, before qbemir runs: the EDG build
  linked in from the main checkout does not match this tree's tests).
- The default route is unchanged: `run.sh` (94), `cache.sh` (93), `eh-host.sh`, `gdb-jit.sh`.

**Numbers** (the same VM, busy with other work, so about ±10%; `tierup.sh --bench`).

The 500-function compile test: sljit alone takes 19.4-20.4 ms, and with tiering on (no tier-up happens) 19.4-20.3 ms.
Callgrind counts 2.3% more instructions in the whole run (14% more in `qbesljit_fn`: the counts and the out-of-line
calls). MIR `-O2` alone takes 172 ms. Keeping the text and symbols costs little; the text is cut only at the first
tier-up of a unit.

Kernels: 5 calls each. The table gives the first call, the best call and the total, in ms, after 0.6-0.9 ms of sljit
code making (2-2.7 ms of `-O2` code making for MIR alone):

| kernel           | sljit alone (first / best / 5) | tiered (first / best / 5; tier-up) | MIR -O2 (first / best / 5) |
|------------------|-----------------------------|-------------------------------------|----------------------------|
| `kdot(20000)`    | 56 / 52 / 271               | 59 / 14 / 117; 0.73 ms              | 15 / 14 / 72               |
| `kmatmul(100)`   | 36 / 28 / 167               | 33 / 7.8 / 65; 0.78 ms              | 14 / 8.3 / 58              |
| `kcollatz(300)`  | 150 / 120 / 694             | 140 / 84 / 515; 0.47 ms             | 92 / 78 / 450              |
| `kfib(32)`       | 20 / 20 / 104               | 24 / 24 / 122; 0.28 ms              | 28 / 27 / 140              |

After the first call, a tiered kernel runs at `-O2`'s speed. The first call is sljit's, since its loops got hot
inside it. `kfib` is all calls, and MIR's code for it is no faster than sljit's (the table above has the same without
tiering: 28 against 27 ms). Tiering it cost about 20%: the stub's extra jump on each recursive call of
the sljit code before the tier-up, and the counts. With the cells (above) tiered `kfib(30)` takes 7.31-7.65 ms, sljit alone
7.66-7.70 ms and MIR `-O2` alone 8.44-8.46 ms (MIR's prologue keeps a frame pointer and saves 3 registers, and it calls
through a register loaded with `movabs`). Its recursion calls its own MIR item; a call to another function of the
unit that is already tiered imports that function's MIR code (`callitemof`), so it too skips the stub.

In a later run with the VM at a load of 10 (`tierup.sh --bench`, best of 5 calls): `kdot(20000)` 72 ms sljit alone,
16.7 ms tiered, 31 ms MIR alone; `kmatmul(100)` 48, 9.1, 15 ms; `kcollatz(300)` 154, 128, 100 ms; `kfib(32)` 35, 25,
33 ms. The 500-function compile test: 15.7 ms sljit alone, 11.9 ms with tiering, 263 ms MIR `-O2` (all noise above
the ordering).

The counts themselves cost something until the tier-up. The measurement used sljit with counts but a count never
reached (`QBEMIR_TIERUP=2000000000`), against `QBEMIR_TIERUP=0`, best of 5 runs:

| kernel          | without counts | with counts, before | with counts now (cells, `lcreg`) |
|-----------------|----------------|---------------------|----------------------------------|
| `kdot(5000)`    | 12.77-12.95 ms | 13.0 ms             | 12.81 ms                         |
| `kmatmul(30)`   | 8.40 ms        |                     | 8.41 ms                          |
| `kcollatz(100)` | 36.2-37.0 ms   | 40.5-41.3 ms (+9-14%) | 35.5 ms                        |
| `kfib(30)`      | 7.66-7.7 ms    | 9.63 ms (+25%)      | 7.13-7.81 ms                     |

`kfib`'s +25% was not the count (7.82 ms with counts and no stub) but the stub's jump on each of its 2.7 million calls
(9.08 ms with the stub and no counts): the cells took it away. `kcollatz`'s was the count in memory on its inner loop
(a frame slot instead: 40.9 ms), which the count register took away. Only code that is not yet tiered pays the
rest, and frames that were already running when their function was tiered.

**Limits.**
- Unwinding, exceptions and the calls beyond sljit's (above) on x86-64 SysV and riscv64 LP64D (see "Targets").
- Dynamic allocs are `malloc` blocks: a `longjmp` over the frame leaks them, and an exception unwinding such a frame
  looks the function up under a mutex.
- On a target without `qsl_tpoff` the test after a call with a landing pad is MIR's hybrid: in a function with few
  such calls, the count of every thread's landed exceptions, so while another thread has one in flight each such call
  goes through the stub.
- On the code cache's partial path (no image) sljit functions are compiled again; tiered ones are loaded. sljit code
  is cached on x86-64 and riscv64. Its line numbers for GDB are not cached: a function loaded from the image is registered
  by name and range, without lines.
- In GDB's JIT interface (see "Debuggers") an sljit function and its MIR version have the same name.
- 32-bit operations on registers that hold 64-bit temporaries rely on x86 zero-extending the upper half, as QBE does.
- Register choice is by weight only. Phis on loop headers usually live in slots unless they are heavy.
- Tiering: on-stack replacement is off by default (`QBEMIR_OSR=1`); it keeps the dead sljit frame under the
  continuation's until the function returns, makes a second MIR function per hot loop end, and its continuations are
  not cached. One count for calls and loop iterations. A tier-up compiles in the calling thread,
  which waits (0.1-1 ms for a kernel), unless `QBEMIR_TIERBG=1`; in the background one worker compiles one function at
  a time, and `qbemir_free` waits for the compile in progress. A failed tier-up (none seen) leaves the function in
  sljit. A failure inside MIR's module or link stops tiering for the context.
- MIR's code calls a function of its unit through a register (`movabs`, `call *r`), where the tier-up does not inline
  the call ("Profile-guided tier-up").
- The profile is the unit's: a callee or a call target in another unit is called as before (MIR could inline across
  modules only with that unit's IL in the tier's module too, and its symbols). The inlining decision knows a callee's
  own count, not the edge's. A function tiered on its first calls has no targets and no samples yet, and nothing
  tiers it again when they arrive.

**Next.**
- Tiering: weigh the count by the function's size (a large function with a short loop compiles for longer than it
  runs, with or without on-stack replacement), and weigh loop iterations below calls.
- On-stack replacement: turn it on by default once Path B's programs have run with it for a while; keep the
  continuations in the code cache; continuations for variadic functions and aggregate results (the frame would pass
  its save area and result buffer); the landed exception handed over, for loops in handlers.
- Speculation on top of `qbecont_exit`: nothing makes specialized copies yet. A tier-up that does would need the
  generic continuation as code (as `osrmake` makes it, with `QBECONT_DENSE`) and a stub that makes it on first use.
- The profile and on-stack replacement together: a continuation gets the callees inlined and the call targets
  tested as a tier-up does (not a value version: its parameter is the frame). A continuation made early can inline
  a callee before that callee's own indirect calls have a profile, and a copy's calls are never split, so such a site
  stays indirect (`kfnptr` at `QBEMIR_TIERUP=1000 QBEMIR_OSR=1`: same result, no split). Splitting inside copies,
  from the callee's own slots, would fix that.
- The profile: a second tier-up of a function whose first one came before its call sites had targets; callees of
  other units; value versions are only worth their compile where the optimizer folds more than branches (MIR has no
  division by a constant, no unrolling by a known trip count).
- QBE's parser no longer dominates the sljit route (see "Translation cost"); sljit's code generation and qbesljit's
  saving of float registers around calls (`fsave`) are the larger part now.

## Targets

qbemir and its sljit tier are built for the target of `$CC` (`$CC -dumpmachine`); what depends on it is in one file
each, behind a small interface:

| file | interface | what it holds |
|---|---|---|
| `tools/qbe-mir/qbemir-<arch>.c` | `qbemir-arch.h` | QBE's `Target` for the parser; the C ABI class of an aggregate (`AClass`: in memory, or up to `QARCH_MAXCLS` parts, each of a class at an offset: AArch64's HFAs have four) and how MIR passes it (`qarch_blktype`: a block type, or `MIR_T_UNDEF` for its parts as scalars); the unwind rules of MIR's frame (CIE and FDE instructions from the code hook's `MIR_gen_frame_t`); the code cache's call relocations; the cycle counter; Path B's frame helpers (`qarch_pbframe`); and for `qbemir-elf.c` (`qbemir-elf.h`) the ELF machine, GDB's view of MIR's prologue and the inline asm object's relocations |
| `tools/qbe-mir/qbesljit-<arch>.c` | `qbesljit-arch.h` | the sljit tier's calls and parameters beyond sljit's own (the classification, raw instructions that load and store the argument registers and call), the prologue sljit writes (read back for the FDE), sp's move below a call's stack arguments where sljit keeps its own saves at sp (`qsl_spadj`, AArch64), the test of this thread's exception flag off the thread pointer (`qsl_tpoff`, `qsl_tpload`, `qsl_tpjump`, `qsl_tpset`), the frame record's register (`qsl_fprec`), the tier-up stub (its target word, which calls through the stub's cell read too), and tierhot with the floating point scratch registers kept |

Each header lists its interface at the top; a new target defines all of it. Everything else in qbemir.c, qbemir-elf.c
and qbesljit.c is the same for every target (the dynamic allocs, the loop counters in registers, calls through the
stub's cell, line numbers, background tiering among them).

`scripts/setup-qbe-mir.sh` builds the host's target into `build/qbe-mir`, another (a cross compiler as `CC`) into
`build/qbe-mir-<arch>`. The tests take the target from `QBEMIR_ARCH` (`tests/qbe-mir/arch.sh`, sourced by each script):
another target's programs run under `qemu-<arch>` (`QBEMIR_EMU`), with the cross compilers as `CC` and `CXX` (C hosts,
inline asm) and a sysroot of symbolic links to `/usr/<arch>-linux-gnu` as `QEMU_LD_PREFIX` (made in its build
directory: c2mir reads `/usr/include`). A test list of its own is `tests/qbe-mir/expected-<arch>` when there is one
(`expected-aarch64`). Path B makes x86-64 IL; another target runs it as far as the two agree (sizes, `va_list`, `long
double`), except AArch64, whose IL `pathb-ssa-build` makes for QBE's `arm64` (`PATHB_QBE_TARGET=arm64 --il-only`; the
front end is still the host's: `arch.sh`'s `qmpb`).

```
CC=riscv64-linux-gnu-gcc scripts/setup-qbe-mir.sh     # build/qbe-mir-riscv64
QBEMIR_ARCH=riscv64 tests/qbe-mir/run.sh              # (and cache.sh, cache-trim.sh, sljit.sh, tierup.sh, eh-host.sh, gdb-jit.sh, cases.sh)
CC=aarch64-linux-gnu-gcc scripts/setup-qbe-mir.sh     # build/qbe-mir-aarch64
QBEMIR_ARCH=aarch64 tests/qbe-mir/run.sh
```

x86-64 (SysV) is the code that was there, moved: `qbemir-x86_64.c`, `qbesljit-x86_64.c`.

### RISC-V

RISC-V 64 Linux, RV64GC with the LP64D ABI, tried under qemu-user (`qemu-riscv64`) with Ubuntu's cross toolchain
(`riscv64-linux-gnu-gcc`, `g++`) and `gdb-multiarch`.

**MIR.** MIR's riscv64 back end runs its own C tests under qemu as well as it does on x86-64 (the failures are headers
missing from the cross sysroot and x86-only tests). qbemir needs three changes to it, on the branch `riscv64` of the
submodule, merged into `nfcxx`:
- **the code hook and relocatable code** (`code-hook`, `code-relocs` for riscv64): the frame (fp kept, the saved
  registers, s0 and ra among them, at their offsets from fp, and the new `MIR_gen_frame_t.cfa_off`: CFA = fp +
  `cfa_off`, the frame's size), each call, and the relocations. riscv64 code loads every address from a constant pool
  and calls through a register, so the only relocations are 64-bit absolute ones at the pool's slots (and self-relative
  ones for switch tables): no call or jump to patch. `MIR_gen_builtin_addr` covers riscv64's builtins.
- **va_start after named arguments on the stack:** with a0-a7 used by named arguments, `va_start` pointed at
  `prev sp + (n - 8) * 8`, past the named floating point and block arguments on the stack: `vararg2`'s functions with
  ten ints and ten doubles read the wrong varargs.
- **a float argument in an integer register when fa0-fa7 are used:** the psABI passes it there (as a vararg), MIR put
  it on the stack, so MIR's code and gcc's disagreed from the ninth float argument on. MIR's own calls agreed with
  each other, so QBE's tests did not see it; the sljit tier (and `tests/qbe-mir/il/abi_cc.ssa`, against gcc) did.
- **mark insns' code offsets** (`code-hook-lines` for riscv64): the code hook's frame lists each mark's offset, for
  GDB's line table.

**qbemir** (`qbemir-riscv64.c`):
- **ABI:** aggregates as QBE's `rv64/abi.c` classifies them: larger than 16 bytes by reference (MIR copies a block
  and passes its address); a struct of one or two scalars, at least one a float (no unions), in fa and a registers
  when there are enough of both and it is not a vararg, otherwise in one or two integer registers (MIR's block
  case). MIR has no case for the floating point struct, so qbemir passes its parts as scalar arguments (`MIR_T_UNDEF`)
  and returns them as two results; a parameter of that kind is two parameters stored into a buffer on entry.
- **Unwinding:** the CIE (data alignment -8, return address column ra, CFA = sp on entry) and, from the code hook, an
  FDE whose rule holds at every call: CFA = s0 + `cfa_off`, each saved register at its offset. Exceptions land as on
  x86-64 (qbemir's personality wrapper at the call's return address).
- **TLS, env, narrow references:** as on x86-64 (`qbemir.tls.base`, the env cell). Data that narrow (32-bit)
  references reach goes to the low 2 GiB: riscv64 Linux has no `MAP_32BIT`, so qbemir asks `mmap` for addresses from
  256 MiB up until it gets one below 2 GiB.
- **Code cache:** the ABS64 and SELF64 relocations, nothing else (`qarch_relsize`). The whole image loads as on
  x86-64, sljit's and tiered code included; the frame's `cfa_off` is saved with each function (its FDE needs it), and
  the exception flag's `lui`/`ld` immediates are set to the loading process's offset (`qsl_tpset`).
- **GDB:** `EM_RISCV` objects; MIR's prologue for GDB is `addi sp; sd ra; sd s0; mv s0, sp` (or `c.mv`). Line
  numbers from MIR's marks and sljit's labels, as on x86-64.
- **Frame and return addresses:** `__pathb_retaddr` is `ld a0, 8(s0)`, `__pathb_frameaddr` `mv a0, s0`, `__pathb_sp`
  `mv a0, sp`: MIR's riscv64 frame keeps s0 at the frame's sp, the caller's s0 at `0(s0)` and ra at `8(s0)`.
- **Inline asm:** the helpers are assembled with `-mno-relax` (no relaxation relocations to apply) and loaded with
  `R_RISCV_64`, `32`, `32_PCREL`, `ADD*`/`SUB*`/`SET*`, `CALL`/`CALL_PLT` (through a 24-byte stub `auipc t1; ld t1;
  jr t1` when the target is out of reach), `JAL`, `BRANCH`, `RVC_JUMP`/`RVC_BRANCH`, `PCREL_HI20`/`GOT_HI20` with their
  `PCREL_LO12_I`/`S` (the LO12 finds its HI20 by the label), and `HI20`/`LO12` when the address fits. The object's
  `.eh_frame` is loaded and registered as on x86-64 (`gdb-jit.sh`'s `.cfi`-only helper has a riscv64 version).
- **Atomics:** MIR's riscv64 code for qbemir's helpers (`qbemir.cas.*`, xadd) as they are: C compiled by gcc.

**sljit tier** (`qbesljit-riscv64.c`):
- **Calls and parameters** beyond sljit's own, as the psABI has them (the classification above, plus a float in an
  integer register when fa0-fa7 are used, a variadic aggregate of 16-byte alignment in an even register pair, an
  aggregate split between a7 and the stack). The raw instructions are `ld`/`lw`/`fld`/`flw` and `sd`/`fsd` from the
  frame (a `w` argument loaded with `lw`, sign-extended as the psABI wants; a float with `flw`, NaN-boxed), through
  t2 when an offset does not fit 12 bits; the call is `jalr ra, 0(t1)`, the target moved from a5 to t1 before the
  argument registers are loaded. `vaarg` reads `va_list` as a pointer to the next 8-byte slot.
- **A variadic function stays MIR's:** its varargs must follow its register save area just below the CFA, where
  sljit's prologue puts ra and the saved registers. (`tests/qbe-mir/sljit/refused-riscv64` lists the tests this
  leaves to MIR under `QBEMIR_SLJIT_FORCE`: `vararg1`, `vararg2`.)
- **Unwinding:** sljit's prologue is read back: `addi sp, sp, -N` (or `c.addi16sp`; past 2 KiB -2048 first, the rest
  by `addi` or a `sub` of t1 loaded by `lui`/`addi`/`xori`), then `sd`/`c.sdsp` of ra and the saved registers and
  `fsd`/`c.fsdsp` of the floating point ones, up to the first store of a register that is not callee-saved.
- **sljit's code size:** `sljit_get_generated_code_size` says twice the size of riscv code (it counts 16-bit units as
  4 bytes), so each FDE and GDB symbol covered the next function too, and GDB unwound a breakpoint in one function by
  the next one's rule; qbesljit halves it (`qsl_codesize`). A bug to report upstream.
- **Tiering:** the stub is `auipc t1, 0; ld t1, 16(t1); jr t1` and the 8-byte target (24 bytes, each stub at a 16-byte
  boundary, the cache flushed after writing it); a call through the stub's cell loads its target word at 16;
  tierhot keeps ft0-ft11 and fa0-fa7 around the call.
- **Inline asm:** assembled in process by `tools/qbe-as` as on x86-64; one with `.cfi_*` goes to `cc`.
- **Exceptions:** the test after a call with a landing pad reads this thread's flag at `tp + off` (`lui`, `add tp`,
  `ld`; TLS variant I: initial-exec data at one offset from tp in every thread, 0 included).
- **Frame records** (`__pathb_retaddr`, `__pathb_frameaddr` callers): in s0, MIR's frame pointer, which is sljit's
  `SLJIT_S0` (`qsl_fprec` 0), the register sljit's entry gives the first argument: such a function takes its
  parameters from the argument registers (as `abipar` does) and keeps no temporary in a saved register; ra is at
  CFA - 8 as on x86-64.
- **Dynamic allocs** (an alloc in a loop): as on x86-64, the chain of blocks in a frame slot at sp, which `dynpers`
  finds by `_Unwind_GetCFA` (sp at the call on riscv64 too).

**Tests** (qemu-riscv64, `QBEMIR_ARCH=riscv64`):

| test | result |
|---|---|
| `run.sh` | 96 passed, 0 failed (x86-64's 97 but `dark.ssa`, which QBE skips on rv64); the same with `--sljit`; 94 with `QBEMIR_SLJIT_FORCE=1 --sljit` (`vararg1`, `vararg2` refused: variadic) |
| `cache.sh` | 94 passed (369 functions from the whole image), 0 failed; the same with `--sljit` |
| `cache-trim.sh` | 109 passed, 0 failed |
| `eh-host.sh` (the IL made by Path B on the host, the host program by `riscv64-linux-gnu-g++`) | ok |
| `gdb-jit.sh` (`gdb-multiarch` against `qemu-riscv64 -g`) | 18 ok, 0 failed (line numbers and the `.cfi`-only asm helper included) |
| `sljit.sh --cases` | 96 and 96 (`--eager`) passed; 94 with every function sljit's (`vararg1`, `vararg2` left to MIR); `frame_chain.ssa` across the tiers; exceptions (and dynamic allocs) ok, from the code cache too; the kernels agree with MIR; `cases.sh --sljit` as `cases.sh` |
| `tierup.sh` | ok (QBE's tests at 1 and 2, kernels, exceptions, landing pads; 1, 5 and 100 threads; in the background too) |
| `cases.sh` (Path B's x86-64 IL) | 72 ok, 5 failed, 1 skipped: x86-64's 5 known failures (nfcxx's step); the frame and return address cases pass (`cpu_supports`, x86's `__builtin_cpu_supports`, which failed here, is now left out as x86-only); the same with `QBEMIR_SLJIT_FORCE=1 --sljit` |
| `lex-boundary.sh` | ok |

`gdb-jit.sh` under qemu: "run" becomes "continue" against qemu's gdb stub, and qbemir is told to register
(`QBEMIR_GDB=1`), since qemu hides the debugger from the process. GDB's riscv prologue analysis takes the load in
MIR's one-instruction `tleaf` for prologue and puts a breakpoint after it, so the tier-up test there stops once fewer.

**Not done:**
- A variadic function in the sljit tier (see above).
- MIR's interpreter shim (`_MIR_get_interp_shim`) still takes a ninth float argument from the stack; qbemir does not
  use MIR's interpreter. `_MIR_get_ff_call` is fixed.
- Path B targets x86-64 only (`pathb-ssa-build` knows x86-64, i386 and arm64), so C++ runs on riscv64 only where
  x86-64's IL means the same: `cpu_supports` (x86's `__builtin_cpu_supports`) and the cases whose x86 inline asm
  needs an x86 assembler are left out.
- Not tried on RISC-V hardware; qemu-user does not check misaligned accesses or the instruction cache.
- `asm_cfi_eh.cpp` (x86 asm in the C++ source) runs on x86-64 only; Path B's IL for C++ carries the asm as written.

### AArch64

AArch64 Linux, LP64 with AAPCS64, tried under qemu-user (`qemu-aarch64`) with Ubuntu's cross toolchain
(`aarch64-linux-gnu-gcc`, `g++`) and `gdb-multiarch`.

**MIR** (`3rd/mir`, branch `aarch64`, on `nfcxx` with `riscv64` merged; merged into the local `nfcxx`, not pushed):
- **the code hook:** MIR's aarch64 prologue is `sub sp, sp, N; str x30, [sp, 8]; str x29, [sp]; mov x29, sp` (a
  larger frame: `sub` by a register), then the callee-saved registers at x29 + offsets (v8-v15 as q registers); the
  hook reports them with x29 and x30, and `cfa_off` = N (CFA = x29 + N). Each call (`blr`, `bl`) and the line marks
  as on x86-64.
- **relocatable code:** an address is `movz` and three `movk` (`MIR_GEN_RELOC_MOVW64`: the 64-bit value in their
  four 16-bit immediates, 16 bytes), a switch table's entries `SELF64`; calls go through a register, so there is no
  branch to patch. `MIR_gen_builtin_addr` covers aarch64's builtins (long double, va_arg, block moves).

**qbemir** (`qbemir-aarch64.c`):
- **ABI:** as QBE's `arm64/abi.c`: an HFA (one to four floats or doubles, `QARCH_MAXCLS`) in as many v registers, as
  separate scalars (MIR has no case for it); other aggregates up to 16 bytes in one or two x registers (MIR's block
  types); larger ones by reference (a copy's address); a result in memory through x8 (MIR's own convention for a
  block result). Variadic arguments as named ones (Linux).
- **Unwinding:** the CIE (code alignment 1, data alignment -8, return address x30, CFA = sp on entry) and the FDE
  from the code hook: CFA = x29 + `cfa_off`, each saved register at its offset (DWARF 64-95 for v registers, by
  `DW_CFA_offset_extended`). Exceptions land as on x86-64.
- **Code cache:** ABS64, SELF64 and MOVW64 (`qarch_relsize`, `qarch_patchcall`: the four `movz`/`movk` immediates).
  The whole image loads as on x86-64, sljit's and tiered code included.
- **GDB:** `EM_AARCH64` objects; MIR's prologue for GDB ends at `mov x29, sp` after the `str x29`.
- **Inline asm:** assembled in process by `tools/qbe-as` as on x86-64. `R_AARCH64_ABS64`/`32`, `PREL64`/`32`, `CALL26`/`JUMP26` (through a 16-byte stub `ldr x16, 8;
  br x16` when out of reach), `CONDBR19`, `TSTBR14`, `LD_PREL_LO19`, `ADR_PREL_LO21`, `ADR_PREL_PG_HI21` with the
  `ADD_ABS_LO12_NC` and `LDST*_ABS_LO12_NC` ones, `MOVW_UABS_G0..G3`, and the GOT ones (`ADR_GOT_PAGE`,
  `LD64_GOT_LO12_NC`) through slots of their own.
- **Path B's markers:** an AArch64 nfcxx marks functions returning through x8 (`# pathb-hidden-entry`, `-thunk`,
  `-ind`); `qarch_markerasm` turns them into the asm entries and thunks.
- **TLS, env, atomics:** as on x86-64 (portable).
- **Path B's frame helpers** (`qarch_pbframe`): `__pathb_retaddr` reads [x29, 8], `__pathb_frameaddr` is x29,
  `__pathb_sp` is sp (MIR keeps the frame record at x29).

**sljit tier** (`qbesljit-aarch64.c`):
- **Calls and parameters** beyond sljit's own as AAPCS64 has them (the classification above; x8 for the hidden
  result: `qsl_hidreg`). The raw instructions are `ldr`/`str` of x, w, d and s registers at the frame, through x17
  when an offset does not fit; the call is `blr x16`, the target moved there from x5. sljit keeps x29 and x30 at
  [sp] (`SLJIT_LOCALS_OFFSET` 16) where a call's stack arguments go, so a function that passes some moves sp down by
  their size after the prologue and back before each return (`qsl_spadj`).
- **A variadic function stays MIR's** (`va_list` is AAPCS64's structure).
- **Unwinding:** sljit's prologue is read back (`stp x29, x30, [sp, -N]!`, or `sub sp` and `stp` for a larger frame,
  the stores of the saved x and d registers, `mov x29, sp`, and qbesljit's own `sub sp` after it), with a row after
  each instruction (`QslPrologue`'s `at`, `spat`), so that GDB stopped inside the prologue unwinds too.
- **Exceptions:** the test after a call with a landing pad reads this thread's flag off `tpidr_el0`: `mrs x0,
  tpidr_el0; movz x17, lo; movk x17, hi, lsl 16; ldr x0, [x0, x17]` (`qsl_tpload`), so that the code cache can put any
  32-bit offset in (`qsl_tpset`).
- **Frame records** (`__pathb_retaddr`, `__pathb_frameaddr`): sljit's prologue already makes one, the caller's x29 at
  [x29] and x30 at [x29, 8] for the whole body, as MIR's frames have it (`qsl_fprec` -2: nothing more to do, and no register taken
  from the allocator).
- **Tiering:** the stub is `ldr x16, 8; br x16` and the 8-byte target (16 bytes); tierhot keeps q0-q7 and q16-q31.

**Tests** (qemu-aarch64, `QBEMIR_ARCH=aarch64`):

| test | result |
|---|---|
| `run.sh` | 96 passed, 0 failed (x86-64's 97 but `dark.ssa`, which QBE skips on arm64; `abi10`, `conaddr` and `abi_cc` with gcc-built hosts, `expected-aarch64`) |
| `cache.sh` | 93 passed (355 functions from the whole image), 0 failed |
| `cache-trim.sh` | 109 passed, 0 failed |
| `eh-host.sh` (arm64 IL from Path B on the host, the host program by `aarch64-linux-gnu-g++`) | ok |
| `gdb-jit.sh` (`gdb-multiarch` against `qemu-aarch64 -g`) | 18 ok, 0 failed (line numbers and the `.cfi`-only asm helper included) |
| `sljit.sh --cases` | 96 and 96 (`--eager`) passed; 94 with every function sljit's (`vararg1`, `vararg2` left to MIR: `tests/qbe-mir/sljit/refused-aarch64`); `frame_chain.ssa` with some functions MIR's ok; exceptions (and dynamic allocs) ok, also from the code cache; the kernels agree with MIR; `cases.sh --sljit` as `cases.sh` |
| `tierup.sh` | ok (QBE's tests at 1 and 2, kernels, exceptions, landing pads; 1, 5 and 100 threads; in the background too) |
| `cases.sh` (Path B's arm64 IL) | 71 ok, 6 failed, 1 skipped, 1 x86-only (`cpu_supports`): x86-64's 5 known failures (nfcxx's step) and `eh_exception_ptr` (below); the frame and return address cases pass |
| `asm.sh` | 8 passed, 0 failed |
| `lex-boundary.sh` | ok |

**Not done:**
- Path B's front end is the host's: its IR's ABI decisions are x86-64's. A function returning a class through a
  hidden pointer is marked for x8 (`hidden-result`, `hidden-dest`) only by an AArch64-built nfcxx, so from an x86-64
  host such calls pass the pointer as the first argument and break (`eh_exception_ptr`: `std::current_exception`).
  `char` signedness, `va_list` and `long double` are the host's too.
- c2mir cannot read AArch64's `<signal.h>` (`__uint128_t`), hence the gcc-built `conaddr-host.c`.
- A variadic function in the sljit tier.
- Not tried on AArch64 hardware (qemu-user does not check the instruction cache).

## Next

- Line numbers for code from the code cache (save the rows with the function's code), and variables (`.debug_info`
  with locations: MIR does not say where a value lives).
- sljit tier: see its section (tiering in the background, more eligible functions).
- Translation: building the MIR module is now the larger part (see "Translation cost"); a full hit in the code cache
  skips it (the image), a partial one does not.
- Code cache: the image needs every function compiled when it is saved (a cold lazy run pays for the uncalled ones);
  the key hashes all the IL (0.5 ms on 400 KB), which a cheaper hash or the caller's own
  hash could cut.
- Offer the `ra-gap-search` and `lazy-gen-lock` branches upstream: they do not depend on qbemir.
