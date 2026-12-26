# --no-sym-names: a constant no string names, when its static node does not link (set twice, or in another order)
class Limits
  LOW = 1
  LOW = 2 if LOW == 1
  HIGH = 9
  NAMES = %w[a b].freeze
  attr_accessor :low, :high

  def initialize
    @low = LOW
    @high = HIGH
  end

  def names; NAMES end
end

module Later
  FIRST = :a if Limits.new.low == 1
  SECOND = :b
  THIRD = nil
  def self.all; [SECOND, THIRD] end
end

l = Limits.new
l.high += 1
p [l.low, l.high, l.names, Limits::HIGH, Later.all]
def missing
  Later::FIRST
rescue NameError => e
  e.message
end
missing
