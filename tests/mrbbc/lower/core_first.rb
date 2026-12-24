# CORE_FIRST: the program defines size, call, push, first, key? and the like on its own classes and modules, none of which
# a core value can be an instance of, so an Array, String, Hash or closure receiver runs the builtin with no lookup.
# Program objects still find the program's methods.
Pair = Struct.new(:first, :size)
module Units
  module_function
  def size(t) = "size of #{t}"
  def call(x) = "called #{x}"
end
class Stack
  def initialize = @items = []
  def push(v)
    @items.push(v * 2)
    self
  end
  def size = @items.size + 100
  def last = :stack_last
  def empty? = :never
  def include?(v) = "include #{v}"
  def key?(k) = "key #{k}"
  def length = -1
end
s = Stack.new.push(1).push(2)
a = [1, 2, 3]
h = { a: 1 }
f = ->(x) { x + 1 }
g = proc { |x, y| [x, y] }
vals = [a, "abc", h, s, Pair.new(:f, 9)]
r = vals.map { |v| v.size }
r << a.length << "ab".length << h.length << s.length
r << a.empty? << "".empty? << {}.empty? << s.empty?
r << a.first << a.last << s.last << Pair.new(7, 8).first
r << a.include?(2) << "abc".include?("b") << h.include?(:a) << s.include?(1) << h.key?(:a) << h.key?(:b) << s.key?(1)
r << f.call(1) << g.call(1, 2) << Units.call(3) << Units.size(:int)
a.push(4).push(5, 6)
r << a << s.size << [].push(1) << 5.size
# (a size that a Float operator reads: the site asks a program method for an unboxed Float, the builtin gives its value)
r << a.size * 1.5 << "ab".size / 4.0 << s.size + 0.5
r
