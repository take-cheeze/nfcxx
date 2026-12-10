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

The submodule follows the branch qbemir needs (`branch = code-hook` in `.gitmodules`); once there are several, a branch
merging them. To update MIR, rebase the branches onto upstream and push them, then
`git submodule update --remote 3rd/mir` and commit the new submodule commit.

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
After every call that has a landing pad, the code tests a global count of landed exceptions. On that rare path it takes
this thread's exception and branches to the pad, whose `ehptr` and `ehsel` read it. That branch is an ordinary MIR edge,
so register allocation sees it. The stack and the callee-saved registers are what the unwinder restored, exactly as at
a return. The normal path pays a load and a branch per such call.

**Cost.** The frame pointer is kept in every function with a frame (one register less for allocation, two instructions
of prologue): the C benchmark below runs in about 178 ms instead of 165 ms. Unwind tables are made when a function is
compiled, so a lazily compiled function gets its tables on its first call; compile time did not change measurably.

## Status

All of QBE's tests pass at MIR's levels 0 to 3, both lazily and eagerly compiled: 91 run, plus 2 refused on purpose
(`tests/qbe-mir/expected`).
- **`abi10`:** its C driver is wrong when c2mir compiles it, because c2mir passes 128-byte-aligned structs differently
  from gcc. That IL runs against a gcc-built host instead (`tests/qbe-mir/abi10-host.c`).

The fib example from the design discussion translates in about 0.3 ms and links in 0.2 ms.

**Path B's C++ (`tests/qbe-mir/cases.sh`):** `tests/cases/*.cpp` (66, plus 1 PATHB-SKIP) and `tests/qbe-mir/cases/*.cpp`
(`eh_frames.cpp`: throws through frames with values in callee-saved registers, from IL code and from libstdc++). All give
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

## Next

- Thread-local data (`thread` symbols): MIR has no TLS; a per-thread block found through a helper call would do.
- An sljit baseline tier, built from the same parsed IL, for code that runs once.
