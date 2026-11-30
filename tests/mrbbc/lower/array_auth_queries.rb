class CustomMax
  def max
    42
  end
end
class IndexValue
  def ==(value)
    scratch = "allocate".dup
    value == :match
  end
end
values = [:gray, :pass, :fail, :pass]
severity = [].max
result = [
  values[severity || 0], values.__send__(:[], 1),
  values.index(:pass), values.index(:unknown), [nil, false, 0].index(false),
  [[1], [2]].index([2]), [IndexValue.new].index(:match), values.__send__(:index, :fail),
  [].max, [3].max, [0, 2, 1].max, [-3, -1, -2].max, [1, 2.5, 2].max,
  [9007199254740993, 9007199254740992].max,
  ["a", "z", "aa"].max, [:a, :z, :b].max, [[1, 3], []].map(&:max),
  [1, 3].__send__(:max), [1, 3].freeze.max, CustomMax.new.max
]
result
