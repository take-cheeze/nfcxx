# ffmpeg and OpenCV filters as ONNX (2026-12-26)

`lean/Vision` turns a chain of filters on one plane of 8-bit pixels into an ONNX graph whose output is the same in every
bit, and proves it. The definitions that are proved are the ones that run, as in `lean/Autograd` and `lean/Arith`.

    cd lean && lake build Vision vision_onnx
    ruby scripts/uopgen/vision/define.rb -o out.onnx "1080 1920" hflip "cv.gaussian 5" negate
    tests/lean-pathb/vision/run.sh       # proofs, nfcxx's build against Lean's, and every pixel against the real programs
    ruby tests/lean-pathb/vision/bench.rb   # the table below

The filters are listed in `lean/Vision/Text.lean`. Colours and sizes are not among them: they are written in Ruby (`scripts/uopgen/vision`) and tested, not
proved ("Colours and sizes" below).

## What is proved, and what is not

- `Image.lean` is the specification of the filters, written after the C source: five kinds (table, geometry,
  transposition, kernel, extreme of a window), border rules, and the rounding, ffmpeg's in 32-bit floats
  (`(int)(sum * rdiv + bias + 0.5f)`, with `fl` of `Arith/Requant.lean`).
- `Onnx.lean` is the specification of the ONNX operators used.
- `compile_correct` (`Fuse.lean`): if `compile` answers, the nodes compute the filters, for every image of that size. It
  holds for both ways runtimes rescale in `QLinearConv`, the exact quotient and the product with the float reciprocal.
  `compile` answers nothing for a kernel for which it finds no exact form.

Not proved: that the two specifications read their sources right, the text layer and the Ruby that writes the protobuf.
`check.rb` is for those: 498 comparisons with ffmpeg 6.1.1 and OpenCV 5.1.0 through ONNX Runtime, equal in every pixel.

What the comparison found that reading the source did not:

- `convolution` in ffmpeg 6.1.1 mirrors the left and top edges without the edge pixel and the right and bottom ones with it
  (`2 * w - 1 - x`). ONNX's `Pad(reflect)` and OpenCV's default do not. There are builds of the "same" version that mirror
  all four alike, so the border is an argument of `ff.convolution`, and `check.rb` asks the binary which it has.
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

A filter can also stay one node, of the domain `nfcxx.opencv` or `nfcxx.ffmpeg` (`scripts/uopgen/vision/define.rb --ops` lists them):

    ruby scripts/uopgen/vision/define.rb --custom -o m.onnx "1080 1920" hflip "cv.gaussian 5"    # a node for each filter
    ruby scripts/uopgen/vision/define.rb --define in.onnx -o m.onnx                              # any model with such nodes
    ruby scripts/uopgen/vision/define.rb --lower in.onnx -o m.onnx                               # to standard operators, fused

Each node has its definition in the model: a function whose body is what the proved compiler answers for that filter alone.
A runtime that inlines functions needs nothing else. The body depends on the image's size, so there is one overload for
each operator, attributes and size (IR version 10), and the size must be fixed in the model. `calls_correct` proves that
the functions one after the other compute the filters; by `compile_correct` the fused graph then computes the same.

`tools/vision-ops` has kernels for ONNX Runtime, by OpenCV, for all but `nfcxx.ffmpeg::convolution`. ONNX Runtime takes the
kernel where there is one and the definition elsewhere. The kernels are not proved; `custom.rb` compares them with the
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

## From an ffmpeg command

    scripts/uopgen/vision/cli.rb -o m.onnx --size 1920x1080 'ffmpeg -i in.mp4 -vf "format=gray,lut=val*0.8,dilation" out.mp4'

reads a command (`UopGen::Vision::FFmpeg.to_model` from Ruby): options, filter graph with its quoting, and expressions, the
last after `eval.c` and the filters after their sources; `front.rb` and `frames.rb` run the same commands with ffmpeg. The model takes the frames as they
are decoded, a plane an input: gray, planar YUV and planar RGB, 8 bits; rgb24 and bgr24 frames are one input `[1, H, W, 3]`, and rgba, bgra, argb, abgr and bgr0 frames one of `[1, H, W, 4]`.
Frames with alpha (also gbrap and yuva420p, yuva422p, yuva444p) are converted where ffmpeg does the same as without alpha: not scaled, and not between RGB and YUV that both have alpha. Filters:
those of the table below, and the output's `-s`, `-pix_fmt` and `-sws_flags`. What would change pixels and is not known is refused by name, options too: `enable`, a crop that moves, a
scale to nv12. `--like FFMPEG` asks a binary how its `convolution` treats the right edge and `rdiv`, by
which weight `huesaturation=lightness=1` counts red (the source of 6.1.1 takes that of green), which rows `bwdif` makes without the
frames around it at the ends of a video, and two things about `geq` (below), in which builds differ. The model does
not see a file's metadata: a rotation, or a mark that the frames have the full range or another matrix than BT.601 (say so in `scale`).

