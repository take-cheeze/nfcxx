# The type flow and a call that Enumerable answers for a class of the program: its result is unknown, and each may be passed
# anything. Another class's method of the same name gives only Integers.
class Bag
  include Enumerable
  def initialize(xs)
    @xs = xs
    @seen = 0
  end
  attr_reader :seen

  def each(&blk)
    @seen += 1
    @xs.each(&blk)
    self
  end

  def widest
    max_by { |x| x.to_s.size }
  end

  def picked
    first
  end
end

class Plain
  def first
    1
  end

  def max_by
    2
  end
end

class Keep
  def initialize(v)
    @v = v
  end

  def twice
    @v + @v
  end
end

def show(v)
  v.nil? ? "nil" : v.inspect
end

b = Bag.new(["a", "bcd", 4])
n = Bag.new([nil, 2.5])
out = [show(b.widest), show(b.picked), show(n.picked), show(Plain.new.first), show(Plain.new.max_by), show(b.first), show(n.first)]
out << Keep.new(b.first).twice << Keep.new(Plain.new.first).twice << Keep.new(n.to_a[1]).twice
out << b.map { |x| show(x) }.join("|") << b.include?(4) << n.include?(4) << b.seen << n.seen
out << b.each_slice(2).to_a.size << b.sort_by { |x| x.to_s }.first
out.inspect
