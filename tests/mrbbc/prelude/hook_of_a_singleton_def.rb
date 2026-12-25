# A method defined in a class_eval of a singleton class is a singleton method of the class: singleton_method_added runs, not the class's own
# method_added (ActiveSupport::CurrentAttributes defines a delegator that way in its method_added)
# (ActiveSupport's Kernel#class_eval: a program that defines the name dispatches the call)
module Kernel
  def class_eval(...) = singleton_class.class_eval(...)
end

class Current
  class << self
    def method_added(name)
      super
      return if singleton_class.method_defined?(name)
      puts "added #{name}"
      singleton_class.class_eval { def delegated = :delegated }
      sc = singleton_class
      sc.class_eval do
        def twice = [delegated, self]
      end
    end

    def singleton_method_added(name)
      super
      puts "singleton #{name}"
    end
  end

  def user = 1
end

p Current.delegated, Current.twice, Current.new.user
p Current.instance_methods(false), Current.singleton_methods.sort
Current.singleton_class.class_eval { attr_accessor :level }
Current.level = 3
p Current.level
Current.singleton_class.class_eval { define_method(:made) { level } }
p Current.made
Current.singleton_class.class_eval { alias_method :made_too, :made }
p Current.made_too
class Current
  singleton_class.class_eval { def inside = :inside }
end
p Current.inside

# (several methods in a block outside of any method: their rows are static data)
UNIT = lambda {
  Current.singleton_class.class_eval {
    def unit_a = 1
    def unit_b = 2
    def unit_c = 3
    def unit_d = 4
  }
}
UNIT.call
p Current.unit_a + Current.unit_d, Current.instance_methods(false)

o = Object.new
o.class_eval { def of_one = :one }
p o.of_one, o.singleton_methods
