# METHOD_MISSING: type flow stays on, and a send that may run one gives anything. Each String below would be wrong if the
# lowering took the receiver's method_missing for the method of the same name somewhere else.
class Pt
  def tag = 1
  def label = "pt"
end
class Other
  def label = "other"
  def extra = 7
end
module Forward
  def method_missing(name, *args)
    args[0] << Other.new if name == :add
    return Other.new if name == :val || name == :tag || name == :add
    super
  end
  def respond_to_missing?(name, private = false) = %i[add val tag].include?(name) || super
end
class Proxy
  include Forward
end
class Sub < Proxy
  def tag = Pt.new
  def add(list) = list
end
class Box
  def val = Pt.new
end
class Chain < BasicObject
  def initialize = @n = 0
  def method_missing(name, *) = name.to_s
  def respond_to_missing?(name, private = false) = true
end
class H
  def initialize(q) = @q = q
  def via_missing = @q.tag
  def one_name = @q.val
  def any(x) = x.val
  def list
    xs = [Pt.new]
    @q.add(xs)
    xs
  end
  def sub = Sub.new.tag
  def plain = Box.new.val
end
h = H.new(Proxy.new)
[h.via_missing.label, h.one_name.label, h.any(Box.new).label, h.any(Proxy.new).label, h.list[0].label, h.list[1].label, h.sub.label, h.plain.label, Chain.new.anything, Proxy.new.respond_to?(:val), Proxy.new.respond_to?(:nothing)]
