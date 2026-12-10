# A method whose map, select and reject loops keep its frame on the stack (iter_open_frame, CRuby's run: the pinned mruby's
# lazy is a gem it does not build). The other path gives the block to a Lazy, which keeps it: the closure reads and writes
# the frame while the method runs, and a heap copy of it once the method has returned or a raise has left it.
def lazy_map(src, k)
  base = 10
  l = src.map { |x| x * k + base }
  base = 100
  [l, l.first(2)]
end

def lazy_select(src)
  hits = 0
  l = src.select { |x| hits += 1; x.odd? }
  r = l.first(2)
  [l, r, hits]
end

def lazy_reject(src, lim)
  l = src.reject { |x| x > lim }
  lim = 2
  l
end

def plain(a)
  t = 0
  m = a.map { |x| t += x; x * 2 }
  s = a.select { |x| x > t / 4 }
  r = a.reject { |x| x.even? }
  [m, s, r, t]
end

def counter(src)
  n = 0
  src.map { |x| n += 1; [x, n] }
end

def raises_out(src)
  v = 5
  $kept = src.map { |x| x + v }
  v = 7
  raise "out"
end

def deep(n, src)
  return src.map { |x| x * n } if n == 0
  w = n
  l = src.map { |x| x + w }
  [deep(n - 1, src), l]
end

def strings(src)
  pre = "p"
  l = src.map { |x| pre + x.to_s * 3 }
  pre = "q"
  l
end

r = []
l, f = lazy_map((1..).lazy, 2)
r << f << l.first(3)
l, s, hits = lazy_select([1, 2, 3, 4, 5].lazy)
r << s << hits << l.to_a
r << lazy_reject([1, 2, 3, 4].lazy, 3).to_a
r << plain([1, 2, 3, 4])
c = counter([7, 8].lazy)
r << c.to_a << c.to_a
begin
  raises_out([1, 2].lazy)
rescue => e
  r << e.message
end
r << $kept.to_a
d = deep(2, [1, 2].lazy)
r << d[1].to_a << d[0][1].to_a << d[0][0].to_a
st = strings([1, 2].lazy)
junk = []
200.times { |i| junk << "x" * i }
r << st.to_a
r << [1, 2, 3].map { |x| x * 2 } << (1..4).select { |x| x.even? }
r
