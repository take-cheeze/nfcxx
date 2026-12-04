# Method#== and Methods as Hash keys: optcarrot's add_mappings keeps one Method per receiver and name (@peeks[peek] ||= peek).
# Two Methods are equal when their receiver is the same object and their body the same. The reference is CRuby
# (method_objects_eq.want): the pinned mruby has no mruby-method gem.
class Mapper
  attr_reader :peeks

  def initialize
    @peeks = {}
    @ram = [7, 8]
  end

  def peek(addr) = addr
  def poke(addr, data) = data

  def add(peek)
    @peeks[peek] ||= peek
  end

  def run
    first = add(method(:peek))
    again = add(method(:peek))
    add(method(:poke))
    add(@ram.method(:[]))
    add(@ram.method(:[]))
    add([7, 8].method(:[]))
    [first.equal?(again), @peeks.size]
  end
end

m = Mapper.new
other = Mapper.new
l = lambda { |x| x }
eqs = [m.method(:peek) == m.method(:peek), m.method(:peek) == m.method(:poke), m.method(:peek) == other.method(:peek)]
procs = [m.method(:peek) != m.method(:peek), l == l, l == lambda { |x| x }]
[m.run, eqs, procs]
