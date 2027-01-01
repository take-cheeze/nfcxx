# CORE_RESULTS: kinds of comparisons and of sends only core answers, with receivers the flow does not know
class Flags
  attr_reader :on, :lt, :f, :i, :w

  def initialize(v, w)
    @on = v == 1
    @lt = v < w
    @f = v.to_f
    @i = w.to_i
    @w = !v != (w == 2)
  end
end

[[1, 2], [2.5, 2], [3, 10]].each do |v, w|
  x = Flags.new(v, w)
  p [x.on, x.lt, x.f + 0.5, x.i + 1, x.w]
end
# (Array#* of an Integer is a new Array, which the flow knows; of a String it joins, and a number's is a product)
class Rows
  attr_reader :a, :s, :n

  def initialize(v, w)
    @a = [v, w] * 2
    @s = [v, w] * ","
    @n = v * 2
  end
end

[[1, 2], [2.5, 2]].each do |v, w|
  x = Rows.new(v, w)
  x.a << 0
  p [x.a, x.a.size, x.s, x.n]
end
p :done
