# INT_OPS and NIL_ARITH: the kinds they give must hold for what runs: Bignum shifts, negative counts, elements not there.
class H
  def initialize
    @a = [5, -7, 0x7fffffff]
    @v = []
    @a.size.times do |i|
      n = @a[i]
      x = i + 3
      y = x - 9
      @v.push(x & y, x | y, x ^ y, x << 70, y >> 1, x >> y, x % y, y % x)
      @v.push(n + 1, n - 1, n * n, i + n, (n + 1) & 0xff)
    end
    @w = 0
    100.times { |i| @w += (i << 40) % 1009 }
    (1..5).each { |i| @w ^= i }
    3.step(30, 9) { |i| @w |= i }
    5.downto(1) { |i| @w += i }
  end
  def show
    p @v, @w, @v[3].class, @v[3] + 1
    p (begin; @a[7] + 1; rescue NoMethodError => e; e.class; end)
    p (begin; 1 + @a[7]; rescue TypeError => e; e.class; end)
    p (begin; 1 % (@a[0] - 5); rescue ZeroDivisionError => e; e.class; end)
    p @a[7] & 1, @a[7] | 1
  end
end
H.new.show
