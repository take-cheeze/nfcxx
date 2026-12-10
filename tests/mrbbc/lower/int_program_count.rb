# count(obj) when the program defines a count of its own: the program's for its receivers, the builtin's for an Array and
# a String (pathb-c-emit.rb's CEmit#count beside Array#count)
class Reads
  def initialize
    @n = 0
  end

  def count(x)
    @n += x
  end

  attr_reader :n
end
r = Reads.new
r.count(2)
r.count(3)
[r.n, [0, 1, 0].count(0), "hello".count("l"), [nil, 1].count(nil)]
