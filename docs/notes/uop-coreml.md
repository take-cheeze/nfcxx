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

- Float32 nodes are Float16 inside (`CoreMLOptions::fp16`), which is what the ANE computes in, and so are the inputs and
  outputs: the module converts them, and the ANE has no casts to do (some 15% off the matmuls below). With `fp16 = false` the program
  is Float32, for the CPU or the GPU.
- `Expand` writes nothing: the tensor keeps size 1 on the broadcast axes, and Core ML's operations broadcast. A `tile` is written only
  where an operation needs the elements.
- A `ReduceSum` of a `Mul` becomes a `matmul` when every summed axis is in both operands: the axes both have are batch axes, those
  one has are rows or columns.
- **Products with large weights are split** (Float16 programs). The ANE of an M4 reads weights at some 60 GB/s, but at 23 GB/s when
  their size is within 256 KB of a multiple of 16 MB (2048 x 4096, 4096 x 4096; 3072 x 4096 is not). With up to 128 rows that is
  what the product takes, so such weights go in two parts of other sizes, by columns. With more rows it makes no difference.
- **A sum over 8192 elements or more is a sum of products** of 4096: the ANE's compiler refuses many of the long ones (128 x 8192 by
  8192 x 128), and Core ML then runs them on the CPU.
- Chains of transposes and reshapes are one of each at most, and operations nothing uses are not written. This saves no time (Apple's
  compiler does it too), but it avoids a bug, below.
- Weights are blobs in `weights/weight.bin`, in Float16.
- **Weights in fewer bits** (`CoreMLOptions::weight_bits`): the weights of a `matmul` in 8 bits, or in 4 with `ane`, with a scale for each
  column of the product (of each part, if the sum is split). The hardware expands them as it reads them, so a product that waits for its
  weights is faster; which sizes are slow depends on the size as stored, so the split does too. The rounding costs accuracy: on random
  weights an rms error of 0.9% of the result in 8 bits and 15% in 4. Use 4 only for weights that were trained or chosen for it. Scales
  for blocks of a column (128 weights) are refused by the ANE's compiler.
- Rendered: Float32, Int32, Bool, up to 5 dimensions. Refused with `Error`: Int8, Int64, Float64; integer division, shifts and bit
  operations; `Acosh`, `Asinh`, `Atan2`, `Expm1`, `Log1p`; Bool reductions; a graph without an input.
- **Convolutions and poolings are found again** (`lib/uop/nfcuop_window.hpp`). A UOp graph has none: a `Conv` is lowered to a product
  for each kernel position and a chain of `Add`s, a `MaxPool` to a chain of `Max`es of slices. The renderer follows the index of an
  element of such a chain down to the input and the weights, and if these are the indices of a window it writes one `conv` or
  `max_pool`. The weights must be in `CoreMLOptions::weights`; `weight_bits` applies to them. Strides, dilations, padding, groups, one or
  two axes, bias, and a chain that no `Conv` made but means the same all match; anything else keeps its chain, also right and slower.
  A sum pooling is a `conv` with ones. `CoreMLProgram::windows` counts them; `NFCUOP_COREML_NO_CONV=1` turns this off.
  - The ANE takes kernels of up to 15 columns and 31 rows, from the first place to the last. Larger ones are a sum of several. A
    dilation beside a stride above 2 is refused: it is written as zeros in the kernel.
  - A `max_pool` with a stride of 3 or above 4, or with a kernel above 8, is refused, and keeps its chain.
  - Patches (kernel = stride) of 13 to 15 or more than 16 are one `matmul` with the patches as rows: a `conv` takes up to 1.8 ms where that
    takes 0.5, or is refused.

## Results against the interpreter

- Float16: 11 bits, infinity above 65504. The tests allow 1e-2.
- `atan` on the ANE is coarser: up to 0.03 off. `CoreMLOptions::ane` has its own.
- `Max` and `ReduceMax` over a NaN are unspecified. The interpreter skips NaN; Core ML returns NaN, or -65504 from `reduce_max`.
- Int32 overflow is unspecified: Core ML on the CPU wraps on macOS 26, as the interpreter does, and saturates on macOS 15.
- **`less` with a constant on the left is wrong on the ANE** (macOS 26.5, M4): `less(0, y)` gives `less(y, 0)`. The CPU and the GPU
  are right. The renderer writes `greater(y, 0)` instead. The test runs each operation on the ANE, checks with `plan()` that it did
  run there, and compares every element, which is how this was found.

- The ANE rounds ties away from zero (`round(2.5)` is 3; the interpreter gives 2), and turns a NaN into an infinity. Seen with
  `ANEModule`, where every operation is on the ANE; expect it of Core ML too for what it places there.

### Bugs of the ANE's compiler (macOS 26.5, M4)

Found by comparing random programs with the interpreter, on `ANEModule` and on Core ML, which gives its ANE programs to the same
compiler.

