- nfcpoly (`lib/poly`) reads protocol buffers without protoc: `nfcpoly::ProtoSchema` takes `.proto` text at run time (proto2 and
  proto3: nested types, enums, repeated and packed fields, maps, oneof, optional) and encodes and decodes plain values, and
  `ProtoMessage` reads wire bytes lazily, shared between the languages without copying. `Context::enable_protobuf()` gives every
  language `protobuf.add`, `encode`, `decode`, `parse`, `to_json` and `from_json`. Tested by `tests/poly/protobuf.cpp`, which
  `tests/poly/run.sh` now runs too.
  In JavaScript the module takes a `Uint8Array` for wire bytes and `bytes` fields.
