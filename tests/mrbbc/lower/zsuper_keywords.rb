# A bare super passes the named keywords' current values after what the `**` parameter holds, and the method's block. mruby
# passes the values at the entry, only the `**` hash when there is one, and no block.
class Base
  def f(*a, **k) = [a, k.to_a, block_given?]
end
class Opt < Base
  def f(a, k: 1) = super
end
class Assign < Base
  def f(a, k: 1)
    k = 7
    a = 9
    super
  end
end
class Req < Base
  def f(a, k: 3, j: 4)
    super
  end
end
class Rest < Base
  def f(a, b = 2, *r, k: 1, **o)
    o[:q] = r.size
    super
  end
end
class InBlock < Base
  def f(a, k: 1, **o)
    k += 1
    [1].map { super }
  end
end
class Deep < Base
  def f(a, k: 1)
    [1].map { [2].map { super } }
  end
end
class Flo < Base
  def f(a, k: 1.5)
    3.times { |i| a += 0.5 }
    i = 0
    while i < 3
      a = a * 2.0 + 1.0
      k = k * 2.0 + a
      i += 1
    end
    [1].map { super }.first
  end
end
class Own < Base
  def f(a, k: 1, &b)
    b = nil
    [super, super { }, super(a), super(a, k: 5), super()]
  end
end
[Opt, Assign, Req, Rest, InBlock, Deep, Flo, Own].map do |c|
  o = c.new
  extra = c == Rest || c == InBlock ? { z: 6 } : {}
  [o.f(1), o.f(1, k: 5, **extra) { }]
end
