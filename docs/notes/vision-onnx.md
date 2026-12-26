# ffmpeg and OpenCV filters as ONNX (2026-12-26)

`lean/Vision` turns a chain of filters on one plane of 8-bit pixels into an ONNX graph whose output is the same in every
bit, and proves it. The definitions that are proved are the ones that run, as in `lean/Autograd` and `lean/Arith`.

    cd lean && lake build Vision vision_onnx
    scripts/vision_onnx.py -o out.onnx "1080 1920" hflip "cv.gaussian 5" negate
    tests/lean-pathb/vision/run.sh       # proofs, nfcxx's build against Lean's, and every pixel against the real programs
    tests/lean-pathb/vision/bench.py     # the table below

The filters are listed in `lean/Vision/Text.lean`.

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

## Not there

Colour conversion and anything else across planes, resizing, more than 8 bits, float kernels (`gblur`, `unsharp`,
`filter2D` with a divisor that is no power of two), `medianBlur`, borders of a constant colour, and an ffmpeg filter that
runs the graph.

nfcxx's Lean frontend lowers `List.toArray` as a structure, and the first use of the array ends the program ("array
operation on a non-Array value"). `Fuse.lean` builds its array by pushes (`arrayOf`).