| | filters |
|---|---|
| proved (`lean/Vision`) | `negate lut lutyuv lutrgb limiter hflip vflip transpose crop convolution erosion dilation` |
| sizes and formats | `scale scale2ref zoompan format noformat null copy pixdesctest realtime cue fifo perms pad fillborders setsar setdar setfield setrange setparams scroll swaprect shufflepixels super2xsai hqx xbr epx` |
| windows | `boxblur avgblur unsharp cas median removegrain inflate deflate pixelize chromanr yaepblur deband gradfun guided noise bitplanenoise pp7 nlmeans smartblur sab deblock`, `bilateral dblur` (recursive, below), and `erosion` and `dilation` with thresholds |
| edges | `sobel prewitt roberts scharr kirsch edgedetect` |
| colour | `eq hue curves colorlevels colormatrix colorchannelmixer colorbalance colorcontrast colorcorrect vibrance colortemperature colorize huesaturation selectivecolor chromahold lut1d lut3d haldclut colorspace pseudocolor monochrome vignette` |
| float planar RGB (below) | `exposure tonemap multiply` (and `colorchannelmixer colorlevels` again) |
| alpha, and what is keyed | `alphaextract alphamerge colorkey colorhold chromakey lumakey hsvkey hsvhold despill` |
| warps | `rotate shear perspective lenscorrection displace` |
| wavelets | `vaguedenoiser owdenoise` |
| a transform of blocks | `dctdnoiz` |
| spectra, within 1 of ffmpeg (below) | `fftdnoiz fftfilt convolve xcorrelate` |
| pictures of a sphere | `v360` |
| an expression for each pixel | `geq` |
| planes, fields, drawing | `extractplanes mergeplanes shuffleplanes swapuv chromashift rgbashift field il fieldorder drawbox drawgrid delogo removelogo stereo3d` |
| the whole frame's sum, least and largest | `maskfun normalize` |
| an element that is a second video | `morpho` |
| a radius for each pixel from a second video | `varblur` |
| counts of the pixels of each value | `histeq midequalizer histogram waveform vectorscope thistogram` |
| the pixels' values written out | `datascope pixscope` |
| deinterlacing down each column | `pp`, its deinterlacers only (see below) |
| a flood fill (below) | `hysteresis floodfill` |
| several images | `split hstack vstack xstack overlay blend lut2 maskedmin maskedmax maskedmerge maskedthreshold maskedclamp threshold limitdiff mix xmedian premultiply unpremultiply framepack remap` (maps in gray16le) |
| one video into another | `xfade` (and `concat` of video, not counted) |
| frames around each one | `tmix tmedian tblend tlut2 amplify atadenoise dedot tmidequalizer`, and for interlaced video `yadif bwdif w3fdif kerndeint phase estdif` (below) |
| other numbers of frames | `framestep shuffleframes tile untile weave doubleweave separatefields tinterlace interlace telecine detelecine framerate minterpolate` (`mi_mode` `dup` and `blend`) |
| fields of the frames around | `fieldhint` (`mode=pattern`) `fieldmatch` (`combmatch=none`) |
| frames taken out, again or in another order | `trim` (by frame numbers) `tpad` (copies of the first or last frame) `loop reverse random` (with a seed) `select` (expressions of `n` that repeat) `interleave streamselect freezeframes` |
| the frame's number or time, and the rate | `fade` `fps` `setpts` (`PTS`, `PTS-STARTPTS`, `N/FRAME_RATE/TB`) `deflicker` (the am, hm and qm means) |
| what goes from frame to frame | `lagfun photosensitivity backgroundkey hqdn3d` (below) |
| what a measuring filter marks on the picture | `signalstats` with `out=` |
| frames kept by what is in them | `mpdecimate decimate thumbnail` |
| measured and printed, the picture going through (below) | `psnr identity msad ssim blackdetect bbox cropdetect scdet freezedetect vmafmotion corr idet siti blurdetect blockdetect blackframe vif` |
| sources inside a graph (below) | `color smptebars smptehdbars pal75bars pal100bars rgbtestsrc yuvtestsrc haldclutsrc colorchart zoneplate colorspectrum nullsrc` |
| sources that move, drawn in Ruby (below) | `testsrc testsrc2 cellauto life sierpinski gradients mptestsrc allrgb allyuv mandelbrot` |
| a sink | `nullsink` |

**Sources** are of two kinds. Those whose picture does not change with time are constants of the model
(`filters/sources.rb` of `scripts/uopgen/vision/`, as are the files named below). A graph may consist of sources alone, or put them and one video together. A source never ends, so next
to the video each filter that takes both must end with it (`shortest=1`, or a filter that ends with its first input), its rate must
be the video's (`r=`), `d=` is refused, and `run.rb` needs a video to read. Behind a source `format=` must say what it draws
in, where it can draw in several formats.

The **sources that move** (`filters/moving.rb`) are not computed by the model. Their frames are drawn in Ruby after ffmpeg's
C, to the bit, and are inputs of the model (its property `drawn` says which; `UopGen::Vision::FFmpeg.drawn(model)` draws them);
`run.rb` draws one for each frame of the video. What the graph does to them is the model's work. Result `k` is made of frame
`k` of the source, so no filter over time and no filter that counts frames may be in such a graph, nor a second video. The drawing is on
one thread and can be the slowest step: per 1920x1080 frame it took NumPy (in the Python front end that this Ruby replaced) about 2 ms for `testsrc`, 20 ms for `testsrc2`, 60 ms for `life`,
0.2 s for `gradients`, 0.5 s for `sierpinski`'s carpet, and 0.2 s for `allrgb` (4096x4096). Random seeds and colours must be given
(`seed=`, `c0=`, ...). `cellauto` and `life` draw one bit a pixel, which `format=gray` behind them makes 0 and 255 of (`life` with
mold or colours: `format=rgb24`); they take no file.

`mandelbrot` moves too (say `format=rgb24` behind it; `maxiter` below 16 and a picture above 2^20 pixels are refused; its
default 640x480 takes this interpreted code a while). `colorspectrum` is a picture of floats, a constant of the model (nothing but
`gbrpf32le` comes of it). `nullsrc` gives memory that was not written, so only a `geq` that reads no pixel may follow it (and
`format=`). `nullsink` drops what goes in.

Refused: `zoneplate` with a phase that changes with time, a
constant picture over 2^20 pixels (a moving one over 2^24), and patches of `colorchart` that are not square.

That is 255 of the 301 video filters of ffmpeg 6.1.1 that run on the CPU (another 67 need a GPU or a device): 85%, on 18 of its pixel
formats. Some options are refused by name. All but the first row are written in Ruby after ffmpeg's C and assembly (`scripts/uopgen/vision/filters/*.rb`), in exact integers, or in float32 or double with the same operations in the same order: tested, not proved. The filters that count pixels are in `counts.rb`; their
counts come from `ScatterElements` that adds. Refused: `histeq`'s antibanding (it draws numbers one pixel after the other); `histogram`'s
logarithmic levels; `waveform`'s other filters than lowpass, its envelope, graticule and tints; `vectorscope`'s mode `color4`, envelope,
graticule, thresholds, tints and gray frames; `midequalizer` over 2^24 pixels. `pixscope` (the scope, its window of colours and the statistics
under it, rounded as printf rounds them; refused: frames below 640x480, as ffmpeg refuses them, and a `w` whose cells would start
left of the frame, where 6.1.1 writes into the row above) and `datascope` (every mode, both formats of numbers, the axes) are in `scope.rb`: in `datascope` each number has a fixed
place, so a byte of the picture is a table of the pixel's value; a picture above 4096 pixels across or down is refused,
as are axes that do not fit. `front.rb`
compares each with ffmpeg, those of two images on all 65536 pairs of pixels, and random chains of all of them.

