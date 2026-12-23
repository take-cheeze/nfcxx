# each_with_object(all: 1) (the memo is the keyword Hash), lambda(&:name), and Array#combination. The .want is CRuby's.
memo = %w[a b].each_with_object(all: "x", other: 2) { |v, h| h[v] = v.upcase }
splat = { s: 1 }
memo2 = [1].each_with_object(**splat) { |v, h| h[v] = v }
up = lambda(&:upcase)
class Env
  attr_reader :response
  def initialize(response) = @response = response
end
class Keep
  def initialize = @app = lambda(&:response)
  def run(x) = @app.call(x)
end
def combos(list, k)
  out = []
  list.combination(k) { |c| out << c }
  out
end
def first_pair(list)
  list.combination(2) { |a, b| return a + b if a < b }
  nil
end
src = [1, 2, 3, 4]
grow = []
ret = src.combination(3) { |c| src << 9 if src.size < 6; grow << c }
result = [combos([1, 2, 3], 2), combos([1, 2], 0), combos([1], 2), combos([1], -1), first_pair([3, 1, 5]), ret.equal?(src),
          grow.size, [1, 2, 3].combination(2).to_a, [1, 2, 3, 4].combination(3).map { |a| a.sum }, memo.to_a, memo2.to_a, splat.to_a, up.call("q"), Keep.new.run(Env.new(42)), up.lambda?]
result
