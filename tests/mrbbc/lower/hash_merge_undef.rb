class UndefBase
  def greet
    :hi
  end
end

class UndefChild < UndefBase
  undef_method :greet
end

h1 = { a: 1, b: 2 }.merge({ b: 3, c: 4 }) { |k, o, n| [k, o + n] }
h2 = { x: 10 }
h2.merge!({ x: 5, y: 6 }) { |_k, o, n| o * n }
u = UndefChild.new
[h1, h2, u.respond_to?(:greet)]
