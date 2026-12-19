# Module methods the program defines (redefine_method, as ActiveSupport has it) called on singleton class values, a module's
# singleton_class? and singleton_class of self, include of a module into a singleton class, and undef_method in the
# `class << obj` body of a module (Singleton's). CRuby's run (the pinned mruby has no singleton_class).
class Module
  def silence_redefinition_of_method(method)
    if method_defined?(method) || private_method_defined?(method)
      alias_method method, method
    end
  end

  def redefine_method(method, &block)
    visibility = method_visibility(method)
    silence_redefinition_of_method(method)
    define_method(method, &block)
    send(visibility, method)
  end

  def redefine_singleton_method(method, &block)
    singleton_class.redefine_method(method, &block)
  end

  def method_visibility(method)
    case
    when private_method_defined?(method)
      :private
    when protected_method_defined?(method)
      :protected
    else
      :public
    end
  end
end

module Extra
  def extra = :extra
end

module Holder
  SC = singleton_class
  IS = singleton_class?
  class << self
    def declared = :declared
    def gone = :gone
    undef_method :gone
  end
  singleton_class.include(Extra)
end

class Foo
  def self.a = 1
  def self.b = 2
  private_class_method :b

  def inst = :inst
  def priv = :priv
  private :priv
end

out = []
Foo.redefine_singleton_method(:a) { 10 }
Foo.redefine_singleton_method(:c) { 30 }
out << [Foo.a, Foo.c]
out << (begin; Foo.b; rescue NoMethodError; :still_private; end)
Foo.redefine_singleton_method(:b) { 20 }
out << (begin; Foo.b; rescue NoMethodError; :still_private; end)
Foo.redefine_method(:inst) { :changed }
Foo.redefine_method(:priv) { :newpriv }
f = Foo.new
out << [f.inst, f.send(:priv), (begin; f.priv; rescue NoMethodError; :private; end)]
out << Foo.singleton_class.instance_methods(false).sort

out << Holder::SC.inspect
out << Holder::IS
out << Holder::SC.singleton_class?
out << Holder.declared
out << Holder.respond_to?(:gone)
out << Holder.extra
out << Holder.singleton_class.method_defined?(:declared)
out
