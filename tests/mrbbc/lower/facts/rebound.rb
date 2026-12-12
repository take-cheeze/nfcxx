class Plane
  def ox
    ox_helper
  end

  def ox_helper
    1
  end
end

x = Plane.new
x.ox
Plane.class_eval do
  def extra
    1
  end
end
