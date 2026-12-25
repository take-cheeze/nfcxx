# NIL_SPLIT: a receiver that is nil or of one class. The class's method is called after one test; nil takes the send as written.
class Leaf
  def initialize(n) = @n = n
  def n = @n
  def twice = @n * 2
  def to_s = "leaf#{@n}"
end
class Holder
  def initialize
    @leaf = nil
    @list = nil
  end
  def set(n) = @leaf = Leaf.new(n)
  def keep(x) = (@list ||= []) << x
  def twice = @leaf.twice
  def name = @leaf.to_s
  def none? = @leaf.nil?
  def count = @list.size
  def same(o) = @leaf == o
end
class NilClass
  def twice = :nil_twice
end
h = Holder.new
out = [h.twice, h.name, h.none?, h.same(nil)]
out << begin
  h.count
rescue NoMethodError => e
  e.class
end
h.set(4)
h.keep(1)
h.keep(2)
out << h.twice << h.name << h.none? << h.count << h.same(nil)
out