- **Several reductions: one can get another's values.** It depends on which reductions a program has, hardly on their sizes, and a
  program is wrong in every run or in none. Written as `reduce_sum(x)` and `reduce_max(x)`, 7% of the random programs with 4 to 7
  different reductions were wrong on `ANEModule`, and 25% of those that return one of four reductions twice; not seen with fewer than
  four. What the renderer does, all of it exact:
  - a maximum is -min(-x); a value that several outputs have is one output of the program, which the module copies; inputs and outputs
    are Float16 (with Float32 ones 1 or 2 programs in 1000 on Core ML were wrong);
  - with `CoreMLOptions::ane` a sum is a `matmul` with ones. None of 6500 random programs was wrong, nor any set of maxima and sums of
    two inputs along two axes (255 sets, beside each of 9 other outputs). With -sum(-x) 23 of those 2295 were: `max` and `sum` of `x`
    and `y`, all along one axis, beside `x * y`, for example;
  - for Core ML a sum is -sum(-x), because its CPU code adds the terms of a Float16 product in Float16 (600 of them: up to 0.1 off).
    With that 1 of some 9000 random programs, a sum with 5 other reductions, was wrong on the ANE. So for four reductions or more with a
    sum among them `render_coreml` makes both programs, and `CoreMLModule::build` asks Core ML where it would run them: the one with
    -sum(-x) is used if fewer than four of its reductions are on the ANE, else the one with products if all its products are there, else
    the first one without the ANE. So such a program can compile up to three times, and before macOS 14.4, which has no such plan, it does
    not use the ANE.

  Not cures: the order of the operations, other shapes for the reduction, one buffer for several outputs.
- **`sqrt(v * v + 1)` beside a reduction of `v`, for a sum `v` (`x + 1` will do), is refused** at some shapes (10 of 72 tried: 45 x 225,
  54 x 112). `ANEModule` throws; Core ML moves the program to the CPU. The renderer writes the square as `v * identity(v)`, which
  compiles.
- A `reshape` to 5 axes and one back to 4 can swap two axes. The renderer writes one reshape.
- **The quotient of a `conv` with a stride above 2, by a constant, is wrong** for most such strides (5 and 7 always, 6 and 8 when square
  are right). The renderer adds a column to the `conv`'s result and takes it off again, which the compiler does not see through.
- **A `matmul` of n groups with n inner elements, whose weights are a `reshape` of a constant, is wrong** (a 1 x 1 `Conv` of 2 groups and 4
  channels). Constants are written in the shape they are used in.
- **The maximum of two multiples of one value is wrong for some factors**: `max(x, 2 * x)`, `max(-x, 0 * x)`, 8 of 49 pairs tried. The
  compiler makes a leaky ReLU of it. The renderer writes `select(less(p, q), q, p)`.
- `log(x + 1)` is 0 from x = 32767 on, though `log(x)` is right. `Log1p` below does not use it there.

### Bugs of Core ML's CPU code (macOS 26.5, M4)

**An output that is a `reshape` can end the process**: `(x * 2).reshape(2, 2, 84)` of a 1 x 4 x 6 x 14 input traps in `libBNNS`. And
**a `conv` of an input that is reshaped first can read other elements**. Both when the last axis is no multiple of the row alignment. The
renderer multiplies by 1 between the two, and writes convolutions along one axis with three axes, not four with a 1.

**A Float16 maximum or minimum along the last axis is taken over part of the row only**, in the rows after the last multiple of 32,
when the row has a multiple of 32 elements, 256 or more, and the program has a `matmul` and a `reshape`. (Several last axes reduced
together count as one.) So a softmax over 256, 512 or 1024 classes could be wrong whenever Core ML left it to the CPU, also with
`Units::CPUAndANE`. Float32, sums, and reductions along other axes are right. The renderer reduces those axes as the middle one of
`[rows, elements, 1]`, which is right.

## Without Core ML (experimental)

`ANEModule` (`lib/uop/nfcuop_ane.hpp`) gives the same program to the ANE's compiler through macOS's private
`AppleNeuralEngine.framework`. Nothing uses it unless asked:

```cpp
o.ane = true;                                                          // written for the ANE alone
auto m = nfcuop::ANEModule::build(nfcuop::render_coreml({root}, o));   // Error unless all of it can run on the ANE
```

`ANEModule` needs `CoreMLOptions::ane`, and `CoreMLModule` refuses it:

- Bool inputs and outputs, and `And`, `Or`, `Xor` of Bools, which the ANE refuses, go through Float16.
- What the ANE lacks is composed of what it has: `Tan`, `Asin`, `Acos`, `Atan2`, `Sinh`, `Cosh`, `Asinh`, `Acosh`, `Atanh`, `Expm1`,
  `Log1p`; also `Atan`, for precision. The largest error over their domains is 0.005 for `Sinh`, `Cosh` and `Expm1` (0.008 for `Cosh`
  above 11) and 0.002 for the others, relative where the value is above 1.
- Int32 inputs and outputs are still refused.

- **Unsupported.** Apple documents none of it, may change it in any update, and refuses programs with private frameworks in the App
  Store. The classes and methods are looked up at run time; if one is missing, `ane_available` is false. Only run on macOS 26.5, M4.
