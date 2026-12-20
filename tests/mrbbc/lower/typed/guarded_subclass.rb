# shims: 1
# guarded receiver of another class: a subclass instance fails the class test and takes the dispatch (IR only: the
# dispatched native is not registered in the bodies' run)
class TypedPlane
end
class TypedSub < TypedPlane
end
def scale_it(o)
  o.scale(21)
end
scale_it(TypedSub.new)
