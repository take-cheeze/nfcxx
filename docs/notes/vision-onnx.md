# ffmpeg and OpenCV filters as ONNX (2026-12-26)

`lean/Vision` turns a chain of filters on one plane of 8-bit pixels into an ONNX graph whose output is the same in every
bit, and proves it. The definitions that are proved are the ones that run, as in `lean/Autograd` and `lean/Arith`.

    cd lean && lake build Vision vision_onnx
    scripts/vision_onnx.py -o out.onnx "1080 1920" hflip "cv.gaussian 5" negate
    tests/lean-pathb/vision/run.sh       # proofs, nfcxx's build against Lean's, and every pixel against the real programs
    tests/lean-pathb/vision/bench.py     # the table below

The filters are listed in `lean/Vision/Text.lean`. Colours and sizes are not among them: they are written in Python and tested, not
proved ("Colours and sizes" below).

## What is proved, and what is not

- `Image.lean` is the specification of the filters, written after the C source: five kinds (table, geometry,
  transposition, kernel, extreme of a window), border rules, and the rounding, ffmpeg's in 32-bit floats
  (`(int)(sum * rdiv + bias + 0.5f)`, with `fl` of `Arith/Requant.lean`).
- `Onnx.lean` is the specification of the ONNX operators used.
- `compile_correct` (`Fuse.lean`): if `compile` answers, the nodes compute the filters, for every image of that size. It
  holds for both ways runtimes rescale in `QLinearConv`, the exact quotient and the product with the float reciprocal.
  `compile` answers nothing for a kernel for which it finds no exact form.

Not proved: that the two specifications read their sources right, the text layer and the Python that writes the protobuf.
`check.py` is for those: 498 comparisons with ffmpeg 6.1.1 and OpenCV 5.1.0 through ONNX Runtime, equal in every pixel.

What the comparison found that reading the source did not:

- `convolution` in ffmpeg 6.1.1 mirrors the left and top edges without the edge pixel and the right and bottom ones with it
  (`2 * w - 1 - x`). ONNX's `Pad(reflect)` and OpenCV's default do not. There are builds of the "same" version that mirror
  all four alike, so the border is an argument of `ff.convolution`, and `check.py` asks the binary which it has.
- 6.1.1 ignores `rdiv`: `vf_convolution.c` resets it when it reads the matrix. The caller passes the one in effect.

## The encodings

1080p, one gray plane, 4 threads of a 2.1 GHz Xeon with AVX-512, ONNX Runtime 1.29. The direct translations are slow:

| filter | direct | ms | encoding used | ms |
|---|---|---|---|---|
| 3x3 kernel | `QLinearConv` | 14.6 | strips as channels, depthwise | 1.0 |
| 5x5 kernel | `QLinearConv` | 41 | the same | 1.5 |
| 3x3 dilation | `MaxPool` | 57 | `Max` of slices, down then across | 2.1 |
| gain and offset | `Gather` | 5.3 | `DequantizeLinear`, `QuantizeLinear` | 0.8 |

- A frame is one channel, which a runtime gives one thread. Cut in 32 overlapping strips it is a depthwise convolution of
  32 channels. The `Gather` that cuts the strips also makes the border.
- `QLinearConv` rounds half to even, ffmpeg and OpenCV's smoothing half up. Doubled weights and a bias of one more leave no
  sum halfway. Which form is right is decided by trying every sum the window can have (`Quant.check`).
- A table is fitted by `(x - zx) * m + zy`, which is then checked on its 256 values (`findAffine`, `checkCodes`).
- Tables and geometric filters in a row are fused, and tables move to where there are fewer pixels.

## Is it faster?

Milliseconds a frame, ffmpeg by its `bench` filter (stock 6.1.1, built with nasm):

