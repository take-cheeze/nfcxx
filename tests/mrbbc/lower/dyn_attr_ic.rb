# DYN_ATTR_IC: a reader made at run time (attr_reader of a computed name) reads through an inline cache cell of the name.
# Many objects, unset and removed variables, a subclass, a frozen object, a writer of a computed name, and a reader that a
# def replaces later.
class Conf
  NAMES = %w[level sound video depth]
  NAMES.each { |n| attr_reader n.to_sym }
  %w[depth].each { |n| attr_writer n }
  def initialize(h) = h.each { |k, v| instance_variable_set("@#{k}", v) }
end
class Sub < Conf
  def initialize(h)
    @first = 1
    super
  end
end
a = Conf.new("level" => 1, "sound" => "on")
b = Conf.new("level" => 2.5, "video" => :x, "depth" => 9)
c = Sub.new("level" => 3, "depth" => nil)
out = []
3.times do
  [a, b, c].each { |o| out << [o.level, o.sound, o.video, o.depth] }
end
p out
b.depth = 10
c.depth = [1]
a.instance_variable_set(:@level, nil)
b.remove_instance_variable(:@video)
p [a, b, c].map { |o| [o.level, o.video, o.depth] }
d = Conf.new("level" => 4).freeze
p d.level, d.sound, (d.send(:depth=, 1) rescue "frozen")
class Conf
  def level = "defined #{@level.inspect}"
end
p [a, b, c, d].map(&:level)
p a.send("so" + "und"), b.public_send(:depth), (a.level(1) rescue "arity")
0
