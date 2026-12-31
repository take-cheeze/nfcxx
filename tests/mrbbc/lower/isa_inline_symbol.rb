# ISA_INLINE: a Symbol is of Symbol alone, decided inline as a small Integer is of Integer: x.is_a?(Symbol), kind_of?,
# Symbol === x and a `when Symbol`, and the tests of the other core classes and of a program class for a Symbol receiver
# (the s-expression code asks `x.is_a?(Integer)` of Symbols and Integers alike).
class Stack < Array; end
class Plain; end
P = Struct.new(:a)
vals = [:sym, :"with space", :+, "s".to_sym, 0, -7, 2**70, 1.5, "s", [], {}, nil, true, false, 1..2,
        Stack.new, Plain.new, P.new(1), Symbol, Integer, ->(x) { x }]
r = []
vals.each do |v|
  r << [v.is_a?(Symbol), v.kind_of?(Symbol), v.is_a?(Integer), v.kind_of?(Integer), v.is_a?(String), v.is_a?(Array),
        v.is_a?(Hash), v.is_a?(Plain), v.is_a?(P), Symbol === v, Integer === v, Plain === v]
end
kinds = vals.map do |v|
  case v
  when Symbol then 1
  when Integer then 2
  when String then 3
  when Plain then 4
  else 0
  end
end
# the same tests through a class in a local (no constant read before the send): the runtime's answers
[Symbol, Integer, Plain].each { |c| r << vals.map { |v| v.is_a?(c) } }
# the result register is the receiver's: a test in a condition and a chain of tests
count = 0
vals.each { |v| count += 1 if v.is_a?(Symbol) || v.is_a?(Integer) }
x = vals[0]
[r, kinds, count, x.is_a?(Symbol) && !x.is_a?(Integer), (x.is_a?(Integer) ? 1 : x.is_a?(Symbol) ? 2 : 3)]
