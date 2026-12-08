# Axera AX650 Pulsar2 Op-Support & Partitioner (`scripts/uopgen/targets/axera_pulsar2_ops.rb`)

`UopGen::AxeraPulsar2Ops` ports the AX650 Pulsar2 V7.0 op-support table,
real-hardware confirmed-broken registry, out-of-band `neu mode` initializer
checks, and `UopGen::Graph` partitioner from
`onnx-simplifier/scripts/axera/pulsar2_ops.py`:

- `AX650_SUPPORTED_OPS` (92 documented ops + `TopK` alias), `AX650_CONFIRMED_BROKEN_OPS`, `AX650_MIN_OPSET = 11`.
- `referenced_const_data_keys` / `missing_npu_data`: detects out-of-band `npu_params` / `*_neu` stripping.
- `partition(graph)`: partitions a `UopGen::Graph` into AX650-supported vs unsupported nodes.

Test: `tests/uop/axera/run_pulsar2_ops.sh`.
