# a self call (and a call with a receiver) of a name another class defines, in a class rooted at BasicObject: no method of
# the receiver's answers it, so its method_missing does (the name another class defines does not make it a NoMethodError)
class Bag
  def initialize = @n = [1, 2, 3]
  def size = @n.size
end
class Proxy < BasicObject
  def initialize(t) = @t = t
  def method_missing(name, *args, &block) = @t.__send__(name, *args, &block)
  def respond_to_missing?(name, priv = false) = @t.respond_to?(name, priv)
end
class Wrapper < Proxy
  def extra
    "extra:#{size}"
  end
  def direct = self.size
  def viaself = [size, first]
end
w = Wrapper.new([7, 8, 9])
[w.size, w.extra, w.direct, w.viaself, Bag.new.size]
