# Float locals that blocks set from an operator's result (pvf_all): the slot holds a private box that such a SETUPVAR
# writes in place, and every read that copies the value out makes it an ordinary Float first.
def sums(xs)
  s = 0.0
  before = s
  xs.each { |x| s += x * 1.5 }
  m = 0.0
  xs.each_with_index { |x, i| m = m + x * i }
  [s, m, before, before.equal?(s)]
end

# the block copies the local out between the sets: each copy keeps its value
def seen(xs)
  s = 0.0
  out = []
  xs.each do |x|
    s += x * 2.0
    out << s
  end
  out << s
  [out, out[-1].equal?(s), out[0].equal?(out[1])]
end

# the method reads the local between the block's runs
def between(n)
  s = 0.5
  got = []
  n.times do |i|
    s += i * 0.25
    got << s if i.odd?
  end
  t = s
  3.times { s = s * 2.0 }
  [got, t, s, t.equal?(s)]
end

# an operator's slow path meets the local's box
def coerced
  s = 1.5
  e = begin
    [1, 2].each { |x| s = s * x + "k" }
  rescue TypeError => err
    err.class
  end
  [1, 2].each { |x| s += x * 1.0 }
  [s, e]
end

# nested blocks, depth 2 (the home's local) and depth 3
def nested(xs, ys)
  s = 0.0
  xs.each { |x| ys.each { |y| s += x * y } }
  t = 0.0
  xs.each { |x| ys.each { |y| [1].each { |z| t += x * y * z } } }
  [s, t]
end

# a proc and a lambda called outside the inline loops: their values are the local's object
def procs
  s = 0.0
  pr = lambda { |x| s += x * 2.0 }
  [1.0, 2.0].each(&pr)
  r = pr.call(1.5)
  l = ->(x) { s += x * 0.5 }
  v = l.(2.0)
  w = l.call(3.0)
  [s, r, v, w, v.equal?(w), w.equal?(s)]
end

# map and select keep the block's value
def mapped(xs)
  s = 0.0
  ys = xs.map { |x| s += x * 2.0 }
  zs = xs.select { |x| (s += x * 1.0) > 3.0 }
  [ys, zs, s, ys[-1].equal?(ys[-2])]
end

# Integers, mixed, and a break
def mixed
  a = 0
  [1, 2, 3].each { |x| a += x * 2 }
  b = 0
  [1, 2.5, 3].each { |x| b += x * 2 }
  c = 0.0
  r = [1.0, 2.0, 3.0, 4.0].each do |x|
    c += x * 3.0
    break c if c > 5.0
  end
  d = nil
  e = (begin; [1].each { |x| d += x * 1.0 }; rescue NoMethodError; :nm; end)
  [a, b, c, r, e]
end

def loops
  s = 0.0
  1.upto(4) { |i| s += i * 0.5 }
  4.downto(1) { |i| s -= i / 4.0 }
  {a: 1.5, b: 2.5}.each { |k, v| s += v * 2 }
  [[1, 2.0]].each_with_object([]) { |(i, f), acc| s += f * i; acc << s }
  1.step(3, 1) { |i| s += i * 1.0 }
  s
end

s = 0.0
[1.5, 2.5].each { |x| s += x * x }
main_s = s
r = []
r << sums([1.0, 2.0, 3.0]) << seen([1.0, 2.0]) << between(5) << coerced << nested([1.0, 2.0], [3.0, 0.5])
r << procs << mapped([1.0, 2.0, 3.0]) << mixed << loops << main_s
r
