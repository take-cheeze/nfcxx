# Loops versioned on their operands' types (mrb_lower.cpp's ver_loops): a small loop of integer arithmetic runs in a copy
# when its operands are small integers at its entry, and leaves the copy for the original loop when a + - * of the copy
# overflows the small range. Each case gives the guard or an exit a value of another kind, or an overflow in the middle of
# an iteration, so a fact kept too long would give a wrong value or a crash.

def sum_to(n, step)
  s = 0
  i = 0
  while i < n
    s += i * step
    i += 1
  end
  s
end

# the counter, the sum and the product overflow the small range of layout 4 (2**30) and of layout 8 (2**62) part way
def big_steps(n, step)
  s = 0
  i = 0
  while i < n
    s += i * step
    i += 1
  end
  [s, i]
end

def countdown(n, d)
  c = 0
  while n > 0
    n -= d
    c += 1
  end
  [n, c]
end

# a local that turns into a Float inside the loop is not guarded
def turns_float(n)
  s = 1
  i = 0
  while i < n
    s = s * 3
    s = s / 2.0 if i == 4
    i += 1
  end
  s
end

# break and next leave or restart the copy
def with_break(n, lim)
  s = 0
  i = 0
  while i < n
    i += 1
    next if i == 3
    s += i
    break if s > lim
  end
  [s, i]
end

# a nested loop: the inner one is versioned, the outer one is not
def tri(n, d)
  c = 0
  i = 0
  while i < n
    j = 0
    while j < i
      c += j - d
      j += 1
    end
    i += 1
  end
  c
end

# until and a compare with a constant on the left side
def until_loop(a, b)
  k = 0
  until a >= b
    a += 2
    k += 1
  end
  [a, k]
end

# Floats: the guard asks for a Float where the loop is entered with one (zr, zi) or where a value meets Floats (x, cr, ci)
def fsum(n, x)
  s = 0.0
  i = 0
  while i < n
    s += x * i
    i += 1
  end
  s
end

def escape(cr, ci, lim)
  zr = 0.0
  zi = 0.0
  i = 0
  while i < lim && zr * zr + zi * zi < 4.0
    t = zr * zr - zi * zi + cr
    zi = 2.0 * zr * zi + ci
    zr = t
    i += 1
  end
  [i, zr.round(6), zi.round(6)]
end

# Float locals kept in doubles (unboxed) at the loop's entry
def grid(size)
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
      while i < 30 && zr * zr + zi * zi < 4.0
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

r = []
r << fsum(10, 0.25) << fsum(10, 2) << (fsum(4, 2**64) > 1e20) << fsum(0, nil)
r << (begin; fsum(3, "ab"); rescue TypeError => e; e.class; end)
r << (begin; sum_to(3, nil); rescue TypeError => e; e.class; end)
r << escape(0.25, 0.5, 50) << escape(-1.5, 0.0, 40) << escape(1, 0, 50) << escape(0.3, 1, 20) << escape(0.1, 2**70, 3)[0]
r << grid(16) << grid(5)
r << sum_to(10, 3) << sum_to(10, 0.5) << sum_to(4.0, 2) << sum_to(5, -7) << sum_to(0, 3)
r << sum_to(3, 2**40) << sum_to(3, 2**70) << sum_to(10, 1 << 29) << sum_to(10, (1 << 61) - 1)
r << big_steps(5000, 1 << 20) << big_steps(3, 4611686018427387903) << big_steps(70000, 3)
r << countdown(10, 3) << countdown(10, 2.5) << countdown(1 << 40, 1 << 38) << countdown(-(1 << 30), -(1 << 29))
r << turns_float(8) << with_break(10, 20) << with_break(100, 1000)
r << tri(20, 1) << tri(5, 1.5) << until_loop(1, 10) << until_loop(1.5, 4) << until_loop((1 << 30) - 3, (1 << 30) + 4)
# a loop of the main program, and one in a block
m = 0
q = 0
while q < 12
  m += q * q
  q += 1
end
r << m
r << [2, 3].map { |w| x = 0; y = 0; while y < 6; x += y * w; y += 1; end; x }
r
