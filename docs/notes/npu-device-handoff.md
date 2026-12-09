# NPU convolution scheduling device handoff

Use [PR #2366](https://github.com/take-cheeze/nfcxx/pull/2366), branch `take-cheeze/npu-conv-scheduler`.
The entry points live in [tools/npu-isa/conv](../../tools/npu-isa/conv/README.md). This session
should establish correctness on each available target, compare serial with overlapped execution on
the same tiles, and identify traffic or placement that the estimator misses. The
[layout survey](npu-layout-survey.md) lists the follow-on experiments.

| Target | Starting evidence | First device result to collect |
| --- | --- | --- |
| AMD XDNA2 | Numerical tests passed on Ryzen AI MAX+ 395 (Strix Halo), IRON 1.4.3 and XRT 2.25.37. | Same-shape FIFO depth 1/2 timing and an AIE trace. |
| Axelera Metis | Host tests passed for calibration crops, INT8 packing, and simulated delayed results. | Voyager compilation, exact serial/buffered agreement using the same INT8 artifacts, and a DMA timing comparison. |
| Intel NPU | OpenVINO CPU tests passed. The Intel plugin failed to initialize on the AMD host. | Correctness on Intel hardware, then an OpenVINO NPU profile. |
| Qualcomm HTP | ONNX Runtime CPU tests passed. | Correctness on an HTP device with CPU fallback disabled, then a QNN profile. |

## Bring-up

Fetch the branch in the device checkout. Use the SDK environment for the specific device and save
the returned commit, Python version, SDK/runtime, driver and firmware versions, device model,
and any clock or power-mode settings with the result.

```sh
git fetch origin take-cheeze/npu-conv-scheduler
git switch take-cheeze/npu-conv-scheduler
git rev-parse HEAD
python --version
cd tools/npu-isa/conv
```

Run the applicable command, with stdout and stderr captured. The same tests without the hardware
flags use the host paths or skip hardware tests and therefore give a different result.

| SDK environment | Command |
| --- | --- |
| IRON, Peano, XRT, and matching `pyxrt` | `XDNA_TEST=1 python -m unittest -v test_conv_xdna` |
| Voyager 1.9 devkit and AxRuntime with Metis visible | `METIS_TEST=1 python -m unittest -v test_conv_metis` |
| OpenVINO with an available `NPU` device | `NPU_TEST_DEVICE=NPU python -m unittest -v test_conv_schedule` |
| ONNX Runtime with the QNN plug-in and an HTP device | `QNN_TEST=1 python -m unittest -v test_conv_ort` |

On Linux XDNA, run `xrt-smi examine` from the same environment. The Strix Halo host used an XRT
installation with matching Python bindings on `PYTHONPATH`. If the device mmap returns
`Resource temporarily unavailable`, check `ulimit -l`. The device run on that host succeeded from
a user-systemd session that inherited the render group's locked-memory limit. On Metis, check
`axelera.runtime.Context().list_devices()` in the SDK environment before compiling. On Intel,
check `openvino.Core().available_devices`. The Qualcomm hardware test selects a registered QNN
device of type NPU and requires full provider assignment.

## Controlled benchmark

Run this from the same directory after the correctness checks. Save stdout as JSON lines and SDK
logs separately if the runtime logs on stdout. Set `NPU_BENCH` to `xdna`, `metis`, `intel`, or
`qnn`. It defaults to `cpu` for checking the script. The fixture has two valid 3×3 convolutions
and produces an 8×32 output. The tiled cases have a single tile signature, so they isolate streaming
without repeated graph switches. Run the asymmetric-padding and partial-edge cases separately via
the tests above before drawing conclusions.

```python
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from time import perf_counter

import numpy as np

from conv_schedule import Conv, ConvSchedule
from test_conv_schedule import reference

backend = os.environ.get("NPU_BENCH", "cpu")
rng = np.random.default_rng(34)
shape = (8, 12, 36)
x = rng.integers(-16, 17, shape).astype(np.float16) / np.float16(16)
weights = np.eye(8, dtype=np.float16)[:, :, None, None] * np.full((1, 1, 3, 3), .125, np.float16)
bias = np.zeros(8, np.float16)
layers = [Conv(weights, bias, relu=True), Conv(weights, bias)]
expected = reference(x, layers)

if backend == "qnn":
    import onnxruntime as ort
    import onnxruntime_qnn as qnn
    from conv_ort import OrtConvSchedule

    ort.register_execution_provider_library("QNNExecutionProvider", qnn.get_library_path())
    htp = next(d for d in ort.get_ep_devices() if d.ep_name == "QNNExecutionProvider"
            and d.device.type == ort.OrtHardwareDeviceType.NPU)

def make(tile, depth, directory):
    if backend == "xdna":
        from conv_xdna import XdnaConvSchedule
        return XdnaConvSchedule(shape, layers, tile_shape=tile, requests=depth)
    if backend == "metis":
        from conv_metis import MetisConvSchedule
        schedule = MetisConvSchedule(shape, layers, model_dir=directory, tile_shape=tile,
                                     double_buffer=depth == 2)
        schedule.compile(lambda: (sample for sample in calibration))
        return schedule
    if backend == "qnn":
        return OrtConvSchedule(shape, layers, tile_shape=tile, requests=depth, ep_device=htp,
                               provider_options={"backend_path": qnn.get_qnn_htp_path()})
    if backend in ("intel", "cpu"):
        return ConvSchedule(shape, layers, tile_shape=tile, requests=depth,
                            device="NPU" if backend == "intel" else "CPU")
    raise ValueError(f"unknown backend {backend}")

calibration = [rng.uniform(-1, 1, shape).astype(np.float32) for _ in range(8)]
with TemporaryDirectory(prefix="npu-tiles-") as root:
    directory = Path(os.environ.get("METIS_MODEL_DIR", root))
    for tile in ((8, 4), (4, 8), (8, 8), (8, 16), (8, 32)):
        schedules = []
        setup_ms = []
        for depth in (1, 2):
            start = perf_counter()
            schedules.append(make(tile, depth, directory))
            setup_ms.append((perf_counter() - start) * 1000)
        if any(s.tile_shape != tile for s in schedules):
            print(json.dumps(dict(backend=backend, tile=tile, status="planner resized tile",
                                  actual=[s.tile_shape for s in schedules])))
            continue

        first_ms, outputs = [], []
        for schedule in schedules:
            start = perf_counter()
            outputs.append(schedule.run(x))
            first_ms.append((perf_counter() - start) * 1000)
            for _ in range(3):
                schedule.run(x)
        np.testing.assert_array_equal(*outputs)
        for output in outputs:
            np.testing.assert_allclose(output, expected, atol=.04 if backend == "metis" else .002,
                                       rtol=.05 if backend == "metis" else .002)

        samples = [[], []]
        for repeat in range(30):
            for i in (repeat % 2, 1 - repeat % 2):
                start = perf_counter()
                schedules[i].run(x)
                samples[i].append((perf_counter() - start) * 1000)
        for i, schedule in enumerate(schedules):
            print(json.dumps(dict(backend=backend, tile=tile, depth=i + 1,
                                  groups=[len(g) for g in schedule.groups.values()],
                                  setup_ms=setup_ms[i], first_ms=first_ms[i],
                                  median_ms=float(np.median(samples[i])),
                                  p95_ms=float(np.percentile(samples[i], 95)),
                                  samples_ms=samples[i],
                                  max_abs_error=float(np.max(np.abs(outputs[i] - expected))))), flush=True)
```

Record a failed compile or comparison with the tile shape, padding signature, traceback, and
compiler log. Leave the benchmark's end-to-end timings uninstrumented. Do a separate profiling run
on the same shape. Repeat on the real target workload after the synthetic fixture passes, keeping the
same weights, calibration data, graph partition, and requested tile shape when comparing depths.

## Evidence to bring back

1. **Host and device timing.** Report setup, first run, median and p95 for the same actual tile
   shape. Where possible, separate packing, queueing, dispatch, DMA, compute, and stitching. Record
   whether the runtime loads a model per call. The current Metis entry point does, so its warmed
   end-to-end latency still includes device connection and model-instance setup.
2. **Tunneling.** Save compiler placement or a device trace with tensor sizes and addresses or
   memory levels. Identify whether any intermediate visited external memory. A single inference
   request and the estimator's avoided host bytes do not establish physical placement.
3. **Overlap.** Save one common-clock timeline showing transfer and compute intervals. Report
   intervals that overlap and count actual DMA transactions if available. The Metis path submits two
   extra dummy inputs for each buffered group. Record their impact on end-to-end latency.
4. **Estimator calibration.** Compare the same signature's estimated ops and payload bytes against
   a one-slot latency, directional copy rates and launch overhead where measurable. Fit on some
   shapes and report ranking and latency error on held-out shapes. Leave unavailable counters
   blank and identify which figures are estimated.

For XDNA, add an IRON trace pass on the same design and preserve the compiled MLIR and trace; mark
worker compute and the shim or memory-tile DMA channels. For Metis, use AxRuntime
`device_profiling` and `host_profiling` in a dedicated run. For Intel, collect OpenVINO NPU
`PERF_COUNT` and task-level profiling where supported. For QNN, collect detailed profiling or
optrace on a supported QAIRT version. Use separate output paths for per-graph profiles.
[IRON trace guidance](https://www.amd.com/content/dam/amd/en/documents/solutions/ai/iron-aie-api-for-ryzen-ai-npu-tutorial-asplos-2026.pdf)
[AxRuntime API](https://docs.axelera.ai/sdk/reference/apis/axruntime-py/)
[OpenVINO NPU profiling](https://github.com/openvinotoolkit/npu_compiler/blob/develop/guides/how_to_use_profiling.md)
[QNN profiling](https://onnxruntime.ai/docs/execution-providers/QNN-ExecutionProvider.html#qnn-ep-profiling)

## First Strix Halo run

On the Ryzen AI MAX+ 395 with IRON 1.4.3 and XRT 2.25.37, the fixture matched the reference
exactly at both FIFO depths. These are 30 warm, interleaved end-to-end timings per row and include
Python packing and stitching plus IRON runtime overhead.

| Tile | FIFO depth | Median, ms | p95, ms |
| --- | ---: | ---: | ---: |
| 8×4 | 1 | 39.23 | 39.45 |
| 8×4 | 2 | 39.21 | 39.44 |
| 4×8 | 1 | 43.22 | 45.44 |
| 4×8 | 2 | 43.98 | 46.44 |

For 8×8 and larger, the planner resized at least one of the paired schedules, so those shapes
were omitted from the device timing comparison. The 8×4 tile was faster despite tying 4×8
in the logical byte and operation counts. Depth two showed no material end-to-end speedup on
this scalar fixture. A device timeline is still needed to attribute the difference and quantify
how much DMA actually overlapped with compute.