`maskfun` and `normalize` need the sum, the least and the largest of a whole plane. The models get them from `Add`, `Min` and `Max` of the
plane's two halves, again and again, so no backend has anything new to do. `maskfun` at 1080p, one thread: 0.26 ms with gcc, 0.67 with
Path B.

nfcc has no gathers. For it (`__EDG__`), a row that reads pixels at computed places is made 256 at a time: the places, then what is
there, then the arithmetic, so that the first and the last are vector loops. The top half of a 64-bit sum of a
product by 16 bits, which the bilinear blend of the warps takes, is made there in 32-bit words.
In the loops that have 32-bit lanes anyway (the places, and a blend in such words or in floats) the casts to 8 and 16 bits are
not written: a value that does not fit its type is refused when the model is read, so they changed nothing, and each cost two
shifts in a lane, or (from an unsigned to a float) the vector loop. With that, and a clamp whose result is not used no longer
leaving branches (`opt.cpp`, `jumpthread`), 1080p gray on one thread of a busy 4-core Xeon went from 7.1 to 4.1 ms for
`rotate`, 5.9 to 3.4 for `deband` and 27.9 to 8.9 for `shear`. `perspective` (76 ms) and `lenscorrection` (47 ms) are still
scalar, where gcc takes about 6: the first converts `rint` of a quotient of doubles to an integer, which is checked and may
abort, and the second multiplies 64-bit integers, and the vectorizer takes neither.

The reads of bytes in between are scalar (`image_pick`). `-DNFCXX_GATHER` makes them gathers that the C holds as asm
(`image_take`, with `-mavx2`; 32 bytes gathered and stored at once, since 8 at a time does not get forwarded to the loop
behind). They took `deband` from 7.33 to 6.38 ms and `rotate` from 8.62 to 7.91 on one thread of a Sapphire Rapids Xeon, but
on another Xeon (gather much slower) they lost by 2x: 1080p gray, `deband` 11.3 against 4.6 ms, `rotate` 11.9 against 5.9,
`lenscorrection` 6.1 against 4.8, `xfade` pixelize 23 against 13.6. A row whose places take a division never had them.

The loops that resample a row (`scale`, `smartblur`) bring the pixels from a window of the row with a permutation of bytes and
multiply them with `vpmaddwd`, which the vectorizer makes neither of. With `-mavx2` (or AVX-512 VBMI) `nfcc` gets them as asm over
the same tables of windows as gcc's intrinsics (`IMAGE_FIR_ASM`; `-DNFCXX_NO_FIR_ASM` turns them off), and its rows down the
columns are `pmulhw` since the vectorizer takes a product of two 16-bit values. 1080p, one thread, `-march=native` on a busy
4-core Xeon with AVX-512, `nfcc` before and after, then gcc: yuv420p lanczos to 4K 43, 4.6, 3.6 ms; yuv420p to 720p 13, 1.5,
0.8; gray `smartblur` 7.5, 0.72, 0.55; gray lanczos to 720p 21, 1.1, 0.8. Without AVX2 the rows stay scalar.

`varblur` makes its integral image with ONNX's `CumSum`, along the rows and then down the columns. In the C each is a
pass of its own over a whole plane; the one down the columns adds to the row above, and divides the columns among the
threads, not the rows. At 1080p gray on one thread a frame takes 11 to 14 ms with gcc and 13 to 16 ms with `nfcc`
(4 runs each, together), where ffmpeg takes 46 to 49 and the 22 passes this replaced took 76 to 93. Most of what is left
is the eight reads at computed places for each pixel, not the sums (about 2.5 ms).

`morpho` reads its element from the second input anew for every frame, so the element's pixels are data of the model and the
work grows with its size: above 121 pixels it is refused, as is `structure=first`.

Frames of float planar RGB (gbrpf32le) are three float32 inputs, and the models of their filters are standard operators of one
pixel each (`filters/float.rb`), which `uopgen/targets/host_float.rb` makes C of; no product and sum are fused, and NaNs,
infinities and negative zeros come out as ffmpeg's (where two NaNs meet in one sum or product, which one's sign stays is not
promised). The frames must be read in this format: ffmpeg converts to and from it through YUV, which is not modelled, so `format`
and `scale` to or from it are refused, as are all other filters of such frames but `split`. `tonemap=gamma` (the maths library's `pow`),
`desat` on frames that have a matrix, `pc` of `colorchannelmixer`, `preserve` of `colorlevels` and levels measured from the frame are
refused; `lut3d` of float frames too (its x86 code fuses products and sums).

`fftdnoiz`, `fftfilt`, `convolve` and `xcorrelate` (`freq.rb`) are not to the bit: their Fourier transforms are radix-2
in float32 operators, where ffmpeg's are av_tx's, whose assembly differs with the CPU. A pixel is within 1 of ffmpeg's, which the
tests check on noise and on waves to 100x75 (by hand to 1280x720): the value that is rounded or cut off to it differs from
ffmpeg's by far less than 1. Where many values are next to whole numbers, many pixels differ: `convolve` with an impulse of one
pixel, which gives the picture back, is 1 off on up to a fifth of them. Elsewhere it is mostly none, or a few in 100000.
The blocks of `fftdnoiz` lie side by side in one tensor, so its model has some hundred nodes. Refused: `fftdnoiz`'s `prev`, `next`,
other windows, block sizes that are not powers of 2, and widths where ffmpeg would read past the line (the last block's rest of
`width - columns*step` is not more than half the overlap; so is an overlap above 2/3); `eval=frame` of `fftfilt` and weights that
read the spectrum or the frame's number; `impulse=first`, odd sizes (ffmpeg's buffer keeps a column of the frame before) and planes
over 2048 of `convolve`; `deconvolve`, which divides by spectra that are near 0, so that no bound holds. `xcorrelate`'s second input
must be smaller than the first, as ffmpeg wants it.

`dctdnoiz` is its C in float32 operators, operation for operation: the DCT of the blocks of 8 at every place, then the terms
that each block adds to a pixel, in the order in which one thread adds them. Only that: with steps between the blocks
(`overlap` below 7) ffmpeg's threads start them at different rows, so its output depends on their number, and `n=4` and `expr`
are refused too. A frame makes a model of some 6000 nodes, whose C takes gcc most of a minute.

