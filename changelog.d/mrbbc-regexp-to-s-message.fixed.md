- mrbbc: `Regexp#to_s` (and a Regexp interpolated into a String or a pattern) gives `(?on-off:source)` as CRuby and mruby
  do, not the inspect form; `Exception#message` of an exception whose `initialize` does not call `super` is its class's
  name, not nil.
