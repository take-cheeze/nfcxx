# shims: 0
# unproven argument: a parameter of unknown type
class TypedPlane
end
def scale_it(v)
  TypedPlane.new.scale(v)
end
scale_it(21)
