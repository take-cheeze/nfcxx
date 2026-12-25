# TYPE_FLOW: methods called by a Symbol, and coercions the runtime calls itself
class Num
  attr_reader :v
  def initialize(v) = @v = v
  def +(o) = Num.new(@v + o.v)
  def join(o) = "#{v}-#{o.v}"
  def <=>(o) = @v <=> o.v
  def ==(o) = o.is_a?(Num) && @v == o.v
  def each
    yield Num.new(@v)
    yield "s"
  end
  def desc(o) = o.is_a?(String) ? "S" : o.v.to_s
end
class Box
  def initialize(*l) = @l = l
  def each(&b) = @l.each(&b)
  def map
    r = []
    each { |x| r << yield(x) }
    r
  end
end
n = [Num.new(3), Num.new(1), Num.new(2)]
out = []
out << n.inject(:+).v
out << Box.new(*n).map { |x| x.v }
out << n.max { |a, b| a <=> b }.v << n.sort { |a, b| a <=> b }.map(&:v)
out << n.index(Num.new(2)) << (n[0] == 3) << (n[0] == Num.new(3))
n[0].each { |x| out << n[1].desc(x) }
out << n[0].join(n[1])
out
