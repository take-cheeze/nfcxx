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
p :done
