# mod.send(method, module) with a name known at run time (concurrent-ruby's ReInclude re-includes a module into the bases that
# included the re-including one): include, extend and prepend
module Greet
  def greet = "hi from #{self.class}"
end
module Shout
  def shout = "HEY"
end
module Wrap
  def greet
    inner = super
    "[" + inner + "]"
  end
end
class A; end
class B; end
class C
  def greet = "c"
end
calls = [[:include, A], [:extend, B], [:prepend, C]]
mods = [Greet, Shout, Wrap]
calls.each_with_index { |(method, base), i| base.send method, mods[i] }
[A.new.greet, B.shout, C.new.greet, A.include?(Greet), C.ancestors.first == Wrap]
