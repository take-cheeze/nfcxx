# A direct call of a method takes the pending exit from the method's result: a raise, a block's return through the methods
# between, and a break out of an iterator, each passing direct calls on the way.
class W
  def chk(x) = x > 2 ? raise(ArgumentError, "big #{x}") : x * 2
  def run(xs) = xs.map { |x| begin; chk(x); rescue ArgumentError => e; e.message; end }
  def each_of(xs)
    xs.each { |x| yield x }
    :none
  end
  def find(xs) = each_of(xs) { |x| return x if x > 1 }
  def outer(xs) = [find(xs)]
  def stop(xs) = each_of(xs) { |x| break x * 100 if x == 2 }
  def deep(n) = n.zero? ? chk(9) : deep(n - 1)
  def guarded(n)
    deep(n)
  rescue ArgumentError => e
    e.message
  end
end

def run
  w = W.new
  [w.run([1, 2, 3]), w.outer([0, 1, 5]), w.outer([0]), w.stop([1, 2, 3]), w.stop([1]), w.guarded(3)]
end
run
