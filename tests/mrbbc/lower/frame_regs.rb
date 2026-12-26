# MRBBC_FRAME_REGS=1 (scripts/pathb-qbe-frame.rb) keeps frame registers in temporaries. The paths where a register's memory
# and its temporary must agree again: a slow path (a big Integer, a Float, nil), a callee, a block, a rescue and a collection.
class Pair
  attr_reader :a, :b
  def initialize(a, b)
    @a = a
    @b = b
  end

  def +(other) = Pair.new(@a + other.a, @b + other.b)
  def coerce(n) = [Pair.new(n, n), self]
end

# the loop's registers leave the small Integers half way
def grow(x, n)
  i = 0
  s = 1
  while i < n
    s = s * 3 + x
    i += 1
  end
  [s, i]
end

# one register: Integer, Float, nil, String by turns
def turns(n)
  v = 1
  out = []
  i = 0
  while i < n
    case i % 5
    when 0 then v += 1
    when 1 then v = v * 1.5
    when 2 then v = nil
    when 3 then v = "s#{i}"
    else v = i
    end
    out << v
    i += 1
  end
  out
end

def captured(n)
  sum = 0
  i = 0
  add = ->(k) { sum += k }
  while i < n
    add.call(i)
    sum += 1
    i += 1
  end
  [sum, i]
end

def rescued(list)
  good = 0
  bad = 0
  i = 0
  while i < list.size
    begin
      good += 10 / list[i]
    rescue ZeroDivisionError, TypeError
      bad += i + good
    end
    i += 1
  end
  [good, bad, i]
end

# an Array only its elements' address keeps in use while the value is made
def replaced(n)
  a = [0, 0, 0]
  i = 0
  while i < n
    b = a
    a = [i, i.to_s + "x", [i]]
    b[i % 3] = a[1] + b[i % 3].to_s[0, 4]
    a[2] = b if i % 7 == 0
    i += 1
  end
  [a, i]
end

def objects(n)
  p = Pair.new(1, 2)
  i = 0
  while i < n
    q = Pair.new(i, i.to_f)
    p = p + q
    p += p if i == 3
    i += 1
  end
  [p.a, p.b]
end

def fib(n) = n < 2 ? n : fib(n - 1) + fib(n - 2)

def swapped(a, b, n)
  while n > 0
    a, b = b, a + b
    n -= 1
  end
  [a, b]
end

# reads of a register on only one side of a call
def sides(n, flag)
  x = n + 1
  y = flag ? fib(n) : x
  z = flag ? y : fib(x)
  y = z + x if flag
  [x, y, z]
end

loops = [grow(1, 10), grow(2, 60), grow(0.5, 6), turns(12), captured(20), rescued([1, 0, 5, nil, 2]), replaced(30)]
calls = [objects(9), fib(12), swapped(0, 1, 100), swapped("a", "b", 5), sides(7, true), sides(7, false)]
[loops, calls]
