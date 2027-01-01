# TYPE_FLOW, IVAR_SET: instance_variable_set of a computed name in another receiver leaves type flow on. The variables of the
# receiver's class have no kind (Cell's @v is an Integer at every store the program spells, a Float through Filler#put),
# a class apart keeps its kinds (Other's @v), and a receiver of no known class leaves no variable of any class a kind
# (Loose#poke on an element of a mixed Array: Third's @w).
class Cell
  def initialize = @v = 1
  def twice = @v * 2
end
class Other
  def initialize = @v = 3
  def twice = @v * 2
end
class Third
  def initialize = @w = 5
  def half = @w / 2
end
class Filler
  def put(c, n, v) = c.instance_variable_set(n, v)
end
class Loose
  def poke(a, n, v) = a[0].instance_variable_set(n, v)
end
c = Cell.new
a = c.twice
Filler.new.put(c, ("@" + "v").to_sym, 1.5)
t = Third.new
b = t.half
Loose.new.poke([t, 1], "@w", 5.0)
out = [a, c.twice, Other.new.twice, b, t.half]
p out
