# An object's ivars sit in slots of its class's layout, which the class learns from its instances; an instance that sets
# the same names in another order, sets more names than its slots, or removes and sets again keeps every value, as do its
# copies, subclasses that add ivars, and an object with more names than a layout holds.
class Pt
  def initialize(order, base)
    order.each { |k| set(k, base + k) }
  end

  def set(k, v)
    case k
    when 0 then @a = v
    when 1 then @b = v
    when 2 then @c = v
    when 3 then @d = v
    else @e = v
    end
    self
  end

  def all = [@a, @b, @c, @d, @e]
  def drop(name) = remove_instance_variable(name)
end

class Pt3 < Pt
  def initialize(order, base)
    super
    @f = base * 2
  end

  def all = super + [@f, defined?(@g) ? @g : :none]
  def more = (@g = "g"; self)
end

class Many
  NAMES = (0...300).map { |i| :"@m#{i}" }
  def fill(step)
    NAMES.each_with_index { |n, i| instance_variable_set(n, i * step) }
    self
  end

  def total = NAMES.sum { |n| instance_variable_get(n).to_i }
end

orders = [[0, 1, 2], [2, 1, 0], [0, 2, 4, 1], [4, 3, 2, 1, 0], [1], [3, 0], [0, 1, 2, 3, 4]]
pts = (0...70).map { |i| Pt.new(orders[i % orders.size], i * 10) }
junk = (0...3000).map { |n| "junk#{n}" * 2 }
pts[1].drop(:@b)
pts[1].set(1, :back)
pts[3].drop(:@e)
pts[8].drop(:@a)
copies = [pts[1].dup, pts[3].clone, pts[9].dup.set(4, :late)]
subs = (0...20).map { |i| Pt3.new(orders[i % orders.size], i) }
subs[3].more
frozen = Pt.new([2, 0], 5).freeze
many = [Many.new.fill(1), Many.new.fill(2)]
many[0].instance_variable_set(:@m7, -1)
many[1].remove_instance_variable(:@m299)
[pts.map(&:all).flatten.compact.size, pts[1].all, pts[3].all, pts[8].all, pts[69].all, copies.map(&:all),
 subs[3].all, subs[4].all, subs.map { |s| s.all.compact.size }.sum, frozen.all, frozen.frozen?,
 many.map(&:total), many[1].instance_variable_defined?(:@m299), many[0].instance_variable_get(:@m250),
 pts[2].instance_variable_get(:@e), pts[5].instance_variable_defined?(:@b), junk.size]
