class Plane
  def ox=(v)
    ox_helper
    self.ox_helper
    v
  end

  def ox_helper
    1
  end
end

class Tile < Plane
  def go
    ox_helper
  end
end

Plane.new.ox = 3
