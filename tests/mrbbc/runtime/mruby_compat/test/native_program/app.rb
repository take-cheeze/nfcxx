# The program side of the native gem test: Counter is defined natively (driver.cpp), before this runs.
c = Counter.new(5, 2)
c.add(3)
puts c.value
puts Counter.new(1).value

class Counter
  def exercise
    add(4)
    [value, visit { |n| n + 1 }, visit { break 42 }]
  end

  def forward(&block)
    visit(&block)
  end
end

class RubyCounter
  def initialize
    @base = 99
  end

  def value
    99
  end

  def exercise
    value
  end
end

puts c.exercise
puts c.forward { |n| n * 2 }
puts RubyCounter.new.exercise
# a second program initialize: under --mrbbc-shared-dispatch, new dispatches through the shared dispatcher, which runs the
# native initialize itself
class Pair
  def initialize(a)
    @a = a
  end
end
puts Pair.new(1).nil?
puts Counter.new(7).value
