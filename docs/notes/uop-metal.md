# nfcuop on Metal

`render_metal` (`lib/uop/nfcuop_metal.hpp`) turns UOp roots into one Metal Shading Language program; `MetalModule` compiles it from
source with the Metal framework and runs it on the GPU. No Xcode and no `metal` tool are needed. Tests: `tests/uop/metal/run.sh`
(`bench` times matmuls).

```cpp
nfcuop::MetalProgram p = nfcuop::render_metal({root});
std::vector<nfcuop::Array> out = nfcuop::MetalModule::build(p)->run({{"x", x}});
```

## Rendering

The program is `render_opencl`'s ([uop-opencl.md](uop-opencl.md)) in Metal's language, from the same code in `nfcuop_cgen.cpp`: the
same choice of stored nodes, element expressions and arena plan, one kernel per stored node. Buffers: inputs, outputs, arena.

- **Matmul** (`matmul[simd]`; `MetalOptions::matmul`): a Float32 `ReduceSum` of a product that is a matmul (M and N at least 4, K at
  least 8, any batch, either operand transposed), as `simdgroup_float8x8` products. A threadgroup of up to 2 x 2 SIMD-groups computes a
  block of up to 64 x 64 (32 x 32 when M or N is at most 32). Per 8 or 16 steps of K its threads copy the block's part of both operands
  into threadgroup memory, zeros past the edges, and the SIMD-groups multiply from there. With M or N at most 8 a threadgroup is one
  SIMD-group that loads its tiles from the buffers. `NFCUOP_METAL_NO_PACK=1` does that for all.
- **Matrix by vector** (M or N is 1, the other at least 32): a kernel of its own, four results a lane, or a dot product per result when the
  matrix is contiguous along K.
- **Softmax** (`[row]`): the maximum, the sum and the division of a row of at least 64 are one kernel, a SIMD-group per row.
- **Attention** (`flash[simd]`): `softmax(f(Q @ K^T)) @ V`, where `f` is elementwise (a scale, a mask) and nothing else reads the scores or
  the probabilities, is one kernel that stores neither. A SIMD-group takes 8 rows of Q; up to 8 of them share a block of 32 keys of K and V in
  threadgroup memory. The sums and products so far are rescaled when a row's maximum rises. At most 128 wide, at least 2 queries and
  64 keys. `NFCUOP_METAL_NO_FLASH=1` turns it off.
- An output that is a reshape of a stored node is that node's buffer; no kernel copies it.
- **Reductions** of Float32 along one axis of at least 64 elements use a SIMD-group per output (`[sg]`).
- **Float16 operands** (`MetalOptions::fp16`, off by default): the products are `half` tiles added into Float32 sums
  (`matmul[simd fp16]`). A node that only products read is stored in 16 bits (`[h]`); another operand gets a 16-bit copy when at least
  16 rows or columns read it (256 for an input), written by the operand's own kernel when it has one. A product with one operand
  left in Float32 is `matmul[simd fp16/32]`. `half_inputs` names inputs the caller gives in Float16 (weights), which need no copy.
  Everything else stays Float32.
- Intel's paths of `render_opencl` (`[t16]`, `[col]`) are not used.
- Metal has no double: `Expm1` and `Log1p` are helpers in float, and `Atan2` is Metal's.

Refused with `Error`: Float64, symbolic shapes, a kernel of more than 31 buffers, a node of 2^32 elements or more.

## Results against the interpreter

The kernels are compiled without fast math and without contraction, so `+ - * /` and `sqrt` give the interpreter's bits. The
exceptions: subnormal numbers, which a GPU may flush to zero; matmuls and the sums of `[sg]` and `[row]`, which round otherwise (2e-6 in the
tests); fused attention, which divides at the end (1e-5); and the other Float32 functions, which are Metal's (1e-5 in the tests).

With `fp16`, operands are rounded to 11 bits and are infinite from 65520. The tests allow 2e-3; random matrices gave 2e-4 to 4e-4.

## Runtime

The runtime calls the Objective-C runtime through `dlopen` (`nfcuop_objc.hpp`), so the library is plain C++, links against no
framework and builds on Linux, where `metal_available` is false. It needs a GPU of family Apple7 (M1) or later, for the
SIMD-group matrices. Buffers are in shared memory and kept between runs.

**State and weights stay on the device**, as with `ANEModule`. `MetalModule::build(program, {{"cache", 1}})` makes output 1 the value of the
input `cache` in the next run: the two buffers change places after each run, and nothing is copied. A state starts as zeros. `write` sets an
input once for all later runs (weights), `read` gives its value now. In `run_raw` a null input keeps its value and a null output is not
copied. A step with weights of 16 MB and a cache of 8 MB takes 0.51 ms, and 1.27 ms if the host gives and takes them each time
(`tests/uop/metal/run.sh bench`).

