- More of the mrbbc runtime's gem builtins are now separate parts (`tests/mrbbc/runtime/mrbrt_gem_*.c`): mruby-sprintf,
  mruby-pack, mruby-math, mruby-encoding (String#encode), mruby-string-ext (squeeze, codepoints, blockless each_char,
  tr and tr_s), mruby-array-ext (Array#fill) and mruby-hash-ext (transform_values, transform_keys, invert). A build that
  removes these gems (`--without-gem`, `--gems`) and links the parts separately (`-DMRBBC_SEPARATE_GEMS=1`) leaves their
  code out of the program. This saves about 30 KB of text at -O2 for a build that removes all seven. The runtime object
  cache now finds the parts from their file names, so a new part needs no list entry. `tests/bc2cpp/mrbbc_gem_layers.rb`
  now uses `nm` to check that a program has every function of a kept part and none of a removed one. The default
  single-object build is unchanged.
