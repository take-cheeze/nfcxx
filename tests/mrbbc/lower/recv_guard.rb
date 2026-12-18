# RECV_GUARD: a receiver the facts do not know runs the program method of its exact class, else takes the lookup
class Hero
  attr_accessor :hp
  def initialize(hp) = @hp = hp
  def name = "hero"
  def empty? = false
  def hit(n) = "hero -#{n}"
  def secret = "hero secret"
end
class Mage < Hero
  def name = "mage"
end
class Knight < Hero
end
class Slime
  def hit(n) = "slime -#{n}"
end
class Box
  def peek = "box"
  private
  def secret = "box secret"
end
def show(list)
  list.each do |x|
    out = [x.class]
    out << x.name if x.respond_to?(:name)
    out << x.hit(2) if x.respond_to?(:hit)
    out << x.empty? if x.respond_to?(:empty?)
    out << x.hp if x.respond_to?(:hp)
    puts out.join(" ")
  end
end
odd = Hero.new(7)
def odd.name = "odd"
def odd.hit(n) = "odd -#{n}"
show([Hero.new(1), Mage.new(2), Knight.new(3), Slime.new, [], "", odd])
def bump(x)
  x.hp = x.hp + 1
  x.hp
end
puts bump(Hero.new(4)), bump(Mage.new(5)), bump(odd)
def try(x)
  x.secret
rescue NoMethodError
  "private"
end
puts try(Hero.new(0)), try(Box.new)
def hit_it(x) = x.hit(1)
begin
  hit_it(nil)
rescue NoMethodError
  puts "nil has no hit"
end
begin
  hit_it(Box.new)
rescue NoMethodError
  puts "box has no hit"
end
