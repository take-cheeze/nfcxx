# nfcuop on the Apple Neural Engine, through Core ML

`render_coreml` (`lib/uop/nfcuop_coreml.hpp`) turns UOp roots into a Core ML ML Program (MIL operations in a protobuf written by
hand, no coremltools); `CoreMLModule` compiles it with Core ML and runs it. Tests: `tests/uop/coreml/run.sh` (`bench` times matmuls).

```cpp
nfcuop::CoreMLOptions o;
o.weights["w"] = w;                                         // Vars that are constants of the model
auto m = nfcuop::CoreMLModule::build(nfcuop::render_coreml({root}, o));   // Units::CPUAndANE
std::vector<nfcuop::Array> out = m->run({{"x", x}});
for (const auto& op : m->plan()) ...                        // op.op, op.device: "ANE", "GPU", "CPU"
```

## What runs on the ANE

The ANE has no public instruction set; Core ML is the only documented way to it. So this back end does not generate ANE code: it
generates a program that Core ML compiles for the ANE, and **Core ML decides, per operation, whether the ANE runs it**. `plan()`
(`MLComputePlan`, macOS 14.4) reports the decision. On an M4:

- Small graphs stay on the CPU: 64 x 96 @ 96 x 128 by itself does, 512 x 512 goes to the ANE.
- Seen on the ANE: `matmul`, `add`, `sub`, `mul`, `real_div`, `maximum`, `less`, `greater`, `not_equal`, `select`, `exp2`, `log`,
  `sin`, `atan`, `sqrt`, `round`, `reduce_sum`, `reduce_max`, `reshape`, `transpose`, `tile`, `pad`, `reverse`, `slice_by_size`, `cast`.
- Seen on the CPU inside such graphs: `tan`, `sinh`, `cosh`, `asin`, `acos`, `atanh`, `logical_and`, `logical_xor`, casts to Int32.

## Rendering

- Float32 nodes are Float16 inside (`CoreMLOptions::fp16`), which is what the ANE computes in; inputs and outputs are Float32. With
  `fp16 = false` the program is Float32, for the CPU or the GPU.
- `Expand` writes nothing: the tensor keeps size 1 on the broadcast axes, and Core ML's operations broadcast. A `tile` is written only
  where an operation needs the elements.
- A `ReduceSum` of a `Mul` becomes a `matmul` when every summed axis is in both operands: the axes both have are batch axes, those
  one has are rows or columns.
- Weights are blobs in `weights/weight.bin`, in Float16.
- Rendered: Float32, Int32, Bool, up to 5 dimensions. Refused with `Error`: Int8, Int64, Float64; integer division, shifts and bit
  operations; `Acosh`, `Asinh`, `Atan2`, `Expm1`, `Log1p`; Bool reductions; a graph without an input.
- There is no convolution: a UOp graph has none (`Conv` is lowered to a matmul per kernel position), and it is not recognised back.
  Such a graph renders, but not as the `conv` operation the ANE is built for.

## Results against the interpreter

- Float16: 11 bits, infinity above 65504. The tests allow 1e-2.
- `atan` on the ANE is coarser: up to 0.024 off.
- `Max` and `ReduceMax` over a NaN are unspecified. The interpreter skips NaN; Core ML returns NaN, or -65504 from `reduce_max`.
- Int32 overflow is unspecified: Core ML on the CPU wraps on macOS 26, as the interpreter does, and saturates on macOS 15.
- **`less` with a constant on the left is wrong on the ANE** (macOS 26.5, M4): `less(0, y)` gives `less(y, 0)`. The CPU and the GPU
  are right. The renderer writes `greater(y, 0)` instead. The test runs each operation on the ANE, checks with `plan()` that it did
  run there, and compares every element, which is how this was found.

- The ANE rounds ties away from zero (`round(2.5)` is 3; the interpreter gives 2), and turns a NaN into an infinity. Seen with
  `ANEModule`, where every operation is on the ANE; expect it of Core ML too for what it places there.

## Without Core ML (experimental)

`ANEModule` (`lib/uop/nfcuop_ane.hpp`) gives the same program to the ANE's compiler through macOS's private
`AppleNeuralEngine.framework`. Nothing uses it unless asked:

```cpp
auto m = nfcuop::ANEModule::build(nfcuop::render_coreml({root}, o));   // Error unless all of it can run on the ANE
```

- **Unsupported.** Apple documents none of it, may change it in any update, and refuses programs with private frameworks in the App
  Store. The classes and methods are looked up at run time; if one is missing, `ane_available` is false. Only run on macOS 26.5, M4.
- It is not a lower-level language. The input is MIL text (`CoreMLProgram::text`), and Apple's compiler still chooses tiling,
  scheduling and memory. The register-level format under it is undocumented, and is not used here.
- What it gives: the whole program is on the ANE, small graphs too, or `build` throws; and a call costs less. Refused on the ANE:
  Int32 and Bool inputs and outputs, `Acos`, `Asin`, `Atanh`, `Cosh`, `Sinh`, `Tan`. The results are bit for bit Core ML's where
  Core ML uses the ANE (the matmuls below).
- How: `_ANEInMemoryModelDescriptor` with the text and the weights; `model.mil` and `weights/weight.bin` written to the model's
  `localModelPath`, without which the compiler only answers `InvalidMILProgram`; compile, load; one IOSurface per input and output,
  laid out as `modelAttributes` says (rows are padded); `_ANERequest`; evaluate. The sequence is from the reverse engineering in
  [maderix/ANE](https://github.com/maderix/ANE).
- Multi-input programs work. 150 modules built in one process work too.

| `x @ w`, N | `ANEModule` | Core ML |
| --- | --- | --- |
| 512 | 0.11 ms | 0.17 ms |
| 1024 | 0.32 ms | 0.43 ms |
| 2048 | 1.55 ms (11.1 TFLOPS) | 1.90 ms |

(Evaluation only; Core ML's time includes its handling of the arrays.)

## Measured (Apple M4, macOS 26.5)

`x @ w`, w constant, Float16 inside, median of 20 whole predictions, by the units Core ML was given:

| N | CPU | CPU and GPU | CPU and ANE |
| --- | --- | --- | --- |
| 512 | 0.28 ms | 0.56 ms | 0.18 ms |
| 1024 | 1.32 ms | 1.74 ms | 0.44 ms |
| 2048 | 9.54 ms | 5.97 ms | 1.89 ms (9.1 TFLOPS) |
