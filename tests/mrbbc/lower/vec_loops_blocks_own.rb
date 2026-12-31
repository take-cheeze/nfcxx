# VEC_LOOPS of a block in a program that breaks what the inline iterators assume: Integer has a times of the program's
# and Array an each_with_index, a map, a sum and an inject, so mrbbc_it_begin answers 0 for them and the chunks, which come after it, do not run: the
# program's methods call the block. A class of the program has an each, which leaves an Array's each the iterator's.
class Integer
  def times
    i = self - 1
    while i >= 0
      yield i
      i -= 2
    end
    self
  end
end

class Array
  def each_with_index
    i = 0
    while i < size
      yield self[i], i + 1
      i += 3
    end
    self
  end

  def map
    r = []
    i = size - 1
    while i >= 0
      r << yield(self[i])
      i -= 2
    end
    r
  end

  def inject(from)
    i = 1
    while i < size
      from = yield(from, self[i])
      i += 2
    end
    from
  end

  def sum
    t = 1
    i = 0
    while i < size
      t += yield(self[i])
      i += 5
    end
    t
  end
end

class Bag
  def initialize(n) = @n = n
  def each
    yield @n
    yield @n + 1
  end
end

def add(a, b, c, n)
  n.times { |i| c[i] = a[i] + b[i] }
  c
end

def dot(a, b)
  s = 0
  a.each_with_index { |x, i| s += x * b[i] }
  s
end

def total(a)
  s = 0
  a.each { |x| s += x }
  s
end

def checksum(a)
  s = i = 0
  while i < a.size
    s += a[i]
    i += 1
  end
  s
end

def twice(a) = a.map { |x| x * 2 + 1 }
def squares(a) = a.sum { |x| x * x }
def inject_from(a) = a.inject(0) { |t, x| t + x }

N = 1200
a = Array.new(N) { |i| i % 97 }
b = Array.new(N) { |i| i % 89 - 40 }
c = add(a, b, Array.new(N * 2, 0), N)
t = twice(a)
first = [c.size, checksum(c), c[0, 6], c[-6, 6], dot(a, b), total(a), total(Bag.new(5)), total(1..9)]
first + [t.size, t[0, 5], squares(a), twice(1..5), squares(1..5), inject_from(a), inject_from(1..5)]
