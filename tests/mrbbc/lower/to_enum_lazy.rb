# Enumerator::Lazy over a kept to_enum Enumerator: the producer runs only as far as the chain needs (the log of its steps and of
# the stages' blocks proves the interleaving), also when it is endless; each_with_index / with_index and take_while chain on.
class Gen
  attr_reader :log

  def initialize
    @log = []
  end

  def count
    return to_enum(:count) unless block_given?
    n = 0
    begin
      loop { @log << "p#{n + 1}"; yield n += 1 }
    ensure
      @log << "ensure"
    end
  end

  def three
    return to_enum(:three) unless block_given?
    yield 1
    yield 2
    yield 3
  end
end

def t
  yield
rescue Exception => x
  "ERR #{x.class}: #{x.message[0, 60]}"
end

g = Gen.new
e = g.count
r1 = t { e.lazy.map { |x| g.log << "m#{x}"; x * 2 }.select { |x| x % 3 == 0 }.first(2) }
l1 = g.log.dup
g.log.clear
r2 = t { e.lazy.reject(&:odd?).take(2).to_a }
l2 = g.log.dup
g.log.clear
r3 = t { e.lazy.take_while { |x| x < 4 }.force }
l3 = g.log.dup
g.log.clear
r4 = t { e.lazy.map { |x| x + 1 }.first }
l4 = g.log.dup
g.log.clear
r5 = t { e.lazy.each_with_index.map { |x, i| x * i }.first(3) }
r5b = t { e.lazy.with_index(10).map { |x, i| x + i }.first(2) }
r6 = t { g.three.lazy.map { |x| x * 10 }.to_a }
r7 = t { e.lazy.filter_map { |x| x * 2 if x.even? }.first(2) }
r8 = t { e.lazy.each_slice(2).first(2) }
r9 = t { e.lazy.class }
[r1, l1, r2, l2, r3, l3, r4, l4, r5, r5b, r6, r7, r8, r9]
