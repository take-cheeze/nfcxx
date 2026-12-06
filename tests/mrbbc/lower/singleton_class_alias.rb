# obj.singleton_class.alias_method(new, old) of names made at run time (lib/discourse_plugin_registry.rb's
# define_filtered_register, lib/plugin/instance.rb's extend_list_method): an alias among obj's singleton methods, its value
# the new name's Symbol (CRuby's); the send family reaches the new name
class Registry
  def self.items = [1, 2]
  def self.define_filtered(name)
    singleton_class.alias_method :"_raw_#{name}", :"#{name}"
    define_singleton_method(name) { public_send(:"_raw_#{name}").map { |x| x * 10 } }
  end
end
class Target
  def self.list = [:a]
end
def extend_list(klass, method)
  alias_name = "__original_#{method}__"
  [1].each { klass.singleton_class.alias_method(alias_name, method) }
  klass.define_singleton_method(method) { public_send(alias_name) | [:b] }
end
o = Object.new
def o.hi = :hi
r = o.singleton_class.alias_method(:hello, :hi)
Registry.define_filtered(:items)
extend_list(Target, :list)
[Registry.items, Registry.public_send(:_raw_items), Target.list, r, o.public_send(:hello), Target.__send__(:__original_list__)]
