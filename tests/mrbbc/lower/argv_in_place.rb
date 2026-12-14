# Calls pass their registers as the argument vector: the callee's result lands in the receiver's register, arguments that
# are calls themselves, optional and rest parameters, a block that writes the caller's locals, self calls and
# method_missing all see the values the call gave.
class Pt
  attr_reader :x, :y
  def initialize(x, y)
    @x = x
    @y = y
  end
  def add(o) = Pt.new(@x + o.x, @y + o.y)
  def scale(k, j = k) = Pt.new(@x * k, @y * j)
  def to_a = [@x, @y]
  def swap(a, b) = [b, a, self.x]
  def rest(a, *r) = [a, r.size, r.last]
  def each_twice(a, b)
    yield a
    yield b
    a + b
  end
  def method_missing(name, *args) = [name, args]
  def respond_to_missing?(name, all) = true
end

def twice(v) = v * 2
def pair(a, b) = [a, b]

def run
  p = Pt.new(1, 2)
  q = p.add(Pt.new(3, 4)).scale(2).add(p.scale(10, 100))
  acc = 0
  sum = p.each_twice(twice(3), twice(4)) { |v| acc += v }
  r = pair(pair(1, 2), twice(pair(3, 4).size))
  [q.to_a, p.swap(p.x, p.y), p.rest(1, 2, 3, 4), sum, acc, r, p.zap(5, 6), self.pair(7, twice(8))]
end
run
