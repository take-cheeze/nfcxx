# A program's own methods of the names core_more_method takes, and respond_to?.
r = []
r << begin
  class G1; def store(a, b) = [a, b]; def hex = 1; def merge(*a) = a.size; def pred = 0; def sum(x) = x; end; g = G1.new; [g.store(1, 2), g.hex, g.merge(1, 2), g.pred, g.sum(4), "ff".hex, 5.pred, [1].sum(2), {a: 1}.merge({b: 1}, {c: 1}).size]
end
r << begin
  [1.respond_to?(:gcd), {}.respond_to?(:store), "".respond_to?(:hex)]
end
r
