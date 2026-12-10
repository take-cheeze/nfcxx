# iter_inline is for the builtins only: a program that defines times or each (here in Integer and in a class of its own)
# keeps the call, so its method runs, and an Array's each is still the builtin's.
class Integer
  def times
    yield 42
    :mine
  end
end

class Foo
  def each
    yield 1
    yield 2
    self
  end
end

def t1
  r = []
  v = 3.times { |i| r << i }
  [r, v]
end

def t2(o)
  s = 0
  o.each { |x| s += x }
  s
end

def t3(n)
  r = []
  n.upto(n + 2) { |i| r << i }
  r
end

res = [t1, t2(Foo.new), t2([5, 6]), t3(4)]
res
