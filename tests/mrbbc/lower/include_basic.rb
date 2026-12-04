module Greet
  GREETING = "hi"
  def greet
    "#{GREETING} #{name}"
  end

  def who
    "greet-who"
  end

  def tag
    "G(" + super + ")"
  end
end

module Loud
  def greet
    super.upcase + "!"
  end
end

class Base
  def tag
    "base"
  end

  def who
    "base-who"
  end
end

class Person < Base
  include Greet
  def initialize(n)
    @n = n
  end

  def name
    @n
  end

  def tag
    "P:" + super
  end
end

class Shouter < Person
  include Loud
end

p1 = Person.new("ann")
s = Shouter.new("bob")
r = []
r << p1.greet << p1.who << p1.tag
r << s.greet << s.tag
r << p1.is_a?(Greet) << s.kind_of?(Loud) << p1.is_a?(Loud) << (Greet === s)
r << Person.include?(Greet) << Shouter.include?(Greet) << Person.include?(Loud)
r << s.instance_of?(Shouter) << s.instance_of?(Person) << p1.instance_of?(Person)
r << Shouter.ancestors
r << s.respond_to?(:greet)
r
