# CALL_INLINE: a local of the inlined method that one path alone assigns is nil at each call, not what the call before left.
class K
  def initialize = @n = 0
  def pick
    if @n < 2
      y = @n + 10
    end
    @n += 1
    y
  end
end
class Use
  def run(k)
    out = []
    i = 0
    while i < 4
      v = k.pick
      out << v
      i += 1
    end
    out
  end
  def any(xs)
    out = []
    i = 0
    while i < xs.size
      v = xs[i].pick
      out << v
      i += 1
    end
    out
  end
end
k = K.new
out = [Use.new.run(K.new), Use.new.any([k, k, k, k])]
out
