# shims: 0
# redefined: the program defines scale, so the name is not the native's and dispatch takes the Ruby method
class TypedPlane
  def scale(n)
    n + 1
  end
end
TypedPlane.new.scale(21)
