# A small method with a loop, put in place of its call: the loop's jump back has its label
class Reader
  def number(v)
    v = v[0] while v.is_a?(Array)
    v || 0
  end

  def halve(n)
    n -= 2 while n > 3
    n
  end

  def go(a, n)
    [number(a), halve(n), number(a) + halve(n)]
  end
end

r = Reader.new
[r.go([[5]], 9), r.go(nil, 2), r.go([[[]]], 4), r.go(3, 10)].inspect
