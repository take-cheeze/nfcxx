# Running whole models on the Intel NPU

`run_model.py` runs an ONNX model on the NPU as a sequence of OpenVINO-compiled segments and checks the logits
against onnxruntime. It replaces the experiment scripts on the test machine (`port3/mixed_resnet50_segments.py`,
`port3/mixed_resnet50_dpu_full.py`, `whole_graph.py`, and three copies of the compile-and-cache code in
`dpu_layers.py`, `dpu_relu.py` and `dpu_ops.py`). The per-op walk no longer needs tinygrad.

OpenVINO's NPU compiler builds every segment. This tool only chooses the cut points, runs the blobs in order, and
measures. It is the baseline that our own descriptor work (`tools/npu-isa/dpu`) has to beat.

## Cut policies

| `--cut` | segments | ResNet50 device calls |
| --- | --- | --- |
| `op` | one per node; a Relu that is the only consumer of a Conv, Add or Gemm is fused into it; Flatten runs on the host as a view | 72 |
| `block --group N` | cut where a residual block ends: after an Add and its Relu, or its QuantizeLinear and DequantizeLinear in a QDQ model; N blocks per segment, then the classifier tail | 17 (N=1), 9, 5, 3, 2 (N=16) |
| `whole` | the whole graph | 1 |

`--mode copy` returns each output to a host array and feeds host arrays to the next call. `--mode chain` binds a
segment's output tensor directly as the next segment's input tensor. `--precision` sets the IO precision of every
segment (the network input is converted once). `--streams N` also measures throughput with N images in flight,
each on its own set of infer requests, and checks that every lane gives the single-run output. `--async` runs
those lanes from completion callbacks instead of one thread each; see below.

## Usage

On takecheeze-h8, with the OpenVINO build in `~/openvino_git` and the Python packages in `~/venv-tinygrad`:

```sh
export OPENVINO_COMPILE_TOOL=~/openvino_git/bin/intel64/Release/compile_tool
export LD_LIBRARY_PATH=~/ze-loader/lib
export NPU_BLOB_CACHE=~/npu-models-run/cache     # optional; blobs are cached by model hash
~/venv-tinygrad/bin/python run_model.py ~/models/resnet50_opset17.onnx --cut block --group 1 --mode chain --profile
```

The exit status is nonzero if top-1 differs from onnxruntime, or if a stream lane differs from the single run.

## Results: ResNet50 (opset 17, 1x3x224x224)

takecheeze-h8 (NPU 5020), OpenVINO 2026.4.1 Python package, blobs from compile_tool 2026.5.0, 2026-12-08. One
random input (seed 0). Latency is the median over 20 inferences (50 for `whole`, 10 for `op`). Every row agrees with
onnxruntime on top-1 (904), with a max logit difference of 0.0105 (logits up to 7.54). With seed 7, the max
difference is 0.0073, and the per-op and whole-graph outputs differ from each other by up to 0.0039, one fp16 step at
that magnitude.

Latency, one image at a time (ms):

| cut | calls | copy FP32 | copy FP16 | chain FP16 |
| --- | --- | --- | --- | --- |
| `op` | 72 | | 27.6 | 17.6 |
| `block` N=1 | 17 | 13.8 | 11.6 | 9.2 |
| `block` N=2 | 9 | | 7.6 | 6.7 |
| `block` N=4 | 5 | | 5.8 | 6.7 (min 4.6) |
| `block` N=8 | 3 | | 6.0 | 5.6 |
| `block` N=16 | 2 | | 4.7 | 5.0 |
| `whole` | 1 | 4.0 | 4.3 | 4.2 |

Throughput with `--mode chain`, FP16 IO, several images in flight:

| cut | streams | images/s | ms per image |
| --- | --- | --- | --- |
| `whole` | 1 | 318 | 3.15 |
| `whole` | 2 | 420 | 2.38 |
| `whole` | 4 | 421 | 2.38 |
| `block` N=1 | 2 | 183 | 5.48 |
| `block` N=1 | 4 | 193 | 5.19 |
| `op` | 4 | 92 | 10.8 |

What changed against the earlier scripts on the test machine:

