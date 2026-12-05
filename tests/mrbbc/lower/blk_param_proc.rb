# A method's block parameter as a value: tested with nil?, called, yielded to, kept in an instance variable and called
# after its method returned (with allocations in between, so a collection runs while the block is only in the ivar), passed
# on with &b, read by a block of the method (the comparator wraps the caller's block), and given as &:to_s.
class Box
  def with(&b)
    @b = b
    self
  end

  def given?
    !@b.nil?
  end

  def run(x)
    @b.call(x)
  end
end

def opt(&b)
  return :none if b.nil?
  [b.call(2), yield(3), block_given?]
end

def wrap(xs, &cmp)
  return xs.sort if cmp.nil?
  xs.sort { |a, b| cmp.call(a, b) <=> 0 }
end

def keep(&b)
  b
end

def pass_on(xs, &b)
  xs.map(&b)
end

def mk(n)
  base = "v" * n
  Box.new.with { |x| base + x.to_s }
end

box = mk(2)
junk = []
200.times { |i| junk << ("s" + i.to_s) * 3 }
k = keep { |x| x * 10 }
r = [opt, opt { |x| x + 1 }, wrap([3, 1, 2]), wrap([3, 1, 2]) { |a, b| b - a }, box.run(7), box.given?, Box.new.with.given?]
r + [opt(&:to_s), k.call(4), pass_on([1, 2]) { |x| x * 3 }, junk.size]
