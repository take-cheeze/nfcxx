# Metis program generator in Ruby (`scripts/uopgen/metis_gen.rb`)

`scripts/uopgen/metis_gen.rb` turns a traced, calibrated int8 CNN graph into one AxScript program for the Axelera Metis
AIPU (Voyager SDK 1.9, the alto compiler) plus its constant tensors. It is a port of the generator half of the `mtg`
frontend (`~/layerprof/mtg` on the Metis host: `lower.py` and the `Emitter` of `metis.py`). Stdlib-only CRuby 3.3.

| file | what |
|---|---|
| `targets/metis_nd.rb` | dense C-order arrays with numpy's dtypes, float32 / float18 rounding, Python float `repr`, the blob files |
| `targets/metis_lower.rb` | graph -> Metis IR: channel layout (64-channel blocks), swICR stem with the maxpool border, fused residual, offset storage, stem bias, MVM bias row |
| `targets/metis_onnx.rb` | a quantized ONNX model -> that graph, without Python (see "From ONNX") |
| `targets/metis_emit.rb` | IR -> program: segments by spatial size (batch 1 / B28 / HALF / BB), buffer homes, weight packing (`pack_weight`, swICR stem, block-diagonal depthwise, bias rows, residual identity tiles) |
| `targets/metis_stream.rb` | IR -> the core's task stream, without AxScript and alto (`--axm`, see "Task streams") |
| `targets/metis_{tasks,dpu,kernel_c}.rb`, `targets/stored_zip.rb` | what that shares with `tools/metis-llm/plamo3/taskstream`: the stream's words, DPU programs, the C around a stream, the container |
| `metis_gen.rb` | the CLI (`--compare` checks against the Python generator) |

## Pipeline

```
Metis host (Python, SDK venv)                      anywhere with Ruby
model + calibrate / PTQ (tinygrad, torch)
export_rb.py MODEL DIR  -> graph.json/.bin  --->  ruby scripts/uopgen/metis_gen.rb DIR OUT
                                                    -> mir.json/.bin, net_src.py, consts.json/.bin
metis_rb.py OUT [REF.pkl]  <-----------------------
  compile net_src.py with consts (alto), run, check bit-exact vs exec_tg on mir.json, time
```

What stays in Python: model definition, calibration / quantization, tracing (tinygrad, torch), the device op wrappers
(`fused_conv.py` subclasses SDK compiler classes), compiling (`axelera.compiler`), the runtime, and the bit-exact
tinygrad executor of the IR (`exec_tg.py`).

## Task streams

    ruby scripts/uopgen/metis_gen.rb DIR OUT --axm=OUT/model.axm --axkernelcc=VENV/bin/axkernelcc

writes the finished model. Of the SDK only `axkernelcc` (a native C compiler) is used: no Python, no alto. `metis_stream.rb` takes the
same lowered IR, segments and weight packing as the AxScript emitter and differs in what it does with them:

- **No copies.** An operation writes where its result has to be: a residual's slot, a concat's part, an image's place in the
  next segment's batch. alto's program gathers batches in L2 and copies them back.
- **Weights ahead.** A step's weights, scales and biases are one blob in the order the core reads them, on its way into L1 while
  steps before it compute. So is the next image.
- **The IMC filled ahead.** The array has 4 sets. A step's weights go into sets the running step does not use, while that computes.
- **Steps queued behind one another.** A step's commands are issued while the one before runs. Its IFDs wait for that one's ODR with a
  hardware token, not the core with a software one.
- **L2.** The blobs that are loaded most often (a batch gathered from smaller ones loads its weights again) stay in L2, up to `--l2=MB`
  for each core, 7.5 unless told otherwise. The runtime loads no pool above about 8 MB there, and `--l2=0` leaves L2 to other models.
- **L1** is allocated from the steps each buffer is live in. Where it is short, blobs start later; if
  that is not enough, the smaller batches of `--fallbacks` are tried in turn.

On the card (h8, 2026-12-25, power limiter off, both builds on the same day), all outputs bit-exact with `exec_tg` on the IR
(8 to 32 images):

