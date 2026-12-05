# alias_method in a class << self body copies the singleton method visible when it runs: a later def of the original name
# does not change the alias, and an alias of an inherited class method copies the superclass's.
class Base
  def self.greet = "base"
end

class Child < Base
  class << self
    alias_method :old_greet, :greet
    def greet = "child " + old_greet
    alias previous greet
    def greet = "again"
  end
end

[Child.greet, Child.old_greet, Child.previous, Base.greet]
