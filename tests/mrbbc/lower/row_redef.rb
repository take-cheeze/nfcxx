# ROW_DISPATCH in a program that redefines core methods: the guard compares the Array the program's own [] gives, by the
# words of its elements, so a redefined Array#[], Symbol#== or Integer#== changes nothing it should not.
class R
  TABLE = [[:f, :g], [:h, 1, 2], [:k]]

  def initialize
    @log = []
  end

  def g
    @log << :g
  end

  def f(x)
    send(x)
  end

  def h(a, b)
    @log << a + b
  end

  def k
    @log << :k
  end

  def run(i)
    send(*TABLE[i])
    @log.dup
  end
end

r = R.new
p r.run(0), r.run(1), r.run(2)
class Symbol
  def ==(other)
    true
  end
end
class Integer
  def ==(other)
    false
  end
end
p r.run(0), r.run(1), r.run(2)
class Array
  alias_method :old_at, :[]
  def [](i)
    i.is_a?(Integer) && size == 3 && old_at(0).is_a?(Array) ? old_at(2 - i) : old_at(i)
  end
end
p r.run(0), r.run(2)
0
