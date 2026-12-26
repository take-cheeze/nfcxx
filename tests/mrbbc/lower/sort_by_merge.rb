# Array#sort_by is a merge sort: stable for every length around its runs, and the keys compare by their own <=> or <.
class Ver
  attr_reader :n
  def initialize(n)
    @n = n
  end

  def <(o)
    $calls += 1
    raise ArgumentError, "bad" if $bad && $calls > 20
    @n < o.n
  end

  def <=>(o)
    $calls += 1
    raise ArgumentError, "bad" if $bad && $calls > 20
    @n <=> o.n
  end
end
$calls = 0
$bad = false
out = []
[0, 1, 2, 7, 8, 9, 15, 16, 17, 31, 40, 100].each do |n|
  a = (0...n).map { |i| [(i * 37 + 11) % 7, i] }
  s = a.sort_by { |x| x[0] }
  ok = true
  (1...n).each do |i|
    p, q = s[i - 1], s[i]
    ok = false if p[0] > q[0] || (p[0] == q[0] && p[1] > q[1])
  end
  out << [n, s.size, ok]
end
b = (0...50).map { |i| (i * 17) % 50 }
out << (b.sort_by { |x| -x } == (0...50).map { |i| 49 - i })
out << b.sort_by { |x| x.to_f / 3 }.first(5)
out << %w[pear fig apple kiwi date plum lime nut grape melon].sort_by { |w| w }
out << b.sort_by { |x| [x % 3, -x] }.first(6)
out << b.sort_by { |x| Ver.new(x) }.first(4)
$bad = true
$calls = 0
begin
  b.sort_by { |x| Ver.new(x) }
rescue ArgumentError => e
  out << e.message
end
out << (0...3000).map { |i| (i * 7919) % 3001 }.sort_by { |x| x }.each_cons(2).all? { |x, y| x <= y }
out
