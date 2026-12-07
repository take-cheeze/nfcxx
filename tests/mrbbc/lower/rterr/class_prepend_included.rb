# prepend of a module a superclass includes (mrbbc_prepend): CRuby puts it in the ancestors twice ([M, C, B, M, ...]), which
# the lowered super does not tell apart, so it is the closed world's NotImplementedError.
module M
  def hi = "m"
end
class B
  include M
end
class C < B
  prepend M
end
C.new.hi
