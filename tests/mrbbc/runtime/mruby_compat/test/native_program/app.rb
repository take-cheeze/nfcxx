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
# Holder (driver.cpp) marks an Array by reading it in its mark callback: an Array whose Float items the lowered code
# stored unboxed keeps them unboxed through the collection, and they read the same after it
def fill(n)
  a = [0.0, 0.0, 0.0, 7]
  i = 0
  while i < 3
    a[i] = n * 1.5
    n += 1.0
    i += 1
  end
  a
end
h = nil
held = fill(2.0)
h = Holder.new(held)
h.collect
junk = []
40.times { |i| junk << "s#{i}" * 4 << [i * 0.5] }
h.collect
puts h.marked
puts held[0] + held[1] + held[2]
puts held.inspect
# a native Marshal (mruby-marshal's) comes before the runtime's, which takes plain data only
puts Marshal.dump(Counter.new(8))
puts Marshal.load("9").value
