# The program side of the CRuby layer's test: Cx is the C extension cxtest.c (Init_cxtest runs before this). run.sh runs it
# under CRuby with the extension built by mkmf, and lowered by mrbbc with the extension built against the layer; the outputs
# must be the same. CRuby loads the extension with -rcxtest.

def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

show('version') { [Cx::VERSION, Cx::LIMIT] }
show('add') { Cx.add(2, 40) }
show('sum') { Cx.sum(1, 2, 3, 4) }
show('sum none') { Cx.sum }
show('args') { Cx.args(:a, 'b', 3) }
show('scan 1') { Cx.scan(1) }
show('scan 4') { Cx.scan(1, 2, 3, 4) { 0 } }
show('scan 0') { Cx.scan }
show('add arity') { Cx.add(1) }
show('types') { [nil, true, false, 1, 2**64, 1.5, 's', :s, [], {}, Cx, Cx::Counter, Cx::Counter.new, Cx::Point.new(1, 2)].map { |v| Cx.types(v) } }
show('truth') { [nil, false, true, 0, ''].map { |v| Cx.truth(v) } }
show('nums') { Cx.nums(21, 2.75) }
show('nums float') { Cx.nums(3.9, 1) }
show('bad long nil') { Cx.bad_long(nil) }
show('bad long str') { Cx.bad_long('1') }
show('bad long true') { Cx.bad_long(true) }
show('str') { Cx.str('abc') }
show('str type') { Cx.str(12) }
s = +'hello'
Cx.upcase_in_place(s)
show('upcase in place') { s }
show('upcase frozen') { Cx.upcase_in_place('lit'.freeze) }
show('encoding') { Cx.encoding('abc') }
show('encoding utf8') { Cx.encoding("café") }
show('collections') { Cx.collections([1, 2, 3], { x: 1, 'y' => [2] }) }
show('call') { Cx.call(10, :+, 5) }
show('call str') { Cx.call('ab', :*, 3) }
show('call user') { Cx.call(Cx::Point.new(3, -4), :instance_variable_get, :@x) }
show('each twice') { Cx.each_twice(3) { |a, b| b ? a + b : a * 2 } }
show('each twice no block') { Cx.each_twice(3) }
show('loop') { Cx.loop(5) { |i| i } }
show('loop break') { Cx.loop(5) { |i| break i * 100 if i == 2 } }
# a raise out of a C method that a Ruby rescue catches leaves that call's frames behind: a later break must still leave
# the outer C loop (not jump into the dead frame)
show('rescue then break') do
  Cx.loop(4) do |i|
    begin
      Cx.raise_it(0)
    rescue ArgumentError
      nil
    end
    break [:broke, i] if i == 1
  end
end
show('nested yield') { Cx.loop(3) { |i| Cx.each_twice(i) { |a, b| b ? a + b : a } } }
show('syms') { Cx.syms }
show('send block') { Cx.send_block(->(x) { x * 6 }) }
show('raise 0') { Cx.raise_it(0) }
show('raise 1') { Cx.raise_it(1) }
show('raise 1 class') { Cx.raise_it(1) rescue $!.class.ancestors.include?(StandardError) }
show('raise 2') { Cx.raise_it(2) }
show('raise 3') { Cx.raise_it(3) }
show('protect ok') { Cx.protect(nil) }
show('protect fail') { Cx.protect(5) }
show('rescue ok') { Cx.rescue(nil) }
show('rescue fail') { Cx.rescue(6) }
show('ensure ok') { Cx.ensure(nil) }
show('ensure log') { Cx.ensure_log }
show('ensure fail') { Cx.ensure(7) }
show('ensure log 2') { Cx.ensure_log }
def leave_protect(log)
  Cx.protect_yield(log) { |l| return [:returned, l.size] }
  :not_left
end
def leave_ensure(log)
  Cx.ensure_yield(log) { |l| return [:returned, l.size] }
  :not_left
end
show('protect yield') { log = []; [Cx.protect_yield(log) { 1 }, log] }
show('protect return') { log = [5]; [leave_protect(log), log] }
show('protect break') { log = []; [Cx.protect_yield(log) { break :broken }, log] }
show('ensure return') { log = [5]; [leave_ensure(log), log] }
show('ensure break') { log = []; [Cx.ensure_yield(log) { break :broken }, log] }

c = Cx::Counter.new(5, 'hits')
c.incr
c.incr { |n| puts "yielded #{n}" }
show('counter') { [c.count, c.value, c.to_s] }
show('counter default') { Cx::Counter.new.to_s }
show('counter make') { Cx::Counter.make(41).incr.count }
show('counter loop') { k = Cx::Counter.new; 10.times { k.incr }; k.count }
show('counter label kept') { Cx.churn(5000); c.to_s }

pt = Cx::Point.new(3, -4)
show('point') { [pt.x, pt.y, pt.norm1] }
pt.y = 10
show('point y=') { [pt.y, pt.norm1] }
show('point no x=') { pt.respond_to?(:x=) }

Cx.keep([1, 'two', :three])
Cx.churn(20_000)
show('kept') { Cx.kept }

