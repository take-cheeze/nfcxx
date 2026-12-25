# a core method that only the prelude has, called on self in class methods, class bodies and singleton classes; in a class
# whose instances lack it, NoMethodError
class Tie
  def self.subs = subclasses
  def self.subs2 = self.subclasses
  class << self
    def subs3 = subclasses.map { |c| c.name }
  end
  def subs4 = subclasses
end
class A < Tie; p subclasses; end
p Tie.subs, Tie.subs2, Tie.subs3
begin; Tie.new.subs4; rescue NameError => e; p e.name; end
