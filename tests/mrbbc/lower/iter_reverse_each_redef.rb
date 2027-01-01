# The program's own Array#reverse_each is the one that runs: the loop of iter_inline asks first (MRBBC_IT_GUARD).
def walk(c)
  out = []
  c.reverse_each { |x| out << x }
  out
end
p walk([1, 2, 3])
class Array
  def reverse_each
    i = 0
    while i < size
      yield at(i) * 10
      i += 1
    end
    self
  end
end
p walk([1, 2, 3])
p walk([])
