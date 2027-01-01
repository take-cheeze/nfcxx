# CONST_NARROW with final constants (the default): a const_set can only add one, which may come before the constant a read found
# before (an inner scope's before the top level's, a subclass's before its superclass's, an included module's). Those names stay
# lookups.
NAME = :top
CONF = "top"
OTHER = 1

module Scope
  def self.name_of = NAME
  def self.other = OTHER
end

class Parent
  CONF = "parent"
end
class Child < Parent
  def conf = CONF
end

module Mixed; end
class User
  include Mixed
  def conf = CONF
end

def snap = [Scope.name_of, Scope.other, Child.new.conf, User.new.conf, NAME, CONF, OTHER]

r = [snap]
Scope.const_set(:NAME, :inner)
Child.const_set(:CONF, "child")
Mixed.const_set("CONF", "mixed")
r << snap
r
