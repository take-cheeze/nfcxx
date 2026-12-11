- mrbbc: compiled Ruby helpers run faster, most of all on large inputs:
  - pathb-ir-opt on a 2.4 MB IR: 8.5 s to 4.8 s;
  - pathb-qbe-emit on its own 11.6 MB IR: 4.0 s to 2.9 s, now faster than CRuby with YJIT;
  - pathb-c-emit, pathb-ssa and pathb-ssa-structurize: 8 to 20% fewer instructions.

  The fixes:
  - The lowered inline send cache now reads the runtime's cell at the right offsets. Before, it never hit, so every send
    with a constant count called `mrbbc_find_ic`. The runtime now checks the offsets when it is compiled.
  - Interpolation (`STRCAT`) appends to its fresh base String in place, as mruby does. It no longer copies the whole
    String at each part, and an Integer, Symbol or nil part makes no object.
  - A top-level operator def is looked up once per method epoch, not at every `==` of nil or a Symbol.
  - A frozen string literal site keeps its String in a cell of its own (`mrbbc_str_new_frozen_ic`).
  - `String#<<`, `Array#<<`, `is_a?`, `Array#[]`, `Hash#[]`, `===` in `case`/`when`, and `Array#include?` take shorter
    paths.

  Outputs are unchanged. See `docs/notes/mrbbc-pathb-speed.md` ("Interpolation, operator lookups and send caches") and
  `tests/mrbbc/lower/runtime_hot_paths.rb`.
