# shims: 0
# wrong type: a String where int64_t is declared; dispatch keeps the boxed TypeError
class TypedPlane
end
TypedPlane.new.scale("21")