| filter | ffmpeg | OpenCV | ONNX |
|---|---|---|---|
| `convolution` 3x3 / `filter2D` | 1.54 | 0.56 | 1.05 |
| `convolution` 5x5 / `filter2D` | 6.29 | 1.40 | 1.59 |
| `convolution` 7x7 / `filter2D` | 15.82 | 2.64 | 2.20 |
| `dilation` / `dilate` | 3.14 | 0.19 | 2.17 |
| `erosion,dilation` | 5.84 | 0.51 | 4.29 |
| `negate` / `bitwise_not` | 0.39 | 0.05 | 0.17 |
| four tables (`negate`, `lut`, twice) | 1.65 | 0.57 | 1.67 |
| `lut`, gain and offset | 0.41 | 0.22 | 0.89 |
| `lut`, a square | 0.44 | 0.21 | 4.45 |
| `hflip` | 0.15 | 0.15 | 2.23 |

On a CPU: against ffmpeg yes for kernels, most where ffmpeg has no SIMD (5x5 and 7x7), and somewhat for erosion and
dilation; no for general tables and flips. Against OpenCV no, but for the 7x7 kernel. What ONNX adds beside that is that the
filters can run on a GPU or an NPU, in one graph with a network behind them; that has not been measured.

## Custom operators

A filter can also stay one node, of the domain `nfcxx.opencv` or `nfcxx.ffmpeg` (`scripts/vision_onnx.py --ops` lists them):

    scripts/vision_onnx.py --custom -o m.onnx "1080 1920" hflip "cv.gaussian 5"    # a node for each filter
    scripts/vision_onnx.py --define in.onnx -o m.onnx                              # any model with such nodes
    scripts/vision_onnx.py --lower in.onnx -o m.onnx                               # to standard operators, fused

Each node has its definition in the model: a function whose body is what the proved compiler answers for that filter alone.
A runtime that inlines functions needs nothing else. The body depends on the image's size, so there is one overload for
each operator, attributes and size (IR version 10), and the size must be fixed in the model. `calls_correct` proves that
the functions one after the other compute the filters; by `compile_correct` the fused graph then computes the same.

`tools/vision-ops` has kernels for ONNX Runtime, by OpenCV, for all but `nfcxx.ffmpeg::convolution`. ONNX Runtime takes the
kernel where there is one and the definition elsewhere. The kernels are not proved; `custom.py` compares them with the
definitions. The library is linked with `nodelete`: ONNX Runtime unloads it with the last session, while OpenCV's threads
still run, and the process crashed.

Milliseconds a 1080p frame, in one run (the ffmpeg column is stock 6.1.1):

| filter | ffmpeg | OpenCV | standard, fused | custom, with kernels |
|---|---|---|---|---|
| `dilation` | 4.23 | 0.29 | 2.25 | 0.27 |
| `erosion,dilation` | 6.54 | 0.59 | 4.54 | 0.51 |
| `lut`, a square | 0.51 | 0.24 | 4.80 | 0.40 |
| `hflip` | 0.20 | 0.16 | 2.31 | 1.01 |
| `negate`, `lut`, twice | 1.50 | 0.58 | 1.82 | 1.23 |
| 5x5 `convolution` (no kernel) | 7.98 | 1.43 | 1.65 | 1.58 |

Nodes with kernels are not fused with each other. The domains are nfcxx's own: neither project defines ONNX operators here.

`rdiv` and `bias` are floats of the node, and `rdiv` is the one in effect. `Crop` has no `nfcxx.opencv` operator: in OpenCV
it is indexing. Nodes inside the body of an `If` or a `Loop` are refused.

## From an ffmpeg command, from OpenCV code

    scripts/vision_ffmpeg.py -o m.onnx --size 1920x1080 'ffmpeg -i in.mp4 -vf "format=gray,lut=val*0.8,dilation" out.mp4'

reads a command (`vision_ffmpeg.to_model` from Python): options, filter graph with its quoting, and expressions, the
last after `eval.c` and the filters after their sources; `front.py` runs the same commands with ffmpeg. The model takes the frames as they
are decoded, a plane an input: gray, planar YUV and planar RGB, 8 bits; rgb24 and bgr24 frames are one input `[1, H, W, 3]`. Filters:
`negate lut lutyuv lutrgb limiter hflip vflip transpose crop convolution erosion dilation scale format null copy`, and the output's `-s`,
`-pix_fmt` and `-sws_flags`. What would change pixels and is not known is refused by name, options too: `enable`, a crop that moves, a
scale to nv12. `--like FFMPEG` asks a binary how its `convolution` treats the right edge and `rdiv`, in which builds differ. The model does
not see a file's metadata: a rotation, or a mark that the frames have the full range or another matrix than BT.601 (say so in `scale`).

