# Pure-Ruby `.axmodel` Protobuf Reader & Patcher (`scripts/uopgen/targets/axera_axmodel.rb`)

`UopGen::AxeraAxmodel` implements a zero-dependency ONNX protobuf wire-format
reader and in-place initializer patcher for compiled Axera `.axmodel` and
`.axmodel.gz` files (CRuby stdlib `zlib` only):

- `read_file` / `write_file`: transparently handles `.axmodel` and `.axmodel.gz`.
- `inspect_model(bytes)`: extracts `op_types` and initializer `dims`, `data_type`, and `raw_data`.
- `patch_initializers(bytes, replacements, update_dims: true)`: replaces named
  initializers (`npu_params`, `*_neu` MCode blobs, etc.) while preserving all
  other `ModelProto`, `GraphProto`, `NodeProto`, and `value_info` fields byte-for-byte.

Test: `tests/uop/axera/run_axmodel.sh`.
