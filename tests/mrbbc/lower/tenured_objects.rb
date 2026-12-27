# Frozen trees that live through collections ("Tenured objects" in tests/mrbbc/runtime/mrbrt.c): what they refer to stays, also
# what the runtime itself stores in them later, and objects that are not frozen, or refer to one that is not, are traced as ever.
class Leaf
  attr_reader :name, :kids

  def initialize(name, kids)
    @name = name
    @kids = kids
    freeze
  end

  def total = @kids.sum(1) { |k| k.total }
end

class Holder
  attr_accessor :item

  def initialize(item) = @item = item
end

def tree(depth, tag)
  kids = depth == 0 ? [] : [tree(depth - 1, "#{tag}l"), tree(depth - 1, "#{tag}r")]
  Leaf.new("node #{tag}".freeze, kids.freeze)
end

def names(t) = [t.name] + t.kids.flat_map { |k| names(k) }

def churn(n)
  last = nil
  n.times { |i| last = ["garbage #{i}", [i, i.to_s]] }
  last
end

t = tree(5, '')
want = names(t).join(',')
churn(2000)
GC.start
churn(2000)
p t.total, names(t).join(',') == want

# a frozen array of an object that is not frozen: the object changes after the collections
holder = Holder.new('first')
outer = [holder, 'x'.freeze].freeze
churn(2000)
holder.item = "second #{outer.length}"
churn(2000)
p outer[0].item
holder.item = ["third #{outer.length}"]
GC.start
churn(2000)
p outer[0].item

# the runtime's own variable of a frozen object: its singleton class
deep = t.kids[0].kids[1]
single = deep.singleton_class
id = single.object_id
single = nil
churn(2000)
GC.start
churn(2000)
p deep.singleton_class.object_id == id, deep.name

# the only reference to an anonymous class is its instance
anon = Class.new do
  def initialize(v)
    @v = v
    freeze
  end

  def show = "anon #{@v}"
end.new("value #{t.total}".freeze)
churn(3000)
GC.start
churn(3000)
p anon.show

# slices of a long frozen string share its bytes, and are made after it is old
long = Array.new(300) { |i| "part#{i}" }.join(' ').freeze
churn(3000)
part = long[10, 1500]
tail = part[700, 700].freeze
long = part = nil
churn(3000)
GC.start
churn(3000)
p tail.length, tail[0, 20]

# Floats in a frozen object and array
class Point
  def initialize(x, y)
    @x = x
    @y = y
    freeze
  end

  def to_a = [@x, @y]
end
points = Array.new(50) { |i| Point.new(i * 1.1, i / 7.0) }.freeze
floats = Array.new(50) { |i| i * 0.3 }.freeze
churn(3000)
sum = points.sum(0.0) { |q| q.to_a.sum } + floats.sum
churn(3000)
GC.start
p sum == points.sum(0.0) { |q| q.to_a.sum } + floats.sum

# old trees replaced by new ones again and again
keep = nil
30.times { |i| keep = tree(4, i.to_s) }
churn(2000)
p keep.total, keep.kids[1].name

# a copy that is not frozen changes, the original does not
row = [1, 'two'.freeze, [3].freeze].freeze
churn(2000)
copy = row.dup
copy << "four #{copy.length}"
copy[2] = [copy[2], 'five']
churn(2000)
GC.start
p row, copy
copy.length
