# nfcast-py against faster-cpython

This is the full write-out of what `lib/ast/py` has taken from
`markshannon/faster-cpython` (`plan.md`: four stages, ~1.5x each, aiming at 5x over
four releases; `tiers.md`: tiers -1 to 3), what it has not, and what the nots would
have to become to fit this engine. The short checklist lives in `nfcast-py.md`,
"faster-cpython: done and left"; this file is the evidence behind it.

## Why this is not a port

nfcast-py is not a CPython implementation. It is a closed-world, suspendable subset
for the Ren'Py interpreter (`mruby-renpy`), running on the same targets as the rest
of rpg-maker-clone: the browser (wasm), the PSP and other 32-bit targets. That fixes
the constraints every item below is judged against:

- **No runtime code generation.** No executable memory on wasm/PSP, no threads, no
  `ucontext`, no C++ exceptions. The Stage 3/4 JIT cannot be taken as written.
- **No C-stack continuations.** A native call may suspend the whole Python call
  chain, however deep, and resume frames later. Execution state is therefore a heap
  `Frame` (`locals`, value stack, `pc`, cells) run by one loop over heap frames, not
  a tree of self-evaluating nodes. A compiled region would have to end at every
  suspension point, with the frame as its entry and exit state.
- **The heap is precise and collectable only at safe points** (the top of the loop),
  so a specialization may hold values only if it is cleared by the collector, never
  rooted by it.

Everything that survives those constraints is in the bytecode loop; everything that
does not is rewritten below as a precompiled tier or dropped.

## Stage 1 — the adaptive, specializing interpreter (3.10)

The plan's headline for Stage 1: an adaptive interpreter that specializes during
execution, exploiting type stability, without runtime code generation. This is the
stage nfcast-py has taken, in bytecode form. Quickening lives in `Instr::aux`
(`lib/ast/py/nfcast_py_impl.hpp`); a hit counts in `stats.quickened`, a guard
failure in `stats.deopts`.

### Feedback before speculation

`docs/notes/ast.md`, "Feedback", applied to `BINARY_OP`/`COMPARE_OP` in
`lib/ast/py/nfcast_py_vm.cpp` (`fb_class`, `fb_record`, `fb_deopt`):

- An instruction starts as `Q_NONE`. Each execution is an observation, classed
  int (both ints/bools), float (both numbers, a float among them) or other.
- After `State::feedback_warm` (default 2) agreeing observations it installs the
  integer or numeric form (`Q_INT`/`Q_FLOAT`, `stats.speculations_installed`).
- A non-numeric or disagreeing observation gives up to `Q_GENERIC`
  (`stats.feedback_generic`); that is not a deopt, because nothing was speculated.
- A numeric guard failure at a specialized instruction is a deopt and re-profiles
  (the failing observation counts as the first of the new class), at most
  `State::reprofile_max` (2) times; past the bound it goes generic for good.
- `feedback_warm <= 1` specializes on the first operands and never re-profiles,
  as the engine did before feedback.

The specialized forms cover int add/sub/mul, floordiv/mod, pow, shifts and bitwise,
and numeric add/sub/mul/truediv plus comparisons. Overflow, division by zero and
negative shifts fall through to the generic form, which raises exactly as before.
`tests/nfcast-py/cases/feedback.py` exercises an int loop turning float at one
call site, mixed operands giving up, and the extended operators; `host.cpp` checks
the counters.

### Inline caches

The caches are in the same `Instr` (fields `cached`, `cache_key`, `ver`,
`cache_ok`), are not written to bytecode images, and are cleared by
`StateImpl::collect` before marking — a cache must never root a value, or a dropped
generator would stay reachable through a `Code` object and its `finally` would
never run (a bug caught by `host.cpp` during development).

| Instruction | Cache and guard | Fall-through |
| --- | --- | --- |
| `LOAD_GLOBAL` | the value, against the globals and builtins dict `version`s | any store/delete/clear bumps a dict's version (`dict_set`/`dict_del`/`dict_clear`) |
| `LOAD_ATTR` on instances | raw value from the instance's own type dict, against the type and instance-dict versions; instance dict must not have gained the name | property getters, exception specials, `__getattr__` |
| `LOAD_ATTR` on str/list/dict/scalars | raw value from the immediate type dict, against that dict's version | kinds with special cases in `getattr` (types, functions, natives, bound methods, generators, host objects, `super`, wraps); `__doc__` |
| `CALL` | a Python function with exact arity, no defaults/`*args`/`**kwargs`/keyword-only, non-generator; skips `bind_args` | generators, natives, types, hosts, instances |
| `CALL` on a bound method | same eligibility for the unbound function, receiver prepended | as above |
| `CALL_KW` | keyed on the `LOAD_CONST` names tuple; interned names resolve to slots by `Str*` pointer | duplicates, unknown names, positional collisions — the generic binder raises |
| `FOR_ITER` | inlined over ranges, lists and tuples | generators, `__next__` instances, other iterators |
| `BINARY_SUBSCR` | list/tuple at an int index | out of bounds (generic raises `IndexError`), other kinds/index types deopt |
| `UNPACK_SEQUENCE`/`UNPACK_EX` | push straight out of a list/tuple vector | other iterables, wrong length |

