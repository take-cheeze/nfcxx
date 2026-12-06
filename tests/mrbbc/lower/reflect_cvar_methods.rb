# class_variable_get, _set and _defined?, class_variables, const_set, remove_instance_variable, instance_methods and
# public_instance_methods of the program's own classes (CRuby's run: the pinned mruby has no mruby-metaprog); the method
# lists are sorted, and only the program's methods are compared (the runtime does not list Object's)
module Matcher
  module ClassMethods
    def matches(re) = class_variable_set(:@@matcher, re)
    def matcher = class_variable_defined?(:@@matcher) ? class_variable_get(:@@matcher) : nil
  end
end
class Engine
  extend Matcher::ClassMethods
  matches(/abc/)
  def check_a = 1
  def check_b = 2
  def other = 3
  protected def prot = 4
  private def priv = 5
  def self.check_methods = instance_methods.find_all { |m| m =~ /\Acheck_/ }.sort
end
class Sub < Engine
  @@own = 1
  def up = 1
  def drop
    @x = 1
    @y = 2
    [remove_instance_variable(:@x), instance_variable_defined?(:@x), instance_variable_get(:@y)]
  end
end
class Plain; end
r = []
r << Engine.matcher << Plain.class_variable_defined?(:@@matcher) << Engine.class_variable_get("@@matcher")
r << Plain.class_variable_set(:@@n, 5) << Plain.class_variable_get(:@@n) << Plain.class_variables
r << Sub.class_variables << Sub.class_variables(false) << Engine.class_variables
r << Engine.check_methods << Engine.instance_methods(false).sort << Engine.public_instance_methods(false).sort
r << Sub.instance_methods(false) << Sub.instance_methods.include?(:check_a) << Sub.instance_methods.include?(:priv)
r << Sub.new.drop
r << Plain.const_set(:Limit, 10) << Plain::Limit << Plain.const_set("Name", "n") << Plain::Name
k = Object.const_set(:Made, Class.new)
r << k.name << Made.equal?(k)
r
