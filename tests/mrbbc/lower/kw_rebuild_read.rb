# The Hash of the keywords that a body rebuilds after KEYEND stays where something may read the keyword register (KW_REBUILD
# refuses): a zsuper in the body or in a block of it. Each passes the keywords' current values, as CRuby does.
class P
  def a(x: 1, y: 2)
    [:p, x, y]
  end
  def b(x: 1, y: 2)
    [:pb, x, y]
  end
  def c(x: 1, y: 2)
    [:pc, x, y]
  end
end
class C < P
  def a(x: 3, y: 4)
    super
  end
  def b(x: 5, y: 6)
    x = 50
    [1].map { super() + super }
  end
  def c(x: 7, y: 8)
    y += 1
    [1].each { |v| x += v }
    super
  end
end
c = C.new
out = []
2.times do
  out << c.a << c.a(x: 9) << c.b << c.b(y: 0) << c.c << c.c(x: 1, y: 1)
end
out
