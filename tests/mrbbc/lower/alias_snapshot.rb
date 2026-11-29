class Aliased
  def value(x = 3, scale: 2)
    x * scale
  end
  alias saved value
  alias chained saved
  alias value value
  def value(x = 5, scale: 4)
    x + scale
  end
end
x = Aliased.new
[x.saved, x.chained(7, scale: 3), x.value, x.respond_to?(:saved)]
