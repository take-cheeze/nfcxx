# A Hash whose keys are instances, Struct values or classes keeps its index: a lookup does not walk the keys.
# Struct keys are eql? by their members, other instances by identity, and a class with its own eql? and hash by those.
P = Struct.new(:a, :b)
class Node
  attr_reader :n
  def initialize(n)
    @n = n
  end
end
class Named
  attr_reader :name
  def initialize(name)
    @name = name
  end
  def eql?(other)
    other.is_a?(Named) && name == other.name
  end
  def hash
    name.hash
  end
end
nodes = (0...3000).map { |i| Node.new(i) }
by_node = {}
nodes.each { |x| by_node[x] = x.n }
sum = 0
nodes.each { |x| sum += by_node[x] }
by_struct = {}
3000.times { |i| by_struct[P.new(i, i.to_s)] = i }
3000.times { |i| sum += by_struct[P.new(i, i.to_s)] }
by_class = { Node => 1, P => 2, String => 3 }
20.times { |i| by_class[Class.new] = i }
nested = { P.new(1, [2, :x]) => :found }
20.times { |i| nested[P.new(i + 5, nil)] = i }
named = {}
40.times { |i| named[Named.new("n#{i}")] = i }
mixed = { 1 => :int, "1" => :str, P.new(1, 1) => :struct, nodes[0] => :node, Node => :cls }
20.times { |i| mixed[i + 10] = i }
[sum, by_node.key?(Node.new(1)), by_node.size, by_struct.key?(P.new(3, "3")), by_struct.key?(P.new(3, 3)),
 by_class[Node] + by_class[P] + by_class.fetch(String), by_class.size,
 nested[P.new(1, [2, :x])], nested[P.new(1, [2, :y])], nested[P.new(7, nil)],
 named[Named.new("n7")], named.key?(Named.new("zz")),
 mixed[1], mixed["1"], mixed[P.new(1, 1)], mixed[P.new(1, 1.0)], mixed[nodes[0]], mixed[Node], mixed[nodes[1]]]
