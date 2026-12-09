# Type facts (lower_irep's type_facts): what a register holds (a small Integer, an Integer, a Float) flows through the
# function and meets at joins; an operator leaves out the tag tests the facts decide. Each case changes the kind of a
# register on some path, so a fact kept too long would give a wrong value or a crash.

# a Float accumulator and an Integer counter around a loop's back edge
def float_loop(n)
  s = 0.0
  t = 1.5
  i = 0
  while i < n
    s += t * 2.0
    t = t / 2 + 0.25
    i += 1
  end
  [s, t, i]
end

# a join of an Integer and a Float
def join_kinds(c)
  x = c ? 3 : 2.5
  y = x * 2
  z = x + 0.5
  [y, z, x < 3, x - 1]
end

# a small integer that overflows in a loop: an Integer, then a Bignum, then mixed with a Float
def overflow_loop
  i = 1
  k = 0
  while k < 70
    i = i * 2 + 1
    k += 1
  end
  [i, i - 1, i + 0.5 > 2e21, (i * 1.0) > 1e20, k * 1.5]
end

# a register made a String or nil in one branch only
def one_branch(c, d)
  x = 1.5
  x = "s" if c
  y = 4
  y = nil if d
  a = x * 2
  b = d ? y : y + 1.5
  [a, b]
end

# a block that sets a captured local, called by each, by a later call and by an operator of the program
class Trip
  def initialize(&b)
    @b = b
  end

  def +(o)
    @b.call
    o
  end
end

def captured
  x = 1.0
  [1].each { x = "a" }
  r1 = x * 2
  y = 2.0
  pr = -> { y = [7] }
  z = y * 3
  pr.call
  r2 = y * 3
  w = 0.5
  t = Trip.new { w = "w" }
  q = t + w
  [r1, z, r2, q, w * 2]
end

# rescue and ensure: the handler and the code after them see what the protected code set
def rescued(c)
  x = 1.5
  begin
    x = "q"
    raise "e" if c
    x = 4
  rescue
    x += "r"
  end
  y = 0.25
  i = 0
  while i < 3
    begin
      y = :sym if i == 2
      break if i == 2
      y += 1
    ensure
      i += 1
    end
  end
  [x * 2, y, i]
end

# optional parameters: the entry ENTER picks skips the defaults, so a default's kind holds only on its own path
def opt_kinds(x, y = 2.5, z = 4)
  [x * y, y + z, z * 2, y - 0.5]
end

# a retry: the handler jumps back to the protected code with the local made a String
def retried
  n = 0
  x = 1.5
  y = nil
  begin
    n += 1
    y = x * 2
    raise "again" if n < 3
  rescue
    x = "ab"
    retry
  end
  [n, y]
end

# Integers past the small range of layouts 4 and 8, and comparisons of two proved small integers
def wide
  a = 2_000_000_000
  b = 1_073_741_823
  c = 4_611_686_018_427_387_903
  p1 = 3
  p2 = 5
  [a + a, b + 1, c + 1, a * 1.5, p1 < p2, p1 >= p2, p1 == p2, p1 + p2, p1 * p2 - 1.0, 7 / 2, 7.0 / 2]
end

# a Float met by nil, a String and an object after a join
def float_meets(v)
  x = 2.5
  x = v if v
  begin
    x - 1.0
  rescue => e
    e.class
  end
end

r = [float_loop(5), join_kinds(true), join_kinds(false), overflow_loop, one_branch(false, false), one_branch(true, true),
     captured, rescued(true), rescued(false), opt_kinds(2), opt_kinds(2, 3), opt_kinds(1.5, 2, 0.5), retried, wide,
     float_meets(nil), float_meets("x"), float_meets(3), float_meets(Object.new)]
r
