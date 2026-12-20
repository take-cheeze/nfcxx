# public_instance_methods and instance_methods of a core class the builtin-parameter table covers (Time): its own public methods,
# with inherit the Comparable, Object, Kernel and BasicObject ones too, and a method the program adds to the class. delegate.rb's
# DelegateClass(::Time), which ActiveRecord::Type::Time inherits, reads them (CRuby 3.3's run).
class Time
  def program_added = :added
end
own = Time.public_instance_methods(false)
all = Time.public_instance_methods
r = [own.include?(:strftime), own.include?(:program_added), own.include?(:between?), own.include?(:object_id)]
r << all.include?(:strftime) << all.include?(:between?) << all.include?(:object_id) << all.include?(:__send__)
r << all.include?(:program_added) << all.size - all.uniq.size << Time.instance_methods.include?(:+)
r << (Time.public_instance_methods - [:to_s, :inspect]).include?(:to_s) << Time.protected_instance_methods
r
