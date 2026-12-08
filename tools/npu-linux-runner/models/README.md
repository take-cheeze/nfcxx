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
each on its own set of infer requests, and checks that every lane gives the single-run output.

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

- Segment pipelining across streams (segment k of image i+1 while segment k+1 of image i runs). This needs
  `AsyncInferQueue` per segment. Two plain streams already saturate the whole-graph case.
- Batch above 1. The ONNX file has a fixed batch of 1.
- Accuracy on real images (ImageNet labels) for FP16 against int8. This tool checks only against onnxruntime on one
  random input.
- Our own descriptors per segment in place of OpenVINO's: see `tools/npu-isa/dpu/NOTES.md` for what is decoded.
