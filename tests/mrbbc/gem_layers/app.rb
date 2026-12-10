# mrbgem layers (tests/bc2cpp/mrbbc_gem_layers.rb): builtins of mruby-string-ext, mruby-array-ext, mruby-hash-ext,
# mruby-enum-ext, mruby-compar-ext, mruby-sprintf, mruby-math, mruby-pack, mruby-encoding and mruby-time, called with a
# receiver, with self, through send, and as constants (send itself is mruby-metaprog's); a program's own definition of a
# removed builtin; and builtins of the core, which no gem takes away.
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
try("String#%") { "%03d" % 5 }
try("String#tr") { "hello".tr("el", "ip") }
try("String#squeeze") { "aaabbb".squeeze }
try("String#codepoints") { "ab".codepoints }
try("Array#pack") { [65, 66].pack("C*") }
try("String#unpack1") { "AB".unpack1("C") }
try("Array#fill") { [1, 2].fill(0) }
try("Hash#invert") { { a: 1 }.invert }
try("Hash#transform_values") { { a: 1 }.transform_values { |v| v + 1 } }
try("String#encode") { "abc".encode("US-ASCII") }
try("Array#sort") { [3, 1].sort }
try("String#upcase") { "a".upcase }

class String
  def swapcase
    "own swapcase"
  end
end
try("own String#swapcase") { "abc".swapcase }
