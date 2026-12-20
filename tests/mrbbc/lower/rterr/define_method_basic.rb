# define_method in a class body, in a block of one and in a class method: the block is the method's body, run with the
# receiver as self, reading the locals of the scope it was made in
class Shape
  define_method(:area) { |w, h| w * h }
  (%w[red] + [%w[gre en].join]).each { |c| define_method("#{c}?") { @color == c } } # (names computed at run time: not literals)
  define_method(:color=) { |c| @color = c }
  def self.constant(name, value)
    define_method(name) { value }
  end
  define_method(:early) do |x|
    return :neg if x < 0
    [1, 2, 3].each { |i| return i * 10 if i == x }
    :none
  end
  define_method(:opt) { |a, b = 5, *r| [a, b, r] }
end
Shape.constant(:sides, 4)
Shape.constant(:name_of, "shape")
s = Shape.new
s.color = "red"
v = Shape.new.__send__(:area, 2, 3)
r = [s.area(3, 4), s.__send__(:red?), s.__send__("green?"), s.__send__(:sides), s.__send__(:name_of), s.early(-1), s.early(2)]
r << s.early(9) << s.opt(1) << s.opt(1, 2, 3, 4) << v << s.respond_to?(:sides)
r
