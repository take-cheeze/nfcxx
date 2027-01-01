# --compact: a Struct member's reader is a method that reads the variable by its name (mrbbc_getiv_i), which keeps the slot
# the last read of the name found in the class. Two Struct classes with the same names in another order, a subclass, an
# object of a class that has the name as a plain variable, and a member that is nil or not set all read their own.
Ab = Struct.new(:a, :b)
Ba = Struct.new(:b, :a)
class Abc < Ab
  def initialize(a, b, c)
    super(a, b)
    @c = c
  end
  def c = @c
end
class Loose
  def initialize(a)
    @a = a
  end
  attr_reader :a, :b
end
out = []
xs = [Ab.new(1, 2), Ba.new(3, 4), Abc.new(5, 6, 7), Loose.new(8), Ab.new(nil, 9), Ba.new(10)]
3.times do
  xs.each { |x| out << [x.a, x.b] }
end
xs[0].a = 11
xs[1].b = 12
out << xs[0].a + xs[1].b
out << xs[2].c
out << Ab.new(1, 2).to_a + Ba.new(1, 2).to_a
out << (Ab.new(1, 2) == Ab.new(1, 2))
out
