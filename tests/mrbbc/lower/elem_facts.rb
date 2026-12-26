# What the Arrays of the program hold (ELEM_FACTS): the class of an item read from an Array that only the program's visible
# writes fill. elem_facts_open_*.rb hold programs whose Arrays take other values in ways the rule must see.
class Unit
  attr_accessor :hp, :tag
  def initialize(hp, tag) = (@hp = hp; @tag = tag)
  def hit(n) = @hp -= n
end

class Skill
  attr_accessor :hp
  def initialize(hp) = @hp = hp
  def hit(n) = n * 2
end

class Database  # (no initialize: its variables are nil till a write)
  attr_accessor :unit, :skills, :none
end

class State
  attr_accessor :unit, :order
  def initialize(n)
    @unit = Array.new(n) { |i| Unit.new(10 + i, i) }
    @order = []
  end
end

class Game
  attr_reader :db
  def initialize(db) = (@db = db; @skills = db.skills)

  def strike(s, i, k)
    x = s.unit[i]
    x.hit(@skills[k].hit(1))
    x.tag = k
    s.order << x.hp
    x.hp
  end

  def missing(s, i) = s.unit[i].hp
  def last(s) = s.unit[-1].hp
  def slice(s, r) = s.unit[r].size
end

def sample
  d = Database.new
  k = [Skill.new(1), Skill.new(2)]
  k[0].hp = 7
  d.skills = k
  u = [Unit.new(3, 0)]
  u << Unit.new(4, 1)
  u.push(Unit.new(5, 2), Unit.new(6, 3))
  u[4] = Unit.new(7, 4)
  d.unit = u
  d
end

g = Game.new(sample)
s = State.new(3)
p g.strike(s, 0, 0), g.strike(s, 1, 1), g.strike(s, -1, 0), s.order, s.unit.map(&:tag)
p g.last(s), g.slice(s, 0..1), g.slice(s, 1..)
[3, -4, 100].each do |i|
  begin
    p g.missing(s, i)
  rescue NoMethodError => e
    puts "#{i}: #{e.class}"
  end
end
begin
  g.strike(s, 0, 9)
rescue NoMethodError => e
  puts e.class
end
p g.db.unit.size, g.db.unit[4].hp, g.db.skills[0].hp, g.db.none, Database.new.unit
s.unit[5] = Unit.new(1, 1)  # (4 is nil then)
p s.unit[4].nil?, s.unit[4], s.unit[5].hp
begin
  s.unit[4].hit(1)
rescue NoMethodError => e
  puts e.class
end
begin
  Database.new.unit[0]
rescue NoMethodError => e
  puts e.class
end
s.unit.size
