# Array#sort past the size where an insertion sort does, and Integers that differ only past a Float's 53 bits
rows = (0...3000).map { |i| (i * 7919) % 3001 }
class Weight
  attr_reader :w, :n
  def initialize(w, n)
    @w = w
    @n = n
  end
  def <=>(other) = w <=> other.w
end
stable = (0...200).map { |i| Weight.new(i * 7 % 5, i) }.sort
failed = begin
  ([1] * 20 + ["a"]).sort
rescue ArgumentError => e
  e.class.to_s
end
class Odd
  def <=>(_other) = raise("no order")
end
left = begin
  Array.new(30) { Odd.new }.sort
rescue RuntimeError => e
  e.message
end
[rows.sort == (0..3000).to_a - [rows.max + 1, 3001 - 7919 % 3001], rows.sort.each_cons(2).all? { |a, b| a < b }, rows.sort.size,
 [2**60 + 1, 2**60, 2**60 + 3, 1.5, 2**60 + 2].sort, (0...300).map { |i| (i * 37 % 300).to_s }.sort.first(4),
 (0...50).map { |i| [i % 3, -i] }.sort.first(3), (0...40).map { |i| :"s#{i * 11 % 40}" }.sort.last(2),
 (0...40).map { |i| i.even? ? i / 4.0 : 40 - i }.sort.first(5),
 stable.map(&:w).tally.values.uniq, stable.each_cons(2).all? { |a, b| a.w < b.w || (a.w == b.w && a.n < b.n) }, failed, left,
 { b: 1, a: 2 }.sort, [].sort, [3].sort, rows.first(9).sort!]
