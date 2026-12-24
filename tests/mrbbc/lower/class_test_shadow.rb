# ISA_INLINE (class_test) where the class is not the one the name suggests: `Struct` and `String` of the program's own, a class
# assigned under another name, a constant chosen at run time, and a class defined after a method of it is first called.
module Own
  class Maker
    def initialize(*a); end
  end
  class Struct
    def self.new(*a) = ::String
  end
  Made = Struct.new(:a)
  class String; end
  def self.tests(v) = [v.is_a?(Made), v.is_a?(String), String === v, Made === v]
  def self.pick(v)
    case v
    when Made then :made
    when String then :own
    else :no
    end
  end
end
module Late
  Name = String
  def self.test(v) = v.is_a?(Late::Name)
end
class Pair; end
Other = Pair
def other(v)
  case v
  when Other then :other
  else :no
  end
end
def bits(a) = a.map { |x| x ? "1" : "0" }.join
vals = ["s", Own::String.new, Pair.new, [1], 3, nil]
[vals.map { |v| bits(Own.tests(v)) }, vals.map { |v| Own.pick(v) }, vals.map { |v| Late.test(v) }, vals.map { |v| other(v) }]
