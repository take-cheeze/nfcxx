# nfcxx design

Experimental, lightweight C++ compiler. Goals: no LLVM build, host + Hexagon DSP + GPU targets,
UB-free by construction (with a path to Lean proofs), minimal API-compatible standard library.

## Pipeline

```
C++ --EDG front end--+--> Path A: EDG C back end -> C -> host cc / cproc+QBE   (implemented, host)
                     |                                 -> clang-19 --target=hexagon + qemu-hexagon (checked, tests/hexagon)
                     +--> Path B: EDG IL -> own IR -> QBE   (implemented through stage 3; scripts/pathb-*, be/)
                                                    -> C+HVX / SPIR-V,WGSL   (planned)
```

Status per component, with the test that covers each claim: `docs/README.md`. Path B is the default on x86-64 Linux (`docs/notes/pathb-default.md`). Path A is what `./nfcxx` does elsewhere and for ASan, freestanding, modules and cosmo: the generated C goes through `cproc` -> QBE IL -> `qbe` -> asm (default off x86-64 Linux),
or through gcc with `--backend=gcc`. Path B is the long-term design: structured control flow,
explicit address spaces, explicit safety checks inserted when lowering from EDG's IL.

## Findings so far (answers to the handoff's open questions)

- **EDG builds with GCC 13** (~3 min on 4 cores), after dropping `-Wno-error=return-mismatch`
  (a GCC 14 flag) from `bases/docker/dev-env/gcc/edg_eccp_config`. `scripts/setup-edg.sh` does this on a copy of the base dir, keeping the `3rd/edg` submodule clean.
  Cross-target runtime libs (aarch64, armv7, ...) fail without 32-bit headers; only host `libC.a` is needed.
- **Tools**: `eccp` (driver: cpfe -> gcc -> `edg_prelink` -> link), `cpfe` (front end), `edg_prelink`
  (template instantiation via `.ti` files), `libC.a` (runtime). `cpfe` must run with cwd at the
  base dir (`bases/docker/dev-env/gcc`) to find `lib/predefined_macros.txt`.
- **Generated C relies on C's UB**: signed `+` is emitted as plain `a + b`, pointers are typed
  (strict-aliasing applies), array indexing is unchecked. At `-O2` GCC folds `a + 1 < a` to false.
  Path A therefore needs `-fwrapv -fno-strict-aliasing`; real UB freedom needs Path B checks.
  `tests/cases/signed_overflow_wraps.cpp` guards this.
- Templates come out as `extern` declarations in the first pass; the prelinker re-invokes the front
  end to instantiate them, so Path A must keep going through `eccp`/`edg_prelink` (multi-TU safe).
- Vtables are emitted as `const long *__vptr` plus dispatch through function-pointer casts; lambdas
  become plain structs (`_ZZ4mainEUliE_`). Names are Itanium-mangled.

## QBE back end (Path A, host)

`scripts/qbe-cc` is a gcc-style compiler wrapper handed to `eccp` (via `NFCXX_CC`, which `setup-edg.sh` wires
into the copied `edg_eccp_config`): `cc -E | cproc-qbe | qbe | cc -c`; the link step still uses `cc`.

- **Signed overflow wraps without any flags**: cproc/QBE don't exploit C UB, so `tests/cases/signed_overflow_wraps.cpp`
  passes on the QBE backend without `-fwrapv`. Division by zero, `INT_MIN / -1` and float->int overflow are still
  machine-dependent in QBE and need checks inserted by us (Path B).
