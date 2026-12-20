# a self call of a name another class defines, in a class whose method_missing answers it: the lookup misses, so method_missing
# does (not the lookup's NoMethodError)
class Bag
  def size = 5
  def each_one = yield(1)
end
class P
  def method_missing(n, *a, &b) = b ? "mm:#{n}:#{b.call}" : "mm:#{n}:#{a.size}"
  def respond_to_missing?(n, p = false) = true
  def go = size
  def go2 = size(1, 2)
  def go3 = each_one { 9 }
end
[P.new.go, P.new.go2, P.new.go3, Bag.new.size]
