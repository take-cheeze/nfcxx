- nfcpoly (`lib/poly`) passes maps between C++ and every language: a Ruby Hash, a Lua or ast table with string keys, a Python
  dict, a JavaScript plain object or a Go `map[string]any`. `Value::is_map()` checks for one, and
  `as<std::map<std::string, T>>()` converts it.
- `nfcpoly::Json` is an immutable JSON document: compact nodes, each key stored once, reference counted, and read lazily
  (`get`, `at`, `pointer`). `Context::enable_json()` gives every language `json.decode`, `json.parse` and `json.encode`, and a
  parsed document is shared between the languages without copying. Tested by `tests/poly/json.cpp`, which `tests/poly/run.sh`
  now runs too.
- nfcpoly PHP: an array that is not a list is a map (an integer key as its decimal text), both ways, and PHP gets `$json`,
  `$ffi` and `$protobuf` like the other languages.
