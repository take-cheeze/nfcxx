class P; attr_reader :v; def initialize(v); @v = v; end; def add(o); P.new(@v + o.v); end; def twice; @v * 2; end; end
def t; yield; rescue NoMethodError => e; e.class; end
h1 = {a: 1}
r = []
r << %w[a b].inject(:concat) << [h1, {b: 2}].inject(:merge).to_a << [1, 2].inject(:===) << t { [1, 2, 3].inject(:max) }
r << [[1, 2], [3, 4]].inject(:zip) << [[1, 2], [2, 3]].inject(:union) << [[1, 2], [2, 3]].inject(:intersection) << [7, 2].inject(:divmod)
r << [10, 3].reduce(:div) << [[3, 4], 1].inject(:first) << [{a: {b: 1}}, :a, :b].inject(:dig) << ["a,b", ","].inject(:split)
r << [1, 2, 3].inject(:+) << [P.new(1), P.new(2)].inject(:add).v << [[1], [2]].inject(0) { |a, x| a + x.sum }
r << t { [1, 2].inject(:nope) } << t { %w[a b].inject(:push) } << t { [nil, 1].inject(:+) }
r << %w[a b].map(&:upcase) << [[1, 2], [3]].map(&:sum) << [[2, 1]].map(&:minmax) << ["x"].map(&:frozen?) << [1, 0].map(&:nonzero?)
r << [[1, 2]].map(&:entries) << [P.new(4)].map(&:twice) << t { [1, 2].map(&:nope) } << t { [1].map(&:upcase) } << t { %w[a].map(&:keys) }
r << [1, 2].each_slice(1).map(&:first)
def s(n, a, b); a.send(n, b); end
r << s(:concat, "a", "b") << s(:merge, {a: 1}, {b: 2}).to_a << s(:===, Integer, 2) << s(:zip, [1], [2]) << s(:first, [1, 2, 3], 2)
r << s(:eql?, 1, 1) << s(:divmod, 7, 2) << s(:dig, {a: 1}, :a) << s(:values_at, [1, 2], 0) << s(:=~, "a", /a/) << s(:match?, "a", /a/)
r << t { s(:max, 1, 2) } << t { s(:upcase, 1, 2) }
r
