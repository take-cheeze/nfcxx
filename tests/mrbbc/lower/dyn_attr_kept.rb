# ACCESSOR_KEPT: a reader made at run time (attr_reader of computed names), called on the same object from another
# object's method (`@conf.level` in a loop), gets its variable from the lookup's kept answer. What makes the next call
# look again: a writer's store, instance_variable_set, a removed variable, another object, a def of the name, a singleton
# method, an alias, a private reader, an argument, a Float, and a variable never set.
class Conf
  NAMES = %w[level sound ratio unset]
  NAMES.each { |n| attr_reader n.to_sym }
  attr_writer "level".to_sym
  def initialize(l, s, r)
    @level = l
    @sound = s
    @ratio = r
  end
end
class Core
  def initialize(conf) = @conf = conf
  attr_writer :conf
  def level = @conf.level
  def sound = @conf.sound
  def ratio = @conf.ratio
  def unset = @conf.unset
  def busy(n)
    t = 0
    n.times { t += 1 if @conf.level >= 2 }
    t
  end
  def arg = @conf.level(1)
end
a = Conf.new(1, "on", 1.5)
b = Conf.new(3, "off", 2.25)
c = Core.new(a)
out = []
4.times { out << c.level << c.sound << c.ratio << c.unset }
out << c.busy(10)
a.level = 2
out << c.level << c.busy(10)
a.instance_variable_set(:@level, 7)
out << c.level
a.remove_instance_variable(:@sound)
out << c.sound << c.sound
a.instance_variable_set(:@unset, [1])
out << c.unset
p out
out = []
3.times do
  c.conf = b
  out << c.level << c.ratio + 1
  c.conf = a
  out << c.level << c.ratio + 1
end
p out, (c.arg rescue $!.class)
def b.level = :single
c.conf = b
p c.level, (c.busy(3) rescue :compared)
c.conf = a
p c.level
class Conf
  alias_method :sound, :ratio
end
p c.sound, c.ratio
class Conf
  def level = "def #{@level}"
end
p c.level, c.level
class Conf
  private :ratio
end
p (c.ratio rescue $!.class), c.unset
0
