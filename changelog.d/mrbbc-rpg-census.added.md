- `tests/bc2cpp/mrbbc_rpg_census.rb` lowers the pinned rpg-maker-clone closed world with `mrbbc_lower --report-all` and
  prints the refusals grouped by reason (`--max-refusals N` fails above N; it skips without the world checkout). Its native
  method list is derived from the closed build's native gem sources (bc2cpp's scanner plus `mrb_define_alias` names and
  `M->x_class` owners). At the pin: 176 native methods, 27 refusals in 22 of 4806 functions (an ad-hoc run on main gave 60).
- mrbbc lowers a native method's call with keyword arguments (their Hash is the last argument, as mruby's C API gives it to
  a format without `:`), a self call of `new` (Class#new of self, with keywords), `def self.x` past child 255 (SCLASS,
  METHOD, DEF), and `File.open(path[, "r" | "rb"])` without a block, whose File's `read(length)` is lowered too.
