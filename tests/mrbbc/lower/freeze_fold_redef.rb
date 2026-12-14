# A program that defines nil? and is_a? keeps the sends: the fold is decided by the program's own methods, not the builtins.
class Plane
  def nil?
    :redefined
  end

  def is_a?(_c)
    :redefined
  end
end
Plane.new.nil?