- It is not a lower-level language. The input is MIL text (`CoreMLProgram::text`), and Apple's compiler still chooses tiling,
  scheduling and memory. The register-level format under it is undocumented, and is not used here.
- What it gives: the whole program is on the ANE, small graphs too, or `build` throws; and a call costs less. The results are bit for
  bit Core ML's where Core ML uses the ANE (the matmuls below). The ANE's compiler refuses Bool inputs and outputs, `Acos`, `Asin`,
  `Atanh`, `Cosh`, `Sinh` and `Tan`, which `ane` avoids.
- How: `_ANEInMemoryModelDescriptor` with the text and the weights; `model.mil` and `weights/weight.bin` written to the model's
  `localModelPath`, without which the compiler only answers `InvalidMILProgram`; compile, load; one IOSurface per input and output,
  laid out as `modelAttributes` says (rows are padded); `_ANERequest`; evaluate. The sequence is from the reverse engineering in
  [maderix/ANE](https://github.com/maderix/ANE).
- **State stays on the ANE**: `build(program, {{"cache", 1}})` says that output 1 is the input `cache` of the next run. The program has two
  requests with the two buffers exchanged, and `run` takes them in turn; nothing is copied. `read` and `write` give and set the value.
- `run_raw` takes and gives `float` buffers, without the `Array`s; a null input keeps its value, a null output is not read.
- Multi-input programs work. 150 modules built in one process work too.

| `x @ w`, w constant | `ANEModule`, `ane` | Core ML | without the split: `ANEModule` | Core ML |
| --- | --- | --- | --- | --- |
| 512 x 512 x 512 | 0.08 ms | 0.15 ms | | |
| 1024 x 1024 x 1024 | 0.27 ms | 0.34 ms | | |
| 2048 x 2048 x 2048 | 1.4 ms (12.1 TFLOPS) | 1.6 ms | | |
| 1 x 4096 x 4096 | 0.61 ms | 0.5 to 0.8 ms | 1.33 ms | 1.32 ms |
| 32 x 2048 x 4096 | 0.38 ms | 0.38 ms | 0.73 ms | 0.80 ms |
| 128 x 4096 x 4096 | 0.66 ms | 0.75 ms | 1.47 ms | 1.57 ms |
| 128 x 8192 x 1024 | 0.43 ms | 0.65 ms | refused | 14.2 ms |

(Evaluation only; Core ML's time includes its handling of the arrays.)

Tried, and not faster on an M4: a 1 x 1 `conv` instead of the `matmul` (in 5 layouts), splitting by rows, more parts than two, and
`transpose_y`.

`ANEModule`, by `weight_bits`:

| `x @ w` | 16 | 8 | 4 |
| --- | --- | --- | --- |
| 1 x 2048 x 4096 | 0.34 ms | 0.22 ms | 0.14 ms |
| 1 x 4096 x 4096 | 0.57 ms | 0.35 ms | 0.22 ms |
| 128 x 4096 x 4096 | 0.63 ms | 0.38 ms | 0.36 ms |

A whole run with a state of 2048 x 2048 takes 0.59 ms, and 1.03 ms if the state goes to the host and back.

**A run costs 0.08 ms at least**, however small the program. No other way into the framework is faster: `_ANEClient`'s
`evaluateWithModel:` and `doEvaluateDirectWithModel:`, buffers mapped before (`mapIOSurfacesWithRequest:`), and any QoS class take the
same; requests from 2 or 4 threads take longer. `beginRealTimeTask`, for `evaluateRealTimeWithModel:`, answers no. So
small work belongs in one program, or on the CPU, where Core ML puts it (0.03 ms for 1 x 1024 x 1024).

## Measured (Apple M4, macOS 26.5)

`x @ w`, w constant, Float16 inside, median of 20 whole predictions, by the units Core ML was given:

| N | CPU | CPU and GPU | CPU and ANE |
| --- | --- | --- | --- |
| 512 | 0.20 ms | 0.10 ms | 0.16 ms |
| 1024 | 0.72 ms | 1.54 ms | 0.34 ms |
| 2048 | 6.78 ms | 5.99 ms | 1.61 ms (10.7 TFLOPS) |

Convolutions and poolings, `ANEModule`, a run, against the chain of products they were before (0.07 ms is what any run takes):

| | chain | now |
| --- | --- | --- |
| 3 x 3, 64 to 64 channels, 56 x 56 | 0.23 ms | 0.08 ms (2.9 TFLOPS) |
| 7 x 7, stride 2, 3 to 64 channels, 224 x 224 | 4.57 ms | 0.08 ms (2.9 TFLOPS) |
| 3 x 3 depthwise, 256 channels, 28 x 28 | 0.28 ms | 0.07 ms |
| patches of 16 x 16, 3 to 768 channels, 224 x 224 | 2.75 ms | 0.21 ms |
| patches of 14 x 14, 3 to 768 channels, 224 x 224 | 2.76 ms | 0.5 ms |
