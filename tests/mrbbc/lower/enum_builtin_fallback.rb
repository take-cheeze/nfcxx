# inject, reduce, none? and count of an Array with a block, at sites the program's own Enumerable methods also answer (a
# class that includes it): the Array still gets the builtin, as rpg-maker-clone's world compiles mruby's Enumerable
# (Game::Battle#avg_agi's side.reduce(0) { ... }). A program object without the methods still raises.
module Enumerable
  def inject(*args, &block)
    acc = args[0]
    each { |x| acc = block.call(acc, x) }
    acc
  end
  alias reduce inject

  def none?(&block)
    each { |x| return false if block.call(x) }
    true
  end

  def count(&block)
    n = 0
    each { |x| n += 1 if block.call(x) }
    n
  end
end

class Bag
  include Enumerable

  def initialize(*xs)
    @xs = xs
  end

  def each(&blk)
    @xs.each(&blk)
    self
  end
end

class Plain
end

def sum_of(c) = c.reduce(0) { |s, x| s + x }
def total_of(c) = c.inject(10) { |s, x| s + x }
def big_none(c) = c.none? { |x| x > 5 }
def odd_count(c) = c.count { |x| x.odd? }

def none(c)
  c.reduce(0) { |s, x| s + x }
rescue NoMethodError => e
  e.message[0, 26]
end

r = [sum_of([1, 2, 3]), sum_of(Bag.new(4, 6)), total_of([5]), total_of(Bag.new(1)), big_none([1, 2]), big_none(Bag.new(9)), odd_count([1, 2, 3]), odd_count(Bag.new(1, 3)), none(Plain.new)]
r
