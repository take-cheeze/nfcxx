# reverse_each as a loop in the caller (iter_inline): an Array's items from the last down; another receiver, and a program's
# own reverse_each, take the call.
class Bag
  def initialize(*xs) = @xs = xs
  def reverse_each
    yield :bag
    @xs.reverse_each { |x| yield x }
    self
  end
end
class Mine < Array
  def reverse_each
    yield :mine
    super
  end
end
def walk(c)
  out = []
  r = c.reverse_each { |x| out << x }
  [out, r.equal?(c)]
end
def stop_at(c, v)
  c.reverse_each { |x| return x if x == v }
  :none
end
def nested(a)
  s = 0
  a.reverse_each { |row| row.reverse_each { |x| s = s * 10 + x } }
  s
end
def shrink(a)
  seen = []
  a.reverse_each { |x| seen << x; a.pop; a.pop }
  seen
end
def grow(a)
  seen = []
  a.reverse_each { |x| seen << x; a << 9 if seen.size < 3 }
  [seen, a]
end
def nexts(a)
  out = []
  a.reverse_each do |x|
    next if x.odd?
    out << x
    break if x == 2
  end
  out
end
p walk([1, 2, 3])
p walk([])
p walk(Bag.new(4, 5))
p walk(Mine.new([6, 7]))
p walk({ a: 1, b: 2 })
p stop_at([1, 2, 3], 2), stop_at([1, 2, 3], 9)
p nested([[1, 2], [3, 4]])
p shrink([1, 2, 3, 4, 5])
p grow([1, 2])
p nexts([1, 2, 3, 4, 5, 6])
p walk([1.5, 2.5])
begin
  walk(5)
rescue NoMethodError
  p :no_method
end
p((1..3).reverse_each.to_a)