- **Sources**: `3rd/qbe` was (Path B's code generator is `tools/pathb-cg` now) [take-cheeze/qbe](https://github.com/take-cheeze/qbe), a daily mirror of upstream
  `https://c9x.me/git/qbe.git` (its `master` and tags; sync workflow + `scripts/sync-c9x.sh` live on that repo's `main`).
  Plain `git clone` of c9x.me fails (dumb-HTTP server resets connections), hence the curl-based sync script.
  `3rd/cproc` is the take-cheeze/cproc fork of michaelforney/cproc, branch nfcxx-asan-combined (the pin; needs a QBE new enough to parse `call extern`, i.e. current upstream).
  Move both forward together.
- **EDG output quirk**: EDG emits a top-level `__asm__(".align 2");` after functions; cproc has no top-level asm, so the
  wrapper strips it (alignment hint only).
- **Exceptions work** on the QBE backend (`tests/cases/exceptions.cpp`): EDG lowers them to plain C plus its EH runtime
  in `libC.a`, so cproc/QBE never see anything special.
- **Not supported by cproc** (so not by the QBE backend of Path A): `long double` ("long double is not yet supported"),
  `volatile` stores in EDG-generated C are handled by `qbe-prep`, which drops the qualifier (the plain store is
  x86-64 only; `docs/notes/coreclr-gc.md`), see `tests/c/volatile_setjmp.c` for the locals rule, inline asm (only `__asm__ volatile("int $3")` is rewritten,
  `tests/cases/qbe_int3_break.cpp`). All work with `--backend=gcc`. Path B handles volatile itself
  (`tests/pathb-qbe/cases/volatile.cpp`, `docs/notes/pathb-stage3.md`) and still refuses `long double` and inline asm
  with operands.

## Path B plan: own back end on EDG's lowered IL

Stages 1 to 3 below are done (`docs/notes/pathb-stage1.md` to `pathb-stage3.md`, tests `tests/pathb/run.sh`,
`tests/pathb-ir/run.sh`, `tests/pathb-qbe/run.sh`); stages 4 (Lean) and 5 (GPU, C+HVX) are not started. The text
below is the original plan, kept for the reasoning.

What EDG gives us (from `3rd/edg/doc/source/{lower_il,il,c_gen_be}.rst` and the sources):

- The front end builds a full **C++ IL**. An optional **IL lowering** pass (`lower_il.c`, `lower_init.c`, `lower_eh.c`,
  `lower_name.c`) rewrites it into a **C89-level, tree-structured IL**: templates already instantiated, classes laid out,
  constructors/destructors/new/delete expanded, exceptions turned into EH-runtime calls, vtables and name mangling
  (Itanium) chosen. This is exactly what `c_gen_be.c` prints as C; the generated C is "cfront-like, unreadable".
- The IL stays a **tree**: ~35 statement kinds (`stmk_block/if/while/for/switch/goto/label/return/try_block/init/...`)
  and expression nodes, walked with `il_walk.h`. Structured statements survive, which GPU targets (SPIR-V merge
  blocks, no goto in WGSL) need. `stmk_goto`/`stmk_label`/`stmk_assigned_goto` also exist, so a structurizer is still needed.
- **Plug point**: the front end calls `back_end()` (`cfe.c`) when `BACK_END_SHOULD_BE_CALLED`. `c_gen_be.c` defines it
  under `BACK_END_IS_C_GEN_BE`, and is ~12k lines that double as the reference IL traversal. Our back end is a new
  file that defines `back_end()` (plus a cleanup hook) and is linked into `cpfe` instead of `c_gen_be.c`.
- The IL is in memory when `back_end()` runs; the `--ii_file` IL-to-file path is compiled out in the stock config, so
  Path B means building `cpfe` ourselves (a CMake wrapper compiling EDG's sources with our back end and macro config)
  rather than driving the stock binary.
- Lowering can be skipped to see the C++ IL (classes, ownership-relevant types) before it is flattened; useful for
  language-level safety checks (borrowing) that C-level IL can no longer express.

Stages:

1. **Harness**: out-of-tree build of `cpfe` with `BACK_END_IS_C_GEN_BE` off and a stub `nfcxx_be.c`; dump the lowered
   IL of the existing `tests/cases` programs as an s-expression text form (this also becomes the Lean-side input format).
2. **Mid-level IR** (own, small): structured control flow, explicit address spaces, no UB-carrying ops. Every
   arithmetic/memory op that can be UB in C becomes an op with defined semantics or an explicit check that traps
   (div by zero, `INT_MIN / -1`, shifts >= width, array bounds, null).
3. **QBE emission straight from the IR** (drops the cproc hop and its gaps: `long double`, `volatile`).
4. **Translation validation** of IR -> QBE IL; formalize the IR + QBE subset in Lean.
5. GPU (SPIR-V/WGSL) and Hexagon (C + HVX intrinsics) back ends from the same IR.

## Still open

- Runtime needs of generated C for exceptions/RTTI, and porting to Hexagon.
- How cleanly libc++/libstdc++ headers parse under `--g++`/`--clang` emulation.
- EDG IL documentation quality for the Path B lowering (see `doc/source/ext_intf.rst` in the EDG repo).
- QBE shift semantics; Hexagon SDK clang vs upstream LLVM compatibility.

## Next steps

1. Replace the gcc assembler/linker with QBE-only tooling where possible (QBE emits asm; `cc` still assembles and links).
2. Hexagon: the open toolchain route (clang-19, qemu-hexagon) is wired in `tests/hexagon/run.sh`; the Hexagon SDK
   and `hexagon-sim` are still not available (`docs/notes/hexagon.md`, section 4).
3. Done: Path B stages 1 to 3 (harness, IR, QBE emitter with translation validation).
4. Open: Path B on hosted C++ headers (the harness base ships only EDG's `include_c++`), `long double`, Lean model of the IR.
5. Freestanding core library (`lib/`, done) + shared builtins; SPIR-V/WGSL back end; HVX vectorization (not started).
