# class_eval { alias ...; undef_method ...; def ... } of a receiver known at run time, in a program that defines class_eval
# on another class (CodeGenerator::MethodSet#class_eval): the builtin runs the block with the class as self, so its alias,
# undef and def act on the class
class MethodSet
  def class_eval(&block) = (@blocks ||= []) << block
end
class Target
  def raise_it = "raised"
  def other = "other"
end
def make(k)
  k.class_eval do
    alias __raise__ raise_it
    def extra = "extra"
    undef_method :other
  end
  k
end
t = make(Target).new
r = begin; t.other; rescue NoMethodError; "gone"; end
[Target.method_defined?(:__raise__), Target.method_defined?(:extra), r, MethodSet.new.class_eval { 1 }.size]
