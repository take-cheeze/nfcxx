# VEC_LOOPS with << and >> by a constant: a right shift needs no test, a left shift one that shifts back; the left operand
# is a small integer or the loop's own code runs (an Array's or a String's << is no shift).

def avg(a, b, c, n)
  i = 0
  while i < n
    c[i] = (a[i] + b[i]) >> 1
    i += 1
  end
  c
end

def scale(a, c, n)
  i = 0
  while i < n
    c[i] = (a[i] << 3) - (a[i] >> 2)
    i += 1
  end
  c
end

def far(a, c, n)
  i = 0
  while i < n
    c[i] = a[i] << 30
    i += 1
  end
  c
end

def hash_sum(a, n)
  s = 0
  i = 0
  while i < n
    s += (a[i] << 4) ^ (a[i] >> 3)
    i += 1
  end
  s
end

def nibbles(s, d, n)
  i = 0
  while i < n
    d.setbyte(i, (s.getbyte(i) >> 4) | (s.getbyte(i) << 4))
    i += 1
  end
  d
end

def byte_mix(s, n)
  t = 0
  i = 0
  while i < n
    t += ((s.getbyte(i) << 9) - 70000) >> 3
    i += 1
  end
  t
end

def wide_byte(s, d, k, n)   # the sum is past 32 bits before the shift
  i = 0
  while i < n
    d.setbyte(i, ((s.getbyte(i) << 30) + k) >> 28)
    i += 1
  end
  d
end

def push_all(c, a, n)   # an Array's <<
  s = 0
  i = 0
  while i < n
    c << 2
    s += a[i]
    i += 1
  end
  s + c.size
end

def by_var(a, c, k, n)   # not a constant: the loop's own code
  i = 0
  while i < n
    c[i] = a[i] >> k
    i += 1
  end
  c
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
other = Array.new(N) { |i| (i * 91) % 777 - 500 }

try("avg") { avg(base, other, Array.new(N, 0), N) }
try("scale") { scale(base, Array.new(N, 0), N) }
try("far") { far(base, Array.new(N, 0), N) }
try("hash sum") { hash_sum(base, N) }
try("push all") { push_all([], base, N) }
try("push all int") { push_all(5, base, N) }
try("by var") { by_var(base, Array.new(N, 0), 2, N) }
try("by var negative") { by_var(base, Array.new(N, 0), -2, N) }

# a left shift that leaves the small integers: at the first, a middle and the last index, and at a chunk's edge
[0, 1, 511, 512, 513, 700, N - 2, N - 1].each do |at|
  [2**58, -(2**58), 2**59 - 1, 2**31, -(2**31) - 1, 2**32, 2**61, -(2**61), 2**62 - 1, -(2**62), 2**70, 1.5, nil, :s, [1]].each do |bad|
    a = base.dup
    a[at] = bad
    try("avg #{at} #{bad.inspect}") { avg(a, other, Array.new(N, 0), N) }
    try("scale #{at} #{bad.inspect}") { scale(a, Array.new(N, 0), N) }
    try("far #{at} #{bad.inspect}") { far(a, Array.new(N, 0), N)[at] }
    try("hash sum #{at} #{bad.inspect}") { hash_sum(a, N) }
  end
end
big = Array.new(N) { |i| 2**57 + i }
try("scale big") { scale(big, Array.new(N, 0), N) }
try("hash sum big") { hash_sum(big, N) }
edge = Array.new(N) { |i| i.even? ? 2**31 - 1 : -(2**31) }   # << 30 stays a small integer for these
try("far edge") { far(edge, Array.new(N, 0), N) }

bytes = (0...N).map { |i| (i * 7 + i / 3) % 256 }.pack("C*")
def bshow(tag, s) = puts("#{tag}: #{s.bytesize} #{s.bytes.sum} #{s.bytes[0, 6].inspect} #{s.bytes[-4, 4].inspect}")
bshow("nibbles", nibbles(bytes, "\0" * N, N))
try("byte mix") { byte_mix(bytes, N) }
bshow("wide byte", wide_byte(bytes, "\0" * N, 3, N))
bshow("wide byte negative", wide_byte(bytes, "\0" * N, -(2**33), N))
try("wide byte big") { wide_byte(bytes, "\0" * N, 2**40, N).bytes.sum }
