# a to_enum / enum_for Enumerator kept in a variable (or passed on): the method runs when the Enumerator is consumed, so each
# and map see $~ of each scan match and a program method's side effects interleave with the block; to_a, first, next, count,
# select and with the Enumerable methods that run on the values.
class StopIteration < IndexError
end

class Gen
  def initialize(log)
    @log = log
  end

  def pairs(n)
    n.times do |i|
      @log << "y#{i}"
      yield i, i * i
    end
    :done
  end

  def items
    return to_enum(:items) unless block_given?
    yield 10
    yield 20
    yield 30
  end
end

def consume(en)
  en.map { |x| x + 1 }
end

s = "ab12 cd345 ef6"
e = s.to_enum(:scan, /[a-z]+(\d+)/)
m = e.map { Regexp.last_match.dup }
ends = []
e.each { |g| ends << [g, $~.end(0)] }
w = s.to_enum(:scan, /\d+/)
log = []
g = Gen.new(log)
pe = g.to_enum(:pairs, 3)
seen = []
pe.each { |a, b| seen << [a, b, log.size] }
mapped = pe.map { |a, b| log << "b#{a}"; a + b }
it = g.items
nx = [it.next, it.next, it.next]
stop = begin
  it.next
rescue StopIteration
  :stop
end
r = [m.size, m.map { |x| x[0] }, m.map { |x| x.begin(0) }, ends, w.to_a, w.first, w.count, w.select { |d| d.size > 1 },
     w.map { |d| d.to_i }.sum, seen, mapped, log, nx, stop, consume(g.items), g.items.to_a, g.items.first, pe.to_a,
     e.to_a, w.min, w.sort, e.class, w.size]
r
