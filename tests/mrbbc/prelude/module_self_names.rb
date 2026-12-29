# a class's bare calls of Module's reflection methods in a program where another class has methods of the names
# no-const-final
class Base
  @@count = 3
  X = 1
  def one = 1
  class << self
    def all = [const_get(:X), const_defined?(:X), constants, ancestors.first, superclass, method_defined?(:one), instance_method(:one).name, instance_methods(false), class_variable_get(:@@count), class_variable_defined?(:@@count)]
    def set
      const_set(:Y, 5)
      class_variable_set(:@@count, 4)
      remove_const(:X)
    end
  end
end
class Fake
  %w[].each { }
  def const_get(*) = :fake
  def const_defined?(*) = :fake
  def const_set(*) = :fake
  def constants = :fake
  def ancestors = :fake
  def superclass = :fake
  def method_defined?(*) = :fake
  def instance_method(*) = :fake
  def instance_methods(*) = :fake
  def class_variable_get(*) = :fake
  def class_variable_set(*) = :fake
  def class_variable_defined?(*) = :fake
  def remove_const(*) = :fake
  def all = [const_get(:X), const_defined?(:X), const_set(:A, 1), constants, ancestors, superclass, method_defined?(:one), instance_method(:one), instance_methods(false), class_variable_get(:@@count), class_variable_set(1, 2), class_variable_defined?(:@@count), remove_const(1)]
end
p Base.all, Base.set, Base::Y, Base.constants, Base.class_variable_get(:@@count), Fake.new.all