## Measured (Apple M4, macOS 26.5)

GPU time of an N x N matmul, all its kernels, median of 20 (`tests/uop/metal/run.sh bench`):

| N | fp32 | fp16, inputs copied | fp16, half inputs |
| --- | --- | --- | --- |
| 1024 | 1.38 ms | 1.33 ms | 0.79 ms |
| 2048 | 5.5 ms (3.1 TFLOPS) | 5.5 ms (3.1) | 5.0 ms (3.5) |
| 4096 | 43.7 ms (3.1) | 41.8 ms (3.3) | 39.4 ms (3.5) |

### Beside Apple's libraries and MLX

`tests/uop/metal/stock.sh` (M4, macOS 26.5, MLX 0.33): wall time in ms with the inputs on the device, the median of three runs of the
script, each a median of 40. Each cell is fp32 / fp16; nfcuop's outputs are Float32 in both.

| | nfcuop | MPSMatrix | MPSGraph | MLX | Accelerate (CPU) |
| --- | --- | --- | --- | --- | --- |
| matmul 512 x 512 x 512 | 0.46 / 0.47 | 0.46 / 0.46 | 0.46 / 0.41 | 0.37 / 0.33 | 0.15 |
| matmul 1024 x 1024 x 1024 | 1.63 / 0.80 | 1.54 / 0.78 | 1.12 / 0.76 | 0.83 / 0.78 | 1.15 |
| matmul 2048 x 2048 x 2048 | 5.70 / 5.21 | 5.21 / 4.79 | 5.19 / 5.74 | 5.29 / 4.88 | 9.16 |
| matmul 4096 x 4096 x 4096 | 44.0 / 39.6 | 40.1 / 36.4 | 40.1 / 49.9 | 42.0 / 37.5 | 74.8 |
| matmul 1 x 4096 x 4096 | 0.80 / 0.48 | 0.81 / 0.54 | 0.78 / 0.52 | 0.80 / 0.48 | 0.98 |
| matmul 32 x 2048 x 4096 | 0.60 / 0.59 | 0.53 / 0.38 | 0.52 / 0.37 | 0.50 / 0.36 | 1.54 |
| 256 matmuls of 64 x 64 x 64 | 0.30 / 0.22 | | 0.29 / 0.20 | 0.30 / 0.22 | |
| attention, 12 heads, 1024 tokens, 64 | 1.63 / 1.49 | | 1.52 / 2.79 | 1.40 / 1.21 | |
| softmax 4096 x 1024 | 0.52 / 0.43 | | 0.52 / 0.35 | 0.51 / 0.34 | |
| elementwise 2048 x 2048 | 0.66 / 0.50 | | 0.67 / 0.43 | 0.67 / 0.42 | |
| sum of rows 4096 x 4096 | 0.79 / 0.54 | | 0.80 / 0.48 | 0.77 / 0.46 | |

- Large matmuls take some 10% longer than MPSMatrix's; before the operands went through threadgroup memory it was 1.7 times (69.5 ms at 4096). Loading a
  tile from the buffers in each SIMD-group reads every operand element once per 32 rows or columns of the result, and a block once per 64.
- Attention takes 16% (fp32) and 23% (fp16) longer than `mx.fast.scaled_dot_product_attention`; in kernels of its own it took 4.17 / 3.50. MLX's ops one by
  one take 3.49 / 2.10.
- The largest gap left is 32 rows with Float16 operands, 1.6 times MPS's.
- Blocks of 128 x 128 over 4 x 4 SIMD-groups were slower (11.4 ms at 2048), and so were 96 x 96 and 64 x 128. Padding the rows in threadgroup memory
  changed nothing.
- Times below 1 ms vary by some 20% from run to run.
- The Float32 products of all of them are the same to the last bit where they have more than one row (MLX's but for 512): each adds along k
  in order, with fused multiply-adds, as a plain loop with `fmaf` does.

At 512 the times vary by more than the modes differ. Three ways to use Float16 were compared, at N = 2048 with Float16 inputs:

| products | sums | time | largest error, relative to the largest element |
| --- | --- | --- | --- |
| `float` tiles, converted from `half` storage | Float32 | 12.9 ms | 3e-4 |
| `half` tiles | Float16 | 5.8 ms | 1.7e-2, and it grows with K |
| `half` tiles | Float32 (used) | 6.5 ms | 3e-4 |

The last is an overload of `simdgroup_multiply_accumulate` whose operands and sums have different types. It was run on macOS 26 only;
where the system's Metal compiler lacks it, `MetalModule::build` throws with the compiler's message.
