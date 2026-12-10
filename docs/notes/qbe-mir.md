# qbemir: QBE IL to machine code in process, through MIR

`tools/qbe-mir` compiles QBE IL (what Path B, and any other front end of `3rd/qbe`, writes) to machine code in memory,
in the calling process, with [MIR](https://github.com/vnmakarov/mir). There is no `.s` file, assembler, linker,
`dlopen` or child process. It is the first step towards a low-overhead JIT for nfcxx: today `lib/eval`, `lib/ffi` and
the numeric tier of `lib/ast` run the whole `nfcxx -shared` pipeline and then `dlopen` the result.

```
scripts/setup-qbe-mir.sh        # build/qbe-mir/libqbemir.a, qbemir-run and libnfcxxld.so (fetches MIR at a pinned commit)
build/qbe-mir/qbemir-run [-O N] [--eager] [--dump] [--time] [--eh-terminate] [-l LIB]... [--driver X.c]... X.ssa... [-- ARGS]
tests/qbe-mir/run.sh            # QBE's own tests (3rd/qbe/test) through qbemir
tests/qbe-mir/cases.sh          # tests/cases/*.cpp: nfcxx (Path B) -> pathb-ssa-build --il -> qbemir-run
```

The library API is in `tools/qbe-mir/qbemir.h`:
- `qbemir_new(opt)`
- `qbemir_add_il(q, name, text, len)`
- `qbemir_add_c` (C through MIR's c2mir, for test drivers)
- `qbemir_eh_terminate(q, on)` (see "C++ through Path B")
- `qbemir_link(q, lazy)`
- `qbemir_init(q)` (static constructors and destructors)
- `qbemir_sym(q, name)`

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

- exception tables: `ehpad`, `ehunwind`, `eh.lp`, `ehptr`, `ehsel` (unless `qbemir_eh_terminate`);
- `env` parameters and arguments;
- thread-local symbols;
- 4-byte data references.

**C++ through Path B.** Code that throws through JIT code needs unwind tables, which MIR does not write. By default a
function with exception tables (any C++ function with a cleanup or a catch) is refused. With `qbemir_eh_terminate`
(`--eh-terminate`) it is translated without them, as with `-fno-exceptions`: right while nothing throws, and an
exception that reaches a MIR frame ends the program in `std::terminate` (the unwinder finds no FDE). Real support needs
`.eh_frame` for MIR's code (`__register_frame`), which MIR's generator does not describe; until then code that throws
stays on the native route.

## Status

All of QBE's tests pass at MIR's levels 0 to 3, both lazily and eagerly compiled: 91 run, plus 2 refused on purpose
(`tests/qbe-mir/expected`).
- **`abi10`:** its C driver is wrong when c2mir compiles it, because c2mir passes 128-byte-aligned structs differently
  from gcc. That IL runs against a gcc-built host instead (`tests/qbe-mir/abi10-host.c`).

The fib example from the design discussion translates in about 0.3 ms and links in 0.2 ms.

**Path B's C++ (`tests/qbe-mir/cases.sh`, 66 cases of `tests/cases` plus 1 PATHB-SKIP):**

| qbemir-run flags | ok | refused | throws (terminates) | failed |
|---|---|---|---|---|
| (none) | 48 | 18 (17 exception tables, 1 thread-local) | 0 | 0 |
| `--eh-terminate` | 59 | 2 (thread-local) | 5 | 0 |

`--eh-terminate -O0` and `--eh-terminate --eager -O3` give the same counts. The 5 that throw are the cases that test exceptions (`exceptions`, `eh_libstdcxx_throw`, `eh_exception_ptr`,
`frame_share`, `throw_only_class_return`).

**Cost.** A C test (qsort, a struct by value, snprintf, a 10^8-iteration loop) from Path B's IL: qbemir translates it in
about 0.45 ms and links and compiles all of it (eager) in about 1.2 ms, against about 2.8 ms of `qbe` and 21 ms of
`cc -c` and link on the native route: the back end's tail goes from about 24 ms to 1.6 ms. MIR's code runs that loop in
165 ms against 118 ms native (QBE's), about 1.4x slower.

**MIR issues worked around:**
- `MIR_get_global_item` crashes on anonymous items.
- MIR's GVN crashes on a memory operand without a base register, so constant addresses are loaded into a register.

## Next

- Thread-local data (`thread` symbols): MIR has no TLS; a per-thread block found through a helper call would do.
- Unwind information for MIR's code, so C++ that throws can run in process.
- An sljit baseline tier, built from the same parsed IL, for code that runs once.
