# --compact: a block's entry is mrbbc_block_enter_bind4, which binds a yield of exactly the required parameters itself. The
# other yields go through mrbbc_bind: fewer or more arguments, one Array spread over two parameters, an optional or a rest
# parameter, a block without parameters given some, and a block with many locals.
def y0 = yield
def y1(a) = yield(a)
def y2(a, b) = yield(a, b)
def y3(a, b, c) = yield(a, b, c)
out = []
3.times do |i|
  out << y1(i) { |a| a + 1 }
  out << y2(i, 2) { |a, b| a * b }
  out << y3(i, 2, 3) { |a, b, c| [c, b, a] }
  out << y1([i, 5]) { |a, b| [b, a] }
  out << y1(i) { |a, b| [a, b] }
  out << y3(i, 2, 3) { |a, b| [a, b] }
  out << y2(i, 2) { |a, b = 7, c = 8| [a, b, c] }
  out << y1(i) { |a, *r| [a, r] }
  out << y3(i, 2, 3) { |a, *r| [a, r] }
  out << y2(i, 2) { 4 }
  out << y0 { |a| a }
  out << y1(i) { |a|
    p1 = a + 1
    p2 = p1 * 2
    p3 = [p1, p2]
    p4 = p3.map { |v| v + a }
    p5 = p4.size
    p6 = "#{p5}"
    [p1, p2, p3, p4, p5, p6]
  }
end
out << [[1, 2], [3, 4]].map { |a, b| a + b }
out << [[1, [2, 3]]].map { |a, (b, c)| a + b + c }
out << { 1 => 2 }.map { |k, v| k + v }
out
