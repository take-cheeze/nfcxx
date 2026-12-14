# A define_method of a literal name in a class body, whose body reads no local of an enclosing scope, is a method of the class
# (a static def row): its visibility, arity errors, return, optional arguments, instance variables and constants behave as
# they do for a method made at run time.
K = 7
class Pt
  attr_reader :x
  def initialize(x) = @x = x
  define_method(:double) { @x * 2 }
  define_method(:add) { |a, b = K| @x + a + b }
  define_method(:early) do |v|
    return :neg if v < 0
    v + @x
  end
  define_method(:shout) { |*rest, key: 1| [rest, key] }
  private
  define_method(:hidden) { :h }
  public
  define_method(:open) { hidden }
end
p = Pt.new(3)
r = []
r << p.double
r << p.add(1)
r << p.add(1, 2)
r << p.early(-1)
r << p.early(4)
r << p.shout(1, 2, key: 5)
r << p.open
begin
  p.add
rescue ArgumentError => e
  r << e.message
end
begin
  p.double(1)
rescue ArgumentError => e
  r << e.message
end
r
