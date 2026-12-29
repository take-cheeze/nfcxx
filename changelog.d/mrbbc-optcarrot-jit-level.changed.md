- mrbbc: optcarrot's native build runs at about Ruby 4.1's JIT speed: 206 fps with pathb-cg (the default) and 251 with the C backend against
  175 for `--yjit`, 210 for `--zjit` and 167 for TruffleRuby 34 (600 frames, medians of interleaved runs; 110 fps before).
  A frame is 55 million instructions, down from 109 million. A call of a small method has the method's fast code in place (`FE_INLINE`), fast
  code keeps a slot's word unsettled while only tests read it (`RAW_SLOT`), has `%`, `ary << v`, `AREF` and bodies with a
  cold instruction, constant reads have a cell per site (`CONST_SITE`), and the runtime keeps the answers of sends by a
  run-time name (`DYN_SEND_CACHE`) and reads run-time accessors through an inline cache (`DYN_ATTR_IC`).
  `docs/notes/mrbbc-pathb.md` ("Fast code at the call, and what else optcarrot's frame needed"),
  `tests/mrbbc/lower/fast_entry_inline.rb`, `const_site.rb`, `dyn_attr_ic.rb`, `dyn_send_cache.rb`, `ary_rotate_short.rb`.
