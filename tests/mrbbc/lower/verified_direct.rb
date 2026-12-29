# VERIFIED_DIRECT: the program removes, undefines, aliases and redefines methods, so no self call here is proved; each one is
# called direct only when the lookup finds the predicted method, and by the send otherwise.
module Loud
  def voice = "LOUD"
end

class Base
  def kept(x) = "kept #{x}"
  def voice = "soft"
  def gone = "gone"
  def hidden = "hidden"
  def aliased = "aliased"
  def made = "made"
  def shade = "base-shade"
  def solo = "solo"
  def boom(x) = x > 0 ? raise(ArgumentError, "boom #{x}") : "quiet"
  def other = "other"
  def method_missing(name, *) = "mm #{name}"
  def run = [kept(1), voice, gone, hidden, aliased, made, shade, solo, [1].map { kept(2) }]
  def fail_run
    boom(1)
  rescue ArgumentError => e
    e.message
  end
end

class Sub < Base
  def shade = "sub-shade"
end

class Cut < Base; end
class Dropped < Base; end

out = []
out << Base.new.run << Sub.new.run << Base.new.fail_run
one = Base.new
def one.kept(x) = "own #{x}"
two = Base.new
two.extend(Loud)
out << one.run << two.run
out << Cut.new.run
Cut.class_eval do
  define_method(:made) { "cut-made" }
  alias_method :aliased, :other
  undef_method :hidden
end
out << Cut.new.run
Base.class_eval { undef_method :gone }
out << Base.new.run << Dropped.new.run
class Base
  def solo = "again"
end
out << Base.new.run
out
