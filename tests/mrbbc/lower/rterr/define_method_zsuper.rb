# a zsuper (super with no arguments) in a define_method body is CRuby's RuntimeError when it runs (mrbbc_dm_zsuper); in a
# body made in a method of parameters mrbc compiles it with ARGARY, so it is told apart from super()
class Base
  def m(a) = a
end
class Sub < Base; end
def install(a)
  Sub.define_method(:m) { |x| [x].map { super } }
end
install(1)
Sub.new.m(2)
