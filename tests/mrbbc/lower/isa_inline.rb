# ISA_INLINE: is_a? and kind_of? of the core Array, String and Hash are decided inline for the common receivers
# (an Array, String or Hash, of a program subclass too, and a small Integer); every other receiver asks the runtime.
class Stack < Array; end
class Name < String; end
class Table < Hash; end
P = Struct.new(:a)
class Plain; end
vals = [[], [1], "", "s", {}, { a: 1 }, 0, -7, 2**70, 1.5, :sym, nil, true, false, 1..2,
        Stack.new, Name.new("n"), Table.new, P.new(1), Plain.new, Array, String, ->(x) { x }]
r = []
vals.each do |v|
  r << [v.is_a?(Array), v.is_a?(String), v.is_a?(Hash), v.kind_of?(Array), v.kind_of?(String), v.kind_of?(Hash)]
end
# the same tests through a class in a local (no constant read before the send): the runtime's answers
[Array, String, Hash].each { |c| r << vals.map { |v| v.is_a?(c) } }
# the result register is the receiver's: a test in a condition and a chain of tests
count = 0
vals.each { |v| count += 1 if v.is_a?(Array) || v.is_a?(String) }
x = vals[1]
r << count << (x.is_a?(Array) && x[0].is_a?(String)) << (x.is_a?(Array) && !x.is_a?(Hash))
r
