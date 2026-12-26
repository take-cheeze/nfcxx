# attr_* under a computed name (ActiveSupport's attr_internal), and a computed send to an accessor whose name is known only at run time
class Module
  def attr_internal_reader(*attrs) = attrs.each { |a| defi(a, :reader) }
  def attr_internal_writer(*attrs) = attrs.each { |a| defi(a, :writer) }
  private def defi(name, type)
    internal = "_#{name}"
    public_send("attr_#{type}", internal)
    name, internal = "#{name}=", "#{internal}=" if type == :writer
    alias_method name, internal
    remove_method internal
  end
end
class K
  attr_internal_reader :foo, :bar
  attr_internal_writer :foo
  def initialize = @_bar = 2
end
k = K.new
k.foo = 5
p k.foo, k.bar, k.respond_to?(:_foo), k.respond_to?(:foo=)
p K.public_send("attr_#{:accessor}", :zed)
k.zed = 4
p k.zed
begin
  5.public_send("attr_#{:reader}", :zed)
rescue NoMethodError => e
  p e.class
end
class Prov
  def initialize(params = {})
    params.each { |key, value| public_send "#{key}=", value }
  end
  def self.names = %i[authenticator title]
  attr_accessor(*names)
end
a = Prov.new(authenticator: 1, title: "x")
p a.authenticator, a.title
