# A def without parentheses (`def f = expr`) and its block: read by the blocks below it, and passed by a super after another
# value took the register the VM keeps the block in. mruby reads a temporary of the method there.
class Base
  def g = block_given? ? yield(1) : :none
end
class Kid < Base
  def g = [super, super(), [1].map { super() }, 5]
end
def one = [1].map { yield }
def two = [1].map { |x| [2].map { |y| yield(x + y) } }
def given = [1].map { block_given? }
def chain = [1, 2].map { |x| x + yield }.map { |y| y * yield }
def pairs = { a: 1 }.map { |k, v| yield k, v }
def lam = lambda { yield }
def lit = [1, "a", :b, 2.5, nil, true, 1..2, [3][0], 3 - 1, 4 + 1, "#{yield}"]
def cond = block_given? ? [1].map { yield } : 0
def self.sing = [1].map { yield }
k = Kid.new
[one { 7 }, two { |x| x * 2 }, given, given { }, chain { 3 }, pairs { |x, y| [y, x] }, lam { 4 }.call, lit { 8 }, cond,
 cond { 9 }, sing { 6 }, k.g, k.g { |v| v + 1 }]
