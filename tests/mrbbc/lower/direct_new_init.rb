class Box
  def initialize(v)
    @v = v
  end

  def value
    @v
  end
end

class Crate < Box
  def label
    "crate"
  end
end

Box.new(4).value + Crate.new(6).value
