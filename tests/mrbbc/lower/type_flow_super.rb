class Rec
  attr_reader :v
  def initialize(v) = @v = v
  def twice = @v * 2
end
class Base
  attr_reader :parent, :seen
  def initialize(parent)
    @parent = parent
    @seen = []
  end
  def visit(x, y) = @seen << x + y
  def each
    yield 1
    yield 2
  end
end
class Scene < Base
  attr_reader :state, :sum
  def initialize(parent, state, on: true)
    super(parent)
    @state = state
    @on = on
  end
  def visit(x, y)
    super
    @sum = x.twice + y.twice
  end
  def total(rec)
    n = 0
    each { |k| n += k }
    n + rec.twice
  end
  def parts(rec, list)
    a, *b = list
    c = :"sym#{a}"
    [rec.twice, a, b.size, c]
  end
  def yielding(rec)
    r = yield(rec)
    r + rec.twice
  end
end
class Rec
  def +(o) = v + o.v
end
r = Rec.new(3)
s = Scene.new(:p, r)
s.visit(r, Rec.new(4))
out = [s.state.twice, s.parent, s.seen, s.sum, s.total(r), s.parts(r, [1, 2, 3]), s.yielding(r) { |x| x.twice }]
out
