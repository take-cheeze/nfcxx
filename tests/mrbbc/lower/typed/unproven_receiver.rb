# shims: 0
# unproven receiver: a parameter of unknown class
class TypedPlane
end
def scale_it(o, v)
  o.scale(v)
end
scale_it(TypedPlane.new, 21)