- **Per-op walk: 0.61 s to 17.6 ms per image.** The old walk passed every tensor through tinygrad and float32 host
  arrays. Here it chains NPU tensors, and the remaining cost is 0.2 to 0.3 ms per device call.
- **17 segments: 16 ms to 9.2 ms.** FP16 IO halves the bytes at each boundary, and chaining removes the host copy.
  The FP16 gain needs care. Converting fp16 intermediates to float32 on the host is slow in numpy. An early version
  of this tool converted every intermediate after each inference, and that made FP16 look twice as slow as FP32
  (29 ms against 16 ms). Convert only the outputs.
- **Two or more images in flight** hide the per-call overhead. The whole graph goes from 3.15 to 2.38 ms per image,
  and the device saturates at two streams. Segmented runs gain more, because they have more host time to hide.
- **Fewer, larger segments always help, but chaining stops helping at 3 or fewer segments.** There the tensors are
  small next to the call cost, and the chain path's per-call tensor binding costs about as much as the copy.

## Results: int8 ResNet50 (QDQ)

`~/models/resnet50_qdq_real.onnx` is the same network with QuantizeLinear and DequantizeLinear around every conv.
The Relu is folded into the quantization, so a block ends in Add, QuantizeLinear, DequantizeLinear, and the block cut
follows that chain. Same machine and settings, FP16 segment IO; top-1 agrees with onnxruntime's QDQ run (904), with a
max logit difference of 0.23 to 0.31 (logits up to 7.76). One random input checks that the run is faithful, not the
accuracy of the quantization.

| cut | calls | latency (ms), chain | streams | ms per image |
| --- | --- | --- | --- | --- |
| `block` N=1 | 17 | 8.1 | 4 | 3.92 |
| `block` N=4 | 5 | 3.7 | 2 | 2.71 |
| `whole` | 1 | 2.4 | 2 | 1.17 |

**int8 halves the time per image**: about 855 images/s for the whole QDQ graph against about 419 for FP16, with
two streams. Each figure is from three alternating runs of 100 inferences per lane; copy and chain agree within 2%.
One earlier QDQ copy run gave 574 images/s and did not repeat, so compare repeated runs on this shared device.
`resnet50_qdq.onnx` gives the same times.

## Event-driven lanes (`--async`)

`--streams N --async` drives the same lanes without a host thread per lane. Each segment's completion callback binds
its output tensor to the next segment's input and starts it. The last segment's callback starts the lane's next
image. Segment k of one image then runs while segment k+1 of another runs, and no host thread blocks on a device
call. It needs device-only segments (`--cut block` or `whole`).

Same machine, FP16 IO, 100 images per lane. Every lane's output equals the single run. The first three rows were
measured twice, alternating threaded and async, and the repeats agree within 2%.

| model | cut | streams | threaded (images/s) | `--async` (images/s) | gain |
| --- | --- | --- | --- | --- | --- |
| FP16 | `block` N=1 (17 calls) | 4 | 199, 203 | 220, 221 | +9% |
| FP16 | `block` N=4 (5 calls) | 2 | 317, 319 | 368, 368 | +16% |
| FP16 | `whole` | 2 | 423, 421 | 426, 427 | +1% |
| FP16 | `block` N=1 | 8 | 207 | 221 | +6% |
| FP16 | `block` N=4 | 4 | 356 | 370 | +4% |
| int8 (`qdq_inet`) | `block` N=4 | 2 | 453 | 578 | +28% |
| int8 (`qdq_inet`) | `block` N=4 | 4 | 547 | 611 | +12% |
| int8 (`qdq_inet`) | `whole` | 2 | 833 | 866 | +4% |

The gain grows with the share of time spent between device calls: it is largest for short int8 segments and
disappears for the whole graph. Async lanes reach their peak at fewer streams than threaded lanes, and more streams
add little (FP16 `block` N=1: 220 at 4 streams, 221 at 8). Segmented int8 with async lanes (611 images/s) now
gets within 30% of the whole int8 graph (866).

## Accuracy on real images

