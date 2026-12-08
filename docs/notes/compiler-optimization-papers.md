# Papers worth implementing in nfcxx, and the choice of a VLIW DSP target

Survey written 2026-12-06. It answers two questions:

1. Which papers in [FedericoBruzzone/papers-on-compiler-optimizations](https://github.com/FedericoBruzzone/papers-on-compiler-optimizations)
   are worth implementing in nfcxx?
2. Which VLIW DSP should nfcxx target, with nfcxx as a back end of onnxsim?

The papers were picked from the list's titles and compared with the gaps nfcxx's own notes list. Nothing here was measured, except
where a section says "since". Results quoted from papers are the authors'.

## 1. The paper list

The list has about 790 papers, from 1952 to 2025. About half are on polyhedral loop optimization, tiling, cache locality, software
pipelining, VLIW scheduling, or optimal register allocation by integer programming. Most of those do not fit Path B: QBE does its own
register allocation, and most of the code nfcxx compiles is libstdc++, interpreters and llama.cpp. The rest were compared with the
gaps in:

- `pathb-egraph.md` ("Not done");
- `pathb-egraph-ssa-status.md` ("Still missing");
- `pathb-rejected-optimizations.md`;
- `profile-format.md`.

Most useful first:

### Code motion across blocks: partial redundancy elimination (the largest gap)

`pathb-egraph-ssa-status.md` says the e-graph pass has no hoisting, sinking or partial redundancy elimination (PRE), and it loses
memory state at each block boundary.

- **Value-Based Partial Redundancy Elimination** (VanDrunen & Hosking, 2004; "GVN-PRE"). It works on values rather than
  spelled-out expressions, so it suits an e-graph, whose classes are already values. The place to start.
- **Lazy code motion** (Knoop et al., 1992) and **Lazy Demand-driven Partial Redundancy Elimination** (2023). The 2023 one is
  demand-driven, so it stays cheap on very large units, such as the 33 MB ggml-vulkan IR.
- **Register promotion by sparse partial redundancy elimination of loads and stores** (1998). This targets the "memory across
  blocks" gap. Escape analysis already exists in `pathb-egraph.rb`, so loads and stores of slots that do not escape can be moved
  across blocks.
- **Global code motion/global value numbering** (Click, 1995), for sinking. QBE's GVN/GCM pass already does this after the e-graph
  pass, so it is only worth doing in the IR for the back ends that skip QBE: PTX, WebAssembly, WGSL.

### A faster e-graph, and better extraction

`pathb-egraph-ssa-status.md` measures the pass as 90–200× slower than egg on the same rules, and its extraction is greedy.

- **egg: Fast and extensible equality saturation** (2021). The first guess was egg's deferred rebuilding (restore congruence once
  per iteration, not after every union). `pathb-egraph.md` already rebuilds once per round, though, so the gap comes from elsewhere.
  It needs profiling before choosing a fix.
- **Fast and Optimal Extraction for Sparse Equality Graphs** (2024). It extracts the best DAG rather than the best tree per class.
  That addresses the notes' "cost ties" and "greedy per class, not DAG-optimal".
- **Equality saturation: a new approach to optimization** (Tate et al., 2009). Its program expression graphs (PEGs) show how to
  bring loops and branches into the e-graph, which matters once code motion exists.
- **Hydra** (2024) and **Automatic generation of peephole superoptimizers** (2006). Both generate rewrite rules, so the rule tables
  can grow beyond the hand-written ones.

### Strength reduction and induction variables

- **Operator Strength Reduction** (Cooper, Simpson & Vick, 2001). It works on SSA, finds induction variables and replaces
  multiplies in loops. It fits next to the loop-invariant code motion already in `pathb-egraph.rb`.
- **Integer division by constants: optimal bounds** (2021). It needs the wrapping shift operator the notes list as missing. That
  operator also unblocks multiply-to-shift for the weighted cost model.

### Fewer checks under `-fsafe-pointers` and the bounds-check modes

- **ABCD: Eliminating Array Bounds Checks on Demand** (2000) and **Elimination of redundant array subscript range checks**
  (1995). `pathb-rejected-optimizations.md` found no duplicate null checks. A bounds check inside a loop is a different case:
  ABCD can prove it redundant or hoist it out of the loop. Measure on `tests/safeptr` first.

### Code size: inliner growth and near-duplicate template instances

The inliner grew one unit from 8.9 MB to 300 MB, which is why it has `--max-growth` and tiers. Many libstdc++ instances are nearly
identical.

- **HyFM** (2021), **F3M** (2022) and **Optimistic and Scalable Global Function Merging** (2024). They merge near-identical
  functions, such as `vector<T*>` instances that differ only in `T`. F3M is the one built to scale to large units.
- **Inlining for Code Size Reduction** (2021). A size-aware cost model to compare with the inliner's defaults, which its note says
  are not tuned.

### Code duplication for the interpreters (bc2cpp, nfcast, mrbbc)

- **Dominance-based duplication simulation (DBDS)** (2018). It duplicates code after a merge point only where that lets later
  passes simplify it. It pays off on interpreter dispatch loops.
- **Fast-path loop unrolling of non-counted loops** (2018). For loops whose trip count is unknown when they start.

### Vectorizer (the QBE fork)

It only vectorizes loops, so straight-line code is never vectorized.

- **Exploiting superword level parallelism with multimedia instruction sets** (2000, SLP), then **Look-ahead SLP** (2018).
- **If-Conversion in SSA Form** (2004). It turns branches into selects, so loops with an `if` can be vectorized.
- **Throttling Automatic Vectorization** (2015) and **Portable Cost Modeling for Auto-Vectorizers** (2019). They decide when
  vectorizing does not pay.

