# Formalizing NPUs for compilers: a survey, and a plan for nfcuop

Survey written 2026-12-06. The question: how to describe a neural accelerator (NPU, DSP vector unit, tensor core) once, so that a
compiler can be generated or retargeted from the description, rather than written by hand per target. Results quoted from papers are
the authors' own; none was reproduced here.

The work falls into four groups:

1. executable instruction semantics, from which instruction selection is synthesized;
2. an abstraction of "intrinsics", for mapping tensor loop nests onto compute units;
3. analytical models of the memory hierarchy and dataflow, for searching mappings;
4. integration interfaces, which carry no semantics.

## 1. Instruction semantics as the formal interface

- **ILA / 3LA** (Princeton, Harvard, UW).
  - The Instruction-Level Abstraction gives each accelerator command a formal state-transition semantics. 3LA uses it to test prototype
    accelerators end to end on unmodified applications ([TODAES](https://collaborate.princeton.edu/en/publications/application-level-validation-of-accelerator-designs-using-a-forma/),
    [PDF](https://vcanumalla.github.io/pubs/2023-todaes-3la.pdf),
    [summary](https://vlsiarch.eecs.harvard.edu/publications/specialized-accelerators-and-compiler-flows-replacing-accelerator-apis-formal)).
  - Offloading uses "flexible matching": equality saturation over Glenside, a pure tensor IR without binders.
  - The Act paper notes that 3LA does not model scratchpad reuse.
  - Gus Henry Smith's thesis argues for generating backends from formal hardware models in general
    ([arXiv 2408.15429](https://arxiv.org/pdf/2408.15429)).
- **Act / TAIDL** ([arXiv 2510.09932](https://arxiv.org/html/2510.09932v1), OOPSLA 2026,
  [code](https://github.com/act-compiler/act-backend)). The closest to a generic NPU description.
  - An ISA is written in TAIDL, whose semantics build on formal models of tensors and tensor operators.
  - The backend is generated from it: instruction selection by equality saturation, and scratchpad allocation by constraint programming.
    The paper defines soundness and completeness for the generated backend.
  - The authors report 2.3× more code-generation coverage than AWS's production compiler, on the Trainium NKI ISA.
  - TensorLift / ATLAAS ([arXiv 2604.13523](https://arxiv.org/pdf/2604.13523)) lifts tensor-ISA semantics from accelerator RTL through
    MLIR, and lifts all four datapath modules of VTA.
- **Hydride** (ASPLOS 2024; [site](https://hydride.cs.illinois.edu), [paper](https://par.nsf.gov/servlets/purl/10525936)).
  - It parses vendor pseudocode into executable semantics for x86, ARM and Hexagon HVX, and finds shared structure across ISAs (3,557
    instructions in 397 IR operations).
  - It synthesizes Halide's backends from those semantics, and reports +100% over Halide's production HVX backend.
  - It found a semantic bug in Halide's HVX code generator.
  - MISAAL ([link](https://par.nsf.gov/biblio/10635508)) prunes the search, for up to 16× (geomean) faster compilation.
- **Rake** (ASPLOS 2022; [PDF](https://rootjalex.github.io/publications/asplos2022-rake.pdf)) synthesizes instruction selection from
  Halide to HVX through "uber-instructions". **Isaria** (ASPLOS 2024) generates vectorizers from an ISA spec by equality saturation.

The lessons:

- An executable semantics per instruction is both the specification and the test oracle.
- Equality saturation or synthesis replaces hand-written patterns.
- A real NPU needs its memory state (scratchpads, configuration registers) in the model.

## 2. Mapping loop nests onto compute units

- **TVM tensorize / UNIT (CGO 2021).** A tensor instruction is declared as a small compute definition plus its lowering, and loop nests
  that match it are replaced by it.
- **AMOS** (ISCA 2022; [paper](https://light-of-hers.github.io/assets/AMOS.pdf), [code](https://github.com/pku-liang/AMOS)).
  - A hardware abstraction specifies spatial instructions (a compute part and a memory part), and defines mapping as matching.
  - It maps first onto an unconstrained virtual accelerator, then fits that to the physical constraints.
  - It reports >2.5× over hand-written libraries on Tensor Cores and 1.37× over TVM on Intel vector units.
- **Exo** (PLDI 2022; [paper](https://cap.csail.mit.edu/sites/default/files/research-pdfs/Exocompilation%20for%20Productive%20Programming%20of%20Hardware%20Accelerators.pdf)).
  - Hardware instructions, special memories and configuration state are user-level procedures, with their semantics written in Exo.
  - Scheduling is composable rewrites, which effect analyses check for equivalence and memory safety.
  - It targets Gemmini, AVX2/512 and Neon. Exo 2 moves scheduling into a library of about 2,000 lines.
  - The compiler core stays small, and each target lives outside it.

## 3. Memory hierarchy and dataflow models

(From the literature; not re-checked for this note.)

- **Timeloop + Accelergy** (ISPASS 2019).
  - The architecture is a tree of storage levels with sizes and bandwidths.
  - A mapping is a loop nest split across those levels, plus spatial unrolling and bypass choices.
  - An analytical model gives traffic, latency and energy, and a mapper searches the space. This is the de-facto generic description
    language for NPU dataflow.
- **MAESTRO**: data-centric directives (temporal and spatial maps) with a cost model for reuse.
- **Interstellar** (ASPLOS 2020): dataflow as Halide schedules.
- **TENET** (ISCA 2021): polyhedral relations between the iteration space, processing elements and time, so reuse and bandwidth are exact.
- **Eyeriss**'s weight-, output- and row-stationary taxonomy is the vocabulary these all formalize.

This group is what makes overlapping transfer with compute schedulable (`docs/notes/transfer-compute-overlap.md`): with bandwidth per
level and a compute rate, `max(T_dma, T_compute)` per tile, the tile size and the number of stages can all be computed.

## 4. Integration interfaces without semantics

- **TVM BYOC / UMA** ([RFC 0060](https://apache.googlesource.com/tvm-rfcs/+/HEAD/rfcs/0060_UMA_Unified_Modular_Accelerator_Interface.md),
  [discussion](https://discuss.tvm.apache.org/t/rfc-uma-universal-modular-accelerator-interface/12039)) standardizes the hooks:
  partitioner, lowering, codegen. It says nothing about what an instruction means.
- **MLIR** (`linalg`, the transform dialect, MLIR-AIE for AMD's XDNA NPU, IREE) gives a shared IR. The target description is still the
  code of its passes.
- **Vendor stacks** (Qualcomm QNN/HTP, OpenVINO NPU, Apple ANE) are closed operator libraries: a performance baseline, not a formalization.

## 5. Plan for nfcuop

nfcuop already has the hardest piece, an exact oracle (the interpreter `evaluate_array`), and a code generator that is quick to change
(`scripts/uopgen`).

1. **Target descriptions in Ruby with executable semantics.** For each target (host, HVX, later HMX or another NPU), list:
   - its **instructions**: name, operand types and lane shape, a Ruby semantics function, and the C or intrinsic it emits (TAIDL-like);
   - its **memories**: size, alignment, bandwidth, and which unit can reach them (Timeloop-like);
   - its **asynchronous engines** (DMA start and wait).

   The HVX operations of `render.rb` (`nfc_vadd`, `vmul`, `vsel`, `vlt`, `vmax`, and the splat and vector-load rules) are the first table.
   **Done** for the operations: `scripts/uopgen/targets/hvx.rb`, 18 forms; `render.rb` selects from it
   (`docs/notes/uop-kernel-script.md`, "The HVX target as data"). Memories and engines are not in it yet.
2. **A check of each instruction against the interpreter.** Evaluate each instruction's Ruby semantics on random and edge values
   against the same UOp evaluated by `evaluate_array`, then compile the emitted C and compare that too. This is Hydride's "semantics as
   oracle", with an oracle nfcuop already trusts. **Done**: `target_forms` in `tests/uop/test_hexagon.cpp`, on the host and under
   qemu-hexagon.
3. **Instruction selection from the table.** Keep the current greedy classification. Rewrite-based matching (equality saturation in
   the style of Glenside or Act) pays only for fused instructions: HVX `vrmpy` dot products, multiply-accumulate, HMX tiles.
4. **Mapping search from the memory table.** Tile sizes, the number of stages and where data lives (DDR, L2, VTCM) come from an
   analytical model. That is where the transfer/compute pipeline plugs in.

The measurements in `docs/notes/uop-hexagon-measure.md` show why fused instructions come first: an int32 matmul on HVX is bound by
its two-instruction 32-bit multiply.
