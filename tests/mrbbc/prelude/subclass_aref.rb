# self.[] of a program's own Hash, Array and Set subclasses, and the builtin one of a subclass without it
class HH < Hash
  def self.[](x)
    if x.is_a?(HH) && !x.frozen?
      return x
    else
      return self.new(x)
    end
  end
  def initialize(hash = {})
    super()
    @names = {}
    hash.each { |k, v| self[k] = v }
  end
end
a = HH[{ 1 => 2 }]
p a.instance_variables
b = HH[a.freeze]
p b.instance_variables
class H2 < Hash
  def self.[](*a) = [:own, a]
end
class S2 < Set
  def self.[](*a) = [:set, a]
end
class A2 < Array
  def self.[](*a) = [:ary, a]
end
class A3 < Array; end
class H3 < Hash; end
p H2[1], H2[1, 2], H2[], H2[1, 2, 3], S2[1], S2[], S2[1, 2, 3], A2[1], A2[], A2[1, 2], A2[1, 2, 3]
p A3[1], A3[], A3[1, 2], A3[1, 2, 3], A3[1].class, H3[1, 2], H3[1 => 2].class, Array[1, 2], Array[1], Set[1, 2]
