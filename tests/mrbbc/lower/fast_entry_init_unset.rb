# INIT_HELPERS and fast code: a method an initialize runs before the first store of a variable reads it as nil, though the
# type flow has it set (others only see it after). The fast code of a small reader once gave the unset slot's raw word, and
# the program crashed.
# (`@x = 0 if n < 0` makes @x the first slot, so the object has room for it already when the methods run.)
class Peek
  def peek
    @x
  end

  def initialize(n)
    @x = 0 if n < 0
    @z = n
    v = peek
    @a = v == nil
    @b = [v, 1]
    @c = v.to_s
    @x = 5
  end

  def res
    [@a, @b, @c, peek]
  end
end

r = []
3.times { |i| r << Peek.new(i).res }
r
