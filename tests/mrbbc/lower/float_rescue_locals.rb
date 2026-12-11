# Float locals kept in doubles in a function with a rescue (flt_catch_mode): the region boxes them at its exits, the code
# around it before the protect call, and a local the handler reads is not kept so.
def acc(n, k)
  s = 0.0
  i = 0
  while i < n
    s = s + i * k
    i += 1
  end
  s
rescue ArgumentError
  -1.0
end

# the handler reads s: s keeps a value in its slot (it is not kept in a double)
def partial(n, k)
  s = 0.0
  i = 0
  begin
    while i < n
      s = s + k * 2.0
      raise ArgumentError, "stop" if i == 3
      i += 1
    end
  rescue ArgumentError
    s = s + 100.0
  end
  s
end

# set before the region, read after it
def around(a, b)
  x = a * b
  y = x + 1.0
  begin
    y = y * 2.0
    z = y + 1 / 0
  rescue ZeroDivisionError
    z = -1.0
  end
  [x, y, z]
end

# a raise in the middle: the locals of the region are dead at the handler
def mid(a, n)
  t = 0.0
  i = 0
  while i < n
    t = t + a * 0.5
    i += 1
    Integer("x") if i == n
  end
  t
rescue ArgumentError => e
  e.class
end

# a return of an unboxed local inside the region, and a break out of a loop in it
def ret_in(a)
  begin
    u = a * 3.0
    return u if u > 1.0
    u = u + 10.0
    u
  rescue
    0.0
  end
end

def brk(xs)
  s = 0.0
  begin
    i = 0
    while true
      s = s + xs[i] * 2.0
      i += 1
      break if i == xs.size
    end
    s
  rescue NoMethodError
    -2.0
  end
end

# a rescue whose handler writes the local before it reads it, and retry
def retry_it(a)
  tries = 0
  w = 0.0
  begin
    w = a * 4.0
    tries += 1
    raise "again" if tries < 3
    w + 0.5
  rescue
    w = 1.0
    retry
  end
end

# copies, identity and a String meeting an unboxed local
def ident(a)
  c = a * 1.5
  d = c
  r = [c.equal?(d), c.to_s]
  r << ("v" + c.to_s)
  r
rescue TypeError
  :te
end

def mixed_types(v)
  s = 0.0
  s = s + v * 2
  s
rescue TypeError, NoMethodError => e
  e.class
end

# a block with a rescue
def blk(xs)
  out = []
  xs.each do |x|
    begin
      q = x * 2.0
      q = q + 0.25
      out << q
    rescue
      out << :err
    end
  end
  out
end

# a Float returned from the protected region (flt_ret_region), read by an operator of the caller
def safe_div(a, b)
  a / b
rescue ZeroDivisionError
  0.0
end

def kept(a)
  x = a * 2.0
  $kept = x
  x
rescue
  -1.0
end

def summed(n)
  s = 0.0
  n.times { |i| s += i }
  t = s * 0.5
  t
rescue
  -1.0
end

def g_sum
  t = 0.0
  t += safe_div(3.0, 2.0)
  t += safe_div(3, 2) * 1.0
  t += safe_div(3, 0)
  t += safe_div(3.0, 0)
  t += kept(1.25)
  t += summed(4)
  [t, safe_div(1.0, 4.0) + 0, (safe_div("a", 2) rescue :nm), kept(2.0).equal?($kept), (safe_div(nil, 1) rescue :nil)]
end

r = []
r << g_sum
r << acc(10, 0.5) << acc(0, 1.5) << acc(3, 2)
r << partial(10, 1.5) << partial(2, 1.5)
r << around(1.5, 2.0)
r << mid(1.5, 4)
r << ret_in(1.0) << ret_in(0.1) << ret_in(nil)
r << brk([1.0, 2.5, 3.0]) << brk([1.0, nil])
r << retry_it(2.0)
r << ident(2.0)
r << mixed_types(1.5) << mixed_types(3) << mixed_types("a") << mixed_types(nil)
r << blk([1.0, 2, nil])
k = 0
m = 0.0
begin
  while k < 5
    m = m + k * 0.5
    k += 1
  end
  m = m + k / 0
rescue ZeroDivisionError
  m = -m
end
r << m
class Object
  def safe_div(a, b) = a * b + 0.5
end
r << g_sum.first
r
