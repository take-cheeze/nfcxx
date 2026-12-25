# TYPE_FLOW: a keyword parameter has the kind the calls that name it give, and its default's
class A
  def tag = :a
end
class B
  def tag = :b
end
class K
  def one(x: A.new) = x.tag
  def two(n, x: nil, y: A.new) = [n, x ? x.tag : :none, y.tag]
  def need(x:) = x.tag
  def mixed(x: A.new) = x.tag
  def by_splat(x: A.new) = x.tag
  def by_hash(a = 0, x: A.new) = [a.class, x.tag]
  def rest(*r, x: A.new) = [r.size, x.tag]
  def more(x: A.new, **o) = [x.tag, o.keys]
  def list(xs: []) = xs.map { |v| v.tag }
end
class K2 < K
  def one(x: B.new) = super
  def need(x:) = super(x: B.new)
end
k = K.new
h = { x: B.new }
key = :x
out = [k.one, k.one(x: A.new), k.two(1), k.two(2, x: A.new), k.two(3, y: A.new, x: A.new), k.need(x: A.new)]
out << k.mixed << k.mixed(x: B.new)
out << k.by_splat(**h) << k.by_splat
out << k.by_hash << k.by_hash(1, x: A.new) << k.by_hash(1, **{ key => B.new })
out << k.rest(1, 2, x: A.new) << k.rest({ x: B.new })
out << k.more(x: A.new, z: 1) << k.more
out << k.list << k.list(xs: [A.new, B.new])
out << K2.new.one << K2.new.need(x: A.new)
out << begin
  k.need
rescue ArgumentError => e
  e.class
end
out