| model | us/image (1 core): alto | ours | images/s (4 cores): alto | ours |
|---|---|---|---|---|
| ResNet-18 | 872 | 573 | 3631 | 5172 |
| ResNet-50 | 1902 | 1444 | 1761 | 2090 |
| MobileNetV2 | 1952 | 1480 | 1858 | 2410 |
| MobileNetV3-Small | 1347 | 886 | 2299 | 2932 |

That was before the IMC was filled ahead, steps were queued and L2 was used. With those, against the same streams without (h8, the
same day, all bit-exact on 8 images; images/s vary by some 5% from run to run, here the last run):

| model (224 pixels unless noted) | us/image (1 core): before | now | images/s (4 cores): before | now |
|---|---|---|---|---|
| ResNet-18 | 573 | 494 | 5243 | 5811 |
| ResNet-50 | 1443 | 1179 | 2086 | 2907 |
| ResNeXt-50 | 1897 | 1540 | 1432 | 1930 |
| MobileNetV2 | 1480 | 1253 | 2405 | 2860 |
| MobileNetV3-Small | 886 | 720 | 2826 | 3800 |
| SegNet, 128 | 572 | 451 | 1898 | 2167 |
| RsNet, 128 | 648 | 487 | 4026 | 5324 |
| AttnNet, 112 | 147 | 127 | 17160 | 19546 |
| TinyNet | 554 | 505 | 5856 | 6309 |
| TinyDet | 546 | 493 | 5014 | 5360 |
| YOLOv8-like (256) | 1026 | 919 | 1899 | 2077 |
| UNet | 1055 | 1008 | 1562 | 1723 |

What each part gave, us/image on one core and images/s on four, added one after another:

| model | before | L2 | + IMC ahead | + queued steps |
|---|---|---|---|---|
| ResNet-18 | 573, 5243 | 569, 5592 | 532, 5951 | 503, 5846 |
| ResNet-50 | 1443, 2086 | 1418, 2437 | 1432, 2393 | 1177, 2876 |
| MobileNetV2 | 1480, 2405 | 1479, 2452 | 1413, 2547 | 1264, 2851 |
| MobileNetV3-Small | 886, 2826 | 853, 3460 | 774, 3625 | 719, 3796 |

The last column also has a faster planner and better estimates of the steps' cycles. The rest of a step's cost is still about its
matrix words; how long the commands take to issue was only inferred from a fit over these four models (some 4,400 cycles a step).

The general bilinear `resize` and `attn` came later that day, so every operation the lowering emits has a stream now. Ours on the
card, bit-exact on 8 images, next to alto's times of 2026-12-06 (128 images; the power limiter's state then is not recorded):

| model | input | us/image (1 core): alto | ours | images/s (4 cores): alto | ours |
|---|---|---|---|---|---|
| SegNet (a resize of 64 to 100) | 128 | 10821 | 572 | 276 | 1898 |
| RsNet (five resizes) | 128 | 776 | 648 | 3739 | 4026 |
| AttnNet (2 heads over 196 tokens) | 112 | 234 | 147 | 12579 | 17160 |

At 224 pixels: SegNet 951, RsNet 961 and AttnNet (784 tokens) 664 us/image, bit-exact as well; alto's AttnNet does not fit L1 there
without a smaller batch. One attention alone was bit-exact with heads of 64, 128 and 192 channels and 64 to 784 tokens.

- **resize** is a pass over the columns and one over the rows, each to int8. The blend's weights come again after a period
  (64 to 100: every 25 outputs), so a step computes up to 8 neighbouring outputs from up to 8 inputs with one set of weights, everywhere
  that set comes again. The cuts are chosen by an estimate of the cycles.
- **attn** runs a head and an image at a time: the keys go into the IMC as weights, transposed; the scores to L1 as fp16; one DPU
  program a row turns them into int8 numerators and 1 / sum; the values go into the IMC for the last product. A scale below 2^-14 is
  refused (fp16 would lose bits float18 keeps).

Also bit-exact, not timed against alto: TinyNet, UNet, TinyDet, YOLOv8-like, ResNeXt-50 (random weights).

When each copy starts and where each buffer is in L1 is planned by `scripts/uopgen/stream_plan.rb` ([uop-stream-plan.md](uop-stream-plan.md)),
which knows nothing of the Metis.

