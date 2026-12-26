# JUMP_THREAD and CMP_DIRECT: conditions made of comparisons, whose operands and booleans nothing else reads. Two small
# integers are compared where they are; everything else (Floats, Bignums, nil, objects with operators of their own) takes
# the ordinary path, and a boolean or an operand that is read later is still stored.
class Ver
  attr_reader :n
  def initialize(n) = @n = n
  def <(o) = (puts "< #{n}"; n < (o.is_a?(Ver) ? o.n : o))
  def >=(o) = (puts ">= #{n}"; n >= (o.is_a?(Ver) ? o.n : o))
  def <=(o) = (puts "<= #{n}"; n <= (o.is_a?(Ver) ? o.n : o))
  def ==(o) = (puts "== #{n}"; n == (o.is_a?(Ver) ? o.n : o))
end

def space?(c)
  (c >= 9 && c <= 13) || (c >= 28 && c <= 32) || c == 0x85 || c == 0xa0
end

def kind(c)
  if c >= 48 && c <= 57 then :digit
  elsif (c >= 65 && c <= 90) || (c >= 97 && c <= 122) || c == 95 then :word
  elsif !(c >= 0 && c < 128) then :high
  else :other
  end
end

def between(a, x, b)
  return :low if x < a
  return :high unless x <= b
  a == b ? :only : :in
end

def value(a, b) = (a < b && b < 100) || a == 7
def value_or(a, b) = a > b || b == 0 || nil
def not_and(a, b) = !(a < b && b > 3)

def words(s)
  out = []
  i = 0
  n = s.bytesize
  while i < n
    i += 1 while i < n && space?(s.getbyte(i))
    j = i
    j += 1 while j < n && !space?(s.getbyte(j))
    out << s.byteslice(i, j - i) if j > i
    i = j
  end
  out
end

p words("  ab cd\tef\n g ")
p [0, 8, 9, 13, 14, 27, 28, 32, 33, 0x85, 0xa0, 255].map { |c| space?(c) }
p [47, 48, 57, 58, 65, 90, 91, 95, 96, 97, 122, 123, 127, 128, -1].map { |c| kind(c) }

edges = [0, 1, -1, 2**29, 2**30 - 1, 2**30, -2**30, -2**30 - 1, 2**62 - 1, 2**62, -2**62, -2**62 - 1, 2**70 + 3, -2**70 - 3, 1.5, -0.0, 0.0, 1e30]
edges.each { |x| p [x, edges.map { |y| between(x, y, x) }, edges.map { |y| [value(x, y), value_or(x, y), not_and(x, y)] }] }
nan = 0.0 / 0.0
p between(nan, 1, 2), between(1, nan, 2), value(nan, 1), value_or(1, nan), not_and(nan, nan)

p space?(Ver.new(10)), space?(Ver.new(40)), kind(Ver.new(50))
p between(Ver.new(1), Ver.new(2), 3) rescue p $!.class
[nil, "a", :b, [1]].each do |x|
  begin
    p space?(x)
  rescue NoMethodError, ArgumentError => e
    p e.class
  end
  p((x == 1 || x == 2) ? :yes : :no)
end
p between("a", "b", "c"), between("b", "a", "c")

# a local the condition compares is set by a block, and a condition inside a protected body
def captured(n)
  hits = 0
  lim = n
  bump = -> { lim -= 1 }
  i = 0
  while i < lim && i < 50
    bump.call if i == 2 || i == 3
    hits += 1 if i > 1 && lim > i
    i += 1
  end
  [i, lim, hits]
end
p captured(6), captured(60), captured(6.5)

def guarded(a, b)
  begin
    return :first if a < b && b < 5
    raise "big" if a > 9 || b > 9
    :none
  rescue RuntimeError => e
    a == b || b == 10 ? e.message : :other
  ensure
    print a == 1 && b == 2 ? "." : "-"
  end
end
p guarded(1, 2), guarded(4, 4), guarded(10, 10), guarded(3, 10), guarded(10, 3)

# the result of a condition is a value too
def keep(a, b)
  t = a < b && b < 10
  u = a == b || a == 3
  v = (a > b or b)
  [t, u, v, (a < b) == (b > a)]
end
p keep(1, 2), keep(3, 1), keep(5, 5), keep(1, 20), keep(2.5, 3)

def loops(n)
  s = 0
  i = 0
  until i >= n || s > 40
    j = 0
    while j < i
      j += 1
      next if j == 2 || j == 4
      break if j > 6 && i > 7
      s += j
    end
    i += 1
  end
  [s, i]
end
p loops(5), loops(30), loops(0), loops(4.5)

# operands proved small, with the jump a place others jump to as well
def proved(x)
  a = 3
  b = 4
  out = []
  out << 1 if x || a < b
  out << 2 if x || b < a
  out << 3 if (x ? x > 1 : a == b)
  out << 4 unless (x ? x : a >= b)
  k = 0
  out << k while (k += 1) && (x.nil? || k < b) && k < 3
  out
end
p proved(nil), proved(2), proved(0), proved(1.5)
