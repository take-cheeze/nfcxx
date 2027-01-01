# A program that defines the names the prelude answers for core values: its own methods run for its own objects, and for the core
# allow-core-redef
# values whose class it reopens, and the core values keep CRuby's answers for the rest
class Track
  attr_reader :log

  def initialize = @log = []
  def step(*args, **opts) = @log << [:step, args, opts]
  def %(other) = @log << [:%, other]
  def **(other) = @log << [:**, other]
  def [](*args) = @log << [:[], args]
  def strip(*args) = @log << [:strip, args]
  def with_index(*args) = @log << [:with_index, args]
  def with_object(*args) = @log << [:with_object, args]
  def round(*args, **opts) = @log << [:round, args, opts]
  def keys = [:mine]
  def next_values = [:mine]
  def count(*args) = args.size
end

t = Track.new
t.step(2)
t.step(by: 3)
t.step
t % 4
t**5
t[1, 2]
t.strip("x")
t.with_index(1)
t.round(half: :up)
p t.log, t.keys, t.next_values, t.count, t.count(1)

[Track.new, 1, 1.5, (1..5)].each do |value|
  got = value.step(2)
  p got.class
end
[Track.new, 7, 7.5, "%03d", (1..7)].each { |value| p (value % 3).class }
["  a ", Track.new].each { |value| p value.strip }
p (1..4).lazy.map { |x| x * 2 }.with_index(1).to_a
p [5, 6].each.with_index(1).to_a
p((1..3).lazy.with_object([]).map { |x, memo| (memo << x).size }.to_a)

class Integer
  def step(*args) = "mine #{args}"
end
p 1.step(5, 2)

class String
  def strip(*args) = args.empty? ? super : "mine"
end
p " a ".strip("x")

class Shape
  def inspect = "a shape"
  def area(side) = side * side
end
p Shape.new.method(:area).call(3)

# (each value is kept, so the call could be answered with an Enumerator)
class Integer
  def upto(*args) = "upto #{args}"
end
up = 1.upto(3)
steps = 1.step(9)
p up, steps
