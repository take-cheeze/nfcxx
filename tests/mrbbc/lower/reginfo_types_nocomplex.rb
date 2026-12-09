# Type facts in a build without mruby-complex (reginfo_types_nocomplex.flags): a Float on the left of + - * / gives a
# Float whatever the other operand is (or raises), so a chain of them is proved Floats from the first.
def mandel_row(size, y)
  ci = 2.0 * y / size - 1.0
  count = 0
  x = 0
  while x < size
    cr = 2.0 * x / size - 1.5
    zr = 0.0
    zi = 0.0
    i = 0
    while i < 30 && zr * zr + zi * zi < 4.0
      t = zr * zr - zi * zi + cr
      zi = 2.0 * zr * zi + ci
      zr = t
      i += 1
    end
    count += i
    x += 1
  end
  count
end

def odd_operands(v)
  a = 1.5 + v
  [a, a * 2, a - 0.5]
rescue => e
  e.class
end

r = [mandel_row(24, 5), mandel_row(24, 12), mandel_row(7, 3), odd_operands(2), odd_operands(2**70).map { |f| f > 1e20 },
     odd_operands(nil), odd_operands("s"), odd_operands(Object.new)]
r
