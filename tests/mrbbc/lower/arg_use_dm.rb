# ARG_USE off: a method made at run time, and an alias, may answer the name.
class A
  def take(x) = x.length
  def give = take("lit")
  def other(x) = x.length
end
class B < A
  define_method(:take) { |x| x << "!" }
  def grab(x) = x << "?"
  alias other grab
end
def g(o) = [o.give, o.take("lit"), o.other("lit")]
2.times { p g(A.new), g(B.new) }
