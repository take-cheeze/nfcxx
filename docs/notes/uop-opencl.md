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
- A Float32 Permute that moves the source's contiguous axis away from the last (a transpose, `[t16]`) gives each work-item 16
  consecutive elements of the last axis, stored with one `vstore16`, and lets adjacent lanes take adjacent elements of the
  source's contiguous axis, so each load of a sub-group reads one line. The axis with fewer 16-wide tiles is walked
  innermost. The stored [1536, 8960] weight transposes went from 0.72 to 0.38 ms (about 290 GB/s).

## Matrix products on DPAS

With `OpenCLOptions::xmx` set and a device that has `cl_intel_subgroup_matrix_multiply_accumulate_tf32`, `match_matmul` finds
`ut::matmul`'s pattern in a Float32 ReduceSum over a Mul of two views. That needs one reduced axis K, one axis that only the
first operand varies along (M), and one that only the second varies along (N). Other axes are batch axes, at the operands' own
strides; a stride of 0 covers a key head shared by a group of query heads. When an operand has several M-only (or N-only)
axes, the longest one is M and the rest are batch. The product needs M >= 8, N >= 16 and K >= 8.

`OpenCLOptions::matmul` picks the operands' precision; the accumulation is Float32 in each:

- `TF32` (the default, `matmul[xmx]`): `intel_sub_group_tf32_tf32_matrix_mad_k8`, 8 x 16 x 8 per instruction. The hardware
  appears to truncate the fp32 mantissa rather than round it: its error is 4x fp16's.
- `FP16` (`matmul[xmx fp16]`): `intel_sub_group_f16_f16_matrix_mad_k16`, 8 x 16 x 16; the operands are rounded to nearest even
  as they are loaded. The most accurate of the three here and the fastest, but an operand above 65504 becomes infinite.
- `BF16` (`matmul[xmx bf16]`): `intel_sub_group_bf16_bf16_matrix_mad_k16`, Float32's range with a 7-bit mantissa; the
  conversion is `intel_convert_bfloat16_as_ushort` where `cl_intel_bfloat16_conversions` is (in software it halved the speed).

The graph stays Float32: the operands are converted in registers. A sub-group computes TM x TN tiles of C, a work-group
WGM x WGN sub-groups: 4 x 2 and 1 x 4 for tf32 (32 x 128 of C per work-group, 128 registers), 4 x 4 and 2 x 2 for the 16-bit
precisions (64 x 128). Those need 256 registers per thread, which is an option of the whole program, and the other kernels
were 3-4 ms slower in that mode, so the large-tile kernels are a second program (`OpenCLProgram::source256`,
`OpenCLKernel::grf256`). `NFCUOP_OPENCL_GEMM=TM,TN,WGM,WGN` overrides the tiles. On the layer's 2048 x 8960 x 1536 products,
tf32 stays at about 22.5 TFLOPS with any tile; 16-bit goes from 15.5 (4 x 2) to 25.7 TFLOPS. Converting at load time without
the larger tiles was no faster than tf32: the kernel is bound by its loads, not by DPAS.

