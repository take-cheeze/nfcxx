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

- **Matmul** (`matmul[simd]`; `MetalOptions::matmul`): a Float32 `ReduceSum` of a product that is a matmul (M at least 4, N at least
  16, K at least 8, any batch, either operand transposed). A threadgroup is one SIMD-group that computes up to 4 x 4 tiles of
  8 x 8 with `simdgroup_float8x8` products. Whole tiles are loaded from the buffers, partial ones at the edges through
  threadgroup memory padded with zeros.
- **Reductions** of Float32 along one axis of at least 64 elements use a SIMD-group per output (`[sg]`).
- **Float16 operands** (`MetalOptions::fp16`, off by default): the products are `half` tiles added into Float32 sums
  (`matmul[simd fp16]`). A node that only products read is stored in 16 bits (`[h]`); another operand gets a 16-bit copy when at least
  16 rows or columns read it (256 for an input), written by the operand's own kernel when it has one. A product with one operand
  left in Float32 is `matmul[simd fp16/32]`. `half_inputs` names inputs the caller gives in Float16 (weights), which need no copy.
  Everything else stays Float32.
- Intel's paths of `render_opencl` (`[t16]`, `[col]`, `[row]`, flash attention) are not used.
- Metal has no double: `Expm1` and `Log1p` are helpers in float, and `Atan2` is Metal's.

Refused with `Error`: Float64, symbolic shapes, a kernel of more than 31 buffers, a node of 2^32 elements or more.

## Results against the interpreter

The kernels are compiled without fast math and without contraction, so `+ - * /` and `sqrt` give the interpreter's bits. The
exceptions: subnormal numbers, which a GPU may flush to zero; matmuls and `[sg]` sums, which add in another order (2e-6 in the
tests); and the other Float32 functions, which are Metal's (1e-5 in the tests).

With `fp16`, operands are rounded to 11 bits and are infinite from 65520. The tests allow 2e-3; random matrices gave 2e-4 to 4e-4.

## Runtime

The runtime calls the Objective-C runtime through `dlopen` (`nfcuop_objc.hpp`), so the library is plain C++, links against no
framework and builds on Linux, where `metal_available` is false. It needs a GPU of family Apple7 (M1) or later, for the
SIMD-group matrices. Buffers are in shared memory and kept between runs.

## Measured (Apple M4, macOS 26.5)

GPU time of an N x N matmul, all its kernels, median of 20 (`tests/uop/metal/run.sh bench`):

| N | fp32 | fp16, inputs copied | fp16, half inputs |
| --- | --- | --- | --- |
| 1024 | 1.14 ms | 1.13 ms | 0.93 ms |
| 2048 | 9.6 ms (1.8 TFLOPS) | 7.9 ms (2.2) | 6.9 ms (2.5) |
| 4096 | 73 ms (1.9) | 59 ms (2.3) | 53 ms (2.6) |

At 512 the times vary by more than the modes differ. Three ways to use Float16 were compared, at N = 2048 with Float16 inputs:

| products | sums | time | largest error, relative to the largest element |
| --- | --- | --- | --- |
| `float` tiles, converted from `half` storage | Float32 | 12.9 ms | 3e-4 |
| `half` tiles | Float16 | 5.8 ms | 1.7e-2, and it grows with K |
| `half` tiles | Float32 (used) | 6.5 ms | 3e-4 |

The last is an overload of `simdgroup_multiply_accumulate` whose operands and sums have different types. It was run on macOS 26 only;
where the system's Metal compiler lacks it, `MetalModule::build` throws with the compiler's message.
