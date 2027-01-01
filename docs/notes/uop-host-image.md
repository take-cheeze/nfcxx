# uint8 image graphs as host code (`scripts/uopgen/targets/host_image.rb`)

How much faster than ONNX Runtime can the models of [vision-onnx.md](vision-onnx.md) run, with the same pixels? 6 to 150
times on a CPU for filters, and about 30 to 170 times for colours and sizes. ONNX has no cheap way to say what a filter
does, so the models cut images in strips, copy halos and keep every step's whole image. A generator that sees the graph need not.

    ruby scripts/uopgen/vision/load.rb m.onnx -o kernel.c      # or .so
    # from Ruby: require_relative "scripts/uopgen/vision/load" and "scripts/uopgen/vision/define"
    kernel = UopGen::Vision::Host.load(UopGen::Vision::Define.parsed(model), 4); y, = kernel.run(x)   # Strings of bytes

`lib/uop` cannot read these models: it has no uint8 and no `QLinearConv`. This is a generator of its own, in Ruby like the other
targets, which shares `onnx_model.rb` and `onnx_graph.rb`. It takes the operators that `scripts/uopgen/vision` writes, and refuses others.

## What it does

- **Movement.** `Gather`, `Slice`, `Reshape` and `Concat` only change which row and column a load reads. Strips and halos are gone;
  what is left of a border is a loop over the few columns at the edges, and a table of the rows there.
- **Kernels.** One that is a column times a row is two passes. Equal weights are added before they are multiplied.
- **Rescaling.** `QLinearConv`'s float becomes a shift, or the upper half of a 16-bit product, found by a search and checked on
  every sum the kernel can have. Halves that go to the even neighbour have a form of their own.
- **Types.** Each value has the range of what it can be, and the narrowest type that holds it: 16 bits for most sums. Sums of int32 and int64 in the
  model are refused where the range leaves those types.
- **Tables.** What is around a table is folded into it, and it runs as `vpermi2b` (AVX-512 VBMI), 16 `vpshufb` (AVX2) or a loop.
- **Fusion.** A value that is read once is computed in its reader's loop. Others keep the last rows that their readers need (the
  plan runs the rows to find how many), so a chain goes through the L1 cache a row at a time. A transposition, or a value read out of order, is a whole image.
- **One loop.** A row that one other loop reads, at one place, is a variable of that loop and not in memory: `yadif` has 6 loops in place
  of 30. What several loops read, or one at several distances, stays a row.
- **Fields.** A deinterlacer makes the old and the new rows one above the other and then reads them in turns. The rows of such a stack are
  made in the order in which they are read. Before, the stack was a whole image, and because its rows were divided among the
  threads one after the other, some had only the copies and others all the work: 4 threads were 1.1 times as fast as one.
- **Pairs.** A loop that is one sum of products in 32 bits, shifted and cut, takes `vpmaddwd` for each two of them, which gcc does not find.
- **Choices.** One choice inside of another is made with bits (`image_choose`), since gcc makes branches of it and then no vectors.
- **Resampling.** The pixels of a sum that resizing makes lie at uneven distances, which a compiler turns into single loads. For each
  block of 16 results and each two weights a table has a permutation (`vpermb`, or `vpshufb` with AVX2) that brings the pixels to one
  `vpmaddwd`. A block whose pixels are farther apart than a register is done one by one. Weights that change by the row are one number a row.
- **Computed places.** `Gather` on a plane that was reshaped to one row, at places that are an image of int32, is a load `a[i]` of a plane that is kept
  whole (made once, however many places read it: a rotation reads four): this is how warps read. The range of the places must lie in the plane, so the models clamp them. A byte is
  read as the four around it and a shift, since x86 has gathers of 32 bits and none of 8: `deband` and the warps became 3.5 to 13 times faster.
  gcc has no gathers in its tuning for Intel's processors before Sapphire Rapids (microcode against Downfall made them slow), so `host.rb` turns them on with `-mtune-ctrl=`: on an Ice Lake
  server `rotate` of a gray 1080p frame takes 7.3 ms instead of 23.2, `deband` 5.6 instead of 7.1; `pp7` is the same.
