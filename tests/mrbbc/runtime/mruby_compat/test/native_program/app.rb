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
