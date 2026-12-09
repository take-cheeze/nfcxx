# nfcuop on OpenCL, with DPAS (XMX) matrix products

`render_opencl` (lib/uop/nfcuop_opencl.hpp) turns UOp roots into one OpenCL C program; `OpenCLModule` builds it on a GPU (the
OpenCL library is opened with dlopen, so nothing links against it) and runs it. Tests: `tests/uop/opencl/run.sh`.

## Rendering

The program is render_c's: the same choice of stored nodes (`real_`), the same element expressions and the same arena plan.
Only the loop nest differs. Each stored node is a kernel with one work-item per element (the flat index decomposed into the
node's axes), and the intermediates are slots of one arena buffer, 64-byte aligned for the 2D block reads. Buffers are in this
order: inputs, outputs, arena. Float32 math calls the float functions (`rint` stands in for `nearbyint`), and `FP_CONTRACT` is
off. Except for the two cases below, a program gives the interpreter's bits.

Two differences from render_c:

- A shared movement op (an operand broadcast to [M, K, N] that two products read) stores the node under it, not the
  broadcast. The broadcast can be thousands of times larger: a layer's MLP would have needed 113 GB.
- A Float32 reduction along one axis of at least 64 elements uses a sub-group of 16 per output. The lanes sit 16 apart along
  the axis, so adjacent lanes read adjacent addresses when the axis is the contiguous one, and `sub_group_reduce_*` combines
  them (`[sg]` in the kernel's label). The sum is then 16 partial sums, not the interpreter's order. The max skips NaN like
  `nfc_max_f32`. On the B60, the softmax max and sum over [2, 6, 2048, 2048] took 1.95 ms each as a serial walk per row
(about 50 GB/s) and take 0.45 ms and 0.38 ms this way (about 220-265 GB/s).

## Matrix products on DPAS

With `OpenCLOptions::xmx` set and a device that has `cl_intel_subgroup_matrix_multiply_accumulate_tf32`, `match_matmul` finds
`ut::matmul`'s pattern in a Float32 ReduceSum over a Mul of two views. That needs one reduced axis K, one axis that only the
first operand varies along (M), and one that only the second varies along (N). Other axes are batch axes, at the operands' own
strides; a stride of 0 covers a key head shared by a group of query heads. When an operand has several M-only (or N-only)
axes, the longest one is M and the rest are batch. The product needs M >= 8, N >= 16 and K >= 8.

The kernel (`matmul[xmx]` in the labels) runs tf32 DPAS: `intel_sub_group_tf32_tf32_matrix_mad_k8`, an 8 x 16 x 8 tile per
sub-group of 16. A work-group is 4 sub-groups along N. Each sub-group holds 32 x 32 of C as 4 x 2 `float8` accumulators and
steps K by 8. The lanes' layouts, as probed on the B60:

| operand | type | element | holds |
|---|---|---|---|
| A (tf32) | `float4` | i | A[2i + lane/8][lane%8] |
| B (tf32) | `float8` | j | B[j][lane] |
| C | `float8` | i | C[i][lane] |
| A (fp16/bf16, k16) | `short8` | i | A[i][lane] |
| B (fp16/bf16, k16) | `int8` | j | B[2j][lane], B[2j+1][lane] |

The kernel clamps row and column indices at the M and N edges, zeroes A past the K edge, and stores only inside C.

An operand that is not a strided view (heads merged by a reshape after a permute) is stored where the chain stops being one,
then the match is tried again. The operands' base nodes are always stored.

B contiguous along K (x @ w^T) runs at about half the speed of B contiguous along N. Each lane's column is then 8 gathers, or one
`intel_sub_group_2d_block_read_transpose_32b_16r8x1c` (`[2d]`, used when the view allows it), which helped only a little. So
when M >= 256, the program stores the permuted weight once and reads that. The copy reads and writes the operand once, while
the product reads it M / 32 times. The same rule stores a^T when A is contiguous along M and N >= 256. Below 256 the copy costs
more than it saves: for the [T, T] attention probabilities against a 128-wide head, it costs 3 ms against a 1.5 ms gain.

Tried and dropped: unrolling K by two steps, with both steps' loads issued first, spilled registers at 128 GRF and halved the
throughput. With `-cl-intel-256-GRF-per-thread` (set through `NFCUOP_OPENCL_FLAGS`) it was still slower than one step.

## Results (Arc Pro B60, one Qwen2.5-1.5B layer, B1 x T2048, fp32 graph)

`tests/uop/opencl/bench_onnx.cpp` runs an ONNX model with and without XMX, lists the slowest kernels, and compares the outputs
with reference files (`dir/in/<input>.bin`, `dir/ref/<output>.bin`, raw). `BENCH_C=1` adds the C back end on the same inputs.

| | forward | backward |
|---|---|---|
| nfcuop OpenCL, XMX (tf32) | 21.2 ms | 49.7 ms |
| nfcuop OpenCL, no XMX | 1284 ms | 4387 ms |
| OpenVINO GPU, fp32 | 23.0 ms | 63.6 ms |
| tinygrad CL + XMX (tf32, onnxsim) | 24.3 ms | 51.3 ms |

The relative L2 error against OpenVINO is 1.95e-3 forward and at most 6e-3 backward with XMX (tf32 operands, a 10-bit
mantissa), and at most 4e-6 without XMX. The large products run at 19-20 TFLOPS. The ones left at 5-7 TFLOPS are a^T @ b with
A contiguous along M and N = 128: the attention gradients `P^T @ dO`, about 2 ms each.

## Device selection

The default is the first GPU of a platform whose name contains "Intel". Environment variables override it:
`NFCUOP_OPENCL_LIB` (default `libOpenCL.so.1`), `NFCUOP_OPENCL_PLATFORM` and `NFCUOP_OPENCL_DEVICE` (an index). On a machine
with several Level Zero cards, `ZE_AFFINITY_MASK=<n>` limits the driver to one. `NFCUOP_OPENCL_FLAGS` replaces the build options
(`-cl-std=CL2.0 -cl-fp32-correctly-rounded-divide-sqrt`).

## Not yet

- fp16/bf16 products: the DPAS layouts above are verified, but nfcuop has no Float16 dtype.
- A contiguous along M without a copy: a shuffle after a block read, or staging in local memory.
- A root that is a reshape of a stored node still copies it in its own kernel.
