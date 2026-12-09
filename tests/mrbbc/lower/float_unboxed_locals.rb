# Unboxed Float locals (lower_irep's flt_local): a local that an operator's Float result is moved into keeps the double
# across the loop's back edge, and is boxed into its slot before anything else reads it. Each read below is of another
# kind: an operator, a send, a return, a test, a block, a string, ==, an increment, another local.

def mandel_count(size)
  count = 0
  y = 0
  while y < size
    ci = 2.0 * y / size - 1.0
    x = 0
    while x < size
      cr = 2.0 * x / size - 1.5
      zr = 0.0
      zi = 0.0
      i = 0
      while i < 40 && zr * zr + zi * zi < 4.0
        t = zr * zr - zi * zi + cr
        zi = 2.0 * zr * zi + ci
        zr = t
        i += 1
      end
      count += i
      x += 1
    end
    y += 1
  end
  count
end

def reads(n)
  a = 0.5
  b = 1.0
  i = 0
  while i < n
    a = a * 1.5 + b
    b = a - b
    i += 1
  end
  c = a
  a = 7
  out = [a, b, c, b.round(3), "#{c}", c == b, c > b, b.to_s]
  out << (b ? :t : :f)
  b += 1
  out << b
  out
end

def ints_then_floats(n)
  s = 1
  i = 0
  while i < n
    s = s * 3 - 1        # an Integer while it fits, a Float once a Float operand comes in
    s = s / 2.0 if i == 3
    i += 1
  end
  s
end

def with_block(n)
  acc = 0.0
  seen = 0.0
  i = 0
  while i < n
    acc = acc + 0.25
    i += 1
  end
  [1, 2].each { |k| seen = acc * k }  # acc is read by a block: it stays boxed
  [acc, seen]
end

def opt_args(x, y = 2.0, z = 0.5)
  r = x * y
  k = 0
  while k < 3
    r = r * z + y
    k += 1
  end
  r
end

def strings_and_nil(n)
  a = "x"
  b = nil
  i = 0
  while i < n
    a = a + "y"
    b = 1.5 * i
    i += 1
  end
  [a, b]
end

def returned(n)
  v = 0.0
  i = 0
  while i < n
    v = v + 0.5
    return v if v > 2.0
    i += 1
  end
  v
end

def specials
  z = 0.0
  inf = 1.0 / z
  nan = z / z
  w = inf - inf
  [inf, -inf, nan.nan?, w.nan?, inf > 1e308]
end

def breaker
  i = 0
  f = 1.0
  r = while i < 10
        f = f * 2.0
        break f if f > 100.0
        i += 1
      end
  [r, f, i]
end

top = 0.0
k = 0
while k < 4
  top = top * 2.0 + 1.0
  k += 1
end
r = [mandel_count(20), mandel_count(7), reads(6), ints_then_floats(6), with_block(5), opt_args(1.0), opt_args(2, 3),
     opt_args(1.5, 0.5, 2), strings_and_nil(3), returned(10), returned(2), specials, breaker, top]
r
