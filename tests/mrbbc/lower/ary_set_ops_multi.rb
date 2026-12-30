# SET_SMALL with several arguments: Array#intersection asks each element of the receiver == of the arguments' in turn and
# then of those kept, Array#union asks the receiver's elements and then each argument's eql? of those kept, once, and
# Array#difference asks == of every argument's: the pinned mruby's calls, which are part of the answer. (With one argument
# they are &, | and -: ary_set_ops_own.rb.)
$log = []
class K
  attr_reader :n
  def initialize(n) = @n = n
  def hash = ($log << [:hash, @n]; @n)
  def eql?(o) = ($log << [:eql, @n, o.n]; o.is_a?(K) && @n == o.n)
  def ==(o) = ($log << [:eq, @n, o.n]; o.is_a?(K) && @n == o.n)
  def inspect = "K#{@n}"
end
def t
  $log = []
  r = yield
  [r, $log]
end
a = [K.new(1), K.new(2), K.new(3)]
b = [K.new(2), K.new(3), K.new(4)]
c = [K.new(3), K.new(5)]
out = []
out << t { a.intersection(b, c) } << t { a.union(b, c) } << t { a.difference(b, c) }
out << t { a.intersection(b) } << t { a.union(b) } << t { a.intersection(b, c, a) } << t { a.union(c, b, a) }
out << t { [K.new(1), K.new(1), K.new(2)].intersection(a, a) } << t { a.intersection([], b) }
# values of no program class: by hash and eql?, the same elements
out << [1, 2, 3, 2].intersection([2, 3, 4], [3, 2]) << [1, 2].union([2, 3], [3, 4], [1]) << %w[a b c].intersection(%w[c b], %w[b])
out << (1..10).to_a.intersection((5..20).to_a, (7..8).to_a) << [1, 1.0, "1"].union([1.0, 1], ["1"])
out
