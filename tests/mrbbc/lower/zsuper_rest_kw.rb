# A zsuper (bare super) of methods with rest, post and keyword parameters, in the method and in its blocks: the arguments
# are rebuilt from the parameters' current values, and the keyword hash is passed as the call's keywords.
class Base
  def f(*a, **k, &b)
    [a, k, b ? b.call : :noblock]
  end
  def g(*a)
    a
  end
  def h(a, k: 0, **o)
    [a, k, o]
  end
end
class Kid < Base
  def f(x, *rest, y, k: 1, **o)
    rest = rest + [:more]
    super
  end
  def g(first, *rest)
    first = :changed
    super
  end
  def h(a, k: 5, **o)
    [1].map { super }.first
  end
end
class Kid2 < Base
  def f(*args, **kw)
    super
  end
  def g(a, b = 2, *c, d)
    super
  end
  def h(*a, **kw)
    super(*a, **kw)
  end
end
class Kid3 < Base
  def h(*a, k:)
    super(*a, k: k + 1, z: 9)
  end
end
k = Kid.new
k2 = Kid2.new
[k.f(1, 2, 3, 4), k.f(1, 2, k: 7, z: 8), k.f(1, 2) { :blk }, k.g(1, 2, 3), k.h(1), k.h(1, k: 2, q: 3), k2.f(1, 2, a: 3), k2.f, k2.f(1) { :b2 }, k2.g(1, 9), k2.g(1, 2, 3, 4, 5), k2.h(4, k: 6), Kid3.new.h(3, k: 1)]
