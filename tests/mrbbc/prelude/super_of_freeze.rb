# super in a program's own freeze is Kernel#freeze (delegate.rb's Delegator#freeze)
class Point
  attr_accessor :parts
  def initialize = @parts = [+"a"]
  def freeze
    @parts.freeze
    super
  end
end

class Named < Point
  def freeze = super()
end

module Loud
  def freeze
    puts "freezing"
    super
  end
end

class Words < Array
  include Loud
  def freeze
    each(&:freeze)
    super
  end
end

[Point.new, Named.new].each do |point|
  p point.freeze.equal?(point), point.frozen?, point.parts.frozen?
  begin
    point.parts = 1
  rescue FrozenError
    puts "frozen"
  end
end
words = Words.new([+"x", +"y"])
p words.freeze.equal?(words), words.frozen?, words.first.frozen?