Tests: `tests/nfcast-py/cases/quickening.py` (rebinding, shadowing, class-attribute
changes, dropped generators), `callkw.py`, `attrcache.py`.

### Not done in Stage 1

- **Feedback for the remaining quickened forms.** All of them profile now: `CALL`/`CALL_KW`/`CALL_EX`
  record callee kind, `LOAD_ATTR`/`STORE_ATTR`/`BINARY_SUBSCR` record cacheability, `FOR_ITER` records
  iterator kind (range/sequence/other). `LOAD_GLOBAL` is the exception: its dict-version guard already
  invalidates on the change, so profiling would only delay the cache.
- **A Tier 0/1 split.** There is one tier: module and class bodies run in the same
  loop as functions, and cold code (module bodies, error handlers) pays the same
  dispatch as hot code.

## Stage 2 — runtime tweaks (3.11)

The plan's Stage 2 is "lots of tweaks, rather than any headline improvement".

### Done

- **Integers of less than one machine word.** A `Value` is a 16-byte tagged
  immediate: a 64-bit int, a double, or an object pointer. There are no int heap
  objects, and ints are 64-bit on every target including 32-bit ones.
- **Binary operators.** See the feedback section above.
- **Faster calls and returns, through better handling of frames.** Calls push heap
  frames instead of recursing on the C stack, so depth is a count
  (`State::max_depth`, `RecursionError`) and a PSP stack is not a limit. The
  `CALL`/`CALL_KW` fast paths skip generic argument binding.
- **Zero-overhead exception handling.** A per-code-object exception table
  (ranges, handler, stack depth), searched at the faulting instruction, as in
  CPython 3.11; `finally` bodies are duplicated inline and as handlers. There is
  no `setjmp` anywhere.

### Left

- **Object memory layout and reduced memory-management overhead.** Dicts are one
  insertion-ordered hash table with a separate entries vector and probe-index
  vector (`Dict` in `nfcast_py_impl.hpp`); strings are `std::string`; there are
  no inline small-dict or small-list forms, and no compacting layout. The heap is
  counted in bytes (`obj_size`) for `heap_limit`, but allocation never collects
  and collection is mark-and-sweep at safe points: a minor collection sweeps only
  the young prefix since the last major and never finalizes, but marking is still
  whole-heap and not incremental.
- **Calls and returns beyond the fast paths.** `CALL_EX` has a fast path (above);
  native, host, type and generator
  calls, `__init__` (`R_INIT`) and `yield from` (`SEND`) are generic. There is no
  call inlining.
- **Binary operators beyond int/float.** String concatenation is specialized
  (the `Q_STR` feedback class); string repetition and `%`, mixed types and
  `BINARY_OP` on instances (dunder dispatch) are generic.
- **Stores.** `STORE_GLOBAL` is a versioned `dict_set_str` (the version bump is
  what invalidates `LOAD_GLOBAL` caches). `STORE_ATTR` has a fast path for plain
  direct subclasses of `object` with no property for the name in either dict,
  guarded by both dict versions; other instances go through `setattr`, which
  walks the type chain looking for a property on every store. Dict subscripts
  already hit `dict_find` directly; string subscripts go through the quickened
  `BINARY_SUBSCR` form (ASCII interned, UTF-8 via `utf8_offset`).
- **Bigints: done.** See the checklist entry: `K_BIG` widening behind the int64 overflow paths.
  This is the remainder of the plan's "improved performance for integers".
- **The interpreter loop itself.** One switch over opcodes, with a safe-point
  check (`interrupt`/`gc_stress`) at the top of every iteration. There is no
  computed-goto or threaded dispatch, and no per-opcode loop specialization
  beyond the quickened forms above.

## Stage 3/4 — the JIT (3.12, 3.13)

The plan: a simple JIT for small regions first, then larger regions with better
machine code. `tiers.md` calls these tiers 2 (small, hot regions) and 3 (larger,
hottest regions, derived from tier 2).

