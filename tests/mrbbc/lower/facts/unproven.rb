class Plane
  def ox
    2
  end
end

def probe(o)
  o.ox
end

module Helper
  def assist
    self.ox
  end
end

class Plane
  def self.new(*args)
    super
  end
end

x = Plane.new
x.ox
probe(x)
