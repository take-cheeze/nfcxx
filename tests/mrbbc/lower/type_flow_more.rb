# TYPE_FLOW: values that come in by a break, a singleton method, a copy, a hook or an operator
class A
  def tag = "A"
  def only = 1
end
class B
  def tag = "B"
  def only = "one"
end
class H
  attr_reader :v
  def initialize = @v = A.new
  def tag = @v.tag
  def initialize_copy(o)
    @from = o.tag
  end
  attr_reader :from
end
class R
  def give
    yield
    A.new
  end
  def pass(&b) = give(&b)
  def stop
    give { return B.new }
    A.new
  end
  def safe
    A.new
  rescue StandardError
    B.new
  end
  def fall
    raise "x"
    A.new
  rescue StandardError
    B.new
  end
end
class Ops
  def [](i) = i.tag
  def []=(i, v)
    OUT << i.tag << v.tag
  end
  def %(o) = o.tag
  def -(o) = o.tag
  def <(o) = o.tag
  def =~(o) = o.tag
  def !=(o) = o.tag
  def ===(o) = o.respond_to?(:tag) && o.tag == "B"
  def add!(o) = o.tag
end
OUT = []
out = OUT
h = H.new
k = H.new
def k.swap = @v = B.new
k.swap
out << h.tag << k.tag << k.v.only
c = k.dup
out << c.tag << c.from
r = R.new
x = r.give { nil }
y = r.give { break B.new }
z = r.pass { break B.new }
out << x.tag << x.only << y.tag << y.only << z.tag << z.only << r.stop.only << r.safe.only << r.fall.only
o = Ops.new
out << o[A.new] << o[B.new] << (o % A.new) << (o % B.new) << (o - A.new) << (o - B.new) << (o < A.new) << (o < B.new)
out << (o =~ A.new) << (o =~ B.new) << (o != A.new) << (o != B.new)
o[A.new] = B.new
o[B.new] = A.new
out << (case B.new when o then 1 else 2 end) << (case A.new when o then 1 else 2 end)
out << o.add!(A.new) << o.add!(B.new)
w = nil
w = A.new if h.v
out << (w && w.only)
u = [A.new, B.new].find { |e| e.tag == "B" }
out << u.only
out