**Not possible as written.** Runtime code generation needs executable memory,
which the wasm and PSP targets do not have, and a compiled region would have to
stop at every suspension point and at every GC safe point, with the heap frame
as its entry and exit state — a compiled region that can suspend is not a small
region anymore. What exists is the first slice of the precompiled tier below:
`tools/nfcast-py-lower` generates C++ for suspension-free code objects (the
`Lowered` codegen API in `nfcast_py_impl.hpp`/`nfcast_py_vm.cpp`) and
`tests/nfcast-py/lower_test.cpp` checks the generated code against the
interpreter. The runtime dispatch hook (a `Code::lowered_fn` consulted on entry)
and the remaining instruction set are still open.

The nfcast-py route, recorded in `nfcast-py.md` under Specialization and Next,
item 4, is a **precompiled tier**:

1. Build with nfcxx (`NFCXX_BACKEND`, as `tests/ast/run.sh` does for the AST
   engine).
2. Lower a hot code object whose instructions are all quickened to C++, the way
   nfcast's numeric kernels are lowered, with the frame as the entry/exit state.
   A suspension point simply ends the compiled region and returns to the loop.
3. Promotion would be decided at build time (or by a profile recorded by the
   interpreter), not by runtime code generation.

Until that exists, the interpreter above is the whole engine, and the caches and
feedback are the only speed levers. If a tier 2 is ever attempted, it should
start from the feedback counters: a code object is a candidate only if its
instructions have specialized and stayed specialized (low `deopts` relative to
`feedback_records`), and only regions with no suspension point inside them are
eligible for anything longer than a single call.

## Tier -1 and the plan's guidelines

- **Tier -1 (profiling and debugging).** Deliberately absent, as the plan
  recommends: no `sys.settrace`. The only observability is `State::stats`
  (collections, frees, finalized generators, quickened, deopts, the feedback
  counters, heap bytes, memory errors). A profiling hook, if one is wanted,
  belongs in quickening, so it costs nothing when off.
- **Predictable performance.** No benchmark suite exists for nfcast-py: only the
  correctness cases (compared to CPython 3.14 output, plain, under GC stress and
  from bytecode images) and `stats`. Add a benchmark suite before optimizing
  further — a cache or handler change should be measured, not asserted.
- **Maintainability.** Specializations live in `Instr` with their guards in the
  VM loop; new ones should keep that shape, and each should get a test that
  checks both the specialized path and a program that breaks its assumption
  (the pattern of `quickening.py` and `feedback.py`).

## Checklist

- [x] Adaptive specializing interpreter: quickening, feedback, inline caches
- [x] Small ints as tagged immediates; exception tables; heap frames
- [x] Generational GC (young-prefix minor collections; still whole-heap tracing, no incremental marking). Still open: small-dict/small-list inline forms
- [x] `CALL_EX` fast path (Func-keyed, keyword keys validated against remaining slots). `LOAD_ATTR` caches the bound method for one exact `self`. `CALL` now has profiled fast paths for plain Native/Host callees and for Native behind a `K_BOUND` (no vector building); `__init__` enters an eligible Func directly. Still generic: type constructors beyond that, `yield from` (already resumes generators directly), and method inlining
- [x] Feedback for all quickened forms except `LOAD_GLOBAL` (whose version guard already invalidates)
- [x] String concatenation (`Q_STR`), sequence repetition (`Q_REPEAT`), string subscripts and `STORE_ATTR` for plain instances (dict-version guarded). Still generic: mixed types, `STORE_GLOBAL` (already a bare dict_set_str)
- [x] Bigints behind the int overflow paths (K_BIG: sign + base-2^32 limbs; arithmetic, shifts,
      bitwise, floor div/mod, pow, comparisons, hash, repr, big literals and int() past int64; results
      that fit shrink back to tagged ints; serialized in bytecode images)
- [x] Tier 0/1 split: `Code::entries`/`tier` — feedback only until `State::tier_warm` (default 2)
      entries, then promotion (stats.tier_promotions) allows cache installs at every quickening site
- [x] Precompiled-tier seed, two parts: (1) compile-time inlining of pure leaf functions (no calls,
      yields, cells or try blocks; names rebound at module level or decorated are excluded) — `nested-call`
      went from ~5M to ~16M ops/s; (2) a build-time compiler, `tools/nfcast-py-compile`, writing checksummed
      bytecode images for `State::exec_bytes`, so runtimes need not ship the parser/compiler. The full nfcxx
      lowering of hot code objects to native C++ is still open
- [x] Tier -1 profiling hook: `State::profile_counts` counts executions per instruction (`Code::counts`),
      read back with `State::instruction_counts(fn)`; off by default, one flag check per dispatch
- [x] Benchmark suite: `tests/nfcast-py/bench.sh` / `bench.cpp`, plus `bench.py` running the same
      bodies under CPython/PyPy when present (not in `run.sh`, so CI timing cannot flake)
