# A class that inherits Module (ActiveModel's AcceptsMultiparameterTime, SecurePassword's InstanceMethodsOnActivation): its
# new makes a real module value that carries its class, so the subclass's own methods and its initialize (which runs with the
# module as self: include, define_method, attr_reader, private, super(&blk)) dispatch on a module value, and the value
# is included, extended or prepended as any module is. CRuby's run (the pinned mruby has no define_method on a module).
class Tagged < Module
  module Base
    def base = [:base, tag]
  end

  def initialize(tag, extra: 1)
    include Base
    define_method(:tag) { tag }
    define_method(:extra) { extra }
    private :extra
    attr_reader :seen
    @label = tag
  end

  def label = @label
  def describe = "Tagged(#{label})"
end

class Blocky < Module
  def initialize(n, &blk)
    super(&blk)
    define_method(:n) { n }
  end
end

class Plain < Module
end

class Host
  include Tagged.new(:a, extra: 5)
  def peek = extra
end
class Other
  include Tagged.new(:b)
end
class Ext
end
mod = Tagged.new(:c)
e = Ext.new
e.extend(mod)
blocky = Blocky.new(3) { def hi = :hi }
class Pre
  def tag = :pre
end
class Pre
  prepend Tagged.new(:p)
end
r = []
r << Host.new.tag << Host.new.base << Host.new.peek << (Host.new.extra rescue $!.class) << Other.new.tag << e.tag
r << mod.class << mod.is_a?(Module) << mod.is_a?(Tagged) << mod.is_a?(Class) << (Module === mod) << (Tagged === mod)
r << mod.describe << mod.label << Tagged.new(:z).describe
r << Host.include?(Host.ancestors[1]) << Host.ancestors[1].class << Host.ancestors[1].describe
r << Pre.new.tag << Pre.ancestors.first.class
r << Plain.new.class << Plain.new.is_a?(Module) << Plain.superclass << Tagged.ancestors.first(2)
o = Object.new
o.extend(blocky)
r << o.hi << o.n << blocky.class << blocky.instance_methods.sort
r << mod.respond_to?(:describe) << mod.instance_methods.sort
r