`pp` is libpostproc as built for SSE2, whose averages round up: `li ci md fd l5 lb`, each alone, also with `|y` (not on the chroma) or `|n`
(not on the luma). The deblocking and denoising subfilters (and so the default, `de`) are refused, as are frames of fewer than 16 rows and `l5`
on subsampled chroma whose columns are not a multiple of 8 (the library's two line buffers overlap there).

`minterpolate` in its default mode searches for motion, and `combmatch` of `fieldmatch` looks for combs in what it made; both are
refused, as are `fieldhint`'s modes `absolute` and `relative` (they end the video where the file of hints does) and its hint `+`, and
`pullup`, whose choice of fields goes from field to field with what it chose before. `realtime` and `cue` only wait. For planes of 4:4:4
chroma `fieldmatch` compares what 6.1.1 does, whose rows of differences are shorter than the plane and overlap.

The measuring filters leave the picture as it is, and `run.rb` prints ffmpeg's lines of them, which `video.rb` compares
(`reports.rb`, and `filters/measure.rb` for their part in the model). The model reads the pixels and writes, for each
frame, sums of each row, column or 4x4 block into images that go from one frame to the next; `reports.rb` makes the text of them, in the same
double and float arithmetic. Nothing of it is in the frames or in a metadata file, so `metadata`, `signature` and options such as
`stats_file` are refused. Also refused: these filters behind one that takes frames out, adds or waits for them, `-t`, `-to` and
`-frames:v` (ffmpeg may give the filter more frames than the output has), `scdet=sc_pass=1`, `cropdetect=mode=mvedges` (it needs the
decoder's motion vectors) and, in a graph of several videos, all of them but `psnr identity msad ssim corr vif`. `ssim` of a yuva format is
refused because ffmpeg leaves the alpha out before the filter.

For `corr` and `vif` the model only hands the planes over, and all their arithmetic is Ruby in the report: exact, in the same order
as the C, but not compiled (`vif` with glibc's `log2f` written out). It does the same for `blockdetect`.
The arithmetic of `idet`, `siti` and `blurdetect` over the pixels is in the model; their reports keep the sums, roots and widths. `vif` takes 8 bits, luma at least 40 each way, and no options.
`blackframe` also prints each picture's type, which only the decoder
knows: `run.rb` decodes the video once more, with `showinfo`, to read it. `idet` marks the frames' field order, so filters behind
it that need one are refused, and `analyze_interlaced_flag` is refused. `blurdetect` takes `planes=1` only; `siti` prints nothing
without `print_summary`.

Refused, because ffmpeg itself does not give one answer: `unsharp` on an image too low for its threads (nothing is written), `il` with an
odd number of rows, `fillborders` whose source is a border, `colormatrix` on yuv420p with an odd number of rows (it writes behind the
image; 6.1.1 aborts). `detelecine` and `thistogram` of 6.1.1 hand on frames that are their own memory, which they write
again for the next one. The models give the frames as they were when they were handed on, which is what ffmpeg gives where the
filter behind them reads them at once; where they are held (by the encoder of a command without such a filter, at the end of a
video, or by `-f rawvideo` from run to run) ffmpeg may give a later state of them, and filters over time behind them are refused. `detelecine` refuses `start_frame`, a `pattern` with a 0 (the rate that 6.1.1 then
says is not that of its frames) and patterns that do not come back to their start; `thistogram` refuses `envelope`, logarithmic
levels, `slide=picture` and a parade that scrolls. `zoompan` takes `d=1`, expressions that are the same for every frame and `fps` equal to the
video's. `vibrance` and `colorlevels` of 6.1.1 step through rows wrongly on several threads when they cannot work in place;
the models are what one thread gives. Parts of `pseudocolor` on subsampled formats start at a row of the
other plane that is not theirs when the number of threads does not divide the height. Not there: what depends on
what the filter made before in a way that needs a loop over the pixels (but for `hqdn3d`, `estdif`, `hysteresis` and `floodfill`, below), modes that choose by looking at the picture (`phase=A`), recursive float filters that are not `bilateral` or `dblur` (`gblur`, whose x86 passes of 6.1.1 use fused multiply-add and, with SSE4, another order of
the arithmetic, so they do not give what the C gives), and `deblock`: where one
row of an edge does not fit its limits, 6.1.1 looks at that row again and again and leaves the rows below it, so each block depends on all above it. `spp` and `fspp` are not there: they change pixels only with `qp` (or the decoder's), and then their C and SIMD transforms give different pictures, so matching means transcribing the x86 assembly. `bm3d` is not there: its transforms are libavutil's float ones, which would have to be ported bit for bit. `colormap` is not there: it takes float frames only and solves a linear system from two pictures of patches at run time. `grayworld` is not there: it takes the logarithm and the exponential of every pixel by the maths library, which ONNX Runtime's are not. `greyedge` is not there: 6.1.1 writes its result as if the rows had no gaps between them, and with its default `minknorm=1` adds floats in an order that depends on the threads.
`hqdn3d` denoises along each row, then down the columns, then from frame to frame. The first two are each an ONNX `Scan` whose body is one step, `r = x + table[(r before - x) >> 4]`; the C generator knows that one body (`Ints.recur`) and makes a loop of it, the rows divided among the threads in the first pass and the columns in the second. Of other `Scan`s only those of `bilateral` and `dblur` are compiled. What a pixel keeps for the next frame is 16 bits, two planes of bytes, so the frames must come one after the other, as for the other filters here. A strength whose table does not fit 16 bits is refused.
`hysteresis`, `floodfill` and `estdif` need a loop over the pixels. The first two are one ONNX `Loop` whose body grows a mask by a pixel within another (by `MaxPool`, sides and corners for `hysteresis`, sides for `floodfill`) until it stays as it is, and `estdif`'s is an ONNX `Scan` along the columns whose state is the slope of each line. The C generator makes a stack of places of the first and a loop of `vf_estdif.c`'s of the second, and takes only the body that `targets/loop_kernels.rb` writes. Only 8 bits: 6.1.1's `hysteresis` clears half of each row of a deeper frame. `estdif=deint=interlaced` of a frame without a mark is refused with `mode=field`, which sends it once at twice the rate.
`chromakey` is, like `pseudocolor`, what one filter thread gives: behind the frame's edge it takes what its thread had last.
`overlay` takes an overlay with alpha (yuva420p, yuva422p, yuva444p or gbrap; with `format=rgb` rgba, bgra, argb or abgr over rgb24 or bgr24) on a main image without, straight or premultiplied;
not a main image with alpha, or `format=auto`, which may choose a format of its own for the output.
Also refused: `stereo3d` to or from alternating frames, to `hdmi`, and from rows to a checkerboard (it reads below the frame); `delogo` with
pixels that are not square, or up to the right or lower edge (6.1.1 fails); `yaepblur` with sums above 32 bits; `lut3d` files other than `.cube`; `normalize` with `smoothing`, which is over the frames before, and `maskfun` on frames
of 4K and more, whose sum needs more than 32 bits.
`rotate`, `vignette`, `perspective` and `geq` take expressions of the size, not of the time; `vignette` needs `dither=0`, whose default goes on from frame to
frame, and `noise` has no flags `t` and `a` for the same reason. `perspective` is refused with the horizon in the frame or a plane of one row or column, `guided` with a radius above 6 (the
floats of all its pixels must be added in ffmpeg's order), `colorspace` with an odd size or error diffusion.
`nlmeans` is refused with a research window above 15 (its default), `pp7` without `qp`, `vaguedenoiser=type=bayes`, whose thresholds are sums over the frame, and `bitplanenoise` without `filter=1`. So is `owdenoise=cs=0` on subsampled formats: 6.1.1 copies the chroma with the
luma's size, and aborts. Another build of 6.1.1 was seen to round differently (by up to 2) from yuv420p to rgb24 at widths below 16; the models are what the stock build gives.
`bilateral` and `dblur` are float32 recursions, rounded in the C code's order (tested, not proved), and are ONNX `Scan`s that the C
generator knows: `Ints.lrec`, `r = u + a * r` along the rows or down the columns, either way, of which `bilateral` takes eight (the
rows divided among the threads, or the columns); and `Ints.dblur_rows`, a `Scan` over the rows whose body is a `Scan` along a row,
on one thread, as every pixel needs the one before it. In ONNX Runtime the latter is slow (a step of its own for every pixel).
`bilateral` is refused with `sigmaR=0`, where the C code's table begins with a NaN.
`deblock` (`spatial.rb`) goes through the frame block by block, and ffmpeg's filter of the edges between columns stops
at a block's first row of pixels whose steps are too large. What a row of blocks does to the one below is a function of one number of
0 to 3 for each edge, so the model makes that function for all rows of blocks at once and composes them in pairs; no `Scan` is needed.
Refused: `block` below 6 (`filter=weak`: 4), where one edge's pixels are the next one's too, and a plane whose last edge is within 2
(1) pixels of its right side, where ffmpeg reads what is beyond the frame.

`smartblur` and `sab` blur through swscale (the same columns as `scale`: a 16-bit product each, but the last two rows in C), so they need an x86 build
of ffmpeg with its assembly; one built with `--disable-x86asm` writes wrong pixels for `smartblur`, not the ones the model gives. `smartblur` and `sab` refuse a plane smaller than a filter. `removelogo`
takes its mask only as a binary PGM of the frame's size, and even frame sizes: 6.1.1 leaves a chroma column or row of odd ones unwritten.
Filters that only measure (`blackdetect`, `cropdetect`, `signalstats` without `out=`, ...) are not counted and not accepted: what they are for is not in the pixels.

Milliseconds for a 1080p frame on one thread, against the filter in stock 6.1.1 on one thread (its time less that of `null`; one run each, on a
shared machine). Filters that ffmpeg has only in C gain most; against its hand-written SSE2 of `removegrain` the search for the closest pixel loses:

| | ffmpeg | code | | ffmpeg | code |
|---|---|---|---|---|---|
| `cas=.5` | 38.2 | 3.2 | `removegrain=2` | 3.1 | 1.2 |
| `colortemperature=4000`, rgb24 | 21.0 | 1.1 | `removegrain=1` | 0.7 | 0.7 |
| `huesaturation=40:.2:.1:r+g`, rgb24 | 26.1 | 2.8 | `removegrain=10` | 1.1 | 1.7 |
| `selectivecolor`, 3 ranges, rgb24 | 54.7 | 7.1 | `removegrain=15` | 1.0 | 2.5 |
| `xmedian` of 3 | 56.5 | 0.4 | `scroll=hpos=.3` | 0.4 | 0.5 |
| `chromahold=red:.3:.1` | 3.6 | 0.5 | `swaprect` | 0.6 | 0.4 |
| `colorkey=white:.3:.2`, bgra | 10.7 | 1.7 | `edgedetect`, gray | 55.3 | 5.7 |
| `hsvkey=30:.5:.5:.3:.2`, yuva420p | 63.4 | 2.1 | `lut3d`, gbrp | 50.9 | 8.2 |
| `despill`, bgra | 17.5 | 7.3 | `stereo3d`, rgb24 | 2.6 | 1.8 |
| `monochrome` | 19.1 | 2.0 | `xbr=2`, bgr0 | 215.8 | 52.1 |
| `chromanr` | 121.5 | 27.3 | `hqx=2`, bgra | 147.0 | 29.4 |
| `yaepblur` | 43.9 | 7.0 | `epx=2`, rgba | 7.5 | 10.2 |

Warps and the filters that came with them, ms for a 1080p frame (yuv420p unless said), against a stock ffmpeg 6.1.1. One run on a shared machine:

| filter | here, 1 thread | 4 | ffmpeg, 1 thread | 4 |
|---|---|---|---|---|
| `rotate=.1` | 5.4 | 1.4 | 20.4 | 6.5 |
| `shear=.1:.1` | 6.1 | 1.4 | 33.0 | 10.2 |
| `perspective=50:30:W-70:40:20:H-30:W-40:H` | 6.4 | 2.1 | 11.2 | 4.3 |
| `lenscorrection=k1=-.2:k2=.1` | 3.7 | 0.92 | 5.0 | 1.8 |
| `vignette=dither=0` | 0.82 | 0.25 | 6.3 | 5.5 |
| `deband` | 2.9 | 0.73 | 14.6 | 6.3 |
| `gradfun` | 2.4 | 0.65 | 1.4 | 1.2 |
| `guided` | 17.4 | 5.1 | 449.6 | 153.4 |
| `noise=alls=20` | 0.53 | 0.16 | 0.45 | 0.20 |
| `chromakey=green:.2:.1`, yuva420p | 5.6 | 1.5 | 56.4 | 17.1 |
| `geq='p(X,Y)*0.7+20'`, gray | 0.22 | 0.05 | 55.5 | 16.2 |
| `geq='p(X+9*sin(Y/20),Y)'`, gray | 2.9 | 0.72 | 99.2 | 27.8 |
| `colorspace=all=bt2020:iall=bt709` | 7.8 | 2.0 | 9.3 | 3.6 |
| `displace` | 0.92 | 0.23 | 4.9 | 1.4 |
| `geq='p(X,Y)*(1-hypot(X-W/2,Y-H/2)/W)'` | 2.1 | 0.54 | 189.1 | 50.1 |

`gradfun` is slower than ffmpeg on one thread: ffmpeg keeps running sums, and its last step is hand-written SIMD.

Filters that take noise away, and `v360`, measured the same way (`owdenoise` and `nlmeans` on fewer frames):

| filter, yuv420p | here, 1 thread | 4 | ffmpeg, 1 thread | 4 |
|---|---|---|---|---|
| `bitplanenoise=1:1` | 0.75 | 0.21 | 7.5 | 7.5 |
| `pp7=8` | 19 | 8.2 | 58 | 58 |
| `vaguedenoiser` | 30.1 | 8.56 | 85.8 | 85.6 |
| `owdenoise` | 391 | 190 | 2248 | 2249 |
| `nlmeans=r=5` | 113 | 56.3 | 216 | 152 |
| `nlmeans` | 1802 | 779 | 1882 | 1822 |
| `v360=e:flat:w=1920:h=1080` | 9.16 | 4.4 | 43 | 14.6 |
| `v360=c3x2:e:cubic` | 54.1 | 14.9 | 158 | 52.9 |

On four threads `owdenoise` and `nlmeans` gain only a factor of two; why has not been looked into.

### Pictures of a sphere

For `v360` nothing about the place of a pixel depends on the picture, so `v360.rb` works it all out while the model is made: from the pixel of the result to a
direction, turned, and to a place in the input, in float32 and with the C library's functions, in the order of `vf_v360.c`. The model has a plane of places and two planes of
fractions; the weights of the kernel are computed from the fractions as the picture is made. Where the 4 x 4 pixels are no block of the picture (at its edges, over a pole, from one face of a cube to the next), they
are put together as blocks below the picture, so that all pixels are read alike. The model is large (25 MB for a 1080p gray frame to a flat view).

There are 12 of ffmpeg's projections, each as input and as output: `e he c3x2 c6x1 c1x6 flat sg fisheye dfisheye cylindrical mercator ball`, and the kernels `near line lagrange9 cubic sp16`. The others are refused by name,
as are `alpha_mask` and `out_stereo`: 6.1.1 never writes the second picture of a stereoscopic result, so its pixels are whatever was in memory. With `in_stereo` it reads the first picture alone, and so does the model.

### An expression for each pixel

`geq` is a small compiler (`geq.rb`). What the expression makes of the place alone (`hypot(X-W/2,Y-H/2)`) is worked out while the model is
made, with the C library's own functions, and is a plane of numbers in the model; what it makes of one pixel is a table of 256; the rest is arithmetic
on doubles, which rounds as in C. So a function that does not (`sin`, `pow`) may have the place or one pixel in it, and not both, or two pixels: that is
refused, as are a division by what may be 0, sums over the frame, `st`, `random`, `T` and `N`. Pixels are read at places that are known, or computed from pixels.
Three things that ffmpeg 6.1.1 does are kept: `alpha_expr` that is not given is 0, not 255 as documented; a minus before `lerp`, `gauss` or `squish` is
lost; and `p(X,Y)` in the last column or row is the pixel before it. A build without the last two (`--like`) is followed in them.

### Filters over time

A model stays a function, without memory: what such a filter makes of frame *t* is made of the frames around it, and these are inputs,
`x0@-1` for the first plane of the frame before. Everything in front of the filter is in the model once for each of them. A filter that
makes several frames of one group (`yadif=1`, `telecine`) has outputs `y0`, `y0@1`. The property `window` says how a video of *n* frames is
run, and `UopGen::Vision::FFmpeg.groups(model, n)` is that as code, for each run the numbers of its input frames and how many results there are:

    yadif=1          frames=-1,0,1 first=0 step=1 after=0,0 ... end=1      the first and the last frame are their own neighbours
    tmedian          frames=0,1,2 ...  after=2                             two results less than frames
    atadenoise       frames=-4,...,4   ... end=4                           behind the end ffmpeg takes frame n - 4 again and again
    bwdif            ... edges=first,last                                  other models for the ends: `to_model(..., edge=["first"])`

`tblend`, `tmedian`, `tile` and the like go behind another filter over time; one that repeats the first or the last frame (`tmix`,
`yadif`) does not, because it would repeat what the other makes. `tile` with frames left over, `atadenoise` on fewer frames than it needs (6.1.1 hangs)
and deinterlacers that ask each frame for its field order are refused; `setfield`, `setparams` or `parity=` answer that.

`frames.rb` compares every frame with ffmpeg, on videos of 1 to 12 frames. Milliseconds for a 1080p yuv420p frame, one run on a shared machine,
stock 6.1.1 less the time of `null`. `yadif`, `bwdif` and `w3fdif` have hand-written vector code there; `bwdif` is a tie, whose numbers
move by a third from run to run:

| | code, 1 thread | 4 threads | ffmpeg, 1 thread | 4 threads |
|---|---|---|---|---|
| `yadif` | 2.3 | 1.1 | 3.3 | 1.6 |
| `bwdif=0` | 1.6 | 0.5 | 1.2 | 0.8 |
| `w3fdif=mode=0` | 0.8 | 0.2 | 1.5 | 0.6 |
| `kerndeint` | 0.6 | 0.2 | 7.9 | 7.7 |
| `atadenoise` | 2.8 | 1.5 | 8.7 | 3.1 |
| `dedot` | 1.5 | 0.4 | 16.7 | 6.2 |
| `amplify` | 1.2 | 0.4 | 23.9 | 7.2 |
| `tmix=5` | 0.7 | 0.2 | 6.4 | 1.9 |
| `tmedian` | 0.6 | 0.2 | 48.0 | 15.0 |
| `tblend=all_mode=difference` | 0.4 | 0.1 | 0.4 | 0.2 |
| `interlace` | 0.3 | 0.1 | 0.3 | 0.3 |
| `super2xsai`, rgb24 (one frame) | 12.3 | 2.7 | 16.9 | 5.1 |

A filter that goes by the number of its frame (`fade`) gets it as a further input of four bytes, one for each frame that it
is made of, so the model stays one function of its inputs. `fade` by time, and `fps`, also need the times of the frames: `run.rb`
says them, and without them they are refused. `fps` and `setpts` only say which frames there are and when, so they are no part of the
model. `fps` is refused behind a filter over time or one that takes frames out, and nothing takes frames out behind it or behind `fade`.
`setpts=N/FRAME_RATE/TB` is refused where ffmpeg's `double` cuts a frame's time short by half a frame or more, which it does for raw frames.

`lagfun` keeps a float32 for each pixel from one frame to the next. Its model takes that as further inputs `s0`, `s1`, ... (zeros at
the start) and answers their next values as `s0_new`, ... (`state=n` in the property `window`); `run.rb` feeds them back and
filters such frames one at a time, the rows of each on several threads. The float32 is always a byte that was multiplied by `decay`
some number of times, so the state is that byte and that number, and the model is exact integers and two tables. A decay that needs
more than 4096 ages (above about 0.998 and below 1) is refused. Nothing that looks at several frames or takes frames out goes behind it.

`freezeframes` of one video (`split`) is only another order of its frames; of two it is one of the graphs below. `mpdecimate`, `decimate` and `thumbnail`
choose frames by their pictures, which is not part of the model: module `Chosen` (`view.rb`) does their arithmetic (block sums in
integers, histograms and their squared errors in double) and `groups(model, n, frames)` asks for the frames it looks at. So each must
come first: filters that change the pictures go behind it. Behind `mpdecimate` and `thumbnail` the times have gaps, so `run.rb`
wants `setpts=N/FRAME_RATE/TB` there, except for `thumbnail` with `-frames:v 1` to a picture file. `decimate` changes the rate; its
`ppsrc` and `mixed` are refused.

## Decoding and encoding

An ONNX model has no files, no streams and no memory from frame to frame, so the codecs stay in ffmpeg and the model is between two of them:

    ruby scripts/uopgen/vision/run.rb -v 'ffmpeg -i in.mp4 -vf "unsharp,scale=1280:720" -c:v libx264 -crf 20 out.mp4'

    ffmpeg -i in.mp4 | raw frames | the compiled model, a frame for each thread | raw frames | ffmpeg -i pipe: -i in.mp4 ... out.mp4

The file is the one that the command itself makes: pixels, times, sound, title, aspect, range and matrix (`video.rb` compares them; for the
timings below the bytes are the same too). Two runs on one frame tell the formats and marks that the decoder gives and the encoder takes.
Filters over time work too, with the output's frame rate and first time as ffmpeg has them. Refused: `-ss`, `-r`, `-map`, `untile`, `select` or `mpdecimate` without `setpts=N/FRAME_RATE/TB` behind it, `interleave`
(ffmpeg gives each part the duration of the whole), results that are marked as interlaced only now and then (`telecine`), frames that are not at equal times, and formats that the models do not have.

**Several inputs** (`-i` more than once): an input that no filter reads only lends its sound and other streams, as in ffmpeg. A graph
may read the video of up to four inputs, `[1:v]` or without labels in their order, and `run.rb` runs a decoder for each. The
model has the planes of each as its own inputs (`x0`..., `u0`...), and its property `window` says which frames go together (`sync=`,
`FFmpeg.synced`): what `framesync.c` makes of `overlay`, `blend`, the stacks, `lut2`, the `masked...` filters, `mix`
and the others of that kind (as long as the longest video with the last frame of each again, or with `shortest=1` as long as the
shortest; `mergeplanes` and `threshold` end with the first that does, `displace` with the first video, and `premultiply` is refused if
that ends first), `streamselect` up to the end of the shortest, `remap` as long as its first input (its maps are
videos in gray16le, of which the model reads the bytes; its source must be the first input), the frames that `xfade` takes while it
goes from one video to the other (57 of its 58 named transitions; refused: `custom`, an expression, and `slideleft`, `slideup`, `revealleft` and `revealup` when the offset is a whole number
of frames, for their first frame then reads memory beside the picture), the two halves of `concat` (two videos, no sound), and the
`replace` of `freezeframes`. All videos must be at equal times of one rate and time base, or be a single picture. Refused too: a
`framepack` of two videos (6.1.1 ends
while it still holds the last frame of the video that ends first, or not, as its frames happen to arrive), a filter over time or one that counts the frames anywhere in such a graph, `eof_action=pass`, `repeatlast=0`, two ways of
putting frames together in one graph. `scale2ref` of two videos puts no frames
together: each of its two results is of one of them.

1920x1080, 200 frames of H.264, 4 cores, seconds, measured with the Python runner that `run.rb` replaced; the container's own ffmpeg 6.1.1, best of 2. The second number has the start of the
script, the two probes and the C compiler in it, 1 to 4 s for any length:

| filters | output | ffmpeg | the runner | with its start |
|---|---|---|---|---|
| none (`null`) | raw | 1.8 | 2.1 | 3.2 |
| `unsharp` | raw | 2.9 | 2.3 | 3.5 |
| `scale=1280:720:flags=lanczos,unsharp` | raw | 2.6 | 2.2 | 3.9 |
| `format=gbrp,colorbalance,vibrance,format=yuv420p` | raw | 7.0 | 2.9 | 5.2 |
| `median,sobel` | raw | 13.1 | 2.4 | 5.9 |
| `median,sobel` | libx264 veryfast | 18.9 | 7.1 | 10.7 |

Decoding alone takes 1.8 s, which is why light filters gain nothing: the pipes cost what the filter saves.

What a codec does could be a model in part. The transform, motion compensation and the loop filter are arithmetic on blocks; the entropy
coding (CABAC, Huffman) is one bit after another, each depending on the last, and an ONNX `Loop` for that would be far slower than any
decoder. H.264's intra prediction and deblocking also depend on blocks before them. Nothing of it is done here. A learned codec's networks
are ONNX as they are, with the same exception: its entropy coder.

### In GStreamer

A filter there is an element of the pipeline (`decodebin ! videoconvert ! filter ! x264enc ! mp4mux`), a subclass of `GstVideoFilter`: caps
negotiation settles format and size (`transform_caps`, `set_info`), and `transform_frame(filter, in, out)`, or `transform_frame_ip`, is
called for each frame with the planes and their strides. `visionfilter` (`tools/vision-gst`, 300 lines of C) is one that runs a compiled model:

    tools/vision-gst/build.sh ~/gst/libgstvisionfilter.so        # needs libgstreamer-plugins-base1.0-dev
    ruby scripts/uopgen/vision/cli.rb -o kernel.so 'ffmpeg -s 1920x1080 -pix_fmt yuv420p -i in -vf "unsharp,scale=1280:720" out'
    GST_PLUGIN_PATH=~/gst gst-launch-1.0 filesrc location=in.webm ! decodebin ! videoconvert ! videoscale ! \
        visionfilter location=kernel.so ! vp8enc deadline=1 ! webmmux ! filesink location=out.webm

A model is for one format and one size, so these are the element's only caps, and `videoconvert ! videoscale` before it make what it wants.
The library says them itself (`image_video`, from the `video` property of the model). Times, frame rate and the pixels' aspect pass as they are,
also when the filters change the aspect (`transpose`, `scale` in one direction); colorimetry passes between Y'CbCr formats, with what the
filters make of it. `threads` share each frame. Planes whose rows have gaps are copied. Not there: yuv440p, which GStreamer does not have,
other memory than the CPU's, filters with several inputs, filters over time (the element refuses such a library), a size that changes, and a conversion to RGB by the matrix that the caps name: the
model has BT.601 unless the filters say another (`scale=in_color_matrix=bt709`), and HD video is mostly BT.709.

`gst.rb` compares 17 pipelines, one for each kind of format and also of sizes with gaps, with the models in ONNX Runtime, the times, and what is
refused. Milliseconds a frame, 1080p I420, one picture again and again (`imagefreeze`), one run; GStreamer 1.24.2's elements do like work, not
the same pixels:

| | 1 thread | 4 threads | GStreamer's element | 1 thread | 4 threads |
|---|---|---|---|---|---|
| `hflip` | 0.27 | 0.08 | `videoflip` | 1.11 | |
| `hue=h=30:s=1.4` | 0.44 | 0.19 | `videobalance` | 1.10 | |
| `scale=1280:720:flags=bilinear` | 0.59 | 0.22 | `videoscale` | 1.42 | 1.04 |
| `format=rgb24` | 0.67 | 0.28 | `videoconvert` | 2.28 | 1.06 |
| `boxblur=2,removegrain=2,hue=s=1.3` | 3.67 | 1.53 | | | |

GStreamer's own `onnxinference` is another thing: it passes the picture on as it is and attaches the model's result as tensors
(`GstTensorMeta`), for detectors.

## From OpenCV code

`scripts/uopgen/vision/cv.rb` has OpenCV's functions on images that record what is done with them:

    require_relative "scripts/uopgen/vision/cv"
    CV = UopGen::Vision::OpenCV
    edges = ->(img) { CV.morphologyEx(CV.GaussianBlur(img, [5, 5], 0), CV::MORPH_GRADIENT, nil) }
    model = CV.trace(edges, [1080, 1920])        # custom: true keeps the nodes of nfcxx.opencv
    fast = CV.jit(edges)                         # fast.(string_of_pixels, [1080, 1920]), as native code

Custom nodes are lowered by ONNX functions or by this repository's compiler. `--custom` puts the definition of each `nfcxx.*` node in the
model as a `FunctionProto` with an overload for its size, so that any runtime can inline it. The default does not go through them:
`Nodes.lower` writes the standard nodes of the whole chain at once, because a function is lowered on its own and the filters on both
sides of its border would not be fused. `host.rb` compiles that.

Both give `ai.onnx` operators only, unless asked for custom ones. A function of two images (`add`, `subtract`, `absdiff`,
`max`, `min`, `bitwise_*`) is written in standard operators in `cv.rb`: not proved, but tested on all 65536 pairs. An image may
have three channels, `[1, H, W, 3]` in the model; filters run on each.

## Colours and sizes

`nfcxx.opencv::CvtColor`, `InRange` and `Resize` and `nfcxx.ffmpeg::scale` read and write several planes. Their definitions are exact integer
arithmetic in `ai.onnx` operators (`scripts/uopgen/vision/ints.rb` keeps the range of every value, and refuses what could leave int32), written
after the C and the assembly. The programs round in ways that a formula does not give:

- **OpenCV** (`filters/resize.rb`): `cvtColor` between BGR, RGB, gray, YCrCb and YUV, and to HSV, equal on all 2^24 colours; `resize` with
  `INTER_NEAREST`, `LINEAR`, `AREA`, `LINEAR_EXACT` and `NEAREST_EXACT`. `INTER_LINEAR` drops 4 bits after the columns and 16 of each
  product after the rows. `INTER_CUBIC`, `INTER_LANCZOS4`, `INTER_AREA` with broken factors, and HSV to BGR are computed in floating point, by code that
  depends on the machine: refused.
- **ffmpeg** (`filters/swscale.rb`): `initFilter`'s weights for ten algorithms (`bicubic bilinear area neighbor bicublin gauss sinc lanczos
  spline experimental`), the ranges, matrices and chroma positions, and the flags that choose the rounding. Without `accurate_rnd` the
  columns are the sum of the upper halves of 16-bit products, but the last two rows of the frame are done by other code that rounds
  differently, so the model does them apart. yuv420p to rgb24 of the same size is a third way (`yuv_2_rgb.asm`), and so is RGB whose sum
  leaves 32 bits. This is x86-64 with AVX2; other processors have other assembly for the default flags.
- Refused: `fast_bilinear`, one YUV matrix to another, RGB of an odd width to a chroma of half of it (swscale reads past the row), bgr24 where
  MMX writes it, more than 8 bits.

`front.rb` compares every option above with the programs, and 150 random chains of `scale` and `format` (`SCALES=n SEED=s` for others).
Two ffmpegs, stock 6.1.1 and Ubuntu's, agreed with the models and with the native code on 1289 more.

## As native code

`scripts/uopgen/vision/host.rb` compiles such a model without a runtime, 6 to 150 times faster than ONNX Runtime runs it:
[uop-host-image.md](uop-host-image.md).

## Not there

More than 8 bits, alpha, semi-planar formats (nv12), float kernels (`gblur`,
`filter2D` with a divisor that is no power of two), OpenCV's `medianBlur`, borders of a constant colour, and a filter of ffmpeg that
runs the graph.

nfcxx's Lean frontend lowers `List.toArray` as a structure, and the first use of the array ends the program ("array
operation on a non-Array value"). `Fuse.lean` builds its array by pushes (`arrayOf`).
