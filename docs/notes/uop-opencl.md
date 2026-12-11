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
- An elementwise node that up to 3 kernels read element for element (an elementwise op of its shape, or a reduction over
  it, never through a movement op) is recomputed in each of them instead of stored, when it is at most 8 operations on
  stored nodes. A softmax's `x + mask` and `exp(x - max)` then have no kernel of their own: the max, the sum and the
  division each read the scores. The operations are the same, so the bits are too.
- A Float32 reduction across rows (the axis is not the last, the last is at least 16 long: a bias's gradient) puts its
  lanes on 16 adjacent outputs along the last axis instead (`[col]`); 16 sub-groups of a work-group each take every 16th
  row, and the first adds their partial results in order from local memory. A sub-group per output read 16 lines per load
  (135 GB/s); the [2048, 1536] -> [1536] sums of a layer's backward went from 0.37 to 0.17 ms.
- An elementwise node whose kernel reads reductions along its last axis (of its own rows, at least 64 long) that no other
  kernel reads is one kernel with them (`[row k]`): a sub-group per row runs each reduction's `[sg]` loop, stores its value
  as its own kernel did and keeps it in a register, then the lanes store the row. The row is read again from the cache:
  a softmax read its [2, 6, 2048, 2048] scores from memory three times, now once.
- Attention with 16-bit products (`flash[...]`): a product `P @ V` whose P is a row-fused `E / sum`, with
  `E = exp2((x - max) * c)` and x elementwise over the scores `S = Q @ K^T` (through reshapes only), S and P read by
  nothing else, is one kernel. A sub-group takes 8 rows and walks the keys 32 at a time: S by DPAS (Q's tiles stay in
  registers), x by the graph's own expression, the running row max by a sub-group max, the row sums and the product
  rescaled by E at (old max, new max), and `p = E(x, new max)`, which is already a DPAS A tile (lane = key), into
  `O += p @ V`; O is divided by the sums at the end. This is not the unfused kernels' bits: the division moves to the end
  and the sums run in blocks (`NFCUOP_OPENCL_NO_FLASH=1` keeps the unfused kernels). The forward attention of a layer went
  from 2.4 ms (the scores product, the softmax row and the product with V) to 1.4 ms.
- A row kernel keeps the row value most of its passes read (the scores plus the mask under a softmax, the loaded dP of
  its gradient) in registers when at least two passes read it: it is loaded once into a private array of L / 16 a lane,
  the loops unrolled over it (256 registers past 32). Each pass read the whole row from memory again: the softmax of
  the backward over [2, 6, 2048, 2048] went from 1.94 to 1.24 ms and its gradient's row from 1.68 to 1.15 ms
  (`NFCUOP_OPENCL_NO_ROWCACHE=1` turns it off).
- A 16-bit A contiguous along M (`a^T @ b`, the weight and attention gradients) is read with the transposed 32-bit
  block read: each 32-bit element is a pair of rows, so one read gives two A tiles. Before, such an operand stayed in
  Float32 and was converted per tile.
- A Float32 operand of a 16-bit product that other kernels read as well, or that is an input, gets a 16-bit copy (an
  identity Reshape stored in 16 bits) that the products whose 2D block reads can load read instead. The kernel that
  stores the operand writes the copy beside it (elementwise, reductions, products); an input is converted by a kernel of
  its own. Rounding where the copy is stored is the rounding the product did as it loaded, so the bits do not change. The
  backward pass's products went from 25-35 to 40-51 TFLOPS.

Each kernel picks its index type: 32-bit when its node, the nodes it inlines and the buffers it reads have fewer than 2^31
elements. The index math divides by the sizes, and 64-bit division is emulated: with 64-bit indices (which a program's
[M, K, N] matmul products forced on every kernel) the [2, 6, 2048, 2048] elementwise kernels ran at 180-250 GB/s. A
reshape with literal sizes maps its indices group by group (dimensions with equal products, e.g. [6, 2048] and [12288]),
so a merge is `i2 * 2048 + i3`, not a division per source dimension of the flat index.

## Matrix products on DPAS

With `OpenCLOptions::xmx` set and a device that has `cl_intel_subgroup_matrix_multiply_accumulate_tf32`, `match_matmul` finds
`ut::matmul`'s pattern in a Float32 ReduceSum over a Mul of two views. That needs one reduced axis K, one axis that only the
first operand varies along (M), and one that only the second varies along (N). Other axes are batch axes, at the operands' own
strides; a stride of 0 covers a key head shared by a group of query heads. When an operand has several M-only (or N-only)
axes, the longest one is M and the rest are batch. The product needs M >= 4, N >= 16 and K >= 8 (4: decode attention, whose M is the query heads sharing a key head, 6 or 7 in
Qwen2; DPAS computes 8 rows and the rest are masked).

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
the larger tiles was no faster than tf32: the kernel is bound by its loads, not by DPAS. With 128 rows or fewer (decode, a
row per draw) the 16-bit products take thinner tiles over more work-groups: 1 x 1 and 1 x 4 up to 8 rows, 2 x 1 and 2 x 2 up
to 32, 2 x 1 and 4 x 1 up to 64, 4 x 1 and 4 x 1 up to 128, each within 8% of the best tile per shape over Qwen2 1.5B and 7B
projections and lm_head (`x @ w^T`, w a 16-bit input). At 128 rows q/o_proj went from 42 to 22 us, down_proj from 230 to
144, lm_head from 3.3 to 2.2 ms; at 16 rows the 1.5B projections are within 1.5x of the bandwidth floor.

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

The caller can move that boundary. `OpenCLOptions::half_inputs` names Float32 inputs it gives in 16 bits, in the products'
format (`nfc_model_new2`'s last argument in the C API; the info reports them as float16 or bfloat16): a weight kept on the
card in fp16, half the memory of its Float32 copy (7B's linears: 12 GiB instead of 24). Only 16-bit products may read such an
input, each with a block read; render_opencl refuses it otherwise. Since a weight is usually B^T (`x @ w^T`) and cannot be
copied in 16 bits first without a second 16-bit buffer, B^T is then read with the transposed 32-bit block read over pairs of
k (`intel_sub_group_2d_block_read_transpose_32b_16r8x1c`, `B^T` on the product), no conversion. Against a Float32 weight with
its `[t16]` copy (Qwen2 projections, T = 2048, fp16) the gradients ran 5-17% faster and the forward products 0-26% slower
(the slowest: 18944 -> 3584 forward, 8.1 -> 10.3 ms); all eight projections of a 7B layer together 51.6 -> 49.9 ms, the same
error. `OpenCLOptions::half_outputs` stores outputs in 16 bits, rounded to nearest even (an input given as an output is its
copy, the 16-bit weight from its Float32 master): no other kernel may read them. Host `run()` takes and returns Float32 for
both, rounding and widening on the host. A half input may not also be an output (a model that is the identity of an input
is refused: multiply it by a runtime 1 for a Float32 copy).

Tried and dropped: prefetching the next tiles (`intel_sub_group_2d_block_prefetch_*`, 1 to 8 steps ahead, every sub-group
its own tiles) made the products 1.5-2x slower, with and without the 16-bit storage. Unrolling K by two steps, with both steps' loads issued first, spilled registers at 128 GRF and halved the
throughput. With `-cl-intel-256-GRF-per-thread` (set through `NFCUOP_OPENCL_FLAGS`) it was still slower than one step.

## Results (Arc Pro B60, one Qwen2.5-1.5B layer, B1 x T2048, fp32 graph)

`tests/uop/opencl/bench_onnx.cpp` runs an ONNX model with and without XMX, lists the slowest kernels, and compares the outputs
with reference files (`dir/in/<input>.bin`, `dir/ref/<output>.bin`, raw). `BENCH_C=1` adds the C back end on the same inputs.

| | forward | backward | relative L2 error vs OpenVINO (max over outputs) |
|---|---|---|---|
| nfcuop OpenCL, XMX fp16 | 8.0 ms | 20.8 ms | 4.7e-4 / 1.1e-3 |
| nfcuop OpenCL, XMX bf16 | 7.8 ms | 20.8 ms | 3.7e-3 / 8.4e-3 |
| nfcuop OpenCL, XMX tf32 | 14.4 ms | 38.0 ms | 1.95e-3 / 6.1e-3 |
| nfcuop OpenCL, no XMX | 1284 ms | 4387 ms | 1.4e-6 / 4.1e-6 |
| OpenVINO GPU, fp32 | 23.0 ms | 63.6 ms | |
| tinygrad CL + XMX (tf32, onnxsim) | 24.3 ms | 51.3 ms | |

The program build (with the driver's cache cold) takes about 2 s forward and 9 s backward for the 16-bit precisions. The
slowest products left are the attention gradients `P^T @ dO` (19-21 TFLOPS with 16 bits, with 2 x 4 tiles in 4 x 1
sub-groups for an A read transposed). The backward still stores the attention probabilities (its products read them):
the softmax row (1.2 ms) and its gradient's row (1.15 ms) over [2, 6, 2048, 2048]. A Gather of constant indices in steps
(RoPE's rotate-half) is a strided slice, not a one-hot sum.

## Device selection

The default is the first GPU of a platform whose name contains "Intel". Environment variables override it:
`NFCUOP_OPENCL_LIB` (default `libOpenCL.so.1`), `NFCUOP_OPENCL_PLATFORM` and `NFCUOP_OPENCL_DEVICE` (an index). On a machine
with several Level Zero cards, `ZE_AFFINITY_MASK=<n>` limits the driver to one. `NFCUOP_OPENCL_FLAGS` replaces the build options
(`-cl-std=CL2.0 -cl-fp32-correctly-rounded-divide-sqrt`). `NFCUOP_OPENCL_SPILL=1` prints the bytes each kernel spills
(Intel's `CL_KERNEL_SPILL_MEM_SIZE_INTEL`).

## Device buffers and the C API (training loops)

`OpenCLContext` is one device, context and in-order queue for several modules and the caller's buffers: a training loop keeps
its weights, activations and accumulators on the card and runs graphs on them. `OpenCLModule::build(program, ctx)` allocates
nothing; `run_buffers(in, out)` binds the caller's `cl_mem`s each run, and every module on the context uses one arena, the
context's `scratch`, grown to the largest (they run one at a time on the queue). An output may be given an input's buffer when
each element is computed from the same element of that input only (an accumulator `acc + g`).

`lib/uop/nfcuop_capi.cpp` is the same as a C API (`nfc_ctx_open`, `nfc_alloc` / `nfc_write` / `nfc_read` / `nfc_zero`,
`nfc_model_new(ctx, onnx, len, "fp16")`, `nfc_model_info` as JSON, `nfc_model_run`), built as a shared library by
`tools/nfcuop-capi.sh`; an ONNX initializer is uploaded once and bound by the model. onnxsim's layer-wise trainer
(`--backend nfcuop`) loads it through ctypes. Its gradients are computed unnormalized there: a Dr. GRPO loss divided by
rollouts x max tokens (384000) puts them near 1e-12, below fp16's range, so the head's normalizer is 1 and the optimizer
divides the accumulated gradients.

`nfc_copy_rect` copies a 2D region between buffers (`clEnqueueCopyBufferRect`: rows of bytes at a source and destination
pitch), `nfc_copy_rows` a list of source rows to consecutive destination rows. onnxsim's decode (`pocketrl_rollout.py`)
uses them to append each step's keys and values to its cache column and to fetch fp16 embedding rows, which a Gather would
lower to a one-hot reduction over the vocabulary. `NFCUOP_OPENCL_PROFILE=1` times every kernel of every run (each run
then waits for its kernels) and prints each module's per-run kernel times when the module is freed.

## Not yet

- The weights' 16-bit copies are made on every run (about 0.8 ms of the backward); a training step could keep them.
- B contiguous along K (and tf32's A contiguous along M) without a copy: a shuffle after a block read, or staging in local
  memory.
- Flash attention in the backward pass (recomputing P per block for dV and dS rather than storing it).
- A root that is a reshape of a stored node still copies it in its own kernel.
