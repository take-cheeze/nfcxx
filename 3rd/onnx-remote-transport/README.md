# onnx-remote transport (vendored from onnxsim)

`remote_transport.h` / `remote_transport.cpp`: the onnx-remote wire protocol (framing, `Request` / `Response`, tensors, profile
events, size limits, `ONNX_REMOTE_PROTOCOL`), copied unchanged from onnxsim's `tools/onnx-remote` at the commit in `PIN`. The
device workers in `tools/onnx-remote-workers` build against them. onnxsim owns the protocol and its "Worker contract" (its
`tools/onnx-remote/README.md`; `python/worker_conformance.py` checks a running worker against it).

Vendored rather than a submodule: onnxsim is a large repository (with its own submodules) and the workers need two files.
`check.sh` compares them with the pinned commit (`ONNXSIM_DIR=<checkout>` to read a local clone instead of GitHub). To move
the pin, copy both files from the new commit and update `PIN`.
