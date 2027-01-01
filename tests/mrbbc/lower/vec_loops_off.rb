# VEC_LOOPS with an index off the counter (a[i + 1], a[i - 1]): the chunks run where every index is in range and where no
# read is of what an earlier iteration stored; everything else is the loop's own code.

def diff(a, d, n)
  i = 0
  while i < n
    d[i] = a[i + 1] - a[i]
    i += 1
  end
  d
end

def stencil(a, c, from, n)
  i = from
  while i < n
    c[i] = a[i - 1] + a[i] * 2 + a[i + 1]
    i += 1
  end
  c
end

def shift_down(a, n)
  i = 0
  while i < n
    a[i] = a[i + 1]
    i += 1
  end
  a
end

def running(a, n)   # reads what the iteration before stored
  i = 1
  while i < n
    a[i] = a[i - 1] + a[i]
    i += 1
  end
  a
end

def running2(a, b, n)   # the same when a and b are one Array
  i = 1
  while i < n
    b[i] = a[i - 1] + 1
    i += 1
  end
  b
end

def push_up(a, c, n)   # a store above the read: of two Arrays, or of one
  i = 0
  while i < n
    c[i + 1] = a[i] * 2
    i += 1
  end
  c
end

def pair_sum(a, n)
  s = 0
  i = 0
  while i < n
    s += a[i] * a[i + 2] - a[i + 1]
    i += 1
  end
  s
end

def byte_diff(s, d, n)
  i = 0
  while i < n
    d.setbyte(i, s.getbyte(i + 1) - s.getbyte(i))
    i += 1
  end
  d
end

def byte_sum(s, from, n)
  t = 0
  i = from
  while i < n
    t += (s.getbyte(i - 1) ^ 5) + s.getbyte(i + 1)
    i += 1
  end
  t
end

def byte_back(s, n)   # reads the byte the iteration before stored
  i = 1
  while i < n
    s.setbyte(i, s.getbyte(i - 1) + 1)
    i += 1
  end
  s
end

def byte_back2(s, d, n)
  i = 1
  while i < n
    d.setbyte(i, s.getbyte(i - 1) + 1)
    i += 1
  end
  d
end

def total(a) = a.inject(0) { |s, x| s + (x.is_a?(Integer) ? x : 7) }
def show(tag, a) = puts("#{tag}: #{a.size} #{total(a)} #{a[0, 5].inspect} #{a[-4, 4].inspect}")
def try(tag)
  r = yield
  if r.is_a?(Array) then show(tag, r) else puts "#{tag}: #{r.inspect}" end
rescue => e
  puts "#{tag}: #{e.class}"   # (some of the messages differ from mruby's)
end

N = 1300
base = Array.new(N) { |i| (i * 37) % 1000 - 300 }

try("diff") { diff(base, Array.new(N, 0), N - 1) }
try("diff short") { diff(base, Array.new(5, 0), N - 1) }           # the store grows d
try("diff past the end") { diff(base, Array.new(N, 0), N) }        # a[N] is nil
try("stencil") { stencil(base, Array.new(N, 0), 1, N - 1) }
try("stencil from 0") { stencil(base, Array.new(N, 0), 0, N - 1) } # a[-1] is the last item
try("stencil late start") { stencil(base, Array.new(N, 0), 700, N - 1) }
try("shift down") { shift_down(base.dup, N - 1) }
try("shift down all") { shift_down(base.dup, N) }                  # the last one becomes nil
try("running") { running(base.dup, N) }
try("running2 two") { running2(base, Array.new(N, 0), N) }
one = base.dup
try("running2 one") { running2(one, one, N) }
try("push up two") { push_up(base, Array.new(N + 1, 0), N) }
one = base.dup
try("push up one") { push_up(one, one, N - 1) }
try("push up grows") { push_up(base, Array.new(3, 0), N) }
try("pair sum") { pair_sum(base, N - 2) }
try("pair sum past the end") { pair_sum(base, N) }

# what the chunks assume, broken at an offset: at the first, a middle and the last index, and at a chunk's edge
[0, 1, 511, 512, 513, 700, N - 2, N - 1].each do |at|
  [2**62, -(2**62), 1.5, nil, "s", 2**70].each do |bad|
    a = base.dup
    a[at] = bad
    try("diff #{at} #{bad.class}") { diff(a, Array.new(N, 0), N - 1) }
    try("stencil #{at} #{bad.class}") { stencil(a, Array.new(N, 0), 1, N - 1) }
    try("pair sum #{at} #{bad.class}") { pair_sum(a, N - 2) }
    try("shift #{at} #{bad.class}") { shift_down(a, N - 1) }
  end
end
big = Array.new(N) { |i| 2**61 - i }
try("diff big") { diff(big, Array.new(N, 0), N - 1) }
try("stencil big") { stencil(big, Array.new(N, 0), 1, N - 1) }
try("pair sum big") { pair_sum(big, N - 2) }
try("frozen") { diff(base, Array.new(N, 0).freeze, N - 1) }
try("frozen shift") { shift_down(base.dup.freeze, N - 1) }
class Odd < Array
  def [](i) = i.is_a?(Integer) ? super(i) || 0 : super
end
try("subclass") { diff(Odd.new(base), Array.new(N, 0), N - 1) }
try("subclass past the end") { pair_sum(Odd.new(base), N) }
try("floats") { diff(Array.new(N) { |i| i * 0.5 }, Array.new(N, 0), N - 1) }

# bytes
bytes = (0...N).map { |i| (i * 7 + i / 3) % 256 }.pack("C*")
def bshow(tag, s) = puts("#{tag}: #{s.bytesize} #{s.bytes.sum} #{s.bytes[0, 6].inspect} #{s.bytes[-4, 4].inspect}")
bshow("byte diff", byte_diff(bytes, "\0" * N, N - 1))
try("byte diff past the end") { byte_diff(bytes, "\0" * N, N) }    # getbyte(N) is nil
try("byte diff short") { byte_diff(bytes, "\0" * 9, N - 1) }       # setbyte past the end raises
try("byte sum") { byte_sum(bytes, 1, N - 1) }
try("byte sum from 0") { byte_sum(bytes, 0, N - 1) }               # getbyte(-1) is the last byte
try("byte sum past the end") { byte_sum(bytes, 1, N) }
bshow("byte back", byte_back(bytes.dup, N))
bshow("byte back2 two", byte_back2(bytes, "\0" * N, N))
one = bytes.dup
bshow("byte back2 one", byte_back2(one, one, N))
try("byte frozen") { byte_diff(bytes, ("\0" * N).freeze, N - 1) }
class Loud < String
  def getbyte(i) = super(i).to_i + 1
end
bshow("byte subclass", byte_diff(Loud.new(bytes), "\0" * N, N - 1))
