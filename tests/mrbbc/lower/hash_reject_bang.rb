# Hash#reject! removes in place the entries its block is truthy for (|x| is the key): the Hash, or nil when none was.
h = { a: 1, b: 2, c: 3 }
seen = []
same = h.reject! { |x| seen << x; x == :b }
none = h.reject! { |k, v| v > 9 }
left = h.to_a
stopped = h.reject! { |k, v| k == :c ? (break :out) : true }
frozen = begin
  { a: 1 }.freeze.reject! { |k, v| true }
rescue => e
  e.class
end
[same.equal?(h), none, left, seen, stopped, h.to_a, h[:c], h[:a], frozen]
