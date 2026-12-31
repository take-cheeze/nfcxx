# VEC_LOOPS in a program that breaks what its sends assume: Integer has an & and a >> of the program's and Array a size, so a loop
# with one of them is left as it is; a subclass of Array with its own length is told apart when the loop is entered.
class Integer
  def &(other)
    self + other
  end

  def >>(other)
    self - other
  end
end

class Array
  def size
    10
  end
end

class Short < Array
  def length
    12
  end
end

def masks(a, c, n)
  i = 0
  while i < n
    c[i] = a[i] & 3
    i += 1
  end
  c
end

def halves(a, c, n)
  i = 0
  while i < n
    c[i] = a[i] >> 1
    i += 1
  end
  c
end

def to_size(a)
  s = 0
  i = 0
  while i < a.size
    s += a[i]
    i += 1
  end
  s
end

def to_length(a)
  s = 0
  i = 0
  while i < a.length
    s += a[i]
    i += 1
  end
  s
end

a = []
t = Short.new
i = 0
while i < 100
  a << i
  t << i
  i += 1
end
[masks(a, a.dup, 100), halves(a, a.dup, 100), to_size(a), to_length(a), to_length(t), to_size(t)]
