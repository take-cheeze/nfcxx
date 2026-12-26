# PARAM_FACTS: names the runtime calls by itself, with arguments the program does not show.
class A
  attr_reader :v
  def initialize(v) = @v = v
  def <=>(o) = o.is_a?(A) ? @v <=> o.v : -1
  include Comparable
  def ==(o) = o.is_a?(A) ? @v == o.v : :none
  def coerce(o) = [o.is_a?(A) ? 0 : o, @v]
  def eql?(o) = o.is_a?(A) && o.v == @v
  def hash = @v.hash
  def ask(x) = respond_to_missing?(x, false)
  def respond_to_missing?(name, all) = name.is_a?(A) || name == :zap
end
a = A.new(1)
p a <=> A.new(2), a == A.new(1), a.coerce(A.new(3))[0], a.eql?(A.new(1)), a.ask(A.new(1))
p [a, 2].include?(3), a.respond_to?(:zap), a.respond_to?(:zip)
p [A.new(3), A.new(1)].min.v, { a => 1 }[A.new(1)]
