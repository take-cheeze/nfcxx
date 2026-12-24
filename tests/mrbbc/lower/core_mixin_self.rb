# A module's self call of a builtin's name that some class defines too: the core method where the module is in a subclass of Array,
# and an object's own method, a private one included.
module Count
  def total = size
  def lead = first
  def add(x) = push(x)
  def tell(&b) = each(&b)
end
class Box
  include Count
  def push(x) = "box #{x}"
  def each = yield(9)
  private
  def size = 8
end
class Bare
  include Count
end
class Rows < Array
  include Count
end
class Odd < Array
  include Count
  def size = 77
end
def t
  yield
rescue NoMethodError => e
  e.class.to_s
end
r = Rows.new
r.push(4)
seen = []
[r, Box.new, Odd.new].each { |o| o.tell { |x| seen << x } }
[[r, Box.new, Bare.new, Odd.new].map { |o| [t { o.total }, t { o.add(1).to_s }, o.is_a?(Box) || t { o.lead }] }, seen]
