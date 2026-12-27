# Intel NPU without OpenVINO

This directory was onnxsim's `scripts/npu` (moved here 2026-12-10); PR numbers in its notes are onnxsim's, and
`onnxsim` in the notes means that repository (its quantizer made the ResNet50 QDQ model). The PLaMo 3 graph builders
are shared with `../hexagon-llm/common`.
Host-side tests (no device): `python -m pytest tests` (numpy, onnx, pytest; they were onnxsim's `tests/test_npu_*.py`).

Everything under this directory compiles and runs on the Intel NPU through the NPU's Level Zero driver alone: the
`intel-level-zero-npu` and `intel-driver-compiler-npu` packages (with `libze_loader.so.1`). OpenVINO is not needed.

- `zenpu.py`: ctypes over the driver's graph extension (`ZE_extension_graph`). `Device().graph(blob)` loads a compiled
  blob, `Device().compile(xml, weights, flags)` has the driver's compiler build an OpenVINO IR; a `Graph` keeps a host
  buffer bound to every argument and a command list that runs it, so a run copies nothing it is not given. It also has
  what the scripts used from OpenVINO: `compile_tool(onnx, blob, "U8", "U8")`, `infer_tool(blob, *inputs)`,
  `Core().import_model / compile_model` with infer requests, and `npu_lock()` (the host's `~/cache/npu.lock`).
- `onnx_npu.py`: builds, checks and times any ONNX model, below.
- `optimize.py`: the ONNX to ONNX rewrites it uses, none of which knows a model.
- `lower.py`: writes the operators that the IR lacks as others, below.
- `pad.py`: one graph for every size of a dimension, by padding, below.
- `split.py`: runs the heavy parts of a model on the NPU and the rest on the host, when the data decides sizes, below.
- `ov_ir.py`: writes the OpenVINO IR (v11 xml and weights) from ONNX, for the operators our graphs use, in the forms
  OpenVINO's ONNX frontend gives them (quantize/dequantize, int8 and int4 weights kept packed, Swish, MatMul transposes,
  merged duplicates), and the build flags OpenVINO's NPU plugin passes the driver.

## Any ONNX model

```sh
python onnx_npu.py build MODEL.onnx OUT.blob                    # rewrites, and int8 weights if faster
python onnx_npu.py build MODEL.onnx OUT.blob --data CALIB.npz   # and layer inputs in uint8 where the device says it pays
python onnx_npu.py check MODEL.onnx OUT.blob --data TEST.npz    # against onnxruntime
python onnx_npu.py bench A.blob B.blob
```

`--set sequence_length=128` gives a symbolic dimension its size, `--set sr=16000` an input a fixed value, `--set input=1x576`
an input its shape.

NPU 5020, driver 1.38, batch 1, 2026-12-26: ordinary fp32 ONNX files, with nothing written per model. "Same class" compares
with onnxruntime in float32 on 100 ImageNetV2 images; 30 others calibrate.

| | fp16 | same class | with `--data` | same class |
|---|---:|---:|---:|---:|
| ResNet-18 | 1.07 ms | 100 | 0.67 ms | 99 |
| ResNet-50 | 2.39 ms | 100 | 1.52 ms | 97 |
| ResNet-50-D | 2.40 ms | 99 | 1.46 ms | 98 |
| ResNeXt-50-D 32x4d | 4.11 ms | 100 | 2.29 ms | 100 |
| MobileNetV2 | 0.59 ms | 100 | 0.47 ms | 98 |
| MobileNetV3-Large | 0.76 ms | 100 | 0.67 ms | 100 |
| ShuffleNetV2 | 0.60 ms | 100 | 0.56 ms | 99 |
| EfficientNet-B0 | 1.18 ms | 100 | 1.11 ms | 100 |
| DenseNet-121 | 1.96 ms | 100 | (keeps fp16) | |
| DeiT-Tiny | 1.94 ms | 100 | (keeps fp16) | |

Looped ConvNeXt V2 LC-U4 as PyTorch exports it takes 36.2 ms, 14.3 after the rewrites and 11.1 with `--data --error 0.25`
(94 of 100 the same class; another search gave 11.6 ms and 97); the builder written for it (`looped_convnext`) 10.5 to 11.0
(99 of 100).

Models of other kinds, against onnxruntime in float32:

| | time | |
|---|---:|---|
| SmolLM2-135M, a prompt of 64 tokens, fp16 | 13.84 ms | the same next token at 767 of 768 positions |
| SmolLM2-135M, one token after 63, fp16 | 7.88 ms | the same token in 12 of 12 |
| SmolLM2-135M, one token after 63, int8 weights | 5.21 ms | the same token in 12 of 12 |
| MiniLM-L6 sentence encoder, 128 tokens, fp16 | 1.20 ms | error 0.002 |
| Silero voice detector, 576 samples (LSTM) | 0.09 ms | error 0.002 |

SmolLM2's int8 weights change 7 % of the tokens of the prompt, so they are for the last position at most.

### Dynamic shapes

The NPU needs fixed shapes. `--pad` compiles one graph at a bound that takes every size up to it:

```sh
python onnx_npu.py build MODEL.onnx OUT.blob --pad sequence_length=128                      # 1 to 128
python onnx_npu.py build CNN.onnx OUT.blob --set input=1x3xhxw --pad h=320:32 --pad w=320:32  # multiples of 32
```

`Padded.load("OUT.blob.json").run(graph, {name: array})` (`pad.py`) pads the inputs with zeros, computes the masks, which are
further inputs of the graph, and crops the outputs. In a `--data` file the arrays come at the bound, and an array under the
dimension's name has the size of each sample.

The results are those of the model at the input's own size, up to fp16: `pad.py` follows which part of each axis is valid
through reshapes, concatenations and strides, and where an operator mixes along such an axis it fills the padding with what
has no effect there (minus infinity for Softmax, zeros for products and convolutions, the last row for a bilinear Resize);
means are taken over the valid part. It does not need the model's own attention mask. What it cannot follow it refuses:

- an operator without a rule in `pad.py`, or a constant that depends on the size (interpolated position tables);
- files with one size written into them, like most vision transformers of the zoo;
- sizes that the data decides (NonZero, NonMaxSuppression): see the next section.

Against onnxruntime at 16 random sizes each, with the time of the same model fixed at the bound:

| | padded | fixed | error |
|---|---:|---:|---:|
| MiniLM-L6, 1 to 128 tokens | 1.49 ms | 1.36 ms | 0.002 |
| SmolLM2-135M, 1 to 16 tokens after 0 to 112 | 9.28 ms | 9.03 ms | 0.004 |
| SmolLM2-135M, one token after 0 to 127 | 8.38 ms | 8.12 ms | 0.006 |
| ResNet-18-D, 32 to 320 pixels a side | 2.92 ms | 1.89 ms | 0.002 |
| CSPResNet-50 | 4.87 ms | 3.50 ms | 0.004 |
| ResNeXt-50 32x4d | 9.38 ms | 7.73 ms | 0.002 |
| MobileNetV3-Small 0.5 | 1.35 ms | 0.52 ms | 0.017 (as when fixed) |
| EfficientNet-B3 | 10.77 ms | 4.41 ms | 0.003 |

SmolLM2 gave the same token everywhere. Attention needs one addition for the whole model; an image needs a mask before every
convolution wider than 1 x 1, so for a few image sizes a blob for each is faster. Reflecting pads and group norms over an
image cost most (DenseNet-121 with blur 19.7 ms, 4.2 fixed; PoolFormer-M48 141 ms, 19.8 fixed). A run takes the time of the bound, whatever the size.

### Sizes that the data decides

A detector has as many boxes as it finds, and a speech synthesizer decides how long its audio is.

```sh
python onnx_npu.py split MODEL.onnx FOLDER --data A.npz B.npz C.npz    # each file one run's inputs
python onnx_npu.py check MODEL.onnx FOLDER --data D.npz ...            # results and times against onnxruntime
```

`split.py` runs the samples in onnxruntime to see the shapes, and cuts the model: convolutions, products and what lies between
them go to the NPU, and the index arithmetic, NonZero, NMS and boxes (fp16 holds no pixel position above 1024 exactly) to
onnxruntime on the host. A dimension that differs between the samples is padded up to a quarter more than the largest seen, or
`--bound n0=100`. A run with more than that, or with another size of what was the same in all samples, does that part on the
host. So the samples should have few and many boxes, short and long texts.

| 5 or 6 inputs, onnxruntime in a process of its own | with the NPU | onnxruntime | |
|---|---:|---:|---|
| Mask R-CNN, 512 x 512 | 159 ms | 582 ms | all 16 boxes above 0.5 found, scores within 0.008 |
| Mask R-CNN, quantized file | 115 ms | 308 ms | all 15 found, scores within 0.083 |
| Piper, en_US-lessac-low | 59 ms | 48 ms | error 0.004 |

RoiAlign runs in C on the host (`roialign.c`, built with `cc` on first use into `~/.cache/npu-zenpu`): 9 ms for the eight of
Mask R-CNN, where onnxruntime takes 52, which makes the model 40 to 60 ms faster. Without a compiler, with `NPU_HOST_C=0`, or for
what the C code does not do (maximum, or a number of samples that follows the box), onnxruntime does it. The NPU is no place for
it: 100 boxes take the driver's kernel 871 ms, and one of ours in its place 71, as the map is too large for the memory on the
chip and the driver runs all RoiAligns on one SHAVE queue.

Piper gains nothing: its text encoder shifts tables by the length of the
text, which `pad.py` refuses, and its NPU part takes 42 ms after work on the host, not the 24 ms of repeated runs.

### Operators

What the IR has is written by `ov_ir.py`. For the rest `lower.py` generates simpler operators, until nothing is left:

- an operator that the ONNX standard defines as a function is expanded from that definition (GroupNormalization, Selu, ...);
- a rule each for what has none: Einsum, STFT, DFT, QLinearConv, dilated average pools, ...;
- onnxruntime's own operators, as in the language models and quantized files it exports: GroupQueryAttention,
  RotaryEmbedding, MatMulNBits, the fused norms and convolutions, QLinearAdd, ...;
- If, Loop and Scan where constants decide the branch and the number of turns;
- dynamically quantized products (DynamicQuantizeLinear, MatMulInteger) become float ones with the int8 weights.

Of 58 models from the ONNX model zoo and Hugging Face 55 convert; 32 of them also ran on the NPU, with
onnxruntime's class on 637 of 640 images. The others, two Mask R-CNN and a speech synthesizer, have
NonZero or NonMaxSuppression and need `split`.

- With `--data`, layers of one kind and shape form a group. Each group is timed on the device with its inputs in uint8, then
  sets of them, then the best set with one more or one less, until that gains nothing. `--error` limits the
  outputs' error on the calibration samples (0.1 of their spread as a rule), and 1 % more error has to buy more than 1 % of
  the time. A search takes 20 s to 7 minutes; hold `npu_lock` meanwhile.
- Quantizing a layer shifts the mean of its channels. The shift is measured on the calibration samples and taken off the bias,
  which costs nothing at run time and halves the error of int8 weights in MobileNetV2 (0.057 to 0.024).
- A model that comes quantized (QDQ) is timed as it is and with fewer conversions, and the fastest form is kept.
- onnxruntime's quantizer splits GELU's erf formula with conversions; the compiler then no longer knows it, and DeiT took
  21.9 ms instead of 4.1.
- The driver's compiler takes some operators and computes something else, without an error: Interpolate unless it scales up by
  whole numbers without aligned corners, and AvgPool that leaves its padding out. `ov_ir.py` writes those in other ways.
  ReXNet's shortcut to a part of the channels (Slice, Add, Concat) also came out wrong, though each of its layers was right
  when read as an output; `lower.py` writes it as the addition of a padded map.
- It divides by multiplying with the reciprocal, which vanishes in fp16 for divisors above 16384 (a hidden state of SmolLM2
  reaches 26000).
- Squares overflow in fp16 above 256 and vanish below 0.01. LRN gets a scaled input (GoogLeNet: 1 of 20 right without), and
  the LayerNorms and L2 norms that `optimize.py` rewrites a scale by their largest value in the calibration samples, or in
  noise without any (EdgeNeXt has 1151).
- `tests/device_ops.py` checks each operator on the device; run it after a driver update.
- It aborts (the whole process) on some quantized models that join maps of different scales, DenseNet-121 for one. So
  `onnx_npu.py` compiles each form in a process of its own, and an abort only drops that form.
- A file that comes quantized is as good as its quantizer made it: a MobileNetV3 gives float32's class on 75 of 100 on the NPU,
  71 in onnxruntime. Starting from the float32 file and `--data` is better.

The compiler is the one the driver ships (`libopenvino_intel_npu_compiler.so`, version 8.3 with driver 1.38), the one
OpenVINO's NPU plugin also uses by default. Compiled from `ov_ir.py`'s IR it gives the blobs OpenVINO gives: PLaMo 3's
int8 and int4 layers and its head, and the int8 residual blocks of `dpu-probes`, differ from OpenVINO's in 11 bytes of the
header area (and OpenVINO appends its own metadata), and their outputs are bit-equal.

`dpu-probes` used to take its templates from `compile_tool` of a local OpenVINO build, whose bundled compiler is 8.5;
its verifiers now compile with the driver's 8.3 (see `dpu-probes/RESEARCH.md`).

```sh
python plamo3/plamo3_npu.py compile OUT        # PLaMo 3: ONNX -> IR -> driver compiler -> blobs
python dpu-probes/blob_sched_run_verify.py     # our own generator, templates from the driver's compiler
```
