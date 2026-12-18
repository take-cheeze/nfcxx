# singleton_class as a value: the singleton class of a class, a module or an object (CRuby's run: the pinned mruby has no
# singleton_class). Equal each time, a Class that prints as #<Class:Foo>, whose reflective calls are the owner's singleton ones.
class Foo
  def self.hi = :hi
  def self.hello = :hello
end

module Util
  def self.helper = :helper
end

class Bar < Foo
  def self.bar_only = :bar
end

class Plain; end
o = Plain.new
def o.solo = :solo

sf = Foo.singleton_class
out = []
out << sf.inspect
out << sf.to_s
out << (sf.equal?(Foo.singleton_class))
out << (sf == Foo.singleton_class)
out << (o.singleton_class.equal?(o.singleton_class))
out << (sf.equal?(Bar.singleton_class))
out << sf.singleton_class?
out << Foo.singleton_class?
out << sf.class.inspect
out << sf.is_a?(Class)
out << sf.name.inspect
out << Util.singleton_class.inspect
out << sf.instance_methods(false).sort
out << Bar.singleton_class.instance_methods(false).sort
out << Bar.singleton_class.instance_methods.include?(:hi)
out << o.singleton_class.instance_methods(false)
out << sf.method_defined?(:hi)
out << sf.method_defined?(:nothing)
out << sf.public_method_defined?(:hi)

sf.attr_accessor :conf, :other
Foo.conf = 3
Foo.other = 4
out << [Foo.conf, Foo.other]
sf.attr_reader :ro
out << Foo.ro
sf.attr_writer :wo
Foo.wo = 9
out << Foo.instance_variable_get(:@wo)
o.singleton_class.attr_accessor :v
o.v = 7
out << o.v
out << o.singleton_class.instance_methods(false).sort

sf.define_method(:dyn) { :dyn }
out << Foo.dyn
sf.send(:define_method, :dyn2) { |x| x * 2 }
out << Foo.dyn2(4)
sf.alias_method :greet, :hi
out << Foo.greet
sf.remove_method :dyn
out << Foo.respond_to?(:dyn)
sf.undef_method :hello
out << Foo.respond_to?(:hello)
sf.send(:private, :greet)
out << (begin; Foo.greet; rescue NoMethodError; :private; end)
out << sf.private_method_defined?(:greet)
sf.send(:public, :greet)
out << Foo.greet
out
