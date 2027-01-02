class C
  def initialize
    @m = (0..3).map { |i| i * 2 }
    @a = [1, 2, 3].map { |x| x + 10 }
    @n = (0...3).map { nil }
    @t = (0...3).map { |i| next i if i > 0; "s" }
    @b = [1, 2].map { |x| break :br if x == 2; x }
    @s = [1, 2].map { |x| self }
    @sum = 0
    4.times { |i| @sum += i }
    0.step(6, 2) { |i| @sum += i }
    0.step(1, 0.5) { |f| @f = f }
    1.upto(3) { |i| @u = i }
    3.downto(1) { |i| @d = i }
    (1..3).each { |i| @e = i }
    (0..2).each_with_index { |v, j| @w = v + j }
    @z = [[0] * 2, [1] * 2].map { |row| row }
    @z[0][0] = "x"
    @rows = (0..1).map { [0] }
    @rows[1] << "str"
  end
  def show
    p @m, @a, @n, @t, @b, @s.size, @sum, @f, @u, @d, @e, @w, @z, @rows
    p @m[0] + 1, @a[5], @t[0].length, @b.to_s.length, @rows[1][1].length, @z[0][0].size
  end
end
C.new.show
