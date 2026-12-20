# a kept to_enum Enumerator over an endless or side-effecting producer: next / peek / rewind run the producer in a Fiber (one
# value at a time, the print order proves it), first(n) / take(n) / find / take_while / include? stop it early (its ensure
# clause runs), and StopIteration comes at the end.
class StopIteration < IndexError
end

class Gen
  attr_reader :log

  def initialize
    @log = []
  end

  def count
    return to_enum(:count) unless block_given?
    n = 0
    begin
      loop { @log << "y#{n + 1}"; yield n += 1 }
    ensure
      @log << "ensure"
    end
  end

  def three
    return to_enum(:three) unless block_given?
    @log << "start"
    yield 1
    @log << "mid"
    yield 2
    @log << "last"
    yield 3
    @log << "end"
    :three_done
  end

  def pairs
    return to_enum(:pairs) unless block_given?
    yield 1, 2
    yield 3, 4
  end
end

def t
  yield
rescue Exception => x
  "ERR #{x.class}: #{x.message[0, 40]}"
end

g = Gen.new
e = g.count
first3 = e.first(3)
take2 = e.take(2)
one = e.first
found = e.find { |x| x > 4 }
tw = e.take_while { |x| x < 4 }
inc = e.include?(6)
anyp = e.any? { |x| x > 2 }
log1 = g.log.dup
g2 = Gen.new
th = g2.three
n1 = th.next
a = g2.log.dup
pk = th.peek
n2 = th.next
b = g2.log.dup
n3 = th.next
stop = t { th.next }
stop2 = t { th.next }
th.rewind
again = [th.next, th.peek, th.next, th.next]
pe = g2.pairs
pn = [pe.next, pe.next]
pstop = t { pe.next }
ee = g.count
nx = [ee.next, ee.next, ee.peek, ee.next]
ee.rewind
nx2 = ee.next
s = "ab12 cd345 ef6"
sc = s.to_enum(:scan, /\d+/)
sn = [sc.next, sc.next, sc.peek, sc.next, t { sc.next }]
g3 = Gen.new
ws = []
wi = g3.count.each_with_index { |x, i| ws << [x, i]; break :broke if i == 2 }
wlog = g3.log.dup
sl = g3.count.each_slice(2).first(2)
ck = g3.count.each_cons(3).first(1)
wo = g3.count.with_object([]).first(2)
wx = g3.count.with_index(1).take(2)
lf = Gen.new.count.lazy.map { |x| x * 3 }.first(2)
[wi, ws, wlog, sl, ck, wo, wx, lf, first3, take2, one, found, tw, inc, anyp, log1, n1, a, pk, n2, b, n3, stop, stop2, again, pn, pstop, nx, nx2, sn]
