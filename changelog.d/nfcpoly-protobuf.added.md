- nfcpoly (`lib/poly`) reads protocol buffers without protoc: `nfcpoly::ProtoSchema` takes `.proto` text at run time (proto2 and
  proto3: nested types, enums, repeated and packed fields, maps, oneof, optional) and encodes and decodes plain values, and
  `ProtoMessage` reads wire bytes lazily, shared between the languages without copying. `Context::enable_protobuf()` gives every
  language `protobuf.add`, `encode`, `decode`, `parse`, `to_json` and `from_json`. Tested by `tests/poly/protobuf.cpp`, which
  `tests/poly/run.sh` now runs too.
  In JavaScript the module takes a `Uint8Array` for wire bytes and `bytes` fields.
- nfcpoly protobuf: oneof is enforced (one member when encoding, the last one read when decoding), a message field that occurs
  twice is merged, proto2 `[default = ...]` values are read, and the well-known types (`Timestamp`, `Duration`, wrappers,
  `Struct` / `Value` / `ListValue`, `FieldMask`, `Any`, `Empty`) are built in for their imports, with their JSON forms. In the ast
  backend a message's bytes count in nfcast's collector pacing.
