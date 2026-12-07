# prepend in a class or module body and Module#prepend (mrbbc_prepend; the pinned mruby's run, which is CRuby's too): a
# prepended module's methods come before the class's own, super in them goes on to the class's method and up its
# superclasses; several modules in one call keep their order, a later prepend comes first, a module already prepended is
# skipped, and an include after a prepend of the same module is skipped too. A module's own prepends come before it wherever
# it is included or prepended. ancestors, is_a?, instance_of?, include? and === see them. Array#prepend still prepends.
# Discourse's rspec freedom patch `class MethodDouble; prepend MethodDoubleExtensions; end`.
# (super is read into a local first: the codegen of `"x" + super + "y"` reads a register it never set)
module Loud
  def hi
    s = super
    "LOUD(" + s + ")"
  end
end
module Tag
  def hi
    s = super
    "tag[" + s + "]"
  end
  def tagged? = true
end
module Plain
  def hi = "plain"
end
module Wrap
  prepend Tag
  def hi
    s = super
    "wrap{" + s + "}"
  end
end
class Base
  def hi = "base"
end
class Kid < Base
  prepend Loud
  def hi
    s = super
    "kid " + s
  end
end
class Two < Base
  prepend Tag, Loud
  def hi = "two"
end
class Later < Base
  prepend Loud
  prepend Tag
  prepend Loud
  def hi = "later"
end
class Over < Base
  prepend Plain
  def hi = "over"
end
class Both < Base
  prepend Loud
  include Loud
  def hi = "both"
end
class Inc < Base
  include Wrap
end
class Pre < Base
  prepend Wrap
  def hi = "pre"
end
class Open < Base
  def hi = "open"
end
class Defs
  prepend Loud
end
class Defs
  def hi = "defined after"
end
Anon = Class.new(Base) do
  prepend Tag
  def hi = "anon"
end

out = []
out << Kid.new.hi << Two.new.hi << Later.new.hi << Over.new.hi << Both.new.hi
out << Inc.new.hi << Pre.new.hi << Defs.new.hi << Anon.new.hi
out << Kid.ancestors.take(4) << Two.ancestors.take(4) << Later.ancestors.take(4) << Both.ancestors.take(3)
out << Inc.ancestors.take(4) << Pre.ancestors.take(4)
out << Open.prepend(Loud).equal?(Open) << Open.new.hi
mods = [Tag]
Open.prepend(*mods)
out << Open.new.hi << Open.new.tagged?
k = Kid.new
out << k.is_a?(Loud) << k.instance_of?(Loud) << k.instance_of?(Kid) << Kid.include?(Loud) << (Loud === k)
out << Base.new.is_a?(Loud) << Base.new.hi
out << [1, 2].prepend(0) << [3].prepend(*[1, 2])
out
