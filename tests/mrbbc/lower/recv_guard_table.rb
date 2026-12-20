# RECV_GUARD_TABLE (--shared-dispatch --sym-ids): the guard is a row of the program's data, found by the receiver's class
class Hero
  attr_accessor :hp
  attr_reader :mp
  def initialize(hp) = (@hp = hp; @mp = hp * 2)
  def size = "hero size"
  def hit(n) = "hero -#{n}"
  private
  def secret = "hero secret"
  public
  def shown = "hero shown"
end
class Mage < Hero
  def size = "mage size"
end
class Box
  def peek = "box"
end
def show(list)
  list.each do |x|
    puts [x.size, x.respond_to?(:hit) ? x.hit(2) : "-", x.respond_to?(:shown) ? x.shown : "-"].join(" ")
  end
end
# a reopened class: its later methods too, once the program has loaded
class Box
  def size = "box size"
  def weight = 3
end
odd = Hero.new(7)
def odd.hit(n) = "odd -#{n}"
show([Hero.new(1), Mage.new(2), Box.new, [1, 2], "abc", odd])
def heavy(x) = x.weight + 1
puts heavy(Box.new)
def bump(x)
  x.hp = x.hp + 1
  [x.hp, x.mp]
end
p bump(Hero.new(4)), bump(Mage.new(5))
def try(x)
  x.secret
rescue NoMethodError
  "private"
end
puts try(Hero.new(0)), try(Mage.new(0))
def hit_it(x) = x.hit(1)
begin
  hit_it(nil)
rescue NoMethodError
  puts "no hit"
end
