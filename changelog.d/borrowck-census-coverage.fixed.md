- Borrow checker census: 9 of the 17 first-party files that produced no IR now lower and are checked (`lib/poly/nfcpoly_{php,python}.cpp`,
  `tools/onnx-remote-workers/*/*.cpp`, `tools/gc7000/glsl.cpp`, `tools/pathb-amdgpu-emit/main.cpp`, `lib/ast/rb/nfcast_rb.cpp`,
  `tools/phpfe/php_lower.cpp`, `tools/mrbbc/mrb_lower.cpp`): `scripts/pathb-borrowck-census.sh` gives each the include directories its
  real build has (the PHP runtime header, Python's, the worker transport and the SDK test stubs), and lowers again with the front end's
  constexpr call depth at 1 when it crashed (a NULL dereference in EDG's interpreter on a large `std::map`/`std::set` initializer under
  C++20; `scripts/pathb-dump.rb` now says "the front end crashed (signal N)" instead of exiting 1 silently, and takes
  `--max_depth_constexpr_call=N` and `--pending_instantiations=N`). The checker's guard-shadow join no longer scans the whole state once per
  success flag, and `join_values` and `widen` skip work that cannot change a result: `lib/uop/nfcuop_cgen.cpp` is checked in 14 minutes of CPU instead of 32 (same output).
