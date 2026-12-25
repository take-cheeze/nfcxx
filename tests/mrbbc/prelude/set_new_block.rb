# the block of Set.new(values) and to_set, given directly, forwarded, as a Symbol, and through a subclass
p ["a", "b"].to_set { |x| x + "1" }, ["a"].to_set { _1 + "2" }, (1..3).to_set { _1 * 2 }, {a: 1}.to_set { |k, v| [v, k] }
def e; return to_enum(:e) unless block_given?; yield 1; end
p e.to_set { it + 1 }
class C; include Enumerable; def each; yield 1; yield 2; end; end
p C.new.to_set { _1 * 3 }, [1,2].each.to_set { _1 + 5 }, Set[1].to_set { _1 + 1 }
def f(&b) = Set.new(["a"], &b)
def g(&b) = b ? Set.new(["a"], &b) : 5
p f { |x| x + "1" }
p g { |x| x + "1" }
p Set.new(["a"]) { |x| x + "1" }
p ["a"].to_set { |x| x + "1" }
class S2 < Set; end
class S7 < Set; def initialize(v, &b) = super(v.map { |x| b ? b.call(x) : x }); end
p S2.new([1]) { |x| x + 1 }.to_a, S7.new([1]) { |x| x + 1 }.to_a, S7.new([1]).to_a
class K; def initialize(&b); @s = Set.new([1, 2]); @b = b; end; attr_reader :s; end
p K.new { 9 }.s, Set.new { 1 }, [Set.new([3], &:to_s), Set.new([3])]
class S3 < Set; def initialize(v) = super(v.map { |x| x + 1 }); end
p S3.new([1]).to_a
class S4 < Set; def initialize(v, &b) = super; end
p S4.new([1]) { |x| x + 5 }.to_a
class S5 < Set; def initialize; super(); @a = 1; end; end
p S5.new.to_a
class S6 < Set; def initialize(v); super(v) { |x| x * 3 }; end; end
p S6.new([4]).to_a
