# the shape of the closed-world prelude's ObjectSpace::WeakMap (a subclass that keeps a set in it, as DescendantsTracker does),
# written here with the same methods so the program compiles standalone
module OS
  class WeakMap
    def initialize = @map = {}.compare_by_identity
    def []=(key, value)
      @map[key] = value
    end
    def key?(key) = @map.key?(key)
    def keys = @map.keys
  end
end
class WeakSet < OS::WeakMap
  alias_method :to_a, :keys
  def <<(object)
    self[object] = true
  end
end
s = WeakSet.new
a = "x"
b = "x"
s << a
s << b
s << a
[s.to_a.size, s.key?(a), s.key?("x"), s.to_a.equal?(s.to_a)]
