# A constant of a `class << self` body is read in that body and in its methods; a name outside reads the class's own or the top level's;
# `::Name` reads the top level's.
SC = :top
class Reg
  SC = :class
  class << self
    SC = :single
    TABLE = [1, 2].freeze
    def sc = SC
    def table = TABLE
  end
  def sc = SC
end
module Out
  def self.top = ::SC
  def self.tops = [::Reg.sc, ::Reg.new.sc]
end
[Reg.sc, Reg.new.sc, Reg.table, Out.top, Out.tops]
