# uint8 image graphs as host code (`scripts/uopgen/targets/host_image.rb`)

How much faster than ONNX Runtime can the models of [vision-onnx.md](vision-onnx.md) run, with the same pixels? 6 to 150
times on a CPU. ONNX has no cheap way to say what a filter does, so the models cut images in strips, copy halos and
keep every step's whole image. A generator that sees the graph need not.

    scripts/vision_host.py m.onnx -o kernel.c      # or .so
    run = vision_host.load(model, threads=4); y = run(x)

`lib/uop` cannot read these models: it has no uint8 and no `QLinearConv`. This is a generator of its own, in Ruby like the other
targets, which shares `onnx_model.rb` and `onnx_graph.rb`. It takes the operators that `scripts/vision_*.py` write, and refuses others.

## What it does

- **Movement.** `Gather`, `Slice`, `Reshape` and `Concat` only change which row and column a load reads. Strips and halos are gone;
  what is left of a border is a loop over the few columns at the edges, and a table of the rows there.
- **Kernels.** One that is a column times a row is two passes. Equal weights are added before they are multiplied.
- **Rescaling.** `QLinearConv`'s float becomes a shift, or the upper half of a 16-bit product, found by a search and checked on
  every sum the kernel can have. Halves that go to the even neighbour have a form of their own.
- **Types.** Each value has the range of what it can be, and the narrowest type that holds it: 16 bits for most sums.
- **Tables.** What is around a table is folded into it, and it runs as `vpermi2b` (AVX-512 VBMI), 16 `vpshufb` (AVX2) or a loop.
- **Fusion.** A value that is read once is computed in its reader's loop. Others keep the last rows that their readers need (the
  plan runs the rows to find how many), so a chain goes through the L1 cache a row at a time. A transposition, or a value read out of order, is a whole image.
- **Mirrored windows** are computed from left to right and the row is mirrored: gcc's code for the other way was 4 times slower.
- **Threads.** OpenMP, a band of rows each.

## Measured

Milliseconds for a 1080p gray frame, 4 threads (`tests/lean-pathb/vision/bench.py`, one run; a Xeon with AVX-512, a shared machine,
on which numbers move by a third between runs). `AVX2` is the same program compiled without AVX-512.

| filter | ffmpeg 6.1.1 | OpenCV | ONNX Runtime | code | on 1 thread | AVX2 |
|---|---|---|---|---|---|---|
| `negate` | 0.64 | 0.16 | 0.19 | 0.030 | 0.18 | 0.038 |
| `lut`, a square | 0.88 | 0.35 | 5.99 | 0.040 | 0.18 | 0.33 |
| `hflip` | 0.25 | 0.15 | 3.37 | 0.029 | 0.17 | 0.029 |
| 3x3 kernel | 2.34 | 0.74 | 1.38 | 0.10 | 0.30 | 0.15 |
| 5x5 kernel | 11.3 | 1.59 | 2.44 | 0.20 | 0.58 | 0.22 |
| 7x7 box | 30.7 | 3.06 | 3.02 | 0.20 | 0.53 | 0.28 |
| `erosion,dilation` | 10.1 | 0.57 | 4.61 | 0.083 | 0.28 | 0.12 |
| two flips, 5x5, two flips, `lut`, `crop` | 13.9 | | 8.24 | 0.19 | 0.54 | 0.28 |
| unsharp mask | | 0.63 | 7.77 | 0.22 | 0.75 | 0.28 |
| blur, `absdiff`, threshold, dilate; two images | | 1.90 | 16.6 | 0.42 | 1.05 | 0.57 |

The kernels are ffmpeg's `convolution` and OpenCV's `filter2D`, which know nothing of the product; `GaussianBlur` and `blur` do.
Compiling takes a quarter of a second to a second, by the machine's `cc`.

## What holds it up

The model is proved to be the filter; this code is not proved to be the model. The rescalings are checked on every sum when the code is
made, and `front.py` compares pixels with ONNX Runtime: the filters of `check.py` and random chains, compiled for the
machine, for AVX2, and for plain x86-64 with the undefined-behaviour sanitizer, on 1 to 5 threads. The random chains found two mistakes that
the plain filters did not.

Not there: other targets (Hexagon's HVX would suit the same plan), vectors other than what gcc makes of the loops, an ONNX Runtime
kernel that holds such code, sizes at run time.
