# Closures of every nesting depth that outlive their makers, Methods copied and bound again, and the kept answers of super
# and of names made at run time, each asked again after the program changed what they were kept from.
def deep(a)
  b = a + 1
  [1].map do |c|
    d = b + c
    [2].map do |e|
      f = d + e
      [3].map do |g|
        lambda { |h| lambda { a += 1; [a, b, c, d, e, f, g, h] } }
      end
    end
  end
end

makers = (1..40).map { |i| deep(i) }
garbage = (1..3000).map { |i| ["g#{i}", { i => i.to_s }, proc { i }] }
garbage = nil
p makers.map { |m| m[0][0][0].call(9).call }.last
p makers.map { |m| m[0][0][0].call(9).call }.first
p makers.sum { |m| m[0][0][0].call(1).call.sum }

frameless = -> { [1, 2].map { |x| -> { x * 2 } } }
p frameless.call.map(&:call)

class Counter
  def initialize(n) = @n = n
  def add(k) = @n += k
  def each_adder
    return to_enum(:each_adder) unless block_given?
    3.times { |i| yield -> { add(i) } }
  end
end
m = Counter.new(1).method(:add)
copy = m.dup
other = m.unbind.bind(Counter.new(100))
500.times { "x" * 40 }
p [m.call(1), copy.call(1), other.call(1), m.owner, other.name]
adders = []
Counter.new(5).each_adder { |l| adders << l }
p adders.map(&:call)
blk = proc { |k| @n + k }
p Counter.new(7).instance_exec(3, &blk), Counter.new(8).instance_exec(3, &blk)

# super
module Loud
  def say(x) = "loud " + super
end
module Twice
  def say(x) = super + super
end
class Base
  def self.make(*a) = [:base, *a]
  def say(x) = "base #{x}"
end
class Mid < Base
  include Loud
  def self.make(*a) = [:mid, *super]
  def say(x) = "mid " + super
end
class Low < Mid
  def self.make(*a) = [:low, *super]
  def say(x) = "low " + super
end
low = Low.new
2.times { p low.say(1), Low.make(1), Mid.make(2) }
Mid.include(Twice)
2.times { p low.say(2) }
class Base
  def say(x) = "new base #{x}"
  def self.make(*a) = [:new_base, *a]
end
2.times { p low.say(3), Low.make(3) }
one = Low.new
one.extend(Twice)
p one.say(4), low.say(4), one.singleton_class.include?(Twice)
class Text < String
  def upcase = "<" + super + ">"
  def +(o) = Text.new(super)
end
class Shout < Text
  def upcase = super + "!"
end
2.times { p Shout.new("a").upcase, Text.new("b").upcase, (Text.new("c") + "d").upcase }

# names made at run time: Strings of one length and place, and one too long to keep by its text
class Names
  def badge_type = :type
  def badge_group = :group
  def badge_grade = :grade
  def a_method_name_that_is_much_longer_than_a_cache_entry_keeps_of_a_name = :long
end
n = Names.new
long = "a_method_name_that_is_much_longer_than_a_cache_entry_keeps_of_a_name"
3.times do |i|
  p %w[type group grade].map { |s| n.public_send("badge_#{s}") }
  p n.public_send(long.dup), n.respond_to?("badge_#{i}"), n.respond_to?("badge_ty" + "pe")
end
class Names
  def badge_type = :type2
  def badge_1 = :one
end
p n.public_send("badge_" + "type"), n.respond_to?("badge_" + "1"), n.public_send("badge_" + "1")
begin
  n.public_send("badge_" + "none")
rescue NoMethodError => e
  p e.class
end

# method_missing, before and after the class includes something
class Ghost
  def method_missing(name, *a) = [name, *a]
  def respond_to_missing?(name, all = false) = name.start_with?("g")
end
g = Ghost.new
2.times { p g.ghost(1), g.respond_to?(:gone), g.respond_to?(:other) }
Ghost.include(Module.new { def ghost(x) = [:real, x] })
p g.ghost(1), g.spirit(2)
