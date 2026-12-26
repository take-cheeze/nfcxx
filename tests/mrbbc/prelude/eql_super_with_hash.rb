class Rec
  attr_reader :id
  def initialize(id) = @id = id
  def eql?(o, *rest)
    super || (o.is_a?(Rec) && o.id == id)
  end
  def hash = id.hash
  def ==(o) = super || eql?(o)
end
class Wrap < Rec
  def eql?(...) = super
end
a = Rec.new(1); b = Rec.new(1)
p a.eql?(b), a.eql?(a), a.eql?(Rec.new(2)), a == b, a == 3
p({a => 1}[b], [a, b, Rec.new(2)].uniq.size)
p Wrap.new(1).eql?(Wrap.new(1)), Wrap.new(1).eql?(Wrap.new(3))
p [1, a, Wrap.new(4)].map { |x| x.eql?(1) }
