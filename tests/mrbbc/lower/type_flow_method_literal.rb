# TYPE_FLOW, METHOD_LITERAL: a `method(:name)` of a literal name leaves type flow on; the methods of the name take the
# arguments its callers give the Method, whatever the direct calls pass
class Pt
  def initialize(n) = @n = n
  def tag = @n
end
class Port
  def initialize(p)
    @p = p
    @log = []
  end
  def port_in(a) = a * 2
  def port_out(a, b) = @log << [a, b]
  def taps = [method(:port_in), method(:port_out)]
  def go = @p.tag + port_in(3)
  def log = @log
end
pt = Port.new(Pt.new(5))
i, o = pt.taps
out = [pt.go, i.call(4), i.call("ab"), i.call([1])]
o.call("x", 1.5)
o.call(:y, nil)
out << pt.log
# the Method of a subclass's method of the name
class Port2 < Port
  def port_in(a) = a.to_s
end
out << Port2.new(Pt.new(1)).taps[0].call(7)
out