- **Planes of numbers.** A constant of the image's size is an array of the program, written as a string, which gcc reads much faster than a list.
- **Colours.** Packed pixels are loads with a step of 3, and a result of three channels is one loop.
- **Mirrored windows** are computed from left to right and the row is mirrored: gcc's code for the other way was 4 times slower.
- **Threads.** OpenMP, a band of rows each. In images of 256 rows and more a thread starts at a multiple of 8, else at any row; the plan of the rows to keep is run from each of them until
  it meets the one from row 0; without that, small images on the way had wrong rows on some numbers of threads. For video, `twin()` is the
  same code with memory of its own, so that each thread has a frame: bands of one frame wait for the slowest whenever a codec has the cores.
- **One loop, however large.** The function of a pixel is always inlined: gcc left large ones out, and a loop with a call in it has no vectors. `pp7` became 8 times faster, `nlmeans` 2.4 times.
- **Time to generate.** Steps that need too many rows at once, or go back, are found from the lists of rows before the plan is run, and the others all in one run where one does not depend on another, not one for each run:
  `owdenoise` at 1080p (one plane) went from more than 38 s to 3 s, `nlmeans` on three planes from 143 s to 21 s.
- **Floats.** float32 and double operations stay in the order of the graph (no fused multiply-add). Values have ranges here too: a division by what may
  be 0 and a float that may be infinite are refused. So gcc may be told that there are no NaNs, and a clamp is one operation: with
  comparisons in place of `fminf`, clamps one behind another became branches, and `colorbalance` took 32 ms where it takes 4.

## Measured

Milliseconds for a 1080p gray frame, 4 threads (`tests/lean-pathb/vision/bench.rb` measures these; the run shown was of its Python predecessor; a Xeon with AVX-512, a shared machine,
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

Colours and sizes, from 1080p, in the same way (another run; the ffmpeg here is Ubuntu's 6.1.1 build):

| | ffmpeg | OpenCV | ONNX Runtime | code | on 1 thread | AVX2 |
|---|---|---|---|---|---|---|
| `scale=1280:720`, yuv420p, bicubic | 1.31 | | 39.8 | 0.26 | 0.97 | 0.63 |
| the same, bilinear | 0.63 | | 20.5 | 0.19 | 0.51 | 0.47 |
| `scale=3840:2160`, yuv420p, bicubic | 2.24 | | 104 | 0.83 | 2.46 | 1.22 |
| `scale=1280:720`, lanczos, `accurate_rnd` | 1.54 | | 50.2 | 0.55 | 2.04 | 0.99 |
| yuv420p to rgb24 | 0.67 | | 21.5 | 0.20 | 0.60 | 0.32 |
| gbrp to yuv420p | 1.92 | | 53.5 | 0.64 | 2.35 | 1.04 |
| `BGR2GRAY` | | 0.17 | 5.15 | 0.19 | 0.64 | 0.28 |
| `BGR2YCrCb` | | 0.48 | 173 | 0.38 | 1.40 | 0.84 |
| `BGR2HSV` | | 0.45 | 59.9 | 0.56 | 2.00 | 1.40 |
| `resize` to 1280x720, gray | | 0.30 | 7.30 | 0.081 | 0.22 | 0.13 |
| `resize` to 1280x720, 3 channels | | 0.59 | 21.4 | 0.59 | 1.36 | 0.63 |
| gray, `resize`, 5x5 Gaussian | | 0.77 | 14.4 | 0.29 | 1.08 | 0.69 |

2 to 5 times faster than ffmpeg's hand-written assembly. Against OpenCV it depends: a gray `resize` is 4 times faster, `BGR2GRAY`, `BGR2HSV`
and a `resize` of three channels are not. ONNX Runtime has a whole image of 32-bit numbers for each step of such a graph, which is most of its
time; that of `cvtColor` varied between processes (planes in place of packed pixels, `BGR2YCrCb`: 24 ms on one thread).

## What holds it up

The model is proved to be the filter; this code is not proved to be the model. The rescalings are checked on every sum when the code is
made, and `front.rb` compares pixels with ONNX Runtime: the filters of `check.rb` and random chains, compiled for the
machine, for AVX2, and for plain x86-64 with the undefined-behaviour sanitizer, on 1 to 5 threads. The random chains found five mistakes that
the plain filters did not, most of them in which rows are kept.

Not there: other targets (Hexagon's HVX would suit the same plan), vectors other than what gcc makes of the loops, an ONNX Runtime
kernel that holds such code, sizes at run time.