### Profile-guided layout

`profile-format.md` says profile-guided optimization is not implemented.

- **Profile guided code positioning** (Pettis & Hansen, 1990). It orders blocks and functions by call and branch counts, and
  splits hot code from cold. It is simple, and a good first use of the profile format.
- **BOLT** (2019) and **Propeller** (2023): later, to reorder code after linking.

### Structurizer and SSA plumbing (smaller)

- **Handling irreducible loops: optimized node splitting versus DJ-graphs** (2002). The structurizer for PTX, WebAssembly and WGSL
  will meet irreducible control flow, such as computed goto in the interpreters.
- **Revisiting Out-of-SSA Translation** (Boissinot et al., 2009). For the device emitters, which must leave SSA form. It may also
  address the refusal of a switch edge into a block with a phi.
- **Lazy Sparse Conditional Constant Propagation in the Sea of Nodes** (2024) and **Combining analyses, combining optimizations**
  (Click, 1995). They fold branches on constants together with value numbering. QBE already propagates constants, so this matters
  only for the back ends that skip QBE.

### Suggested order

1. Profile the e-graph pass against egg and fix what the profile shows.
2. GVN-PRE, then promotion of loads and stores across blocks.
3. Operator strength reduction, with the wrapping shift operator.
4. ABCD, measured on the safe-pointer tests.
5. A function-merging prototype on the units heavy in libstdc++.

Each is small enough to measure before keeping it, the way `pathb-rejected-optimizations.md` does. None of these has been started.

## 2. Which VLIW DSP: Qualcomm Hexagon with HVX

| | Hexagon HVX | TI C7x, Cadence Xtensa HiFi/Vision, CEVA |
|---|---|---|
| Compiler | upstream clang/LLVM (`--target=hexagon -mhvx`) | vendor-only, closed |
| Simulator in CI | `qemu-hexagon-static` from Ubuntu's archive | vendor simulators, licensed |
| Devices onnxsim targets | Radxa Dragon Q8B (SC8280XP, Hexagon v68, Hexagon SDK 6.4); Xiaomi 12S (SM8475, v69, over ADB) | none |
| In nfcxx already | `hexagon.md`, `scripts/pathb-hvx-emit.rb`, a scratch `linux_hexagon` EDG target, the `hexagon-target` CI job | none |
| Baselines to compare with | onnxsim's TVM Hexagon, QNN execution provider and tinygrad DSP numbers | none |

- **VLIW packing.** nfcxx writes C with HVX builtins, and clang's Hexagon back end groups instructions into VLIW packets. No packet
  scheduler of nfcxx's own is needed at first. Writing one would mean a native Hexagon back end, a separate large project.
- **Where nfcxx can beat LLVM.** onnxsim's ConvTranspose handoff note found that LLVM converts between HVX's internal float format
  (qf32) and IEEE float around every float multiply and add: 374 conversions for 374 operations. A hand-written qf32 kernel halved
  the cost. A generator that chains qf32 operations and converts once at the end gets that for every kernel.
- **Limits.**
  - HMX, the matrix unit, cannot be reached with the open toolchain: a probe crashed clang-19, and qemu cannot run it.
  - Running on a device needs the SDK's `hexagon-link` and a FastRPC skeleton library.
  - `flatlink.rb` only links for qemu.

### nfcxx as a back end of onnxsim

onnxsim's `backend.py` is the runner for constant folding and checking (onnxruntime, or the ONNX reference evaluator); that stays
on the CPU. The fit is its code-generation exporters, such as `xnnpack_codegen`: a simplified model goes in, C for the target comes
out.

    onnxsim (simplify, quantize) --ModelProto--> nfcuop Graph::from_onnx
      --> UOp lowering and fusion --> render_hexagon (HVX vectors, scalar tails)
      --> clang --target=hexagon -mhvx-length=128b
            |- qemu-hexagon (CI, against the interpreter)
            `- hexagon-link + FastRPC skeleton --> Q8B / 12S

Steps, with their status as of 2026-12-07:

1. **An HVX renderer in `lib/uop`.** Done as `render_hexagon` (`uop-hexagon.md`). int32 vectors, checked bit for bit under qemu.
   The script generator `scripts/uopgen` adds register tiling, prefetch, double-buffered copies and int8 matmuls in `vrmpy`
   (`uop-kernel-script.md`). Packets executed are in `uop-hexagon-measure.md`. qf32 floats are not done: qemu 8.2 aborts on them.
   Quantized models import: `hir` has QuantizeLinear, DequantizeLinear, MatMulInteger and QLinearMatMul in int8 (`uop.md`), checked
   against onnxruntime, and MatMulInteger lowers to the form that reaches `vrmpy`. uint8 quantization (onnxruntime's default for
   activations) is refused until nfcuop has a uint8 dtype, so a quantizer must be asked for int8 (signed, symmetric or not).
2. **`nfcxx_export.py` on the onnxsim side**, shaped like `xnnpack_codegen.py`: static shapes, a list of supported operators, and
   an error naming any other. Not started; it lives in the onnxsim repository.
3. **Layout.** The handoff note measured NHWC 2–3× faster than NCHW on v69. Permute at generation time, as `xnnpack_codegen`
   does for weights. Not started.
4. **A device run.** A FastRPC skeleton harness on the Q8B, compared with onnxsim's TVM Hexagon and QNN numbers on the same models.
   Not started.
5. **Later.** If tiling and unroll-and-jam leave VLIW slots empty, use the packet- and modulo-scheduling papers from the list. Measure
   first: `uop-hexagon-measure.md` shows the int32 matmul bound by the multiply, not by packing.

The surveys that followed this one are `transfer-compute-overlap.md` and `npu-formalization.md`.
