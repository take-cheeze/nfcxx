# A WeakRef passes a call to its object, also of a name that a core class or a method of the top level has.
require 'weakref'
class Sub
  attr_reader :key, :identity
  def initialize(k) = (@key = k; @identity = 1; @h = {})
  def hash(id = nil) = id ? (@h[id] ||= {}) : super()
  def go(a, b: 2) = yield(a + b)
end
class Msg
  attr_reader :key
end
S = Sub.new("k")
w = WeakRef.new(S)
def key(o) = o.key
p w.key, key(w), key(S)
p w.identity == 1, w.hash("a"), w.go(1, b: 3) { |x| x * 2 }
w.hash("a")[1] = 2
class Two
  def nokey = 1
end
p S.hash("a")
p w.weakref_alive?, w.respond_to?(:key), w.respond_to?(:nokey), w.__getobj__.equal?(S)
begin
  w.nokey
rescue NoMethodError => e
  p e.class
end
p w.send(:key), w.public_send(:identity)
s = WeakRef.new([1, 2, 3])
KEEP = [s.__getobj__]
p s.size, s.map { |x| x + 1 }
