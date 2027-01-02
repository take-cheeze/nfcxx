# CORE_REDEF_LOWER: operators that a program defines on core classes run, also where mrbc compiled an operator instruction
# (a + b, a - 1, a[0], h[k] = v, a == b and a != b), and no type fact takes the result for the core's.
class Integer
  def +(o) = "plus"
  def ==(o) = false
  def [](i) = "bit"
end
class Float
  def *(o) = "times"
end
class Array
  def [](*i) = "aref"
  def []=(i, v)
    push(:set)
  end
  def size = 77
end
class Hash
  def [](k) = "href"
end
class String
  def +(o) = "cat"
  def [](*i) = "sref"
end
def f(a, b) = [a + b, a - 1, a + 1, a == b, a != b, a[0]]
ary = [1, 2]
ary[0] = 3
h = { k: 1 }
x = 1.5
s = "ab"
res = [f(7, 7), x * 2.0, x - 1.0, ary[0], ary.size, ary.length, h[:k], s + "c", s[0]]
res
