# Custom operators in nfcuop graphs

A `hir::Graph` can have nodes of operators that ONNX does not have: a sort, a rasteriser, an optimizer's step on packed state. They
keep their hand-written kernels; everything between them is ONNX operators, fused and rendered as before.

| File | What |
| --- | --- |
| `nfcuop_hir.hpp` | `register_custom_op(domain, op, {infer, eval, in_place})`, `Graph::add_custom_node`; several outputs; ONNX export and import with the domain |
| `nfcuop_custom.hpp` | `plan_steps`: the graph as steps; `evaluate_steps`: the interpreter, with `eval` for the custom nodes |
| `nfcuop_cuda_graph.hpp` | `register_cuda_op`, `CudaGraph`: the steps on a GPU |
| `nfcuop_tensor_core.hpp` | `nfcxx::TensorCoreMatMul` and `use_tensor_cores` |

Tests: `tests/uop/cuda/test_custom.cpp`, run by `tests/uop/cuda/run.sh` (the graph, the ONNX file and the interpreter without a GPU too).

## Steps

- A custom node runs as soon as the custom nodes before it have run. Nodes that share more than their inputs and outputs (a
  program's variables) need a value that says so, which each of them takes and gives: otherwise nothing keeps their order.
- An ONNX operator is in the step before its first reader. So what a late step makes of the graph's inputs is fused into it, and not
  computed early and stored. The exception is an operator that reads a state which a custom node overwrites before that.
- `in_place` says that an output takes an input's buffer. The graph keeps its meaning: the input is copied first when something else
  still reads it. A chain of such nodes that ends in an output of the graph works in the caller's buffer from the start, and when the
  caller gives the same buffer for the input and the output, nothing is copied.
- A custom node's CUDA side is source text with an entry function, or a `launch` of the caller's own.
- `CudaGraphCache` is for graphs that differ little: an ONNX step with the same operators on the same types is rendered once.
  `$NFCUOP_CUDA_CACHE` keeps compiled programs between runs.

## Matrix products on tensor cores

`TensorCoreMatMul` multiplies Float32 matrices with `mma`, in one of four formats. Its reference evaluation is the model in
`lib/cuda/nfcxx_tensor_core.h`, chained as the kernel chains it, so the interpreter gives the GPU's result bit by bit (Blackwell).
2048 x 2048 on an RTX 5050, against the `MatMul` that `render_cuda` writes (a reduction per output):

| | nvcc | nfcxx |
| --- | --- | --- |
| MatMul, Float32 | 26.0 ms | 43.6 ms |
| f16 | 4.6 ms | 5.1 ms |
| bf16 | 4.4 ms | 6.1 ms |
| tf32 | 5.8 ms | 7.0 ms |
| tf32x2 (each operand in two tf32 parts, three products) | 19.4 ms | 22.1 ms |

`use_tensor_cores(graph, outputs, feeds, tolerance)` runs the model on sample inputs and gives each MatMul the cheapest format whose
error is within the tolerance. It needs no GPU.

An example of what it is for: InstantGS's camera transform, a product of [N, 4] points and [4, 3 x views] matrices. The distance
of the projected centre from the exact one, over 8858 projections of playroom's points that are in the frame (1264 x 832):

| | median | worst |
| --- | --- | --- |
| Float32 | 2.6e-5 px | 1.6e-4 px |
| bf16 | 1.45 px | 9.9 px |
| f16, tf32 | 0.19 px | 1.35 px |
| tf32x2 | 3.5e-5 px | 3.0e-4 px |

The 16-bit formats and tf32 are not usable there; tf32x2 is. (This is the model's answer. The trainer does not use it.)

## InstantGS's training step as a graph

An experiment outside the repository: the launch list of each step becomes a graph, a node `instantgs::<kernel>` for each launch, its
buffers as values with a version per write, and the loss either the hand-written kernel or about 185 ONNX operators for each view
(the gradient of `tests/uop/cuda/ssim.hpp`). Playroom, 999 steps, RTX 5050, three runs each:

| | training | SSIM |
| --- | --- | --- |
| InstantGS as it is (one CUDA graph a step) | 1.57 - 1.58 s | 0.9131 - 0.9132 |
| every kernel a custom node | 1.60 - 1.63 s | 0.9131 - 0.9133 |
| and the loss as ONNX operators, nvcc | 2.19 - 2.22 s | 0.9130 - 0.9134 |
| and the loss as ONNX operators, nfcxx | 2.27 - 2.29 s | 0.9132 - 0.9134 |

- The loss's gradient differs from the hand-written kernel's by 1e-4 (relative L2), at every resolution and batch size of the run.
- 0.7 s of the last two rows is building: 73 graphs (the step's structure depends on what is cached and on the views), 9 ms each. The
  rest of the difference is the loss kernel, 1.8 times the hand-written one's time.

## On Vulkan

With `NFCXX_CUDA_TARGET=vulkan` the graph runs through docs/notes/cuda-vulkan.md, on the Radeon too. The same training step there
(playroom, 999 steps, Radeon 8060S, 3 runs each; the machine was otherwise idle):

| | training | SSIM |
| --- | --- | --- |
| InstantGS as it is | 3.73 - 3.78 s | 0.9130 - 0.9131 |
| every kernel a custom node | 3.62 - 3.71 s | 0.9096 - 0.9132 |
| and the loss as ONNX operators | 4.23 - 4.31 s | 0.9121 - 0.9132 |

The loss's gradient agrees with the hand-written kernel's as on CUDA (1e-4). About one run in fifteen ends lower than the others, the
trainer without a graph as well (0.9123 on the RTX). In 7 more runs of each on the Radeon the three were alike: 0.9128 to 0.9135.

A program that finds buffers by the addresses in a kernel's arguments must not guess what an address looks like: NVIDIA's Vulkan
addresses may be below 4 GB, and AMD's have their top bits set. `cudaPointerGetAttributes` knows.

## Not there

- Symbolic sizes on the GPU: a graph is bound first.
- Gradients through custom operators.
- `TensorCoreMatMul` for batches of matrices, for 8-bit formats and in `render_cuda` itself; a Vulkan version (cooperative matrices): the Vulkan target refuses it.
- The model's numbers for GPUs before Blackwell are in `nfcxx_tensor_core.h` from the paper, unchecked.
