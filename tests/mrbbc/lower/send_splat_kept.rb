# SPLAT_KEPT, DYN_SEND_CELL: `send(*table[i])` of a plain Array runs the method on a vector of the stack once the runtime's
# table keeps the name's answer, and `send(name, x)` takes the answer from the site's cell. What must still be the lookup's
# answer: another name or class at the site, an Array the method changes, more arguments than the vector takes, a last
# argument that is a Hash (keywords), a block, a private method under public_send, method_missing, a singleton method, an
# extended module, a redefinition, an Array subclass's instance and a splat of no Array.
class Cpu
  TABLE = [[:nop], [:imm, 1], [:add, 2, 3], [:many, 1, 2, 3, 4, 5, 6, 7], [:more, 1, 2, 3, 4, 5, 6, 7, 8], [:opt, 4, { k: 5 }],
           [:opt, 6], [:eat, 9]]
  attr_reader :log
  def initialize
    @log = []
  end
  def nop = @log << :nop
  def imm(a) = @log << a
  def add(a, b) = @log << a + b
  def many(*a) = @log << a.sum
  def more(*a) = @log << a.size
  def opt(a, h = nil) = @log << [a, h]
  def eat(a)
    TABLE[7][1] = a + 1
    @log << a
  end
  def run(i) = send(*TABLE[i])
  def run_pub(i) = public_send(*TABLE[i])
  def run_blk(i) = send(*TABLE[i]) { |x| x * 2 }
  def call(name, x) = send(name, x)
  def call_pub(name, x) = public_send(name, x)
  def twice(x) = @log << (block_given? ? yield(x) : x)
  def double(x) = @log << x * 2
  def neg(x) = @log << -x
  private
  def hidden(x) = @log << [:hidden, x]
end

class Other < Cpu
  def imm(a) = @log << [:other, a]
  def double(x) = @log << [:other2, x]
end

c = Cpu.new
3.times { 8.times { |i| c.run(i) } }
p c.log
c.log.clear
8.times { |i| c.run_pub(i) }
p c.log
c.log.clear

# the names and the classes change at one site
o = Other.new
[c, o, c, c, o].each { |r| r.call(:double, 3); r.call(:neg, 4); r.call(:imm, 5); r.call_pub(:double, 6) }
p c.log, o.log
c.log.clear
o.log.clear

# a private method: send finds it, public_send does not
Cpu::TABLE << [:hidden, 1] << [:twice, 7]
2.times { c.run(8) }
2.times { c.call(:hidden, 2) }
[-> { c.run_pub(8) }, -> { c.call_pub(:hidden, 3) }].each do |f|
  2.times do
    begin
      f.call
    rescue NoMethodError => e
      c.log << e.class
    end
  end
end
# a block goes with the splat
2.times { c.run_blk(9) }
2.times { c.run(9) }
p c.log
c.log.clear

# a singleton method, then an extended module, on a receiver the table and the cell have seen
def c.imm(a) = @log << [:single, a]
2.times { c.run(1); c.call(:imm, 8) }
d = Cpu.new
2.times { d.run(1); d.call(:imm, 8) }
module Loud
  def add(a, b) = @log << [:loud, a, b]
  def neg(x) = @log << [:loud, x]
end
d.extend(Loud)
2.times { d.run(2); d.call(:neg, 1) }
p c.log, d.log
c.log.clear

# a redefinition
class Cpu
  def nop = @log << :nop2
  def neg(x) = @log << [:neg2, x]
end
e = Cpu.new
2.times { e.run(0); e.call(:neg, 1) }
p e.log

# method_missing takes the names no method has, at a site whose cell holds another name's answer
class Ghost
  def real(x) = [:real, x]
  def method_missing(name, *args) = [name, args]
  def respond_to_missing?(*) = true
  def call(n, x) = send(n, x)
end
g = Ghost.new
p [g.call(:real, 1), g.call(:real, 2), g.call(:boo, 3), g.call(:real, 4), g.call(:boo, 5)]

# an instance of a subclass of Array, a splat that is no Array, and no name
class Row < Array; end
r = Row.new
r << :imm << 42
f = Cpu.new
2.times { f.send(*r) }
f.send(*:nop)
none = []
begin
  f.send(*none)
rescue ArgumentError => x
  f.log << x.class
end
p f.log
:done
