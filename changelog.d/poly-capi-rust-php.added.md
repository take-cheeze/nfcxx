- nfcpoly from C and Rust, PHP as a language, Lua without PUC Lua: `lib/poly/nfcpoly.h` is a C API over the contexts
  (values, bound functions, classes, variables, errors by status and per-thread details; `tests/poly/capi.c`), and
  `lib/poly/rust` a Rust crate over it (`tests/poly/rust/run.sh`). `"php"` runs PHP through tools/phpfe's lowering and
  nfcast's IR interpreter against phpfe's runtime (`lib/poly/nfcpoly_php.cpp`, `scripts/setup-poly-php.sh`), with bound
  functions, values, variables and classes, exceptions both ways, and one context at a time whose declarations are
  forgotten when it ends. `"lua"` runs on nfcast when `nfcpoly_lua.cpp` is not linked. nfcast's IR interpreter runs
  phpfe's PHP too (`tests/nfcast-php/run.sh`: tests/phpfe/run against php) and builds with nfcxx. The Python backend
  collects garbage when its context ends, so a host object held by a traceback cycle is released.
  `docs/notes/poly.md` ("The C API", "Lua on nfcast", "PHP").