That is 16 of the 301 video filters of ffmpeg 6.1.1 that run on the CPU (another 67 need a GPU or a device): 5%, on 8 of its pixel
formats. The next ones that would cost little are those made of what is here: `pad`, `eq`, `boxblur`, `avgblur`, `sobel`, `prewitt`,
`colorchannelmixer`, `extractplanes`, `shuffleplanes`, `hstack`, `vstack`, `blend`, `threshold`.

`scripts/vision_cv.py` has OpenCV's functions on images that record what is done with them:

    import vision_cv as cv2
    def edges(img): return cv2.morphologyEx(cv2.GaussianBlur(img, (5, 5), 0), cv2.MORPH_GRADIENT, None)
    model = cv2.trace(edges, (1080, 1920))       # custom=True keeps the nodes of nfcxx.opencv
    fast = cv2.jit(edges)                        # numpy in and out, as native code

Both give `ai.onnx` operators only, unless asked for custom ones. A function of two images (`add`, `subtract`, `absdiff`,
`max`, `min`, `bitwise_*`) is written in standard operators in `vision_cv.py`: not proved, but tested on all 65536 pairs. An image may
have three channels, `[1, H, W, 3]` in the model; filters run on each.

## Colours and sizes

`nfcxx.opencv::CvtColor`, `InRange` and `Resize` and `nfcxx.ffmpeg::scale` read and write several planes. Their definitions are exact integer
arithmetic in `ai.onnx` operators (`scripts/vision_ints.py` keeps the range of every value, and refuses what could leave int32), written
after the C and the assembly. The programs round in ways that a formula does not give:

- **OpenCV** (`vision_resize.py`): `cvtColor` between BGR, RGB, gray, YCrCb and YUV, and to HSV, equal on all 2^24 colours; `resize` with
  `INTER_NEAREST`, `LINEAR`, `AREA`, `LINEAR_EXACT` and `NEAREST_EXACT`. `INTER_LINEAR` drops 4 bits after the columns and 16 of each
  product after the rows. `INTER_CUBIC`, `INTER_LANCZOS4`, `INTER_AREA` with broken factors, and HSV to BGR are computed in floating point, by code that
  depends on the machine: refused.
- **ffmpeg** (`vision_swscale.py`): `initFilter`'s weights for ten algorithms (`bicubic bilinear area neighbor bicublin gauss sinc lanczos
  spline experimental`), the ranges, matrices and chroma positions, and the flags that choose the rounding. Without `accurate_rnd` the
  columns are the sum of the upper halves of 16-bit products, but the last two rows of the frame are done by other code that rounds
  differently, so the model does them apart. yuv420p to rgb24 of the same size is a third way (`yuv_2_rgb.asm`), and so is RGB whose sum
  leaves 32 bits. This is x86-64 with AVX2; other processors have other assembly for the default flags.
- Refused: `fast_bilinear`, one YUV matrix to another, RGB of an odd width to a chroma of half of it (swscale reads past the row), bgr24 where
  MMX writes it, more than 8 bits.

`front.py` compares every option above with the programs, and 150 random chains of `scale` and `format` (`SCALES=n SEED=s` for others).
Two ffmpegs, stock 6.1.1 and Ubuntu's, agreed with the models and with the native code on 1289 more.

## As native code

`scripts/vision_host.py` compiles such a model without a runtime, 6 to 150 times faster than ONNX Runtime runs it:
[uop-host-image.md](uop-host-image.md).

## Not there

More than 8 bits, alpha, semi-planar formats (nv12), float kernels (`gblur`, `unsharp`,
`filter2D` with a divisor that is no power of two), `medianBlur`, borders of a constant colour, and an ffmpeg filter that
runs the graph.

nfcxx's Lean frontend lowers `List.toArray` as a structure, and the first use of the array ends the program ("array
operation on a non-Array value"). `Fuse.lean` builds its array by pushes (`arrayOf`).
