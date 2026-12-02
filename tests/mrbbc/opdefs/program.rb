# Operator-named methods the program defines itself: a probe class whose operators answer, compared with CRuby.
class Vec
  def initialize(n)
    @n = n
  end

  def n
    @n
  end

  def [](i)
    @n + i
  end

  def []=(i, v)
    @n = i + v
  end

  def %(m)
    @n % m
  end

  def &(o)
    @n & o
  end

  def |(o)
    @n | o
  end

  def **(e)
    @n ** e
  end

  def <=>(o)
    @n <=> o.n
  end

  def -@
    0 - @n
  end

  def +@
    @n + 1
  end

  def ~
    ~@n
  end
end
