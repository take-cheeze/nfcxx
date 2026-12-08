- mrbbc follows mruby 4.1's runtime where the pinned 4.0 differs: a protected method called with an explicit receiver
  from inside its class, a subclass or an including class runs (4.0 raised NoMethodError); `Kernel.puts`, `Kernel.format`
  and the other Kernel module functions called on `Kernel` work (mrbbc_lower makes them self calls); and `==`/`eql?` of a
  recursive Array, Hash or Struct terminates, a pair met again counting as equal (it overflowed the stack). New
  `tests/bc2cpp/mrbbc_mruby41_runtime.rb` compares these with CRuby; `visibility_protected_inside.rb` moves out of the
  lower suite's error cases.
