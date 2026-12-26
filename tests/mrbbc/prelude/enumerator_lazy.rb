# Enumerator::Lazy: each stage's name in inspect, its values, and no more of the source than the result needs
def show(n)
  value = yield
  # (each_with_index is each_with_index(0) in the inspect of Ruby 4.0.10 and later)
  text = value.inspect.gsub("each_with_index(0)", "each_with_index")
  puts "#{n}: #{value.is_a?(Enumerator::Lazy) ? "#{text} => #{value.first(5).inspect}" : text}"
rescue StandardError => e
  puts "#{n}: #{e.class}: #{e.message}"
end

z = (1..4).lazy
show(1) { z.map { |x| x + 1 } }
show(2) { z.collect { |x| x + 1 } }
show(3) { z.select(&:even?) }
show(4) { z.filter(&:even?) }
show(5) { z.find_all(&:even?) }
show(6) { z.reject(&:even?) }
show(7) { z.filter_map { |x| x * 2 if x > 2 } }
show(8) { z.flat_map { |x| [x, x] } }
show(9) { z.collect_concat { |x| [x, [x]] } }
show(10) { z.flat_map { |x| x } }
show(11) { z.take(2) }
show(12) { z.drop(2) }
show(13) { z.take_while { |x| x < 3 } }
show(14) { z.drop_while { |x| x < 3 } }
show(15) { z.uniq }
show(16) { z.uniq { |x| x % 2 } }
show(17) { z.zip([7, 8]) }
show(18) { z.zip([7, 8], 5..9) }
show(19) { z.grep(2..3) }
show(20) { z.grep(2..3) { |x| x * 10 } }
show(21) { z.grep_v(2..3) }
show(22) { z.grep_v(2..3) { |x| x * 10 } }
show(23) { [1, nil, 2].lazy.compact }
show(24) { z.with_index }
show(25) { z.with_index(3) }
show(26) { z.each_with_index }
show(27) { z.each_with_index { |x, i| x } }
show(28) { seen = []; [z.with_index { |x, i| seen << [x, i] }.map { |x| x }.first(2), seen] }
show(29) { z.map { |x| x }.with_index.map { |x, i| x * i } }
show(30) { z.eager }
show(31) { z.map { |x| x * 2 }.eager }
show(32) { z.lazy.equal?(z) }
show(33) { z.map { |x| x }.lazy }
show(34) { z.force }
show(35) { z.to_a }
show(36) { z.first }
show(37) { z.first(2) }
show(38) { z.include?(3) }
show(39) { (1..).lazy.map { |x| x * 2 }.include?(8) }
show(40) { (1..Float::INFINITY).lazy.map { |x| x * 2 }.select { |x| x % 3 == 0 }.reject(&:odd?).first(3) }
show(41) { z.each_slice(2) }
show(42) { z.each_cons(2) }
show(48) { z.size }
show(49) { z.map { |x| x }.size }
show(50) { z.select { |x| x }.size }
show(51) { [z.sum, z.reduce(:+), z.inject { |a, b| a * b }, z.count, z.min, z.max, z.sort, z.to_set] }
show(52) { [z.any? { |x| x > 3 }, z.all?(Integer), z.none?, z.find { |x| x > 2 }, z.each_with_object([]) { |x, a| a << x }] }
show(53) { z.group_by(&:odd?) }
show(54) { z.partition(&:odd?) }
show(55) { z.each_entry.to_a }
show(58) { e = z.map { |x| x * 2 }; [e.next, e.next, e.peek, (e.rewind; e.next)] }
show(59) { z.tally }
show(60) { z.map }
show(61) { z.select }
show(62) { ("a".."e").lazy.map(&:upcase) }
show(63) { {a: 1, b: 2}.lazy.map { |k, v| [k, v] } }
show(64) { {a: 1, b: 2}.lazy.select { |k, v| v > 1 } }
show(65) { {a: 1, b: 2}.lazy.filter_map { |k, v| k if v > 1 } }
show(66) { Struct.new(:a, :b).new(1, 2).lazy.map { |x| x }.to_a }
class Tree; include Enumerable; def each; yield 1; yield 2; yield 3; self; end; end
show(67) { Tree.new.lazy.map { |x| x * 3 }.to_a }
show(68) { Set[1, 2].lazy }
show(69) { z.take(0) }
show(70) { z.take(2).map { |x| x }.first }
show(72) { [4, 5].lazy.zip([1].lazy) }
show(73) { z.is_a?(Enumerator) }
show(74) { [z.class, z.class.ancestors.include?(Enumerable), Enumerator::Lazy.superclass] }
show(76) { (1..3).each_entry.lazy }
show(77) { z.sort_by { |x| -x } }
show(78) { z.min_by { |x| -x } }
show(79) { z.each { |x| x } }
show(80) { (1..20).lazy.select(&:even?).map { |x| x * x }.reject { |x| x % 3 == 0 }.first(3) }
show(81) { log = []; (1..3).lazy.map { |x| log << x; x }.flat_map { |x| [x] * x }.first(2); log }
show(82) { z.each_with_index.map { |x, i| [i, x] } }
show(83) { z.each_with_index.to_a }
show(84) { z.zip(z) }
show(85) { z.eager.map { |x| x + 1 } }
show(86) { [3,1].lazy.map { |x| x }.sort }
show(87) { z.with_index.to_a }
show(88) { z.lazy.eager.class }
show(89) { z.reduce(1) { |a, b| a + b } }
show(91) { [z.chunk_while { |a, b| b != 3 }.to_a, z.slice_when { |a, b| b == 3 }.first(1), z.slice_before { |a| a == 3 }.to_a] }
show(92) { [z.slice_after { |a| a == 3 }.to_a, z.chunk { |a| a > 2 }.to_a, (1..).lazy.chunk_while { |a, b| b % 4 != 0 }.first(2)] }
show(93) { Enumerator::Lazy.new([1, 2, 3]) { |out, v| out << v * 10 if v.odd? }.map { |x| x + 1 }.to_a }
class Counting
  include Enumerable
  attr_reader :given

  def each
    @given = 0
    loop { yield @given += 1 }
  end
end
show(94) { c = Counting.new; [c.lazy.map { |x| x * 2 }.reject { |x| x % 3 == 0 }.first(3), c.given] }
show(95) { [(1..).lazy.filter(&:even?).first(2), (1..).lazy.grep(3..5).first(2), (1..).lazy.flat_map { |x| [x, x] }.uniq.first(3), (1..).lazy.zip(4..).first(2)] }
class Enumerator::Lazy
  def twice = map { |x| x * 2 }
end
show(96) { (1..).lazy.twice.first(2) }
