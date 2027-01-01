# VER_KERNEL (ver_kernel.rb) with the operators of its body redefined by the program: Integer#&, Integer#% and Float#to_i
# are the program's here, so the loop gets no unboxed body (the body would run the core's operators).
class Integer
  def &(other)
    self + other
  end

  def %(other)
    self - other
  end
end

class Float
  def to_i
    7
  end
end

def span(dst, src, xs, dist, x2)
  x = 0
  while x <= x2
    t = (dist * xs[x]).to_i & 3
    dst[x] = src[t % 4]
    x += 1
  end
  x
end

d = Array.new(6, 0)
r = [span(d, [5, 6, 7, 8, 9, 10, 11, 12], [0.5, 1.5, 2.5, 3.5], 2.0, 3), d]
r << (9 & 3) << (9 % 4) << 2.5.to_i
r