What the hardware does and the SDK does not say:

- An IFD command walks at most 4 dims. A read outside a dim's range gives `pad_val`, but not outside the last (vector) dim's: there
  it reads whatever is there. The -128 word of an MVM bias row therefore needs a dummy last dim of one word, and a 1x1 kernel's batch
  has to be folded into its rows.
- The IAU's registers live from one command to the next, so a sum too long for its memory is a loop between two short programs.
- DPU opcode 9 is `min`.
- An IMC set can be written while another one computes.
- An ODR's `produce` token to an IFD comes when its last word is in L1.
- The runtime refuses a constant pool of no bytes.
- `vtrsp_mode` 1 transposes 64 words by 64 bytes, but only on an ODR. The IFD that loads the IMC takes the bits and ignores them.

`tests/uop/metis/test_metis_stream.rb` runs generated streams in an interpreter with these rules (`metis_sim.rb`) and compares every
output with the IR evaluated directly. It has no notion of time, and its lookup table is only the same on both sides, not the
hardware's.

## From ONNX

`metis_gen.rb MODEL.onnx OUT [--axm=..]` takes a CNN with `QuantizeLinear` / `DequantizeLinear` pairs, as onnxruntime's static quantization
writes them, and needs no Python. `OUT/io.json` has the scales of the input `x` and of the outputs.

- **A pair is a range, not a scale.** The Metis wants scales without a zero point (int8, or 0..255 after a relu), so the importer reads the real
  values a pair can stand for and picks its own scale. Concats, pools and slices share one between operands and results. int8 weights stay as
  they are if they are within -127..127.
- **Functions** are trees of `scripts/uopgen/expr.rb`, the ones the Hexagon kernels are rendered from. What reads one value only, in one op or in
  pieces (`x * HardSigmoid(x)`), becomes one tree, and goes into the convolution before it as a relu, a clip or a table of 16 straight pieces.
  The table is constant past the range it was made for. Without a pair between the convolution and the function, the range is what the
  weights can reach, less what the function's result does not show.
- **Sums** of operands with scales of their own are a new op, `qadd` (`a ka + b kb + c`, two `fma`s of the DPU). One scale for both cost up to a
  factor of 6 in resolution: ResNet-50's outputs had a cosine of 0.86 to the float model's, now 0.96. Only the task stream (`--axm`) has
  it, so no AxScript is written for such a model.
- **Lopsided values** (a hard swish's go from -0.375 to some large value) would use half of int8, so they get a zero point. The convolution
  that reads one takes it out in its bias and pads with it. A product does it in the DPU: `qmul`, `(a - za) (b - zb) k + zo`, three `fma`s; its
  gate stays float16 if a convolution makes it. Like `qadd`, only the task stream has it.
- Anything else (asymmetric padding, a view that nothing puts back, an unknown op, transformers) is an error with the op's name.

300 ImageNet images, right answers and cosine of the outputs to the float model's; time on one core and images/s on four (H8, 2026-12-26). The
card's outputs are bit-exact with the lowered IR on 8 images of each.

| model | float | onnxruntime int8 | Metis | cosine: onnxruntime | Metis | us/image | images/s |
|---|---|---|---|---|---|---|---|
| ResNet-18 | 212 | 217 | 217 | 0.998 | 0.997 | 546 | 5713 |
| ResNet-50 | 241 | 238 | 239 | 0.988 | 0.964 | 1392 | 2323 |
| MobileNetV2 | 220 | 216 | 230 | 0.584 | 0.567 | 1075 | 3196 |
| ShuffleNetV2 | 218 | 220 | 217 | 0.989 | 0.988 | 442 | 6608 |
| MobileNetV3-Large | 235 | 221 | 211 | 0.841 | 0.827 | 2505 | 932 |

MobileNetV3 is still the weakest. Before lopsided values had zero points and gates were float16, its cosine was 0.706 and 207 answers were right.
Most of what is lost is lost in onnxruntime too: after the first depthwise block both are at 8 dB of signal to noise.

## Formats

A blob is `NAME.json` + `NAME.bin`: the document, plus `"tensors": {key: {dtype, shape, offset}}` for the little-endian
C-order bytes (8-byte aligned). In the document a tensor is `{"t": key}`, a DPU LUT `{"lut": key}` (its packed 64-float
table) and a numpy float32 scalar `{"f32": value}`.

- `graph.json`: `{version: 1, nodes: [{kind, name, srcs, shape: [C, H, W], dtype, layer: {...}}], outputs}`. `layer`
  holds the mtg layer's attributes (`w m b stride padding groups relu clip_hi lut out` for convs; `k s p`, `scale`,
  `out_hw align`, `heads scale out_scale exp_l inv_l`, ...). `inv_l` (attention) is the reciprocal LUTs for the padded
  key count, precomputed on export (numpy `linspace` / `exp` are not re-derived in Ruby).
