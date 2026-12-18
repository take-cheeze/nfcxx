# The shared send sites' lookup cache (-DMRBBC_FAST_SEND): one site asked about many receivers, again and again, and after
# the answers change (a redefinition, a singleton method, an include into the class).
class A
  def name
    :a
  end

  def size
    1
  end
end

class B < A
  def name
    :b
  end
end

module Loud
  def shout
    :loud
  end
end

class C
  def shout
    :quiet
  end
end

def ask(x)
  x.name
end

def size_of(x)
  x.size
end

def shout_of(x)
  x.shout
end

a = A.new
b = B.new
out = []
3.times { out << ask(a) << ask(b) << size_of(a) << size_of([1, 2]) << size_of("abc") << size_of({ 1 => 2 }) }

def a.name
  :own
end
out << ask(a) << ask(A.new) << ask(b)

class A
  def name
    :again
  end
end
out << ask(A.new) << ask(a) << ask(b)

c = C.new
out << shout_of(c)
c.extend(Loud)
out << shout_of(c) << shout_of(C.new)

class Array
  def size
    :mine
  end
end
out << size_of([1]) << size_of("ab") << size_of(a)
out