The loads are 2D block reads (`cl_intel_subgroup_2d_block_io`, `[2d A B]` in the label) when A is contiguous along K and B
along N, which is the usual case after the stored transposes below. One message reads a whole tile into the DPAS layout, and
reads past the matrix's edges give zero, so the K tail needs no mask. As probed, with the coordinate (column, row):
`32b_8r8x1c` gives element i = [2i + l/8][l%8] (the tf32 A tile), `32b_8r16x1c` gives element i = [i][l] (the 16-bit A tile
and the tf32 B tile) and `32b_16r16x1c` gives element j = [j][l] (the 16-bit B tile). A read needs a 64-byte aligned base (the
view's offset and batch strides in multiples of 16 floats) and a pitch that is a multiple of 16 bytes, at least 64. Other
operands are gathered lane by lane, with the row and column indices clamped. With 16-bit operands, A contiguous along M
(`[2d A^T]`) is read with `intel_sub_group_2d_block_read_transpose_32b_16r8x1c`, which gives lane = row and element = column
of a 16 x 8 block: lane = k and element = m, the k16 A layout. The lanes' layouts, as probed on the B60:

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
With 16-bit operands A^T is read by the transposed block read above instead, at least as fast as the copy, and the
attention gradients `P^T @ dO` (N = 128, never copied) went from 7.5 to 10-13 TFLOPS. The same read for B^T (two per tile)
ran the 2048 x 8960 x 1536 projections at 13 TFLOPS against 26 with the copy, so B is still copied.

With 16-bit precisions, a stored Float32 node that only those products read, each as an operand that a 16-bit 2D block read
can load, is stored in 16 bits (`[h]` on its kernel; `[h A B C]` on a product for its 16-bit operands and result). Its
producer rounds it as it stores it (an elementwise kernel, a reduction, a `[t16]` transpose or a product), and the product
loads it with `intel_sub_group_2d_block_read_16b_8r16x1c` (A) and `intel_sub_group_2d_block_read_transform_16b_16r16x1c`
(B, whose VNNI transform packs rows 2j and 2j + 1 of a column into element j), with no conversion. The products rounded
their operands the same way as they loaded them, so the outputs are the same bits. The conversion, not the memory, was what
held the kernel back: the 2048 x 8960 x 1536 projections went from 26 to 40 TFLOPS and the 2048 x 1536 x 8960 one from 34
to 50. Outputs, inputs and nodes that another kernel reads stay Float32. `NFCUOP_OPENCL_NO_HALF=1` turns it off.

Tried and dropped: prefetching the next tiles (`intel_sub_group_2d_block_prefetch_*`, 1 to 8 steps ahead, every sub-group
its own tiles) made the products 1.5-2x slower, with and without the 16-bit storage. Unrolling K by two steps, with both steps' loads issued first, spilled registers at 128 GRF and halved the
throughput. With `-cl-intel-256-GRF-per-thread` (set through `NFCUOP_OPENCL_FLAGS`) it was still slower than one step.

## Results (Arc Pro B60, one Qwen2.5-1.5B layer, B1 x T2048, fp32 graph)

`tests/uop/opencl/bench_onnx.cpp` runs an ONNX model with and without XMX, lists the slowest kernels, and compares the outputs
with reference files (`dir/in/<input>.bin`, `dir/ref/<output>.bin`, raw). `BENCH_C=1` adds the C back end on the same inputs.

| | forward | backward | relative L2 error vs OpenVINO (max over outputs) |
|---|---|---|---|
| nfcuop OpenCL, XMX fp16 | 14.1 ms | 36.2 ms | 4.7e-4 / 1.1e-3 |
| nfcuop OpenCL, XMX bf16 | 14.1 ms | 36.2 ms | 3.7e-3 / 8.4e-3 |
| nfcuop OpenCL, XMX tf32 | 18.7 ms | 44.6 ms | 1.95e-3 / 6.1e-3 |
| nfcuop OpenCL, no XMX | 1284 ms | 4387 ms | 1.4e-6 / 4.1e-6 |
| OpenVINO GPU, fp32 | 23.0 ms | 63.6 ms | |
| tinygrad CL + XMX (tf32, onnxsim) | 24.3 ms | 51.3 ms | |

The program build (with the driver's cache cold) takes about 2 s forward and 9 s backward for the 16-bit precisions. The
slowest products left are the attention gradients `P^T @ dO` (10-13 TFLOPS with 16 bits, 7 with tf32). The products now
take less than half of the layer: the rest is the unfused attention scores, Float32 elementwise kernels over
[2, 6, 2048, 2048] at 1.6-2.5 ms each.

## Device selection

The default is the first GPU of a platform whose name contains "Intel". Environment variables override it:
`NFCUOP_OPENCL_LIB` (default `libOpenCL.so.1`), `NFCUOP_OPENCL_PLATFORM` and `NFCUOP_OPENCL_DEVICE` (an index). On a machine
with several Level Zero cards, `ZE_AFFINITY_MASK=<n>` limits the driver to one. `NFCUOP_OPENCL_FLAGS` replaces the build options
(`-cl-std=CL2.0 -cl-fp32-correctly-rounded-divide-sqrt`).

## Not yet

- A 16-bit copy beside the Float32 one for a product's operand that other kernels also read, or that is an input (the
  backward pass's six products still at 25-34 TFLOPS, about 7.8 ms): the producer could store both, an input be converted.
- B contiguous along K (and tf32's A contiguous along M) without a copy: a shuffle after a block read, or staging in local
  memory.
- Fusing the attention scores' scale, mask, exp and division into the products around them (flash attention).
- A root that is a reshape of a stored node still copies it in its own kernel.
