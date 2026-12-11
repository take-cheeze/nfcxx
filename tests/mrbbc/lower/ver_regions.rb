# Runs of arithmetic versioned on their operands' types (mrb_lower.cpp's ver_regions): a run of arithmetic outside a
# versioned loop runs in a copy when a guard before it finds its registers small integers or Floats, and leaves the copy
# for a slow one when a + - * of the copy overflows the small range. Each case gives the guard a value of another kind
# (a Bignum, nil, a String, an object with its own operators), or an overflow in the middle of the run, so a fact kept too
# long would give a wrong value or a crash.

class Box
  attr_reader :v
  def initialize(v)
    @v = v
  end

  def size
    @v
  end
end

# the run after a send: a and b are guessed small integers
def poly(o, q)
  a = o.size
  b = q.size
  a * b + a - b * 2 + a * a
end

# a case's branches: the guard asks for what the `when` names
def kind(x)
  case x
  when Integer then x * 3 + x - 1
  when Float then x * 2.0 - x / 4.0
  else 0
  end
end

# is_a? with a class that answers it for anything, and its own operators
class Liar
  def is_a?(c)
    true
  end

  def *(o)
    self
  end

  def +(o)
    :liar_plus
  end
end

def twice_if_float(x)
  if x.is_a?(Float)
    x * x + x
  else
    -1
  end
end

def int_or_not(x)
  if Integer === x
    y = x * x
    y + x * 2
  else
    :no
  end
end

# a branch inside the run, and a value used after it
def branchy(o)
  a = o.size
  b = a > 3 ? a * 2 : a - 1
  b * b + a
end

# Floats from a send: NaN and the infinities pass through the copy
def fl(o)
  x = o.size
  y = x * x + x * 0.5
  y - x
end

# the overflow of the small ranges (layout 4: 2**30, layout 8: 2**62) in the middle of the run
def grow(o)
  x = o.size
  y = x + x
  z = y * 2 + x
  z - y + x * x
end

def safe_poly(o, q)
  poly(o, q)
rescue => e
  e.class
end

results = []
results << poly(Box.new(3), Box.new(4))
results << poly(Box.new(2**40), Box.new(5))
results << poly(Box.new(2**70), Box.new(2))
results << poly(Box.new(1.5), Box.new(2))
results << poly(Box.new(3), Box.new(2.5))
results << safe_poly(Box.new("ab"), Box.new(2))
results << safe_poly(Box.new([1]), Box.new(2))
results << safe_poly(Box.new(nil), Box.new(2))
results << kind(7)
results << kind(2**62)
results << kind(2**30 - 1)
results << kind(-(2**62))
results << kind(1.25)
results << kind(nil)
results << kind("s")
results << twice_if_float(1.5)
results << twice_if_float(3)
results << twice_if_float(Liar.new)
results << twice_if_float(Float::INFINITY)
results << int_or_not(5)
results << int_or_not(2**31)
results << int_or_not(2**62)
results << int_or_not(2.5)
results << int_or_not(nil)
results << branchy(Box.new(2))
results << branchy(Box.new(10))
results << branchy(Box.new(2**61))
results << branchy(Box.new(0.5))
results << fl(Box.new(2))
results << fl(Box.new(0.25))
results << fl(Box.new(Float::INFINITY)).nan?
results << fl(Box.new(-Float::INFINITY))
results << fl(Box.new(2**20))
[0, 1, 2**29, 2**30, 2**31, 2**61, 2**62 - 1, -(2**62), 2**63, 1.0, -2.5].each do |v|
  results << grow(Box.new(v))
end
# in a block and in the main program
s = 0
[1, 2, 3.5].each do |v|
  w = Box.new(v).size
  s += w * w - w + w * 3
end
results << s
m = Box.new(6).size
n = m * m - m + m * m * 2
results << n
results
