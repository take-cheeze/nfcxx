- mrbbc runtime: a Hash's lookup index has 16-bit slots (32-bit past 65535 keys, `fl.idx32`), and on a small target
  (`MRBBC_SMALL_SYMBOLS`) two slots a key rather than four. A Hash with a hundred keys takes 512 bytes of index, not
  2 KB (`tests/mrbbc/lower/hash_index_wide.rb`).
