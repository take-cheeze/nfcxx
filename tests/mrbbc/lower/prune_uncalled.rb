# --prune-uncalled (prune_uncalled.flags): the bodies of unused_helper, chain_dead (and only_from_unused, called only from it),
# dead_singleton, dead_private, Inner#last_def, top_dead and reached_only_here (named only by a pruned body) are left out; each
# def still defines its method.
class Shape
  def initialize(w) = @w = w
  def area = @w * @w
  def unused_helper = [1, 2, 3].map { |x| x * @w }.sum + reached_only_here
  def reached_only_here = 1
  def only_from_unused = 42
  def chain_dead = only_from_unused + 1
  def self.dead_singleton = :gone
  private def dead_private = 7
  def to_s = "Shape(#{@w})"
  def <=>(other) = area <=> other.area
  class Inner
    def used = :inner
    def last_def = :never
  end
end
def top_dead(x) = x.map { |y| y + 1 }
def top_used(x) = x * 2
s = Shape.new(3)
names = [%w[unused_ helper], %w[chain_ dead], %w[dead_ private]].map(&:join)
flags = [names.map { |n| s.respond_to?(n, true) }, Shape.respond_to?(%w[dead_ singleton].join), respond_to?(%w[top_ dead].join, true)]
[s.area, s.to_s, top_used(4), Shape::Inner.new.used, Shape.new(5) <=> s, flags]