- `mir.json`: `{ops: [{kind, name, srcs, a}], t: {name: {c, creal, h, w, dtype, off, u8, cmap}}, outputs, padneg, notes}`.
- `consts.json`: `{consts: {name: tensor or null}, segments: [[first op, last op, batch]]}`.

## Checking it

`metis_gen.rb DIR OUT --compare` compares OUT with the Python generator's `py_mir`, `py_src.py` and `py_consts` that
`export_rb.py` writes next to the graph: every IR attribute and tensor (dtype, shape, values), the program text line for
line, and every constant. Floats are compared exactly; that needs numpy's rounding at each step (float32 sums of folded
offsets, `rint` half to even, float18 by the uint32 bit trick) and Python's `repr` in the program text.

2026-12-08: identical on all 16 models (with `--lower=mvm_bias_real=0` against the Python lowering before it got the
same guard; 4 of them re-checked with both defaults on). That covers
ResNet-18/34/50, ResNeXt-50, MobileNetV2, MobileNetV3-S-like, YOLOv8-like, UNet, SegNet, TinyDet, TinyNet, AttnNet,
RsNet and the three real-weight (torchvision, post-training quantized) models: ResNet-50, MobileNetV2 and
MobileNetV3-Small. Generation takes 0.9 to 58 s (ResNeXt-50) on CRuby 3.3 without YJIT. Real ResNet-18 and
ResNet-34 were added later the same day, both identical, with the relu-add fold rule below on both sides (18 models).
Real ResNeXt-50 was generated without the Python oracle (skipped to save time; its card output is bit-exact).

On the card, Ruby-generated programs are bit-exact with `exec_tg` run on the Ruby IR (`metis_rb.py`):

| model | guard | us/image (1 core) | images/s (4 cores) | top-1 (496 images) |
|---|---|---|---|---|
| TinyNet | Python (`mvm_bias_real=0`) | 378 | 8393 | |
| TinyNet | real channels | 385 | 6933 | |
| MobileNetV2 (random) | Python | 2158 | 1711 | |
| MobileNetV2 (random) | real channels | 2132 | 1717 | |
| MobileNetV2 (torchvision) | Python | 2049 | 1711 | 77.2% (float 79.6%) |
| MobileNetV2 (torchvision) | real channels | **1952** | **1836** | 77.4% |

With every default on (real-channel guard, `post`, `halve`), the torchvision models end to end through Ruby
(`metis_gen.rb --fallbacks`, then `metis_rb.py`), all bit-exact on 496 Imagenette images:

| model | us/image (1 core) | images/s (4 cores) | card top-1 | float top-1 | Python-generated before |
|---|---|---|---|---|---|
| ResNet-50 (B28 = 2 fallback: B28 = 4 overflows L1) | 1901 | 1744 | 84.7% | 85.3% | 1986 us, 1616 images/s, 83.9% |
| MobileNetV2 | 1952 | 1839 | 76.8% | 79.6% | 2049 us, 1711 images/s, 77.2% |
| MobileNetV3-Small | 1347 | 2270 | 75.6% | 77.6% | 1346 us, 2269 images/s, 76.2% |
| ResNet-18 | 872 | 3846 | 78.2% | 78.8% | (first real-weight run) |
| ResNet-34 | 1324 | 2411 | 81.5% | 81.7% | (first real-weight run) |
| ResNeXt-50 32x4d (B28 = 1, segments <= 4: the L1 fallbacks) | 2766 | 1151 | 87.3% | 88.1% | (first real-weight run) |
| ResNet-101 (B28 = 2 fallback; 2026-12-24) | 2984 | 1149 | 82.9% | 84.5% | (first real-weight run) |

