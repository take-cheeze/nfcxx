# Conv on the NPU through our own MLIR -> SHAVE route

`conv_npu.run_conv` computes a 2-D convolution on the Intel NPU 5000 with kernels we generate ourselves:
MLIR loop nest -> LLVM IR (`gen/gen_kernel.sh`, which uses Intel's `vpux-opt`) -> SHAVE ELF via MoviTools
(`gen/build.sh`, wine) -> patched into a one-input carrier blob that OpenVINO compiled for the same I/O size.
The DPU descriptors and weight layout are not involved.

## How it works

- Each launch covers a block of output rows (`ho_t`) and output channels (`cblk`). Its input is one flat fp16
  buffer: the padded input rows for the tile, the weight block, and the bias block, zero-padded to the carrier size.
- Launch sizes stay at or below 262144 elements. Larger single launches returned garbage in our tests.
- One kernel build serves every block of the same tile shape; weights and bias are data.
- Products and sums are f32; each output is truncated to f16.
- Kernels are cached under `~/conv-npu-cache`. OpenVINO is expected at `~/openvino_git/bin/intel64/Release` and the
  level-zero loader at `~/ze-loader/lib`; these paths are hardcoded in `conv_npu.py` and should be made configurable.

## Results

Checked against onnxruntime (fp16 rounding; maximum absolute difference at most about 0.02 on references of
magnitude 4 to 36): every ResNet50 Conv configuration in our test set, including the stem (7x7 stride 2) and the
stride-2 3x3 convs.

## Requirements

- Intel's `vpux-opt` (`$HOME/openvino_git/bin/intel64/Release`) and the NPU compiler tests used by `gen/gen_kernel.sh`.
- MoviTools under `~/.wine-movi` (`moviCompile64.dll`, `moviLLD64.dll`), run through wine; see `tools/npu-isa/README.md`.
- OpenVINO's `compile_tool` (to compile the one-input carrier blobs) and its Python package (in-process launches),
  and the NPU level-zero loader on `LD_LIBRARY_PATH`. The loader must be newer than the driver's requirement;
  a 1.28 system loader failed with `UNSUPPORTED_VERSION` on this machine.
- Python 3 with numpy, onnx and onnxruntime, and the OpenVINO Python package for in-process launches.

`gen/build.sh` also calls `mkext.py` and `patch_raw.py` in this folder.

## Known limits

- Speed: naive scalar SHAVE loops. A full ResNet50 pass takes about a minute, and nearly all of it is kernel compute.
  Vectorizing the kernels is the next step.
- The `Abs` carrier is used because it has a large enough `shave.text` slot. `Neg` produced garbage for this kernel.

## int8 kernels (SAU dp4)

The int8 kernels run a conv of a QDQ-quantized model with the SAU dot-product instruction
(`llvm.shave.sau.dp4.v4i8.rr`, four int8 multiply-adds per call). Activations are uint8 shifted to int8 and packed
four channels per word, channel-last; weights are int8 packed the same way. Each output channel gets a float scale
and bias, so the kernel writes fp16 directly. The packing is described in `conv_int8.py`.

`qdq_params.py` reads each Conv's parameters from the QDQ graph. For `~/models/resnet50_qdq_inet.onnx` (onnxsim's
ResNet50, Imagenette-calibrated) they match the `conv_params.npz` used on h8 for every scale, zero point and weight.
Five biases differ by at most 2e-12.

```sh
python conv_int8_run.py ~/models/resnet50_qdq_inet.onnx 3 56 --kernel v4   # conv index 3 at 56x56
```