show('block sum') { Cx.block_sum([1, 2, 3, 4]) }
show('block find') { Cx.block_find([5, 6, 7], 6) }
show('block find none') { Cx.block_find([5, 6, 7], 9) }
show('block map') { Cx.block_map([1, 2, 3]) }
show('block pairs') { Cx.block_pairs({ a: 1, b: 2 }) }
show('block wrap') { r = []; Cx.block_wrap([1, 2]) { |x| r << x }; r }
show('block wrap break') { Cx.block_wrap([1, 2, 3]) { |x| break [:out, x] if x == 20 } }
show('block raise') { Cx.block_raise([1, 2, 3]) }
show('iterate') { Cx.iterate([3, 1, 2]) }
class OwnInit < StandardError
  def initialize(text) = super("own #{text}")
end
class NoInit < ArgumentError; end
show('new error') { [ArgumentError, NoInit, OwnInit].map { |k| e = Cx.new_error(k, 'bad'); [e.class, e.message] } }
show('raise new error') { raise Cx.new_error(NoInit, 'worse') }
pr = Cx.make_proc(10)
show('proc call') { [pr.call(5), pr.call, pr.arity, pr.lambda?] }
show('proc as block') { [1, 2].map(&pr) }
show('catch') { [Cx.catch_it(nil), Cx.catch_it(42)] }
show('throw from C') { catch(:tag) { Cx.throw_it(:tag, 'thrown'); :no } }
show('gc words') { Cx.gc_words }

class Greeter
  prepend Cx::Loud
  def greet(name, mark = nil) = "hi #{name}#{mark}#{yield if block_given?}"
end
show('super into Ruby') { [Greeter.new.greet('a'), Greeter.new.greet('b', '?') { ' ok' }] }
show('super without one') { Greeter.new.missing_super rescue $!.message.sub(/ for .*/, '') }
show('super into C') { Cx::Counter3.new.incr.count }
show('super of a singleton') { Cx::Counter4.make(4).count }
show('Kernel#format beside an extension\'s') { (1..2).map { |x| format('%02d', x) } }

# an accessor made at run time of a name an extension defines (norm1), read by a self call
KEYS = %i[norm1 other].freeze
Pair = Struct.new(*KEYS) do
  def both = [norm1, other]
end
show('run-time accessor beside an extension\'s name') { [Pair.new(1, 2).both, Pair.new(3).norm1] }
# a writer of the extension that only a computed name sends (pg's Coder#initialize)
show('computed send of a writer') { k = Cx::Counter.new; { step: 4 }.each { |key, value| k.send("#{key}=", value) }; k.count }
show('times') do
  [[1_700_000_000, 123_456_789, nil], [1_700_000_000, 5, 32_400], [-1, 0, -3600]].map { |a| t = Cx.time(*a); [t.to_i, t.nsec, t.utc?, t.utc_offset, t.hour] } +
    [Cx.time_nano(7, 9).nsec]
end
show('a time out of range') { Cx.time(0, 0, 90_000) }
show('a buffer takes an encoding') { [["a", "b"], ["\u2026", "x"], ["x", "\u00e9"], ["\xff".b, "x"]].flat_map { |a, b| Cx.enc_buf(a, b).map { |s| [s.encoding.to_s, s.bytes, s.valid_encoding?] } } }
show('incompatible bytes') { Cx.enc_buf("\u2026", "\xff".b) }
show('export to an encoding') do
  ["abc".dup.force_encoding("US-ASCII"), "abc", "\u00e9x", "\xff\x41".b, "abc".b].flat_map do |v|
    %w[UTF-8 ASCII-8BIT US-ASCII].map { |to| (Cx.export_enc(v, to) rescue $!.class) }
  end
end

# A heap of linked and nested objects, with C objects whose mark functions keep their labels, read again after each of a few
# collections (run.sh runs this program once more with the marking on helper threads)
class CxNode
  attr_accessor :v, :nxt, :kids, :tag
  def initialize(v)
    @v = v
  end
end
show('a heap read after collections') do
  head = nil
  3000.times do |i|
    n = CxNode.new(i)
    n.nxt = head
    n.tag = "t#{i}"
    n.kids = [i, i.to_s, { i => [i.to_f, :leaf] }] if i % 3 == 0
    head = n
  end
  counters = Array.new(300) { |i| Cx::Counter.new(i, "label #{i}") }
  table = {}
  2000.times { |i| table["k#{i}"] = [i, :sym, "v#{i}", counters[i % 300]] }
  sums = []
  4.times do |round|
    garbage = Array.new(2000) { |i| [i.to_s, { i => i }] }
    GC.start
    s = 0
    n = head
    while n
      s += n.v + n.tag.size
      s += n.kids[1].size + n.kids[2][n.v][0].to_i if n.kids
      n = n.nxt
    end
    counters.each { |c| s += c.to_s.size + c.count }
    table.each { |k, v| s += k.size + v[0] + v[2].size + v[3].count }
    sums << s << garbage.size
    extra = CxNode.new(-round)
    extra.nxt = head
    extra.tag = "r"
    head = extra
    counters[round] = Cx::Counter.new(1000 + round, "late #{round}")
  end
  sums
end
