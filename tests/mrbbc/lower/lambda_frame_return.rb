# A `->` lambda that reads its creator's locals (made as a block, mrbbc_block) with a return or a break in its own body: both
# leave the lambda, its arity is checked as a lambda's, and one Array argument is not splatted over its parameters (nor
# over a strict lambda's).
def m
  up = [1, 2]
  f = ->(a, b) do
    return :dup if up.include?(a)
    break :brk if b == 0
    [1].each { |z| next }
    :no
  end
  [f.call(1, 1), f.call(3, 0), f.call(3, 1), f[2, 9], f.(5, 0)]
end

def n
  x = 5
  g = ->(a) { return a + x }
  begin
    g.call(1, 2)
  rescue ArgumentError => e
    [g.call(1), e.message]
  end
end

def o
  x = 1
  l = ->(a, b = 2) { return [a, b, x] }
  r = ->(a, *rest) { x += 1; return [a, rest] if rest.empty?; rest }
  q = ->(a, b) { [a, b, x] }
  err = begin
    q.call([7, 8])
  rescue ArgumentError => e
    e.message
  end
  [l.call([1, 2]), l.([3, 4], 5), r.call(1), r.call(1, 2, 3), x, err]
end

def dup_check(ids)
  seen = []
  is_dup = ->(id) do
    return true if seen.include?(id)
    seen << id
    false
  end
  ids.map { |i| is_dup[i] }
end

strict = ->(a, b = 2) { [a, b] }
[m, n, o, dup_check([1, 2, 1, 3, 2]), strict.call([1, 2]), strict.([3], 4)]
