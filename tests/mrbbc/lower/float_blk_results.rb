# Float block results of the inline loops (sum, inject, map) and Float readers of plain methods
class Acc
  def initialize(v); @v = v; end
  def +(o) = Acc.new(@v + o * 2.0)
  def v = @v
end

class Pt
  def initialize(x, y); @x = x; @y = y; end
  def x = @x
  def y = @y
  def norm2 = x * x + y * y
  def move(d); @x = @x + d; @y = @y * 0.5; self; end
end

def sums(xs)
  r = []
  r << xs.sum { |x| x * 1.5 }
  r << xs.sum { |x| x > 2 ? x * 0.5 : x.to_i }       # Floats and Integers
  r << xs.sum { |x| x.to_i }                          # Integers only
  r << [].sum { |x| x * 2.0 }
  r << (1..4).sum { |i| i / 2.0 }
  r << { a: 1.5, b: 2.5 }.sum { |k, v| v * 2.0 }
  r << xs.sum { |x| next 0.25 if x < 1; x * 3.0 }
  r << xs.sum { |x| break -1.0 if x > 3; x + 0.5 }
  big = [10**20, 1].sum { |x| x }
  r << big
  r << [10**20].sum { |x| x * 1.0 } + 1.0
  r
end

def injects(xs)
  r = []
  r << xs.inject(0.0) { |s, x| s + x * 1.5 }
  r << xs.inject { |s, x| s + x }
  r << xs.inject(1) { |s, x| s * x }
  r << xs.inject(0) { |s, x| x > 2 ? s + x : s }
  r << xs.inject("") { |s, x| s + x.to_s }
  r << [].inject(0.5) { |s, x| s + x }
  r << [2.0].inject { |s, x| s + x }
  r << (1..5).inject(0.0) { |s, i| s + i * 0.1 }
  r << { a: 1.0, b: 2.0 }.inject(0.0) { |s, (k, v)| s + v }
  r << xs.inject(Acc.new(0.0)) { |s, x| s + x }.v
  seen = []
  r << xs.inject(0.0) { |s, x| seen << s; s * 2.0 + x }
  r << seen
  same = []
  xs.inject(0.0) { |s, x| a = s; same << a.equal?(s); s + x }
  r << same
  r << xs.inject(0.0) { |s, x| s.nil? ? 0 : s + x }
  r << xs.inject(0.0) { |s, x| break s if x > 2; s + x * 2.0 }
  r << xs.inject(0.0) { |s, x| next s if x < 2; s + x }
  f = 0.0
  r << xs.inject(0.0) { |s, x| [1].each { f += s }; s + x }
  r << f
  r << xs.inject(0.0) { |s, x| s + (x > 2 ? x.to_i : x) }
  begin
    xs.inject(0.0) { |s, x| x > 2 ? s + nil : s + x }
  rescue => e
    r << e.class
  end
  r
end

def maps(xs)
  r = []
  ys = xs.map { |x| x * 2.0 }
  r << ys
  r << ys[1] + ys[2]
  r << ys[0].equal?(ys[0])
  a = ys[3]
  r << a.equal?(ys[3])
  ys[1] = ys[1] * 10.0
  r << ys
  r << ys.sum { |y| y }
  r << ys.map { |y| y + 1 }
  r << xs.map { |x| x > 1 ? x * 2.0 : x.to_s }
  r << (1..3).map { |i| i * 0.5 }
  r << { a: 1.0 }.map { |k, v| v / 4.0 }
  zs = xs.map { |x| x / 4.0 }
  r << zs.inspect
  r << zs.sort.reverse
  zs << 7.5
  r << zs
  r << zs.frozen?
  ws = xs.map { |x| x - 1.0 }
  r << ws.each_with_index.map { |w, i| w * i }
  r << ws.min
  ws2 = xs.map { |x| x * x }
  r << ws2.index(4.0)
  r << ws2.include?(9.0)
  r << ws2.dup
  r << ws2.hash.is_a?(Integer)
  r << (ws2 == [0.25, 1.0, 4.0, 9.0, 16.0][0, ws2.size])
  r << xs.map { |x| break [x] if x > 2; x * 2.0 }
  r << xs.map { |x| x * 1.0 }.map { |x| x + 1.0 }
  r << xs.map { |x| x * 2.0 }.inject { |s, x| s + x }
  r
end

def readers
  pt = Pt.new(3.0, 4.0)
  r = []
  r << pt.norm2
  r << pt.x + pt.y
  r << pt.x.equal?(pt.x)
  t = 0.0
  i = 0
  while i < 10
    pt.move(0.5)
    t += pt.x * 2.0 - pt.y
    i += 1
  end
  r << t
  r << pt.x
  q = Pt.new(1, 2)
  r << q.x + q.y
  r << q.norm2
  s = Pt.new("a", "b")
  r << s.x + s.y
  r
end

def copies(a, b)
  c = a * b
  d = c
  e = d
  i = 0
  while i < 3
    c = c + 1.0
    d = c
    i += 1
  end
  [c.equal?(d), d.equal?(c), e.equal?(e), [c, d, e]]
end

def news(n)
  w = Array.new(n, 0.0)
  r = [w[0].equal?(w[1])]
  e = 0
  while e < 3
    j = 0
    while j < n
      w[j] += 0.5 * j + w[j] * 0.25
      j += 1
    end
    e += 1
  end
  r << w
  r << w.map { |v| v * 2.0 }.inspect
  v = Array.new(2, 1.5)
  v[0] = v[0] * 2.0
  r << v << v[1].equal?(v[1])
  u = Array.new(3, 1)
  u[1] = u[1] * 2.5
  r << u
  f = Array.new(2, 0.5).freeze
  begin
    f[0] = f[1] * 2.0
  rescue => ex
    r << ex.class
  end
  r << f
  r
end

xs = [0.5, 1.5, 2.5, 3.5]
r = [sums(xs), injects(xs), maps(xs), readers, copies(1.5, 3.0), news(4)]
class Pt
  def x = 100.0
end
r << Pt.new(1.0, 2.0).norm2
r << Pt.new(1.0, 2.0).x * 2.0
r
