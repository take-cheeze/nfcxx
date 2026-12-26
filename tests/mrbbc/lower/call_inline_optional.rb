# CALL_INLINE leaves a method with an optional parameter a call: its body starts where the count of arguments says.
class Limits
  def size(requested = nil) = requested || 3
  def pair(a, b = a + 1) = a * 10 + b
end
class Use
  def initialize = @limits = Limits.new
  def all(n)
    l = @limits
    a = l.size(n)
    b = l.size
    c = l.pair(n)
    d = l.pair(n, 9)
    a * 1000 + b * 100 + c + d
  end
end
Use.new.all(2)
