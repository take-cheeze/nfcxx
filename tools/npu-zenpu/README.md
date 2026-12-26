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

Looped ConvNeXt V2 LC-U4 as PyTorch exports it takes 36.2 ms, 14.5 after the rewrites and 11.6 to 12.3 with `--data
--error 0.25`, by the search (99 of 100 the same class); the builder written for it (`looped_convnext`) 10.99.

- With `--data`, layers of one kind and shape form a group. Each group is timed on the device with its inputs in uint8, then
  sets of them, then the best set with one more or one less. `--error` limits the outputs' error on the calibration samples
  (0.1 of their spread as a rule), and 1 % more error has to buy more than 1 % of the time. A search takes 20 s to 6 minutes;
  hold `npu_lock` meanwhile.
- Quantizing a layer shifts the mean of its channels. The shift is measured on the calibration samples and taken off the bias,
  which costs nothing at run time and halves the error of int8 weights in MobileNetV2 (0.057 to 0.024).
- A model that comes quantized (QDQ) is timed as it is and with fewer conversions, and the fastest form is kept.
- onnxruntime's quantizer splits GELU's erf formula with conversions; the compiler then no longer knows it, and DeiT took
  21.9 ms instead of 4.1.
- The driver's compiler takes some operators and computes something else, without an error: Interpolate unless it scales up by
  whole numbers without aligned corners, and AvgPool that leaves its padding out. `ov_ir.py` writes those in other ways.
  `tests/device_ops.py` checks each operator on the device; run it after a driver update.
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
