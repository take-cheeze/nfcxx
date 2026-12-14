# Self calls of Object builtins (class, dup, clone, freeze, frozen?, is_a?, kind_of?, instance_of?) that the program does not define
# on self's chain: the lowering makes an explicit call on self (object_builtin_lift).
class Base
  def describe
    [self.class, is_a?(Base), kind_of?(Object), instance_of?(Base), frozen?]
  end

  def copies
    [dup.class, clone.class]
  end

  def each_show
    [1, 2].map { |v| [v.class, freeze.frozen?] }
  end
end

class Child < Base
  def describe
    [self.class.to_s, super.size]
  end
end

b = Base.new
puts b.describe.inspect
puts b.copies.inspect
puts b.each_show.inspect
puts Child.new.describe.inspect
