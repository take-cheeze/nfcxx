# loops over core values run in place while nothing defines their iterator, and a method that the program gives a core class later
# allow-core-redef
# (def, alias, prepend, a subclass) is still the one that runs
class Array
  alias old_each each
  def note; "n#{size}"; end
end
def walk(a) = a.each { |x| p x }
def sums(a)
  n = 0
  a.each { |x| n += x }
  a.map { |x| x + n }
end
def tot(h) = h.each { |k, v| p [k, v] }
walk([1, 2]); p sums([1, 2])
class Array
  def each(&b); $kept = b; p :mine; old_each { |x| b.call(x * 10) }; end
end
walk([1, 2]); p sums([1, 2])
p $kept.call(7)
class Hash; def each; p :hash; yield :a, 1; end; end
tot({ z: 1 })
module Loud; def map; super.reverse; end; end
class Array; prepend Loud; end
p sums([1, 2])
class Sub < Array; def select; :sub; end; end
def sel(a) = a.select { |x| x > 1 }
p sel([1, 2, 3]), sel(Sub.new([1, 2]))
class Integer; def upto(n); yield :up; end; end
1.upto(3) { |x| p x }
def rest(*a); a.each { |x| p x }; a.map { |x| x }; end
p rest(1, 2)
# an each that keeps its block, whose frame is gone when the block runs
class Keep
  def each(&b); @b = b; self; end
  def map(&b); @m = b; self; end
  def run(x); @b.call(x); end
  def runm(x); @m.call(x); end
end
def count(k); n = 5; k.each { |x| n += x }; n; end
def both(k); n = 5; k.map { |x| n += x }; n += 100; k; end
def nested(k, list); t = 1; list.each { |y| k.each { |x| t += x + y } }; k; end
def failing(k); n = 1; k.each { |x| n += x }; raise "gone"; end
k = Keep.new
p count(k), k.run(1), k.run(2)
GC.start
p k.run(3)
both(k)
100.times { "x" * 50 }
p k.runm(1), k.runm(2)
nested(k, [10, 20])
p k.run(1), k.run(1)
begin; failing(k); rescue => e; p e.message, k.run(4), k.run(5); end
