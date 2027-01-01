# The value a sort block gives: an Integer or a Float by its sign; nil is the failed comparison of the two elements, and
# any other value is asked `> 0`, which fails as that value's comparison with 0. The .want is CRuby's (the messages of
# rb_cmpint, which the runtime's failed comparisons follow: rterr/array_max_nil); the pinned mruby says "comparison
# failed" for all of them.
def t
  yield
rescue ArgumentError => e
  [e.class, e.message]
end
out = []
out << t { [3, 1, 2].sort { |a, b| b <=> a } } << t { [3, 1, 2].sort { |a, b| (a <=> b).to_f } }
out << t { [1, 2].sort { nil } } << t { [1, 2].sort { "x" } } << t { [1, 2].sort { :s } }
out << t { [1, 2].sort! { "x" } } << t { [2, 1].max { nil } } << t { [2, 1].min { "x" } }
out
