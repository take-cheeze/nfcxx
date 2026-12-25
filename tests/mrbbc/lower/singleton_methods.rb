# Object#singleton_methods and methods(false): a class's, a module_function's, an extended module's and an object's
module Ext
  def from_ext = 1
end
module Util
  def low(a, noop: nil) = a
  module_function :low
  def self.private_one = 1
  private_class_method :private_one
  def self.commands = 2
  BOTH = private_instance_methods & methods(false)
  OWN = singleton_methods(false)
  ALL = singleton_methods()
end
class Base
  def self.base_one = 1
  extend Ext
end
class Sub < Base
  def self.sub_one = 2
end
class Named
  attr_reader :methods
  def initialize = @methods = [:mine]
  def list = methods
end
o = Object.new
def o.single = 1
o.extend(Ext)
kept = begin
  o.methods.include?(:to_s)
rescue NotImplementedError => e
  e.message
end
core = begin
  Class.new(StandardError).singleton_methods.size
rescue NotImplementedError => e
  e.message
end
[Util::BOTH, Util::OWN.sort, Util::ALL.sort, Sub.singleton_methods.sort, Sub.singleton_methods(false), Base.methods(false),
 o.singleton_methods.sort, o.singleton_methods(false), o.methods(false), "s".singleton_methods, 1.singleton_methods,
 Named.new.methods, Named.new.list, Class.new.singleton_methods, kept, core]
