# shims: 1
# guarded receiver: a parameter of unknown class; the send tests for TypedPlane's class and calls the native directly
class TypedPlane
end
def scale_it(o)
  o.scale(21)
end
scale_it(TypedPlane.new)
