# Blocks whose map, select and reject loops keep their frames on the stack (iter_open_frame of a block), and frames with a
# catch table (CRuby's run: the pinned mruby's lazy is a gem it does not build). The other path gives the block to a Lazy,
# which keeps it: the closure refers to the block's frame, its home and its disp, and each of those frames on the stack is
# copied to the heap when its function returns or a raise leaves it.
def in_each(src)
  base = 10
  out = []
  [1, 2].each do |i|
    sq = i * i
    out << src.map { |x| x * sq + base + i }
    sq = 0
  end
  base = 1000
  out
end

def nested(src)
  out = []
  w = 1
  [1, 2].each do |i|
    [10].each do |j|
      out << src.select { |x| (x + i + j + w).even? }
      j = 11
    end
  end
  w = 2
  out
end

def counts(src)
  n = 0
  ls = []
  [3].each do |k|
    ls << src.map { |x| n += k; [x, n] }
    n = 100
  end
  [ls[0].to_a, n, ls[0].to_a, n]
end

def raises_out(src)
  v = 5
  [1].each do |i|
    $kept = src.reject { |x| x == v + i }
    v = 2
    raise "out"
  end
end

def run_blk = yield(5)
def as_closure(src)
  m = 3
  r = run_blk { |a| src.map { |x| x * a + m } }
  m = 4
  r
end

def in_fiber(src)
  t = 1
  f = Fiber.new do
    [7].each { |i| $fib = src.map { |x| x + i + t } }
    Fiber.yield 1
    t = 50
    2
  end
  r = [f.resume]
  t = 9
  r << $fib.first(2) << f.resume << $fib.first(2)
end

# catch tables: a method, and a block, with a rescue and a map site
def rescued(src)
  k = 3
  l = begin
    src.map { |x| x * k }
  rescue StandardError
    nil
  end
  k = 4
  l
end

def rescued_block(src)
  out = []
  [2].each do |i|
    begin
      out << src.map { |x| x + i }
      raise "inner" if i == 2
    rescue => e
      out << e.message
    end
    i = 20
  end
  out
end

def ensured(src)
  q = 1
  begin
    l = src.select { |x| x > q }
  ensure
    q = 2
  end
  l
end

def strings(src)
  pre = "p"
  r = nil
  [1].each { |i| r = src.map { |x| pre + (x + i).to_s * 3 } }
  pre = "q"
  r
end

r = []
a = in_each((1..).lazy)
r << a[0].first(3) << a[1].first(3)
b = nested([1, 2, 3, 4].lazy)
r << b[0].to_a << b[1].to_a
r << counts([5, 6].lazy)
begin
  raises_out([5, 6, 7].lazy)
rescue => e
  r << e.message
end
r << $kept.to_a
r << as_closure([1, 2].lazy).to_a
r << in_fiber([1, 2].lazy)
r << rescued([1, 2].lazy).to_a << rescued([1, 2]) << rescued_block([1].lazy).map { |x| x.is_a?(String) ? x : x.to_a }
r << ensured([1, 2, 3].lazy).to_a << ensured([1, 2, 3])
st = strings([1, 2].lazy)
junk = []
300.times { |i| junk << "x" * i }
r << st.to_a
r << [1, 2].each { |i| [3].map { |x| x + i } } << (1..3).each { |i| (1..2).select { |x| x > i } }
r
