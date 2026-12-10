# qbemir: QBE IL to machine code in process, through MIR

`tools/qbe-mir` compiles QBE IL (what Path B, and any other front end of `3rd/qbe`, writes) to machine code in memory,
in the calling process, with [MIR](https://github.com/vnmakarov/mir). There is no `.s` file, assembler, linker,
`dlopen` or child process. It is the first step towards a low-overhead JIT for nfcxx: today `lib/eval`, `lib/ffi` and
the numeric tier of `lib/ast` run the whole `nfcxx -shared` pipeline and then `dlopen` the result.

```
scripts/setup-qbe-mir.sh        # build/qbe-mir/libqbemir.a and qbemir-run (fetches MIR at a pinned commit)
build/qbe-mir/qbemir-run [-O N] [--eager] [--dump] [--time] [--driver X.c]... X.ssa... [-- ARGS]
tests/qbe-mir/run.sh            # QBE's own tests (3rd/qbe/test) through qbemir
```

The library API is in `tools/qbe-mir/qbemir.h`:
- `qbemir_new(opt)`
- `qbemir_add_il(q, name, text, len)`
- `qbemir_add_c` (C through MIR's c2mir, for test drivers)
- `qbemir_link(q, lazy)`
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

## Not supported (refused with a message)

- exception tables: `ehpad`, `ehunwind`, `eh.lp`, `ehptr`, `ehsel`;
- `env` parameters and arguments;
- thread-local symbols;
- 4-byte data references.

**Over-alignment.** Data aligned above 16 bytes gets only MIR's section alignment, which is malloc's.

**C++ through Path B.** Code that throws through JIT code needs unwind tables, which MIR does not write. Such code must
stay on the current route until that is solved.

## Status

All of QBE's tests pass at MIR's levels 0 to 3, both lazily and eagerly compiled: 91 run, plus 2 refused on purpose
(`tests/qbe-mir/expected`).
- **`abi10`:** its C driver is wrong when c2mir compiles it, because c2mir passes 128-byte-aligned structs differently
  from gcc. That IL runs against a gcc-built host instead (`tests/qbe-mir/abi10-host.c`).

The fib example from the design discussion translates in about 0.3 ms and links in 0.2 ms.

**MIR issues worked around:**
- `MIR_get_global_item` crashes on anonymous items.
- MIR's GVN crashes on a memory operand without a base register, so constant addresses are loaded into a register.

## Next

- Run Path B's IL (`pathb-ssa-build --il=FILE`) for C and C++ cases through `qbemir-run`, and measure it against
  `qbe` + `cc -c` + link.
- An sljit baseline tier, built from the same parsed IL, for code that runs once.
