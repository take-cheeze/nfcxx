- Path B: `scripts/pathb-cc.rb` runs `pathb-ir-opt` as a native mrbbc helper when it is built (`scripts/setup-mrbbc-scripts.rb`)
  and the unit's IR is at most `NFCXX_IR_OPT_MRBBC_MAX` bytes (default 512 KiB), and falls back to CRuby otherwise or if the
  helper fails. `NFCXX_PATHB_IR_OPT_BACKEND=ruby|mrbbc` forces one or the other. With `--emitter=mruby`, `pathb-qbe-emit` runs
  as a native helper in place of the mruby interpreter (`NFCXX_PATHB_QBE_EMIT_BACKEND`). Compiling `tests/cases` went from
  74 s to 63 s. The mrbbc runtime and lowerer are faster on these programs: block dispatch splits by halves instead of testing
  every block, Strings cache their ASCII-only check, sends to builtin receivers cache misses, small objects come from a pool,
  globals are cached, and `# frozen_string_literal: true` literals are one String per site. A slice of a String that is not
  ASCII-only now raises NotImplementedError instead of cutting at a byte offset (`docs/notes/mrbbc-pathb-speed.md`).
