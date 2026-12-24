# the Enumerable methods of a count, a block or a pattern
class Ver
  attr_reader :v
  def initialize(v)
    @v = v
  end
  def <=>(o)
    v <=> o.v
  end
end
def caught
  yield
rescue StandardError => e
  [e.class.name, e.message]
end
log = []
nested = [1, [2, [3, [4]]]]
[
  [3, 1, 2].min(2), [3, 1, 2].max(2), [3, 1, 2].min(0), [3, 1].max(5), (1..5).min(2), (1..5).max(2), [2, 1].min(nil),
  [3, 1, 2].min(2) { |a, b| b <=> a }, [3, 1, 2].min { |a, b| b <=> a }, %w[b a].max { |a, b| a.ord * 1.5 <=> b.ord * 1.5 },
  [Ver.new(3), Ver.new(1), Ver.new(2)].min(2).map(&:v), [5, 4, 3, 2, 1, 0].min(3), [0, 1, 2, 3, 4, 5].max(3),
  caught { [1].min(-1) }, caught { [1].max("a") }, caught { 5.min(1) }[0],
  [3, 1, 2].minmax { |a, b| b <=> a }, %w[aaa b cc].minmax_by(&:size), %w[aaa b].minmax_by { |s| break s },
  [[].min(2), [].max { 1 }, [].minmax { 1 }, [].minmax_by { 1 }],
  [1, nil, 3].one? { |x| x == 1 }, [1, 2, 2].one?(2), [1, "a"].one?(String), { a: 1, b: 2 }.one? { |k, v| v == 1 },
  (1..5).one? { |x| x > 3 }, [].one? { true },
  [1, 2, 4, 5].chunk_while { |a, b| b == a + 1 }.to_a, (1..7).chunk_while { |a, b| b % 3 != 0 }.map(&:size),
  [1, 2].cycle(2) { |x| log << x }, log.dup, [1, 2].cycle(2).to_a, [1, 2, 3, 4].cycle.first(6),
  [1, 2].cycle { |x| break x * 5 if x == 2 }, [[1].cycle(0) { 1 }, [].cycle { 1 }],
  [1, 2].each_entry { |x| log << x }, { a: 1 }.each_entry.to_a, [4, 5].each_entry.with_index.to_a, (1..3).each_entry.to_a,
  nested.flatten(1), nested.flatten(0) == nested, nested.flatten(-1), nested.flatten!(1), nested, [1].flatten!(1), [[1]].flatten!(0),
  [1, 2, 3].permutation.to_a.size, [1, 2, 3].permutation(2).to_a, [1, 2].permutation(0).to_a, [1].permutation(3).to_a,
  [1, 2, 3].permutation(2) { |a, b| log << a * 10 + b }, log
]
