class Gen
  def three
    return to_enum(:three) unless block_given?
    yield 10
    yield 20
    yield 30
  end
end

def t
  yield
rescue Exception => x
  "ERR #{x.class}: #{x.message[0, 60]}"
end

g = Gen.new
e = g.three
a = t { e.each_with_index.to_a }
b = t { e.with_index(1).to_a }
c = t { e.each_with_index.map { |x, i| x + i } }
d = t { e.with_index(5).map { |x, i| x * i } }
f = t { e.with_object([]).to_a }
h = t { e.each_slice(2).to_a }
i = t { e.each_cons(2).to_a }
j = t { e.each.next }
k = t { e.entries }
l = t { e.each_with_index.next }
m = t { e.each_slice(2).next }
n = t { e.with_index.class }
[a, b, c, d, f, h, i, j, k, l, m, n]
