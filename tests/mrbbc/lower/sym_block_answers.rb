# A Symbol block keeps what its Symbol was last found to be for a kind of receiver (YIELD_SYMS): a builtin, a case mapping of
# a String, or the program's method for the plain instances of a class. Each list runs several times, so the later rounds are
# hits, and a def, a reopened core class, a singleton method, an extend, an alias, an accessor, a define_method body and a
# subclass in between must change the answers as a fresh lookup would.
class Pt
  attr_reader :x
  def initialize(x)
    @x = x
  end
  def up
    @x + 1
  end
  def label
    "pt#{@x}"
  end
  define_method(:dm) { @x * 10 }
  alias_method :same, :up
end
class Pt3 < Pt
  def up
    @x + 3
  end
end
module Loud
  def label
    "LOUD#{@x}"
  end
end
class StrSub < String
  def upcase
    "sub:" + super
  end
end

out = []
words = %w[alpha Beta gamma]
syms = [:alpha, :Beta]
pts = [Pt.new(1), Pt.new(2), Pt3.new(3), Pt.new(4)]
mixed = ["a", :b, "c", StrSub.new("d"), "e"]

3.times do
  out << words.map(&:upcase) << words.map(&:capitalize) << words.map(&:swapcase) << words.map(&:size)
  out << syms.map(&:upcase) << syms.map(&:to_s) << [1, 2.5, nil, :s, "t"].map(&:to_s)
  out << mixed.map(&:upcase)
  out << pts.map(&:up) << pts.map(&:x) << pts.map(&:label) << pts.map(&:dm) << pts.map(&:same)
  out << [[1, 2], [3]].map(&:first) << [[1, 2], [3]].map(&:size) << [{ a: 1 }, {}].map(&:empty?)
end

# a method of the program under the name, for the class and for a core class
class Pt
  def up
    @x + 100
  end
end
class String
  def swapcase
    "swapped"
  end
end
2.times { out << pts.map(&:up) << pts.map(&:same) << words.map(&:swapcase) << words.map(&:upcase) }

# a singleton method and an extend on one of the receivers
one = pts[1]
def one.up
  -1
end
pts[3].extend(Loud)
2.times { out << pts.map(&:up) << pts.map(&:label) }

# the method removed again: the superclass's is back
class Pt3
  remove_method :up
end
2.times { out << words.map(&:swapcase) << pts.map(&:up) }

# an argument error and a missing method are not kept as answers
class Pt
  def need(a)
    a
  end
end
errs = []
2.times do
  begin
    pts.map(&:need)
  rescue ArgumentError => e
    errs << e.class
  end
  begin
    pts.map(&:nope)
  rescue NoMethodError => e
    errs << e.class
  end
  begin
    [1, 2].map(&:upcase)
  rescue NoMethodError => e
    errs << e.class
  end
end
out << errs

# the same Symbol through a Proc made of it, and with a second argument
up = :upcase.to_proc
out << words.map(&up) << up.call("x") << :+.to_proc.call(1, 2) << [[1, 2], [3, 4]].inject(&:+)
out
