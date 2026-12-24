# Method objects of builtins: they run by their name
class Integer
  def tripled
    self * 3
  end
end
def caught
  yield
rescue StandardError => e
  [e.class.name, e.message.tr("`", "'")]
end
plus = 5.method(:+)
[
  plus.call(3), plus[4], plus.arity, method(:puts).arity, [1, 2].method(:size).call, [1].method(:size).arity, [1, 2].map(&plus),
  %w[1 2].map(&method(:Integer)), ["1.5"].map(&method(:Float)), "ab".method(:upcase).to_proc.call, 5.method(:tripled).call,
  plus.name, plus.receiver, plus == 5.method(:+), plus == 5.method(:-), (plus >> method(:Float)).call(2), plus.curry[1],
  caught { plus.call }, caught { plus.call(1, 2) }, caught { 5.method(:upcase) }, caught { [1].method(:nope) }, caught { method(:Float).call }
]
