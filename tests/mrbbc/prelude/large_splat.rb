# a splat of more elements than the stack takes: slice, except, values_at and dig
h = {}
1000.times { |i| h["k#{i}"] = i.to_s }
keys = h.keys.first(700)
p h.slice(*keys).size, h.except(*keys).size, h.values_at(*keys).last, h.slice(*keys, "none").keys == keys
p (0...1000).to_a.values_at(*(0...600).to_a).sum
d = Hash.new { |_, k| k * 2 }
p d.values_at(*keys).last(2)
begin
  h.dig(*keys)
rescue TypeError
  p :type
end
