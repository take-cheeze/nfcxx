# An object whose variable list exists before its first listed variable (made for its singleton methods, its extensions or
# the order of its variables) gets that variable without the sites' hits being dropped: the list had nothing a site could
# hold. The sites here keep reading and writing other objects' variables (slots and listed ones) across those moments.
module IeTag
  def tag = "t#{@n}"
end
class IeBox
  def initialize(n) = (@n = n; @m = n + 1)
  def n = @n
  def m = @m
  def m=(v)
    @m = v
  end
end
class IeBare
  def get = @late
  def put(v) = (@late = v)
end
out = []
boxes = Array.new(4) { |i| IeBox.new(i) }
bare = IeBare.new
bare.put(:first)
5.times do |round|
  boxes.each_with_index do |b, i|
    out << b.n << b.m << bare.get
    fresh = IeBox.new(100 + i)
    case (round + i) % 4
    when 0
      fresh.extend(IeTag)
      fresh.instance_variable_set(:@extra, round)
      out << fresh.tag << fresh.instance_variables.inspect
    when 1
      def fresh.own = @own
      fresh.instance_variable_set(:@own, i)
      out << fresh.own << fresh.instance_variables.inspect
    when 2
      fresh.remove_instance_variable(:@n)
      fresh.instance_variable_set(:@n, :back)
      fresh.instance_variable_set(:@z, 1)
      out << fresh.n << fresh.instance_variables.inspect
    else
      other = IeBare.new
      other.extend(IeTag)
      other.put(round)
      out << other.get << other.tag
    end
    b.m = round * 10 + i
    bare.put([round, i])
    out << b.m << bare.get.inspect << fresh.m
  end
end
out.inspect
