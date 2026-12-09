- The wasm explorer's in-browser compiler runs `llvm-to-pathb.rb` and `pathb-wasm-emit.rb` as mrbbc builds compiled with
  Emscripten (`bundle exec ruby scripts/setup-mrbbc-wasm.rb`: `build/mrbbc-wasm/*.{js,wasm}`), not on mruby built with
  Emscripten; `scripts/setup-mruby-wasm.sh` and `scripts/mruby-wasm-config.rb` are removed.
  - `tests/mrbbc/runtime/mrbrt_posix.c` is the runtime's host I/O (`mrbrt_uv.h`) on POSIX calls, for targets without libuv.