ResNet-101 (2026-12-24): the Ruby IR, program and constants are identical to the Python generator's (19 models now), and
the compile takes 476 s on the 6 GB host.

Check the card's power limiter before timing anything (`axdevice` prints `power-limit=`). It is saved as `off` on this
host, but after the 2026-12-24 reboot the card was live at 8.5 W: the saved value had not been applied.
`axdevice --set-power-limit off` applies it. Switching it 8.5 W / off / 8.5 W / off with unchanged binaries, both
rounds agreeing within 1% (means):

| model | 8.5 W: us/image, images/s | off: us/image, images/s |
|---|---|---|
| ResNet-18 | 909, 3412 | 874, 3721 |
| ResNet-101 | 3403, 1036 | 2984, 1149 |

The stem and 13 of the 1x1 convs keep the DPU bias add (bias out of range or too coarse for the MVM row).

A reference pickle (`real_resnet50.py quant`) is only valid for the `lower.py` that wrote it. ResNet-18's was older than
the last edit and differed from the card by up to 1.6; against `exec_tg` on the current IR the card is bit-exact.

ResNet-18/34/101 and ResNeXt-50 use `real_resnet50.py` with `ARCH=` (it now handles basic blocks: the m = 1/K weight scale
only for a 1x1 branch conv, and the maxpool output on stage 1's shared scale when block l1_0 has no downsample).
Top-1 differences of 0.6% are 3 images. MobileNetV3 is bound by IMC weight loads, so the extra MVM bias rows do not
make it faster.

`tests/uop/metis/test_metis_gen.rb` (run by `tests/uop/metis/run.sh`) checks the pieces without the SDK. It covers
`repr`, float18, transposes, the packers and bias blocks. It also builds a small ResNet-like graph and checks each
rewrite (stem border, offsets, fused residual with K = 4, the `res_snap_tol` refusal, MVM bias rows) and the program.

## Changes made during the port (both generators have them)

- `mvm_bias_real` (default on): the MVM-bias guard (`64 * max(m) <= mvm_bias_err`) looks only at the real output
  channels. Padding channels have m = 1 and bias 0, so before this any 1x1 conv whose width is not a multiple of 64
  never got the bias row (TinyNet: 3 convs, random MobileNetV2: 14 -> 1 kept DPU adds, real MobileNetV2: 19 -> 4).
  `--lower=mvm_bias_real=0` gives the old behaviour (the table above compares the two).
- A 1x1 conv reading the 64-channel graph input directly keeps its DPU bias add. The bias row needs a 2-block copy of
  its input, and the emitter never made one for the input. Found by `test_metis_gen.rb`; none of the models hit it.
- A relu add is always offset-stored, whatever its readers' offset fold. A conv reading an offset tensor folds
  `128 * m * sum(w)` into its float18 bias; a 3x3 conv whose fold is over `fold_max` (2048, now a `--lower` option)
  used to refuse the offset input. A relu add has no other way to store its output (the emitter has no add with
  relu), so basic-block ResNets failed with "an add with relu whose output cannot be offset-stored". Real ResNet-18's
  l4_1a folds up to 29973; its lowered IR scores 78.4% top-1 against the graph's 79.2% (the fold is one of the
  differences), and the card 78.2% (table above).

Two rewrites came from mtg while the port was under way (ported 2026-12-08):
- `post`: a per-channel multiplier after the activation, for per-channel output scales behind one shared LUT
  (MobileNetV3's hardswish). It is the last DPU chain step, `cdc.mul(P_<tag>)`. A conv with `post` is neither fused
  into a residual nor offset-stored.
- `halve`: a uint8 tensor that cannot be offset-stored (a reader is a QMul, or a depthwise conv whose offset fold is too
  large) is stored as v / 2 and its readers' m (or QMul scale) doubled. It used to be clipped at 127.
