# mrbgem layers (tests/bc2cpp/mrbbc_gem_layers.rb): builtins of mruby-string-ext, mruby-array-ext, mruby-enum-ext,
# mruby-compar-ext, mruby-sprintf, mruby-math and mruby-time, called with a receiver, with self, through send, and as
# constants (send itself is mruby-metaprog's); a program's own definition of a removed builtin; and builtins of the core,
# which no gem takes away.
def try(label)
  puts "#{label}: #{yield.inspect}"
rescue NoMethodError => e
  puts "#{label}: NoMethodError: #{e.message}"
rescue NameError => e
  puts "#{label}: NameError: #{e.message}"
end

class Box
  def initialize(v)
    @v = v
  end

  def fmt
    format("%03d", @v)
  end

  def clamped
    @v.clamp(1, 5)
  end
end

try("String#each_char") { "abc".each_char { |c| c } }
try("Array#dig") { [1, [2, 3]].dig(1, 0) }
try("Enumerable#each_slice") { r = []; [1, 2, 3, 4].each_slice(2) { |s| r << s }; r }
try("Comparable#clamp") { Box.new(9).clamped }
try("Kernel#format") { format("%d", 7) }
try("Kernel#format in a method") { Box.new(3).fmt }
try("send(:swapcase)") { "abc".send(:swapcase) }
try("Math") { Math.sqrt(16) }
try("Time") { Time.now.class }
try("Array#sort") { [3, 1].sort }
try("String#upcase") { "a".upcase }

class String
  def swapcase
    "own swapcase"
  end
end
try("own String#swapcase") { "abc".swapcase }
