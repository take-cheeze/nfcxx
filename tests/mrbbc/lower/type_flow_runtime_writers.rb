# TYPE_FLOW, RUNTIME_WRITERS: accessors of names known at run time, made in a class's body or in a `def self.` of it, leave type
# flow on. A writer stores a value of no known kind (Conf's @rate is an Integer at every store the program spells, a Float
# through rate=), keeps an Array the flow then knows nothing of (list=), and a class apart keeps its kinds (Other's @rate).
class Conf
  [:rate, :list].each { |n| attr_accessor n }
  def self.option(n) = attr_writer(n)
  option :depth
  def initialize
    @rate = 2
    @depth = 1
    @list = [1, 2]
  end
  def scaled(v) = v * @rate + @depth
  def total
    t = 0
    @list.each { |e| t += e }
    t
  end
end
class Sub < Conf
  option :extra
  def extra2 = @extra.nil? ? 0 : @extra * 2
end
class Other
  def initialize = @rate = 3
  def bump(v) = @rate = v
  def scaled(v) = v * @rate
end
c = Conf.new
a = c.scaled(3)
c.rate = 1.5
c.depth = 0.25
mine = [1]
c.list = mine
mine << 0.5
s = Sub.new
s.extra = 1.5
o = Other.new
o.bump(4)
out = [a, c.scaled(3), c.total, c.rate, s.extra2, s.scaled(1), o.scaled(2)]
p out