`eval_imagenette.py` runs each model on the NPU (one blob, FP16 IO) and on onnxruntime's CPU provider. It uses the
Imagenette validation split, which holds 10 ImageNet classes, 3925 images. The label is the folder's ImageNet-1k
index. Preprocessing: shorter side to 256, center crop 224, ImageNet mean and std.

```sh
~/venv-tinygrad/bin/python eval_imagenette.py --data ~/imagenette2-320/val --json full.json \
    fp32=~/models/resnet50_opset17.onnx qdq_inet=~/models/resnet50_qdq_inet.onnx
```

takecheeze-h8, 2026-12-08, all 3925 images (21 minutes for four models, most of it onnxruntime):

| model | calibration | NPU top-1 (1000-way) | top-1 among the 10 classes | onnxruntime top-1 | NPU = onnxruntime | max logit diff |
| --- | --- | --- | --- | --- | --- | --- |
| `resnet50_opset17` (float) | none | 84.71% | 99.69% | 84.71% | 99.90% (4 differ) | 0.056 |
| `resnet50_qdq_inet` (int8) | 299 Imagenette *train* images | 84.54% | 99.69% | 84.64% | 98.24% (69 differ) | 1.30 |
| `resnet50_qdq_real` (int8) | 8 photos, augmented views | 84.48% | 99.67% | 84.71% | 98.68% (52 differ) | 0.99 |
| `resnet50_qdq` (int8) | not real images | 40.03% | 99.46% | 39.62% | 97.61% (94 differ) | 1.51 |

- **int8 on the NPU costs 0.2 points of top-1** against the float model on the NPU (84.54% against 84.71%). It
  doubles throughput (see above). The validation images are held out: `qdq_inet` was calibrated on the train split.
- **The NPU follows each model.** Float on the NPU (FP16 compute) differs from onnxruntime on 4 of 3925 images.
  The int8 models differ on 1.3% to 2.4% of the images, yet NPU and onnxruntime accuracy differ by at most
  0.4 points. The flips go both ways, so they are not a systematic error.
- **`resnet50_qdq.onnx` is not a usable int8 model**: 40% top-1 on onnxruntime as well, so the loss is in its
  quantization parameters, not on the NPU. It still ranks the 10 Imagenette classes correctly (99.46%), so a
  10-class check does not catch the problem; use the 1000-way top-1. The latency tables above hold for it, because
  only the parameter values differ.
- Weak classes are the same for all three good models: cassette player (482) about 50% and church (497) about 58%.
  The 1000-way top-1 counts a prediction of any other ImageNet class as an error, so these losses are shared, not
  int8 losses.

## Batch above 1 (`--batch N`)

`--batch N` sets the batch dimension of the graph's input and output to N, feeds N different random images, and checks
the top-1 of every image against onnxruntime on the same batched model. `--unroll` instead builds one model holding N
batch-1 copies of the graph (Split on axis 0, the weights shared, Concat at the end), so one device call still runs N
images, but the compiler sees no batch dimension inside the graph.

**The NPU compiler gets batches of 2 to 8 wrong.** This is a known issue that we leave as is: it is not reported
upstream, and the runner does not work around it. Use batch 1 (below); `batch_repro.py` stays to recheck new OpenVINO
releases. Image 0 of the batch is right; the others are off by up to the
size of the logits (max difference 3.7 to 7.8 against logits up to 8), and get wrong classes. takecheeze-h8, NPU 5020,
OpenVINO 2026.4.1 (in-process `compile_model`) and compile_tool 2026.5.0 alike:

