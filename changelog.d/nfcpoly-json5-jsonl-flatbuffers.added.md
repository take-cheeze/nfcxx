- nfcpoly (`lib/poly`) reads and writes JSON5 (`Json::parse_json5`, `encode5`) and JSON Lines (`Json::parse_lines`,
  `json_lines_encode`) into the same lazy `Json` document; every language's `json` module gains `decode5`, `parse5`, `encode5`,
  `decode_lines`, `parse_lines` and `encode_lines`.
- nfcpoly reads FlatBuffers without flatc: `nfcpoly::FlatSchema` takes `.fbs` text at run time (tables, structs, enums, bit flags,
  unions, vectors, fixed arrays, defaults, optional scalars, `id`, `required`, `deprecated`, `force_align`) and builds and reads
  buffers that flatc's verifier accepts, and `FlatTable` reads a buffer in place, shared between the languages without copying.
  `Context::enable_flatbuffers()` gives every language `flatbuffers.add`, `encode`, `decode`, `parse`, `to_json` and
  `from_json`. Tested by `tests/poly/flatbuffers.cpp` against a buffer and JSON from flatc, which `tests/poly/run.sh` now runs too.
