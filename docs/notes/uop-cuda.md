# nfcuop on CUDA

`render_cuda` (lib/uop/nfcuop_cuda.hpp) turns UOp roots into one `.cu` file; `CudaModule` compiles it with nfcxx (or nvcc), links
it with libcudart, loads it with dlopen and runs it. Tests: `tests/uop/cuda/run.sh`.

| Variable | Meaning | Default |
| --- | --- | --- |
| `NFCUOP_CUDA_CC` | a compiler that takes nvcc's flags | `$NFCXX_ROOT/scripts/nfcxx-cuda` |
| `CUDA_HOME` | the toolkit | `/usr/local/cuda` |
| `NFCUOP_CUDA_ARCH` | `sm_NN` | the GPU's |
| `NFCXX_CUDA_TARGET` | `vulkan`: the programs run on a Vulkan device (`NFCXX_VK_DEVICE`), compiled by `$NFCXX_ROOT/nfcxx` | CUDA |
| `NFCUOP_CUDA_CACHE` | a directory that keeps the compiled programs | none |

`run()` takes and returns host arrays; `run_buffers()` launches the kernels on the caller's device pointers and stream, so a
program can be a step of an application that has its tensors on the GPU. Inputs and outputs can be fp16
(`CudaOptions::half_inputs`, `half_outputs`): the graph stays Float32 and the kernels convert as they load and store.

## Rendering

The renderer is render_c's, as for OpenCL (docs/notes/uop-opencl.md): the same element expressions and the same arena plan. The
kernels are CUDA's own:

- **Fusion.** Elementwise nodes of one shape that read each other, or a common buffer, at their own element are one kernel. What
  only the kernel itself reads is a value in a register, not a buffer. A node of at most 8 operations on at most 2 buffers is
  computed again where it is read.
- **Outputs stored in place.** An output that is a Reshape or Permute of a node is stored by the node's kernel, at the permuted
  address; it has no copy kernel.
- **Shared loads.** A kernel loads each element once. Indices are kept as a base plus a constant, so the taps of a stencil that
  name the same element are the same text. The zero padding is a condition on the load; when what is computed from the loads is 0
  if they are, the condition is not tested again.
- **Runs** (`[run 8]`). When neighbours load the same elements, a thread computes 8 rows of a column: a 3 x 3 stencil then loads
  3.75 elements per output, not 9. Only when the number of rows is a multiple of 8, and a third of the loads is saved.
- **Stages** (`[stage of k nodes]`). A stencil over computed values (a kernel that reads another's results at constant offsets of
  at most 4 in the last two axes, and is their only reader) computes them itself: a block of 128 threads computes the values for
  32 x 32 elements in shared memory, waits at a barrier, then computes its own elements, the ones whose neighbours are there. The
  elements at the edge are computed by two blocks; nothing goes through the GPU's memory.
- **Reductions.** A Float32 reduction along the contiguous axis, at least 64 long, has a warp per output (`[warp]`), and so has a
  softmax's row with its reductions (`[row k]`). Any other reduction is a loop in one thread per output.

The program is compiled without contraction, so everything but the warps' sums (32 partial sums) and the functions (exp2, log2,
sin, ...) gives the interpreter's bits. `CudaToolchain::fast` compiles it with `-use_fast_math`.

## The pilot: InstantGS's SSIM loss

`tests/uop/cuda/ssim.hpp` writes the gradient of InstantGS's image loss (SSIM, L1, L2) as a graph of about 40 lines, on the
trainer's own buffers: fp16 images in pairs of rows, 8-bit targets. It becomes one kernel. On an RTX 5050 (sm_120), one
1264 x 832 image, against the trainer's hand-written kernel (compiled by nvcc: 85 us):

| | nvcc | nfcxx |
| --- | --- | --- |
| two kernels, three Float32 images between them | 400 us | 707 us |
| one kernel with a stage and runs, blocks of 32 x 64 | 271 us | 539 us |
| one condition per loaded element, a separable window | 169 us | 222 us |
| blocks of 32 x 32 | 147 us | 199 us |

The gradients differ by 8e-5 (relative L2): the hand-written kernel uses an approximate reciprocal and fused multiply-adds. What
it does that the renderer does not: a warp walks down a strip, passes the neighbours along the row with shuffles, and keeps the
rows above in registers, so it computes almost nothing twice. Other block shapes were slower with both compilers (16 x 32, 24 x 32,
48 x 32, 64 x 32, 16 x 64 and 32 x 64, and runs of 4 and 16).

## Not there

- Matrix products: a matmul is a reduction per output, correct but slow. The tensor cores' product is a custom operator
  (docs/notes/uop-custom-ops.md).
- With nfcxx, the Float64 functions other than sqrt (its device headers have the Float32 ones); nvcc has them all.
- Symbolic sizes; more than one stage in a kernel.
