# A missing required keyword is reported with every other missing one, in the order declared (CRuby's `missing keywords: :k,
# :j`), before any unknown keyword: a method, new, super, a define_method body, a Struct method, a proc and a block.
class B
  def m(kk:, o: 1, k:, j:); [kk, o, k, j]; end
  def z(a, k:, j:); [a, k, j]; end
  def initialize(k: 0, j: 0); end
end
class C < B
  def m(kk: 0, o: 1, k: 0, j: 0)
    super()
  end
  def z(a, k: 1, j: 2)
    super
  end
  def zz(a)
    z(a, a)
  end
end
class D < B
  def initialize(a, k:, j:)
    super(k: k, j: j)
  end
end
S = Struct.new(:a) do
  def t(k:, long_keyword_name:, j:); end
end
def e
  yield
rescue ArgumentError => x
  x.message
end
def kwfwd(*a, **k) = B.new.z(*a, **k)
pr = proc { |k:, j:| k }
pr3 = proc { |a, kk:, k:, j: 1, l:| a }
b = B.new
c = C.new
h = { j: 1 }
r = []
r << e { b.m } << e { b.m(k: 1) } << e { b.m(kk: 1) } << e { b.m(j: 1) } << e { b.m(kk: 1, k: 2, j: 3) }
r << e { b.m(o: 1) } << e { b.m(1) } << e { b.m(**h) } << e { b.m(zz: 1) } << e { b.m(kk: 1, zz: 1) }
r << e { c.m } << e { c.z(1) } << e { c.z } << e { c.zz(1) }
r << e { D.new } << e { D.new(1) } << e { D.new(1, j: 2) } << e { D.new(1, 2, k: 1, j: 1) }
r << e { S.new(1).t } << e { S.new(1).t(j: 1) } << e { S.new(1).t(1) }
r << e { pr.call } << e { pr.call(j: 1) } << e { pr3.call(1) } << e { pr3.call(1, k: 1) } << e { pr3.call(1, l: 1, kk: 1) }
r << e { kwfwd } << e { kwfwd(1) } << e { kwfwd(1, 2, j: 1) } << e { kwfwd(1, j: 1) }
r << e { b.send(:m, k: 1) } << e { b.method(:z).call(1, j: 1) } << e { b.public_send(:z, j: 1) } << e { b.instance_exec { z } }
r << e { [1].each { |x, k:, j:| } } << e { b.z(1, k: 1, j: 2) }
r
