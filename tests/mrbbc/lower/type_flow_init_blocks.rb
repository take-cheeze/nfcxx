# TYPE_FLOW, INIT_FREE_BLOCKS: a block of initialize that never sees self leaves the variables set after it assured; one that
# reads a variable, or a warn the program defines, does not
$kept = []
class Taker
  def take(&b) = $kept << b.call(2)
  def run(o) = $kept << o.peek.inspect
end
class Free
  def initialize(t, list)
    t.take { |x| x * 3 }
    list.to_h { |x| [x, x] }
    warn "" if list.empty?
    @n = 7
  end
  def go = @n + 1
end
class Reads
  attr_reader :t
  def initialize(t)
    t.take { |x| @n.inspect }
    @n = 7
  end
  def go = @n + 1
end
class Selfy
  def initialize(t)
    t.run(self)
    @n = 7
  end
  def peek = @n
  def go = @n + 1
end
t = Taker.new
[Free.new(t, [1]).go, Reads.new(t).go, Selfy.new(t).go, $kept]
