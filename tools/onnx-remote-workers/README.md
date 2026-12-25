# onnx-remote device workers

The onnx-remote workers for devices whose programs nfcxx generates, moved here from onnxsim's `tools/onnx-remote` so a worker
changes together with the code generator and runtime it drives:

| | worker | runs |
|---|---|---|
| `hexagon/` | `onnx-remote-hexagon-worker` | `tghx-<arch>` programs from `scripts/uopgen/targets/dsp_graph.rb` on a Snapdragon cDSP (FastRPC) |
| `axcl/` | `onnx-remote-axcl-worker` | `.axmodel` files on an AX8850 card through AXCL |
| `../metis-llm/plamo3/` | `plamo3_serve serve` | PLaMo 3 on an Axelera Metis: whole requests (`generate`), not graphs (its README) |

**What stays in onnxsim** (onnxsim/onnxsim, `tools/onnx-remote`): the wire protocol and everything that is not one device's —
the transport, the clients, `onnx-remote-compiler`, the reference / ORT / mock workers, the gRPC, ROS2 and DORA gateways and the
ONNX Runtime execution provider. Its README's "Worker contract" is what these workers implement: `capabilities` with
`protocol` `onnx-remote-v5` and `protocol_version` 5, an unknown op refused with an error, `load_compiled` / `run_compiled`.
onnxsim's `python/worker_conformance.py HOST PORT` checks a running worker against it.

**The transport** is vendored, not a submodule: `3rd/onnx-remote-transport` holds `remote_transport.h` / `.cpp` unchanged from
the onnxsim commit in its `PIN`, and `check.sh` there compares them with that commit. The Python client the scripts here use is
`tools/hexagon-llm/common/onnx_remote_client.py` (onnxsim's, kept in step).

`check.sh` runs the host checks CI runs (`.github/workflows/hexagon.yml`, uop-hexagon): the two workers here compile against their SDK
declaration stubs, the Hexagon stub declares every method of the IDL `dsp_graph.rb` emits, `plamo3_serve` answers alike however
its requests are batched (on a fake card), and the transport matches its pin.
