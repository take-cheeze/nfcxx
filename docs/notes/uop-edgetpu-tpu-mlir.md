# Coral Edge TPU (`UopGen::EdgeTpu`) & Sophgo SG2002 TPU-MLIR (`UopGen::TpuMlir`)

Pure-Ruby ports of:
- **Coral Edge TPU** (`onnxsim/edgetpu_export.py`): 40-op `SUPPORTED_TFLITE_OPS`, ONNX pre-check (`check_onnx_for_edgetpu`: static shapes, >3-D leading-dim rule, 4-D NCHW large-activation envelope, per-op support table), `check_tflite_ops`, and `edgetpu_compiler -s` log parser (`parse_compiler_output`).
- **Sophgo SG2002 / CV181x TPU-MLIR** (`onnxsim/rpc/tpu_mlir.py`): static float32 input validation, `model_transform.py`/`model_deploy.py` command builder (`BF16`/`INT8` + calibration table + `--opt`/`--do_winograd`/`--matmul_perchannel`), SG2002 `model_runner` command builder, device timing parser, and `cv181x` PMU counter parser/summarizer.

## Running Tests
```bash
tests/uop/edgetpu_tpu_mlir/run_edgetpu_tpu_mlir.sh
```