- onnxruntime and OpenVINO's CPU device give exactly the per-image results on the same batched model, so the model is
  fine. `NPU_BATCH_MODE=COMPILER` gives the same wrong results; `NPU_BATCH_MODE=PLUGIN` refuses the model ("Cannot
  debatch a model").
- A single op is right at any batch: `--cut op --batch 4` passes. Every residual block fails, and the smallest failing
  ResNet50 chain is 4 ops (Conv 7x7, Relu, MaxPool, Conv 1x1); every 2- and 3-op chain of the first block passes.
- `batch_repro.py` reproduces it without ResNet50: two Conv 1x1 + Relu pairs with random weights fail at batch 2 to 8
  for every size tried (16 to 256 channels, 4x4 to 112x112), with FP32 IO; one pair passes. Batch 16 passes. With FP16
  IO the 4-op chain passes, but ResNet50 still fails at batch 4 and 8 (the first and last images right).

```sh
~/venv-tinygrad/bin/python batch_repro.py --batch 1,2,4 --depth 1,2     # FAIL lines at batch 2 and 4, depth 2
```

Throughput, the whole graph, FP16 IO, two `--async` streams, 50 inferences per lane; two alternating runs (images/s):

| model | batch 1 | batch 4 `--unroll` | batch 4 (wrong results) | batch 16 |
| --- | --- | --- | --- | --- |
| FP16 | 425, 417 | 391, 392 | 427, 428 | 130, 130 |
| int8 (`qdq_inet`) | 781, 755 | 601, 595 | 856, 844 | 215, 210 |

- **Use batch 1 with two or more streams.** It is the fastest correct choice for throughput. The broken batch-4 blob
  would be about 10% faster on int8 if it were right, and the same on FP16.
- `--unroll` is correct at any batch, and lowers the latency per image of a single call (FP16: 3.2 to 3.5 ms per image
  at batch 4, against 3.8 to 4.2 ms at batch 1), but loses throughput against streams.
- Batch 16 is correct but 3 to 4 times slower per image: the compiler takes another strategy there.
- int8 batch 1 gave 755 to 781 images/s in this session against 866 (`--async`) earlier the same day: the device is
  shared, so compare runs from one session.

## Compiler options, weight compression, and a space-to-depth stem

All on the whole graph, FP16 IO, takecheeze-h8. Throughput is from `compile_knobs.py` (two async requests). Short
runs on this shared device move by 3 to 5%, so the space-to-depth figures are 2000 inferences per run, four runs
alternating with the baseline.

**Compiler options give nothing.** The driver's compiler takes only its public options in
`NPU_COMPILATION_MODE_PARAMS`: `optimization-level` (0 to 3), `performance-hint-override` (latency or efficiency),
`enable-activation-sparsity`, `enable-weights-sparsity`, `output-pipelining` and a few profiling switches. Others,
such as `compress-weights-btc` (BitCompactor weight compression, off by default on NPU 5020), are dropped with a
warning in the compile log, and the blob comes out byte-identical. Every public option lands within 2% of the default
on FP16 and on int8. One is wrong: **`enable-activation-sparsity=true` breaks FP16 ResNet50** (max output difference
20.9, another top-1 class); `auto`, the default, is right.

**Weight-only compression helps FP16, not int8** (`weight_compress.py`, symmetric per output channel; Imagenette
val, 3925 images):

| model | weights per inference | images/s | latency | top-1 |
| --- | --- | --- | --- | --- |
| FP16 | 51.4 MB | 392 | 2.48 ms | 84.71% |
| FP16, int8 weights | 28.6 MB | 438 | 2.10 ms | 84.48% |
| FP16, int4 weights | 15.9 MB | 463 | 1.98 ms | 70.19% |
| int8 QDQ | 24.8 MB | 685 | 1.32 ms | 84.54% |
| int8 QDQ, int4 weights | 18.3 MB | 426 | 2.17 ms | n/a |

- int8 weights on the FP16 graph cost 0.2 points and gain 12%. int4 gains 18% and costs 14.5 points: plain
  rounding is not enough for int4.
- int4 weights do not combine with int8 activations: the compiler drops to FP16 convolutions. The same rewrite at 8
  bits (`--form dq`) keeps the int8 path (657 images/s). A 16-level FakeQuantize on the weights falls back the same
  way, and group-wise int4 scales are expanded to FP16 weights at compile time (42 MB).
- Magnitude-pruning the int8 weights to 50% zeros (the compiler then uses weight sparsity on 56 ops) gives only +4%,
  and 75% gives +9% with the output broken. Weight transfers bound only layer4 (see "Utilization and overlap").
- The per-layer counters (`PERF_COUNT`) sum tile tasks per layer and overstate layer1; the task timeline ("Utilization
  and overlap") shows the stem conv as the inefficient layer, and layer1 at the average.

**A space-to-depth stem: +3%, exact.** `first_conv_s2d.py` rewrites the 7x7 stride-2 stem conv on 3 channels into a
4x4 stride-1 conv on a 12-channel 112x112 input. The host makes that input from the image (`s2d_input`, a reshape
and a transpose). The weights are only rearranged, so onnxruntime gives the original output (difference 0 for int8,
1.4e-6 for float), and Imagenette top-1 is unchanged (84.54% int8, 84.71% float). Throughput (images/s):

| model | original | space-to-depth stem | gain |
| --- | --- | --- | --- |
| int8 QDQ | 836, 830, 847, 832 | 851, 861, 859, 865 | +2.8% |
| FP16 | 421, 424, 424, 422 | 438, 436, 439, 434 | +3.3% |

`eval_imagenette.py` feeds a 12-channel model the space-to-depth image.

```sh
~/venv-tinygrad/bin/python first_conv_s2d.py ~/models/resnet50_qdq_inet.onnx ~/models/resnet50_qdq_inet_s2d.onnx --check
~/venv-tinygrad/bin/python compile_knobs.py ~/models/resnet50_qdq_inet_s2d.onnx default -n 2000
```

## The stem's input, and layer1's first block

The int8 space-to-depth model's task trace (`prof.sh`-style flow below; one inference at the slow clock, span 1925)
spends its first 145 units before layer1 on: the input's PermuteQuantize (NCHW fp16 to NHWC uint8) and an
expansion of its 12 channels to 16, 19 units of DPU; the stem conv, 102 (on 16 channels, the DPU's input lanes half
used); the max pool, 16. Two rewrites of the input side (`stem_rewrite.py`, on a `first_conv_s2d.py` model) and one
of layer1.0 (`block_fuse.py`):

- `--u8`: the graph input is the quantized image (uint8, the input QuantizeLinear moved to the host). The NPU then
  only reorders it to NHWC (11 units). Exact.
- `--unfold`: the stem's 4 kernel columns go into the channels: a 48-channel input (channel kx*12 + c is the s2d
  input's channel c at column x + kx, padded on the host) and a 4x1 conv. The weights are only rearranged, so it is
  exact. The conv drops from 102 to 43 units; with fp16 input the 48-channel PermuteQuantize costs more than that
  saves, with `--u8` the 48-channel reorder costs 43.
- `--nhwc` (`compile_tool -il NHWC -iml NCHW`, the model unchanged): with fp16 input the compiler fuses the input's
  transpose into its quantization and tiles the stem conv with the max pool. With uint8 input it does not work: the
  compiler then converts the input to fp16 on SHAVE and runs the stem in fp16; so does a Transpose in the graph.
- `block_fuse.py`: a downsample block's Add(conv3(h), downsample(x)) as one 1x1 conv over Concat(h, x), the two
  weight matrices side by side (the same MACs, no Add, one 256-channel tensor fewer on chip). Concat needs one scale,
  so h is requantized at x's (2.2 times coarser in layer1.0): approximate.

Throughput, two async requests, 2000 inferences a round, 8 rounds alternating, holding `~/cache/npu.lock` (other jobs
on the NPU made unlocked runs drop to 60-180 images/s); top-1 on the 3925 Imagenette validation images:

| model | images/s (8 rounds) | median | latency | NPU top-1 | onnxruntime top-1 |
| --- | --- | --- | --- | --- | --- |
| s2d (before) | 872-893 | 882 | 1.26-1.31 ms | 84.54% | 84.64% |
| s2d, `--u8` | 901-931 | 917 (+4.0%) | 1.21-1.25 ms | 84.54% | 84.64% |
| s2d, `--unfold --u8` | 914-937 | 925 (+4.9%) | 1.24-1.29 ms | 84.54% | 84.64% |
| s2d, layer1.0 fused | 919-946 | 930 (+5.4%) | 1.20-1.25 ms | 84.33% | 84.87% |
| s2d, `--u8`, layer1.0 fused | 901-926 | 911 | | | |
| s2d, `--unfold --u8`, layer1.0 fused | 907-936 | 920 | | | |

(Four rounds earlier the same day: `--unfold --nhwc` 910, every downsample block fused 893.)

- **`--unfold --u8` is the one to use**: +4.9%, bit-exact against onnxruntime of the source model. The host does the
  quantization and the unfold: 0.22 ms an image in numpy (quantized first, unfolded in uint8 padded with the zero
  point), against 0.04 ms for the s2d layout alone. `stem_rewrite.prepare()` makes the input; the model records what
  it needs in its metadata, and `eval_imagenette.py` and `bench_stem.py` follow it.
- **Fusing layer1.0 gains as much, but the gains do not add**, and it is not exact (-0.2 points on the NPU, +0.2 on
  onnxruntime: noise of the requantization). Fusing all four downsample blocks gains nothing.

```sh
python first_conv_s2d.py ~/models/resnet50_qdq_inet.onnx s2d.onnx
python stem_rewrite.py s2d.onnx unfu8.onnx --unfold --u8 --check ~/models/resnet50_qdq_inet.onnx
flock ~/cache/npu.lock python bench_stem.py s2d.onnx unfu8.onnx --rounds 8
python block_fuse.py s2d.onnx f1.onnx --blocks layer1.0 --check
```

## Utilization and overlap

The device reports 15.6 int8 TOPS and 7.8 FP16 TFLOPS (`DEVICE_GOPS`), one tile. ResNet50 is 4.09 G MACs, so
the int8 space-to-depth model at 859 images/s does 7.0 TOPS, 45% of peak; FP16 at 436 images/s does 3.6 TFLOPS, 46%.

**Task timeline.** The plugin does not hand out the raw profiling buffer that the compiler's `prof_parser` turns
into a per-task trace (DPU tasks and each DMA engine). On takecheeze-h8, `~/openvino_git` carries a local, uncommitted
six-line patch in `src/plugins/intel_npu/src/backend/src/zero_pipeline.cpp` (`Pipeline::get_profiling_info`): when
`NPU_DUMP_RAW_PROFILING` names a file, it writes the buffer there. Then:

```sh
B=~/openvino_git/bin/intel64/Release; export LD_LIBRARY_PATH=$B:~/ze-loader/lib
printf "PERF_COUNT YES\n" > pc.cfg
$B/compile_tool -m resnet50_qdq_inet.onnx -d NPU -o p.blob -ip FP16 -op FP16 -c $PWD/pc.cfg
NPU_DUMP_RAW_PROFILING=$PWD/raw.bin $B/infer_tool -m p.blob -d NPU -pc
$B/prof_parser -b p.blob -p raw.bin -f json -o trace.json
python trace_overlap.py trace.json --ideal
```

The trace assumes a 400 MHz profiling clock. One `infer_tool` inference catches the NPU at a varying clock: the span
came out at 1207 (near the 1.16 ms per image measured under load) in one run and at 1991 in another. Compare ratios
within one trace.

int8 ResNet50, the trace near the loaded clock (time units of the trace):

- DPU busy 923 of 1207 (76%); DMA busy 675, 59% of it under DPU work; exposed DMA 278 (23%); both idle 6.
- At the slow clock the same blob shows 8% exposed DMA: the DPU slows down with the clock and the transfers do not.
- The exposed transfers are layer4's weights (16 to 19 per tile, every layer4 conv) and the fc weights at the end
  (32). layer4 holds 15 MB of the 26 MB of int8 weights for 20% of the MACs, so it streams weights faster than it
  computes.
- DPU time per stage against its share of the MACs: the stem conv takes 13.5% of DPU time for 2.9% of the MACs
  (about a fifth of the average efficiency; space-to-depth brings it from 246 to 102), layer1 is average, and layer2
  to layer4 run at 1.2 to 1.4 times the average.

**The ideal schedule needs on-chip memory the NPU does not have.** `trace_overlap.py --ideal` keeps the compiler's
task order and durations and moves weight loads as early as a budget of resident weight bytes allows. The replay
without early prefetch gives 1169 against the measured 1207. With 2 MB of weights resident the makespan is 7% shorter,
with 4 MB 11%, unlimited 21% (the DPU-bound 923-ish). NPU 5020 has 1.5 MB of CMX in all (`CMX_SIZE_1_5MB` in the
compiler), shared with activations and weight tables, and at a 1 MB budget the model falls behind the compiler. So
within one image the compiler's schedule is close to the best this memory allows. The prefetch window itself is a
constant in the compiler (`_prefetchingLevelLimit = 35` levels in `feasible_memory_scheduler.hpp`), not an option.

**Overlapping two images does not help either.** One graph with two images (weights shared), image B's input given
a data dependency on image A at a chosen layer so that B's compute-heavy layers can run under A's layer4 transfers
(images/s, two runs each):

| graph | images/s |
| --- | --- |
| one image (baseline) | 815, 814 |
| two images, lockstep | 785, 771 |
| B starts at A's layer2 | 630, 631 |
| B starts at A's layer3 | 705, 711 |
| B starts at A's layer4 | 748, 749 |
| B starts after A's fc | 769, 779 |

The two-image blobs load every weight once per image (56 MB per request, not 2 x 26.6), spill twice as much (6.1 to
6.5 MB against 2 x 1.5), and the interleaved ones take more DPU time (4115 against 3671 trace units): two images
share the 1.5 MB CMX, so the tiles get smaller.

**Other levers looked at:**

- Per-layer strategies: `write-strategy-to-json=true` (a public option) writes `strategy_out.json` into the working
  directory, one entry per layer (multi-cluster strategy, tiling such as `{"C": 4, "H": 1, ...}`, vertical fusion);
  `read-strategy-from-json=true` reads an edited `strategy_in.json` from there. An unchanged file gives a
  byte-identical blob. Eight output-channel tiles for fc instead of two: 845 against 858 images/s, the exposed fc load
  50 against 32.
- The compiler's private options (prefetch, vertical fusion, spill compression and others) are compiled out of the
  release compiler. The developer flow (`vpux-translate --import-IE`, `vpux-opt --default-hw-mode=...`,
  `vpux-translate --export-ELF`) accepts them but does not round-trip: the printed IR does not parse back
  (`#const.Content` and `#const.FuseWeights` attributes). Rebuilding the compiler library with them is a full rebuild
  of `~/npu_compiler_git` (2577 steps, about 9 hours at `-j2`; `-j4` runs takecheeze-h8's 7 GB out of memory). It
  would not move the prefetch window, which is a constant.

## Why the whole graph stays ahead

Compiler statistics for the whole-graph blob (`NPU_COMPILATION_MODE_PARAMS dump-task-stats=true` in a compile_tool
config file, OpenVINO 2026.5.0, FP32 IO):

- 660 tasks: 219 DPU (NCE) tasks, 392 DMA tasks, and 257 barriers.
- 51.4 MB of weights in 251 constants, uncompressed, and 64.1 MB of DDR-to-CMX traffic per inference. Weight
  streaming dominates. The activations add about 12 MB.
- Activations do not stay on chip for the whole network either: the compiler spills 8 times to DDR and reads back
  6 times, from layer1.2 on.

So a segment boundary costs a DMA out to DDR, a DMA back in, and a device call (0.2 to 0.3 ms). The compiler already
pays DDR round trips inside the whole graph, so the boundaries' extra traffic is small. The remaining gap is the
per-call cost. Two streams remove most of it, so a segmented pipeline with our own segments can come within about 2x
of the compiler's single blob.

## Open items

- Less weight traffic in layer4, the one transfer-bound stage: its weights stream faster than it computes, and
  1.5 MB of CMX leaves no room to prefetch them earlier (see "Utilization and overlap"). Weight compression is
  compiled out of the release compiler, and int4 or pruning cost accuracy so far.
- The stem: `stem_rewrite.py --unfold --u8` (above) brings its conv from 102 to 43 trace units; the 48-channel
  input's NHWC reorder (43 units) is now the stem's cost, and NHWC input loses the int8 path.
- Accuracy on the full ImageNet validation set. Imagenette covers 10 of the 1000 classes.
- Our own descriptors per segment in place of OpenVINO's: see `tools/npu-isa/dpu/NOTES.md` for what is decoded.
