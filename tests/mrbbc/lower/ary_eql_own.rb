# EQL_OWN: Array#eql? and Hash#eql? ask an element of a program class its eql? alone (the same object is eql? without a
# call), and no hash: a class whose hash does not agree with its eql? is still eql? element by element, as in the pinned
# mruby and CRuby. The calls made are part of the answer.
$log = []
class K
  attr_reader :n
  def initialize(n) = @n = n
  def hash = ($log << [:hash, @n]; @n)
  def eql?(o) = ($log << [:eql, @n, o.is_a?(K) ? o.n : o]; o.is_a?(K) && @n == o.n)
  def inspect = "K#{@n}"
end
class Odd
  attr_reader :n
  def initialize(n) = @n = n
  def hash = object_id
  def eql?(o) = o.is_a?(Odd) && @n == o.n
end
def t
  $log = []
  r = yield
  [r, $log]
end
k = K.new(7)
out = []
out << t { [K.new(1), K.new(2)].eql?([K.new(1), K.new(2)]) } << t { [K.new(1), K.new(2)].eql?([K.new(1), K.new(3)]) }
out << t { [k, 1].eql?([k, 1]) } << t { [[K.new(1)], 2].eql?([[K.new(1)], 2]) } << t { [K.new(1)].eql?([1]) } << t { [K.new(1)].eql?([K.new(1), 2]) }
out << [Odd.new(1)].eql?([Odd.new(1)]) << [[Odd.new(1)], 2].eql?([[Odd.new(1)], 2]) << [Odd.new(1)].eql?([Odd.new(2)])
out << Odd.new(1).eql?(Odd.new(1)) << [1].eql?([1.0]) << [1, "a", :b, nil].eql?([1, "a", :b, nil])
out