The reference is a float64 conv of the dequantized values (the QDQ graph's own math). Measured on h8, 2026-12-08:

| conv (graph index) | kernel | launches | best of 3 (s) | rel. error |
| --- | --- | --- | --- | --- |
| 3: 3x3 64->64, 56x56 | v1 | 1 | 0.170 | 4.1e-4 |
| 3 | v2 | 1 | 0.158 | 4.1e-4 |
| 3 | v2u | 1 | 0.238 | 4.1e-4 |
| 3 | v3 | 1 | 0.142 | 4.1e-4 |
| 3 | v4 | 2 | 0.106 | 4.1e-4 |
| 2: 1x1 64->256, 56x56 | v1 / v2 / v2u / v3 / v4 | 4 (v4: 8) | 0.071 / 0.081 / 0.207 / 0.196 / 0.057 | 3.2e-4 |
| 1: 1x1 64->64, 56x56 | v2 | 1 | 0.033 | 3.3e-4 |
| 12: 1x1 256->512 stride 2, 56x56 | v2 | 2 | 0.143 | 3.9e-4 |
| 0: 7x7 3->64 stride 2, 112x112 input | v2 | 1 | 0.046 | 3.0e-4 |

v4 (two output pixels times four channels per pass) is the fastest kernel on both layers. Unrolling the channel loop
(v2u) is the slowest.

### Where the time goes in v2

`bench_int8.py` times variants of the v2 kernel text on the 3x3 64->64 layer at 56x56 (one launch, best of 5):

| variant | change | time (s) |
| --- | --- | --- |
| A | as built | 0.155 |
| B | every load address masked into a 1 KB window | 0.205 |
| C | each dp4 call replaced by an add of the loaded word (loads and loop kept) | 0.069 |
| D | B and C together | 0.166 |

These reproduce the earlier h8 measurement (0.156 / 0.205 / 0.070 / 0.166) within 1%.

- dp4 is the largest cost: A minus C is 0.086 s, about 55% of the kernel. Loads, adds and loop overhead are the other
  45%. Reusing weights cuts loads but not dp4 count.
- B does not isolate load cost, because the mask adds three integer ops per load.
- A dp4-only floor is not measured. A version of v2 with every load replaced by a constant word took 0.0042 s, 37
  times faster than v2. The compiler evidently folds dp4 on constant operands and removes the loop work, so that
  number is not a floor. A floor needs operands the compiler cannot fold, such as a loop-carried value.
- Padding the input buffer to twice its size changes nothing (0.156 s).
- Eight 7-row launches against one 56-row launch: 0.203 s and 0.158 s in two runs today (the earlier h8 note had
  0.206 s), against 0.155 s. Extra launches cost between almost nothing and about 6 ms each, and that cost is not
  stable on the shared device.

## Files

- `conv_npu.py`: tiling planner, MLIR generator, kernel build, in-process launches, `run_conv`.
- `test_conv_npu.py`: checks `run_conv` against onnxruntime for given configurations.
- `conv_int8.py`, `conv_int8_v2.py`, `conv_int8_v2u.py`, `conv_int8_v3.py`, `conv_int8_v4.py`: int8 kernel
  generators (LLVM IR), all with the same launch buffer layout.
- `conv_int8_run.py`: runs one conv of a QDQ model with a chosen kernel and checks it; `qdq_params.py` reads the
  per-conv parameters; `bench_int8.py` times the v2 variants above.
- `gen/`: `gen_kernel.sh`, `build.sh`, `splice.py`, `mlir2typed.py`, `mkext.py`, `patch_raw.py`.

## Scheduling convolution chains on the DPU

`conv_schedule.ConvSchedule` builds reusable OpenVINO graphs for a linear chain of FP16 convolutions
with bias and optional ReLU. It accepts CHW input and OIHW weights. Each layer can have its own
two-dimensional stride and asymmetric padding.

```python
from conv_schedule import Conv, ConvSchedule

schedule = ConvSchedule(
    x.shape,
    [Conv(w1, b1, padding=(1, 1, 1, 1), relu=True), Conv(w2, b2)],
    tile_shape=(16, 32),
    requests=2,
)
y = schedule.run(x)
```

The scheduler walks the chain backward from each output tile to derive the input halo and layer-local
padding. It submits the entire tile graph in one inference, so intermediate activations stay inside
the graph and OpenVINO can keep them in CMX. OpenVINO controls physical placement, spills, and device
DMA. The host packs input tiles and stitches final outputs. Two asynchronous requests let host work
and submitted inference overlap. Actual device concurrency depends on the runtime. Use
`requests=1` for serial inference.

Pass `tile_bytes` to shrink the tile until the estimated weights, biases, and logical FP16 activation
footprint fit. The estimate is per tile and excludes compiler workspace, hardware alignment, and
runtime request buffers. Both dimensions support partial edge tiles. Omit `tile_shape` and
`tile_bytes` to compile the full output as one tile. Weights and biases are captured at compile time.

Run the numerical tests from this directory with `python -m unittest test_conv_schedule`.
They use the OpenVINO CPU plugin by default. Set `NPU_TEST_DEVICE=NPU` to run them on an Intel NPU.
The scheduling path needs NumPy and OpenVINO.

### AMD XDNA

```python
from conv_xdna import XdnaConvSchedule

schedule = XdnaConvSchedule(x.shape, layers, tile_shape=(8, 16), requests=2)
y = schedule.run(x)
```

The IRON backend streams tiles of the same shape and padding through one AIE core. It loads weights
once per tile group and keeps intermediate activations in core-local memory. The input and output
ObjectFifos each have two slots by default, so DMA can fill or drain one slot while the core uses the
other. Set `requests=1` for single buffering. The default 28 KiB per-core data budget counts FP32 input and output once per FIFO slot, plus
one copy of the parameters and each intermediate scratch buffer. The budget uses the largest
possible tile footprint and excludes hardware alignment and compiler overhead. The scalar
kernel uses FP32 arithmetic throughout the chain and converts the final result to FP16 on the host.

The kernel supports `layout="chw"` and `layout="hwc"` for input and output FIFO data and
intermediate scratch. The innermost output loop follows the contiguous dimension. Weight
storage and reduction order are the same for both layouts. The default `layout="auto"`
matches `host_layout`, which defaults to CHW. An explicit device layout can differ from the
host layout. Packing and stitching perform the conversion at the tile boundary.

```python
# x_hwc is FP16 with shape (height, width, channels).
schedule = XdnaConvSchedule(
    (x_hwc.shape[2], *x_hwc.shape[:2]), layers,
    tile_shape=(8, 16), host_layout="hwc", layout="auto",
)
y_hwc = schedule.run(x_hwc)
```

The shape passed to the constructor is always logical CHW. The returned array is contiguous
in the selected host layout.

Use MLIR-AIE/IRON 1.4.3 with Peano, XRT, an importable matching `pyxrt`, and an XDNA device. Run
`XDNA_TEST=1 python -m unittest -v test_conv_xdna` in the configured environment. The test covers
an XDNA2 streamed chain at both buffer depths and asymmetric padding with tail tiles. The runtime
needs enough locked memory to map the device. On this Linux host the render group's login limits
provided that allowance, and the tests ran from a user-systemd session that inherited those limits.

### Qualcomm HTP via ONNX Runtime

The ONNX Runtime backend builds one FP32 ONNX graph per tile signature and submits tiles through a
bounded pool. The QNN provider selects the HTP execution precision. The scheduler requires the
whole tile graph to be assigned to the requested provider. The provider controls device placement
and transfer. [QNN Execution Provider documentation](https://onnxruntime.ai/docs/execution-providers/QNN-ExecutionProvider.html)

With a registered QNN plug-in and a selected HTP `OrtEpDevice`:

```python
from conv_ort import OrtConvSchedule

schedule = OrtConvSchedule(
    x.shape, layers, tile_shape=(8, 16), ep_device=htp_device,
    provider_options={"backend_path": qnn.get_qnn_htp_path()},
)
y = schedule.run(x)
```

The ONNX path can be checked on CPU with `python -m unittest -v test_conv_ort`. Set `QNN_TEST=1`
on a Qualcomm system with `onnxruntime_qnn` installed to exercise the HTP plug-in. HTP hardware
verification is pending.

### Axelera Metis via Voyager

```python
from conv_metis import MetisConvSchedule

schedule = MetisConvSchedule(
    x.shape, layers, model_dir="metis-build", tile_shape=(16, 32),
)
schedule.compile(lambda: iter(calibration_images))
y = schedule.run(x)
```

Use Voyager's Python compiler and low-level runtime. Supply representative FP16 or FP32 CHW
calibration images of the full scheduled input shape. The scheduler crops them with the same halos
used at inference and compiles one batch-one model per distinct tile graph. It reuses artifacts for
identical graphs in the build directory. Use a separate build directory when changing calibration.
The runtime packs quantized NHWC input and depads and dequantizes output before stitching CHW FP16
tiles. Internal precision follows Voyager's calibrated INT8 compilation.

Each tile graph contains the whole convolution chain and the scheduler requires a compiled artifact
without CPU preamble or postamble. Voyager controls physical placement of intermediates and any
device-memory spills. Each group runs on one Metis core. For groups of three or more tiles the
runtime enables DMA double buffering, ignores the first two results, and submits two dummy inputs
to drain the last two real results. Use `double_buffer=False` for serial inference. Smaller groups
run serially to avoid the fill/drain overhead.
[Voyager double buffering guide](https://docs.axelera.ai/sdk/tutorials/axruntime-python/double-buffering/)

Run `python -m unittest -v test_conv_metis` to check halo crops, quantized packing, and delayed
result ordering with a simulated runtime. With Voyager and Metis hardware configured, set
`METIS_TEST=1` to compare serial and double-buffered inference and check the dequantized result
against the convolution reference.

### Where tunneling and overlap happen

| Backend | Intermediate activations | Transfer and compute |
| --- | --- | --- |
| AMD XDNA | The AIE kernel keeps them in core-local scratch across consecutive layers. | Two input and output FIFO slots let device DMA run while the core computes another tile. |
| Axelera Metis | A tile runs as a single compiled AIPU graph. Voyager chooses memory placement. | AxRuntime double buffering pipelines host–device DMA with inference across equal-signature tiles. |
| Intel OpenVINO | A tile runs as a single compiled graph. OpenVINO chooses CMX placement and spills. | The request pool overlaps host work with inference. The plugin controls device DMA. |
| Qualcomm QNN | A tile runs as a complete provider graph. QNN chooses placement. | The request pool overlaps host work with inference. The provider controls device DMA. |

Each backend transfers the tile's input halo and stitches the final tile output. Adjacent tiles can
recompute a shared halo. Device-side overlap throughput gains have not been measured.

### Estimating schedules with tinygrad

Install `tinygrad==0.14.0` and pass the same convolution chain and input shape used by the runtime.
The estimator lowers one FP32 tinygrad graph per distinct tile signature using the Python renderer.
It reports kernel count, operations, and memory traffic estimates without executing inference.
Transport bytes use the requested element width, which defaults to one byte for Metis INT8.
The planner's tile budget is still its logical FP16 working-set estimate.

```python
from conv_estimate import Rates, estimate_schedules

estimates = estimate_schedules(
    x.shape, layers, candidates=[None, (12, 24), (12, 16), (8, 8)],
    requests=2, element_bytes=1,
    rates=Rates(10e9, 1e9, 1e9, dma_start_seconds=1e-6, dispatch_seconds=2e-6),
)
print(estimates[0]["tile_shape"], estimates[0]["totals"])
```

Omit `rates` to get counts without latency estimates. With rates, the estimator ranks candidates
using a pipeline with independent input DMA, compute, and output DMA, bounded by the number of
buffer slots. The report also gives `ideal_pipeline_seconds`, the unlimited-buffer estimate for
the same three independent stages. For `n` equal tiles it is
`read + compute + write + (n - 1) * max(read, compute, write)`.
With a single shared DMA engine, the ideal steady-state period is bounded below by
`max(compute, read + write)`. The implemented timing model assumes independent DMA directions.
Both estimates drain between tile signatures. The model excludes constant transfers, DMAs for
vendor-specific alignment and spills, and Metis dummy submissions from timing. It reports the
actual number of submits required by the Metis backend separately, including the dummy submissions.
The intermediate round-trip bytes show what passing every intermediate through the host would
cost at the selected element width. They do not measure physical on-device traffic or spills.

See the [device handoff](../../../docs/notes/npu-device-handoff.md) for a serial versus buffered
benchmark and the [layout survey](../../../docs/notes/npu-layout-survey.md) for layout experiments.

### Scheduling a model with onnxsim annotations

For a simplified batch-one NCHW ONNX model containing a linear chain of standard convolutions,
constant FP16 or FP32 weights, optional bias, and optional ReLU, load the model and use it directly.

```python
import onnx
from conv_estimate import estimate_onnx_schedules
from conv_xdna import XdnaConvSchedule

model = onnx.load("simplified-annotated.onnx")
reports = estimate_onnx_schedules(model, candidates=[(8, 8), (8, 16)], element_bytes=4)
schedule = XdnaConvSchedule.from_onnx(model, tile_shape=reports[0]["tile_shape"], host_layout="chw")
```

The estimator uses an onnxsim build that exposes `onnxsim.model_info.annotate_metadata`. It
annotates the actual generated FP32 tile graphs so halo recomputation is reflected in their MAC
and memory counts. With modeled rates, timing uses the annotated FLOPs. Existing model-level
`onnxsim.*` totals are retained as a whole-model reference. You can also choose
`cost_source="onnxsim"` in `estimate_schedules` for a chain built from `Conv` objects.

The onnxsim peak is graph-level liveness. XDNA still budgets physical FP32 FIFO slots and
scratch independently, and the estimate's `tile_bytes` constraint remains its logical FP16
budget. `XdnaConvSchedule.from_onnx` reads the graph and any attached annotations with ONNX
alone. It preserves FP32 constants while using the scheduler's existing FP16 host I/O.
Grouped or dilated convolutions, symbolic input shapes, and graph branches are outside this path.

### MatMul, Gemm, and Attention

`estimate_onnx_schedules` also accepts a static ONNX graph with a single MatMul, Gemm, or
Attention node. `OnnxOperatorSchedule` executes the same tile graphs through OpenVINO, with
bounded requests per graph. The default device is `NPU`. Use `device="CPU"` for host validation.

```python
from conv_estimate import estimate_onnx_schedules
from onnx_operator_schedule import OnnxOperatorSchedule

reports = estimate_onnx_schedules(model, candidates=[None, (16, 64)])
schedule = OnnxOperatorSchedule(model, tile_shape=reports[0]["tile_shape"], device="CPU")
output = schedule.run(inputs_by_onnx_name)
```

- MatMul tiles the output rows and columns, supports broadcast batch dimensions, and keeps the
  reduction dimension whole. Both operands must have rank two or greater.
- Gemm retains `alpha`, `beta`, the transpose flags, and bias broadcasting. It supports two
  rank-two matrix operands with an optional bias.
- Attention tiles queries, keeps the complete key sequence and value width, and lowers to
  MatMul, Softmax, and MatMul with scaling and optional square causal masking. For FP16 I/O
  the tile graph uses FP32 arithmetic. Rank-four Q, K and V must have matching batch and head
  dimensions. Explicit masks, grouped-query heads, and KV-cache inputs and outputs are outside
  this path.

The tile shape is expressed as output rows and columns. For Attention the column count must
span the full value width. The estimator reports onnxsim MACs, graph peak bytes, and dynamic
input and output transfer bytes. A `tile_bytes` limit filters candidate graphs by their annotated
peak. Timing excludes constant transfers and uses the annotated FLOPs, which cover the matrix
multiplications but do not account for the cost of Softmax. The operator tile path was checked
against the ONNX reference through OpenVINO CPU. Device execution is pending.
[ONNX Gemm](https://onnx.ai/onnx/operators/onnx__Gemm.html)
[ONNX Attention](https://onnx.ai/onnx/operators/onnx__Attention.html)

### Inspecting workload and liveness metadata

ONNX estimates include `source_model_workload` for the original graph. Each tile group
estimated with onnxsim includes `workload` for the generated tile graph. These reports
preserve the model totals and initializer count, per-node work and traffic, and each tensor's
shape, dtype, byte count, producer and consumers when available. Node indices are zero-based.
An output's last-use index is the number of nodes, representing the graph boundary.

```python
reports = estimate_onnx_schedules(model, candidates=[None], memory_plan=True)
tile = reports[0]["groups"][0]["workload"]
print(tile["activation_arena"])
print(tile["split_boundaries"])
```

`memory_plan=True` invokes onnxsim's optional `annotate_memory_plan` on the tile graphs.
The report exposes the activation arena size and each planned tensor's logical offset and
size. Source reports read any annotations already attached to the source model. They do
not regenerate its arena. The `split_boundaries` entries report bytes of produced tensors
with consumers on both sides of a cut, excluding graph inputs and initializers. Values with
unknown or symbolic sizes are counted separately. Symbolic expressions stay as strings.
Scheduling still requires static dimensions.

These are graph-level liveness and arena measurements. Device memory budgets, actual spill
traffic, and vendor layout transformations remain backend-specific. XDNA exposes the same
source workload on schedules constructed with `XdnaConvSchedule.from_onnx`.
