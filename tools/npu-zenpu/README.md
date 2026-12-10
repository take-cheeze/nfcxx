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
- `ov_ir.py`: writes the OpenVINO IR (v11 xml and weights) from ONNX, for the operators our graphs use, in the forms
  OpenVINO's ONNX frontend gives them (quantize/dequantize, int8 and int4 weights kept packed, Swish, MatMul transposes,
  merged duplicates), and the build flags OpenVINO's NPU plugin passes the driver.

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
