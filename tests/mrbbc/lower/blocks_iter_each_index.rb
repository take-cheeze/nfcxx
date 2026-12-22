# Array#each_index { } runs as a loop in the caller (iter_inline): the count is the Array's at the start.
def idx(a)
  r = []
  v = a.each_index { |i| r << i }
  [r, v.equal?(a)]
end

def writes(a)
  a.each_index { |i| a[i] = a[i] * 2 if a[i] }
  a
end

def brk(a, k)
  a.each_index { |i| break i if a[i] == k }
end

def ret(a, k)
  a.each_index { |i| return i if a[i] == k }
  nil
end

def nested(a)
  out = []
  a.each_index { |i| a[i].each_index { |j| next if j == 1; out << [i, j] } }
  out
end

def in_block(a)
  n = 0
  a.each { |x| x.each_index { |i| n += i } }
  n
end

def two(a)
  r = []
  a.each_index { |i, j| r << i << j }
  r
end

def flt(a)
  s = 0.0
  a.each_index { |i| s += a[i] * 0.5 }
  s
end

# not an Array: the call's own path
def other(x)
  x.each_index { |i| i }
rescue NoMethodError
  :none
end

def raised(a)
  a.each_index { |i| raise "at #{i}" if i == 1 }
rescue RuntimeError => e
  e.message
end

[idx([]), idx([7, 8, 9]), writes([1, nil, 3]), brk([4, 5, 6], 5), brk([4], 9), ret([4, 5, 6], 6), ret([1], 2), nested([[1, 2, 3], [], [4]]), in_block([[1, 2, 3], [4, 5]]), two([1, 2]), flt([1, 2.5, 4]), other(3), raised([1, 2, 3])]
