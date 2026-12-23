# A Hash reached again while it is being inspected prints as {...}, as an Array prints as [...].
# Keys are Integers and the spaces are dropped: the text is then the same in CRuby 3.3's and mruby 4's Hash#inspect.
h = {}
h[1] = h
via_ary = {}
via_ary[1] = [via_ary]
ary = []
in_ary = { 1 => ary }
ary << in_ary
key = {}
key[key] = 1
twice = { 1 => 2 }
r = [h.inspect, h.to_s, "#{h}", h.to_a.inspect, via_ary.inspect, ary.inspect, in_ary.inspect, key.inspect,
     [twice, twice].inspect, { 1 => twice, 2 => twice }.inspect, h == h, h.hash == h.hash, h.inspect]
r.map { |s| s.to_s.delete(" ") }
