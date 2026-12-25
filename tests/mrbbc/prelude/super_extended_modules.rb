# frozen_string_literal: true

# super along a singleton class: modules extended by a class, its superclass and an object, a class's own singleton method above
# the modules it extends, a prepended one, and a module extended at two levels
module A
  def f = [:a]
  def class_hook = [:a_hook]
end
module B
  def f = [:b] + super
end
module C
  include B
  def f = [:c] + super
end
class X
  extend A
  extend B
end
class Y < X
  extend C
  def self.f = [:y] + super
end
class Z < Y
  extend A
  def self.f = [:z] + super
end
module P
  def f = [:p] + super
end
class Q < Z
  class << self
    prepend P
    def f = [:q] + super
  end
end
p X.f, Y.f, Z.f, Q.f
o = Object.new
o.extend A
o.extend B, P
def o.f = [:o] + super
p o.f
class W
  def f = [:w]
end
w = W.new
w.extend P
p w.f
def w.f = [:single] + super
p w.f
class Object
  def g = [:object]
end
module G
  def g = [:g] + super
end
class V
  extend G
  def self.g = [:v] + super
end
p V.g
module N
  def nothing = super
end
V.extend N
begin
  V.nothing
rescue NoMethodError => e
  p e.class
end
p Q.singleton_class.include?(P), X.singleton_class.include?(P), Q.singleton_class.include?(B), o.singleton_class.include?(A),
  X.singleton_class.include?(Kernel)
[X, 3].each do |v|
  X.singleton_class.include?(v)
rescue TypeError => e
  p e.message
end
