# nfcxx design

Experimental, lightweight C++ compiler. Goals: no LLVM build, host + Hexagon DSP + GPU targets,
UB-free by construction (with a path to Lean proofs), minimal API-compatible standard library.

## Pipeline

```
C++ --EDG front end--+--> Path A: EDG C back end -> C -> host cc (--backend=gcc)   (implemented, host)
                     |                                 -> clang-19 --target=hexagon + qemu-hexagon (checked, tests/hexagon)
                     +--> Path B: EDG IL -> own IR -> tools/pathb-cg -> tools/qbe-as   (default; scripts/pathb-*, be/)
                                                    -> tools/pathb-jit (in-process)
                                                    -> C+HVX / SPIR-V,WGSL / PTX
```

Status per component, with the test that covers each claim: `docs/README.md`. Path B is the default (`docs/notes/pathb-default.md`):
EDG's lowered IL goes through our typed IR (`be/`) to `tools/pathb-cg` (`docs/notes/pathb-cg.md`) and `tools/qbe-as`
(`docs/notes/pathb-qbe-as.md`), with no generated C. Path A (`--backend=gcc`, and the route for `--cosmo`, `--emit-c`,
`--target=`, `-E`/`-M`, or fallback when default-selected Path B refuses a file) compiles EDG's generated C with gcc
(`-O2 -fwrapv -fno-strict-aliasing`). Path B is the long-term design: structured control flow, explicit address spaces,
explicit safety checks inserted when lowering from EDG's IL.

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

## Retired QBE / cproc back end (Path A)

Path A originally had a `qbe` backend (`scripts/qbe-cc`: `cc -E | cproc-qbe | qbe | cc -c`) built on `3rd/cproc` and
`3rd/qbe`, and Path B emitted QBE IL for `3rd/qbe` (and `tools/qbe-mir` for in-process execution). All three have been
removed:

- `3rd/cproc`, `scripts/qbe-cc`, `scripts/qbe-prep`, and `--backend=qbe` were retired once Path B took over as the
  default (`docs/notes/cproc-removal.md`).
- `3rd/qbe` and `scripts/setup-qbe.sh` were replaced by `tools/pathb-cg` (`docs/notes/pathb-cg.md`), which reads the
  same IL (`docs/il/il.txt`) and builds itself on the first compile.
- `tools/qbe-mir`, `3rd/mir`, and `3rd/sljit` were replaced by `tools/pathb-jit` (`docs/notes/pathb-jit.md`), which
  compiles Path B's IL in process using `tools/pathb-cg` and `tools/qbe-as`.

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
- Hexagon SDK clang vs upstream LLVM compatibility.

## Next steps

1. Done: `tools/pathb-cg` replaced QBE (`docs/notes/pathb-cg.md`), `tools/qbe-as` replaced GNU `as` on Path B
   (`docs/notes/pathb-qbe-as.md`), and `tools/pathb-jit` compiles Path B IL in process (`docs/notes/pathb-jit.md`).
2. Hexagon: the open toolchain route (clang-19, qemu-hexagon) is wired in `tests/hexagon/run.sh`; the Hexagon SDK
   and `hexagon-sim` are still not available (`docs/notes/hexagon.md`, section 4).
3. Done: Path B stages 1 to 3 (harness, IR, IL emitter with translation validation), hosted C++ headers
   (`docs/notes/pathb-hosted.md`), `long double` (`docs/notes/pathb-longdouble.md`), and freestanding core library
   (`lib/`).
4. Ongoing: Lean model of the IR (`lean/`), GPU back ends (SPIR-V/WGSL/PTX), and HVX vectorization.
