# EXACT_CORE_SEND, and nil? and ~ in place: a class of the program with a builtin's names takes its own methods, and a value
# the facts prove an Array, a String, a Hash or an Integer the builtin's
class Bag
  def initialize(*xs) = @xs = xs
  def size = @xs.size + 100
  def empty? = false
  def [](i) = @xs[i].to_s
  def first = :bag_first
  def include?(x) = x == :always
  def <<(x)
    @xs << x
    self
  end
  def ==(o) = o.is_a?(Bag)
  def to_s = "bag"
  def &(o) = [:and, o]
  def each
    yield :one
  end
  def push(x) = @xs.push(x * 2)
  def xs = @xs
end
class Use
  def initialize
    @list = [3, 1, 2]
    @name = "abc"
    @map = { a: 1 }
    @bag = Bag.new(7)
    @late = nil
  end
  def core = [@list.size, @list.empty?, @list[0], @list.first, @list.include?(1), @name.size, @name.empty?, @name[1],
              @map.size, @map.empty?, @map[:a], (@list << 4).size, @name == "abc", @list.to_s, @map.to_s]
  def own = [@bag.size, @bag.empty?, @bag[0], @bag.first, @bag.include?(1), (@bag << 8).xs, @bag == 1, @bag.to_s, @bag & 1]
  def late = [@late.nil?, (@late ||= [1]).size, @late.nil?, @late.push(2), @late.first]
  def bits(v) = [~5, ~-1, ~0, ~v, ~(v + 1), 6 & 3, 6 | 1]
  def nils(x) = [x.nil?, nil.nil?, 1.nil?, @bag.nil?, @list.nil?, false.nil?]
  def mixed(flag) = (flag ? @list : @bag).size
  def blocks
    out = []
    @list.each { |x| out << x }
    @bag.each { |x| out << x }
    @bag.push(5)
    out << @bag.xs
  end
end
u = Use.new
out = [u.core, u.own, u.late, u.bits(4611686018427387903), u.bits(-4611686018427387904), u.bits(2.5 > 2 ? 9 : 1), u.nils(nil), u.nils(0),
       u.mixed(true), u.mixed(false), u.blocks]
out
