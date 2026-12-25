# frozen_string_literal: true

# instance_method(:initialize) of a class that defines none: the core's (net/protocol asks for TCPSocket's parameters)
require 'socket'
class Plain; end
class Own
  def initialize(a, b: 1) = @a = a
end
[TCPSocket, String, Array, Hash, Struct, Exception, Own, Plain, Object, Integer, Range, Data].each do |c|
  m = c.instance_method(:initialize)
  p [c, m.name, m.arity, m.parameters]
end
[String, Plain, TCPSocket].each do |c|
  c.public_instance_method(:initialize)
rescue NameError => e
  p e.class
end
p Socket.method(:tcp).parameters.include?([:key, :open_timeout])
begin
  Comparable.instance_method(:initialize)
rescue NameError => e
  p e.message
end
