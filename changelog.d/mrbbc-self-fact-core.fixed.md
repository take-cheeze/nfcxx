- mrbbc: a method the program adds to `Object` or another core class no longer takes its self for an instance of a
  class of the program (`nil?` of a nil self was folded to false). `scripts/mrbbc-used-builtins.rb` counts the codes
  `mrbbc_flt_send0` passes on.
