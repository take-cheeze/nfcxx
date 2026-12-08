# mrbgem layers (tests/bc2cpp/mrbbc_gem_layers.rb): without mruby-math, the program defines a Math of its own (with the gem,
# reopening the core module is not lowered), and a dynamic send of a removed gem's method is NoMethodError.
module Math
  def self.twice(x)
    x * 2
  end
end
puts Math.twice(4)
name = [:swapcase].first
begin
  puts "abc".public_send(name)
rescue NoMethodError => e
  puts "NoMethodError: #{e.message}"
end
