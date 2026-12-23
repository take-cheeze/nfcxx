# The runtime's short paths: a String's === of a String (a `when "text"`), a program global read with none of the tests of
# the runtime's own globals, and a variable read in one object after another of a class (the site keeps the name's symbol
# and slot, checked against each object's class).
class Label < String
  def ==(other) = other.to_s.start_with?("L")
end
def kind(x)
  case x
  when "let", "set" then :assign
  when "" then :empty
  when Label.new("L1") then :label
  when 1 then :one
  when :sym then :symbol
  else :other
  end
end
Node = Struct.new(:op, :kids)
Leaf = Struct.new(:kids, :op, :extra)
class Wide
  attr_reader :op
  def initialize(n)
    @a = n
    @b = n + 1
    @op = "w#{n}"
  end
end
class Bare
  attr_reader :op
end
$count = 0
$names = %w[a b]
def bump = $count += 1
objs = [Node.new("n1", []), Leaf.new([1], "l1", 0), Wide.new(1), Bare.new, Node.new("n2", [2]), Wide.new(2), Leaf.new([], "l2", 1)]
ops = []
3.times { objs.each { |o| ops << o.op } }
10.times { bump }
[%w[let set x] .map { |s| kind(s) }, kind(""), kind("L1"), kind(Label.new("zz")), kind(1), kind(:sym), kind(nil), kind([1]),
 "a" === "a", "a" === :a, "a" === Label.new("a"), Label.new("Lx") === "anything",
 ops, objs.map { |o| o.respond_to?(:kids) ? o.kids : nil }, $count, $names, $unset_global, $stdout.class, $0.class, $PROGRAM_NAME.class]
